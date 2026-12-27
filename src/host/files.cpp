// SPDX-License-Identifier: GPL-3.0-only
#include "host/files.hpp"

#include "host/digest.hpp"

#include <cerrno>
#include <fstream>
#include <stdexcept>
#include <system_error>
#include <unistd.h>

namespace stvc {
namespace fs = std::filesystem;

namespace {
constexpr std::string_view signature = "STVC1.30 flash v1\n";

[[noreturn]] void problem(const fs::path &path, int code = errno) {
  throw std::system_error(code, std::generic_category(), path.string());
}

std::string read_flash(const fs::path &path, std::span<std::byte> memory) {
  std::ifstream input(path, std::ios::binary);
  std::string header(signature.size(), ' '), hash(64, ' ');
  input.read(header.data(), std::streamsize(header.size()));
  input.read(hash.data(), std::streamsize(hash.size()));
  input.read(reinterpret_cast<char *>(memory.data()), std::streamsize(memory.size()));
  if (!input || header != signature || input.peek() != std::char_traits<char>::eof() ||
      digest(memory) != hash) {
    throw std::runtime_error("invalid or corrupt flash state: " + path.string());
  }
  return hash;
}
}

Output::Output(fs::path destination, bool replace)
    : destination_(std::move(destination)),
      temporary_(destination_.string() + ".tmp-XXXXXX"),
      replace_(replace) {
  if (!replace_ && fs::exists(destination_)) { problem(destination_, EEXIST); }
  int fd = ::mkstemp(temporary_.data());
  if (fd < 0) { problem(destination_); }
  file_ = ::fdopen(fd, "wb");
  if (!file_) {
    int reason = errno;
    ::close(fd);
    ::unlink(temporary_.c_str());
    problem(destination_, reason);
  }
}

Output::~Output() {
  if (file_) { std::fclose(file_); }
  if (!temporary_.empty()) { ::unlink(temporary_.c_str()); }
}

void Output::write(std::span<const std::byte> bytes) {
  if (!file_) { throw std::logic_error("closed output"); }
  if (!bytes.empty() && std::fwrite(bytes.data(), 1, bytes.size(), file_) != bytes.size()) {
    problem(destination_);
  }
}

void Output::finish() {
  if (!file_) { throw std::logic_error("closed output"); }
  auto file = file_;
  file_ = nullptr;
  if (std::fclose(file) != 0) { problem(destination_); }
  if (replace_) {
    if (::rename(temporary_.c_str(), destination_.c_str())) { problem(destination_); }
  } else {
    if (::link(temporary_.c_str(), destination_.c_str())) { problem(destination_); }
    if (::unlink(temporary_.c_str())) { problem(temporary_); }
  }
  temporary_.clear();
}

StateFile::StateFile(fs::path path) : path_(std::move(path)) {}

void StateFile::load(Storage &storage) {
  if (path_.empty()) { return; }
  if (fs::is_symlink(path_)) { throw std::runtime_error("use a regular flash state file"); }
  if (!fs::exists(path_)) { return; }
  if (!fs::is_regular_file(path_)) { throw std::runtime_error("expected a flash state file"); }
  original_ = read_flash(path_, storage.contents);
  storage.modified = false;
}

void StateFile::save(const Storage &storage) const {
  if (path_.empty() || (!storage.modified && !original_.empty())) { return; }
  Output file(path_, !original_.empty());
  auto hash = digest(storage.contents);
  file.write(std::as_bytes(std::span(signature)));
  file.write(std::as_bytes(std::span(hash)));
  file.write(storage.contents);
  if (!original_.empty()) {
    Storage current;
    if (fs::is_symlink(path_) || !fs::is_regular_file(path_) ||
        read_flash(path_, current.contents) != original_) {
      throw std::runtime_error("flash state changed during this run");
    }
  }
  file.finish();
}

void save_screen(const fs::path &file, const Display &display) {
  if (file.empty()) { return; }
  Output stream(file);
  constexpr std::string_view header = "P4\n128 64\n";
  stream.write(std::as_bytes(std::span(header)));
  // SPI sends vertical groups of eight pixels. PBM rows are MSB first.
  std::array<std::byte, 1024> pixels{};
  for (unsigned y = 0; y < 64; ++y) {
    for (unsigned x = 0; x < 128; ++x) {
      if (display.lit(x, y)) { pixels[16 * y + x / 8] |= std::byte(128U >> (x % 8)); }
    }
  }
  stream.write(pixels);
  stream.finish();
}
} // namespace stvc
