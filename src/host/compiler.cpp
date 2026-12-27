// SPDX-License-Identifier: GPL-3.0-only
#include "host/compiler.hpp"

#include "host/digest.hpp"

#include <algorithm>
#include <deque>
#include <fstream>
#include <future>
#include <iostream>
#include <llvm/Bitcode/BitcodeReader.h>
#include <llvm/ExecutionEngine/Orc/LLJIT.h>
#include <llvm/IR/LegacyPassManager.h>
#include <llvm/IR/Verifier.h>
#include <llvm/Object/ObjectFile.h>
#include <llvm/Passes/PassBuilder.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/TargetSelect.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/Target/TargetMachine.h>
#include <mutex>
#include <thread>

namespace stvc {
namespace {
namespace fs = std::filesystem;
using Target = llvm::orc::JITTargetMachineBuilder;
using Object = std::unique_ptr<llvm::MemoryBuffer>;
using Symbols = armv7::NativeSymbols;

template <class T> T unwrap(llvm::Expected<T> value) {
  if (!value) { throw std::runtime_error(llvm::toString(value.takeError())); }
  return std::move(*value);
}

Target native_target() {
  static std::once_flag once;
  std::call_once(once, [] {
    if (llvm::InitializeNativeTarget() || llvm::InitializeNativeTargetAsmPrinter()) {
      throw std::runtime_error("unable to initialize the native LLVM target");
    }
  });
  auto target = unwrap(Target::detectHost());
  target.setCodeGenOptLevel(llvm::CodeGenOptLevel::Aggressive);
  return target;
}

std::string pipeline(const Target &target) {
  return digest("stvc-native-1/O3/" LLVM_VERSION_STRING "/" + target.getTargetTriple().str() + "/" +
                target.getCPU() + "/" + target.getFeatures().getString());
}

void optimize(llvm::Module &module, llvm::TargetMachine &machine) {
  llvm::PassBuilder passes(&machine);
  llvm::LoopAnalysisManager loops;
  llvm::FunctionAnalysisManager functions;
  llvm::CGSCCAnalysisManager calls;
  llvm::ModuleAnalysisManager modules;
  passes.registerLoopAnalyses(loops);
  passes.registerFunctionAnalyses(functions);
  passes.registerCGSCCAnalyses(calls);
  passes.registerModuleAnalyses(modules);
  passes.crossRegisterProxies(loops, functions, calls, modules);
  auto pipeline = passes.buildPerModuleDefaultPipeline(llvm::OptimizationLevel::O3);
  pipeline.run(module, modules);
}

Object generate(Target target, const std::string &name, const std::string &ir) {
  llvm::LLVMContext context;
  auto module = unwrap(llvm::parseBitcodeFile(llvm::MemoryBufferRef(ir, name), context));
  auto machine = unwrap(target.createTargetMachine());
  module->setTargetTriple(target.getTargetTriple().str());
  module->setDataLayout(machine->createDataLayout());
  optimize(*module, *machine);
  llvm::SmallVector<char, 0> bytes;
  llvm::raw_svector_ostream sink(bytes);
  llvm::legacy::PassManager backend;
  if (machine->addPassesToEmitFile(backend, sink, nullptr, llvm::CodeGenFileType::ObjectFile)) {
    throw std::runtime_error("LLVM cannot emit native objects on this host");
  }
  backend.run(*module);
  return llvm::MemoryBuffer::getMemBufferCopy(sink.str(), name);
}

// The compiler names each unit by the complete input and the core version.
// A separate directory identifies the host ABI, features and optimization.
// Only use a private, trusted local cache of native objects.
class Cache {
public:
  Cache(const fs::path &path, const Target &target) {
    if (path.empty()) { return; }
    root_ = path / pipeline(target);
    fs::create_directories(root_);
  }

  [[nodiscard]] Object read(const std::string &name) const {
    if (root_.empty()) { return {}; }
    auto cached = llvm::MemoryBuffer::getFile((root_ / name).string(), false, false);
    if (!cached) { return {}; }
    auto data = (*cached)->getBuffer();
    if (data.size() <= 64 || data.take_front(64) != digest(name + data.drop_front(64).str())) {
      return {};
    }
    return llvm::MemoryBuffer::getMemBufferCopy(data.drop_front(64), name);
  }

  void store(const std::string &name, const llvm::MemoryBuffer &object) const {
    if (root_.empty()) { return; }
    auto bytes = object.getBuffer();
    auto hash = digest(name + bytes.str());
    auto tmp = unwrap(llvm::sys::fs::TempFile::create((root_ / "compile-%%%%%%").string()));
    {
      llvm::raw_fd_ostream writer(tmp.FD, false);
      writer << hash << bytes;
      writer.flush();
      if (writer.has_error()) {
        writer.clear_error();
        llvm::consumeError(tmp.discard());
        throw std::runtime_error("cannot write the native cache");
      }
    }
    if (auto error = tmp.keep((root_ / name).string())) {
      throw std::runtime_error(llvm::toString(std::move(error)));
    }
  }

private:
  fs::path root_;
};

class Builder {
public:
  explicit Builder(const Prepare &options)
      : cache_(options.cache, target_),
        limit_(options.threads ? options.threads
                               : std::max(1U, std::thread::hardware_concurrency())),
        verbose_(options.verbose) {
    if (limit_ > 256) { throw std::invalid_argument("too many compiler workers"); }
    jit_ = unwrap(llvm::orc::LLJITBuilder().setJITTargetMachineBuilder(target_).create());
  }

  Program prepare(const armv7::CodeImage &image) {
    auto native = armv7::Core::compile(image, {}, {this, emit, finish, reuse});
    return {std::move(native), reused_, compiled_};
  }

private:
  Target target_ = native_target();
  Cache cache_;
  unsigned limit_, reused_ = 0, compiled_ = 0, loaded_ = 0;
  bool verbose_;
  std::shared_ptr<llvm::orc::LLJIT> jit_;
  std::vector<Symbols::Symbol> symbols_;
  std::uint64_t bytes_ = 0;
  // Keep futures last. On failure their tasks join before the cache goes away.
  std::deque<std::future<Object>> pending_;

  void collect() {
    auto object = pending_.front().get();
    pending_.pop_front();
    auto file = unwrap(llvm::object::ObjectFile::createObjectFile(object->getMemBufferRef()));
    for (const auto &section : file->sections()) {
      if (section.isText()) { bytes_ += section.getSize(); }
    }
    file.reset();
    if (auto error = jit_->addObjectFile(std::move(object))) {
      throw std::runtime_error(llvm::toString(std::move(error)));
    }
    ++loaded_;
    if (verbose_ && !(loaded_ % 16)) { std::cerr << "Prepared " << loaded_ << " units\n"; }
  }

  static bool reuse(void *owner, std::string_view name) {
    auto &self = *static_cast<Builder *>(owner);
    if (self.pending_.size() >= self.limit_) { self.collect(); }
    auto cached = self.cache_.read(std::string(name));
    if (!cached) { return false; }
    self.pending_.push_back(std::async(
        std::launch::deferred, [obj = std::move(cached)]() mutable { return std::move(obj); }));
    ++self.reused_;
    return true;
  }

  static void emit(void *owner, std::string_view name, std::span<const std::byte> bitcode) {
    auto &self = *static_cast<Builder *>(owner);
    auto ir = std::string(reinterpret_cast<const char *>(bitcode.data()), bitcode.size());
    self.pending_.push_back(
        std::async(std::launch::async, [&self, name = std::string(name), ir = std::move(ir)] {
          auto result = generate(self.target_, name, ir);
          self.cache_.store(name, *result);
          return result;
        }));
    ++self.compiled_;
  }

  static Symbols finish(void *owner, std::span<const std::string> exports) {
    auto &self = *static_cast<Builder *>(owner);
    while (!self.pending_.empty()) { self.collect(); }
    for (const auto &name : exports) {
      auto address = unwrap(self.jit_->lookup(name));
      self.symbols_.push_back({name, static_cast<std::uintptr_t>(address.getValue())});
    }
    return {self.symbols_, self.jit_, {.identity = {}, .native_bytes = self.bytes_}, {}};
  }
};
}

Program compile(const armv7::CodeImage &image, const Prepare &options) {
  return Builder(options).prepare(image);
}
} // namespace stvc
