// SPDX-License-Identifier: GPL-3.0-only
// Re-execute complete OS audio calls in Unicorn. The VM continues to
// execute the same calls. No result is fed back into the VM.
#include "host/render.hpp"
#include "support.hpp"

#include <algorithm>
#include <unicorn/unicorn.h>

namespace {
using namespace stvc;
using test::check;
constexpr unsigned strings = 0x0801ff6c, vocoder = 0x0801edf0;
constexpr unsigned calls_per_program = 12;

void require(uc_err err) {
  if (err != UC_ERR_OK) { throw std::runtime_error(uc_strerror(err)); }
}

class Replay final : public InstructionProbe {
public:
  explicit Replay(Firmware &firmware) {
    uc_engine *handle = nullptr;
    // Unicorn's C API combines these enum flags to request Thumb M-class.
    // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
    require(uc_open(UC_ARCH_ARM, uc_mode(UC_MODE_THUMB | UC_MODE_MCLASS), &handle));
    engine_.reset(handle);
    // The library macro encodes direction and count in the control number.
    // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
    require(uc_ctl_set_cpu_model(handle, UC_CPU_ARM_CORTEX_M4));
    require(uc_mem_map(handle, flash_base, 0x80000, UC_PROT_READ | UC_PROT_EXEC));
    require(uc_mem_write(handle, flash_base, firmware.loader().data(), firmware.loader().size()));
    require(uc_mem_write(
        handle, app_base, firmware.application().data(), firmware.application().size()));
    require(uc_mem_map(handle, ram_base, ram_size, UC_PROT_READ | UC_PROT_WRITE));
    // Prime Unicorn's first-use FP state using the OS startup VMSR before
    // loading the first real snapshot. No test code is injected into flash.
    write(UC_ARM_REG_C1_C0_2, 0xf00000);
    write(UC_ARM_REG_FPEXC, 0x40000000);
    write(UC_ARM_REG_R3, 0x07000000);
    require(uc_emu_start(handle, 0x08019acf, 0x08019ad2, 0, 1));
    check((read(UC_ARM_REG_CONTROL) & 7) == 4, "Unicorn FP initialization");
  }

  unsigned calls = 0, output_bytes = 0, active_calls = 0;

  bool before(const armv7::Registers &cpu, std::span<const std::byte> ram) override {
    if (calls == calls_per_program) { return false; }
    auto pc = cpu.r[15];
    if (stop_ && pc == stop_) {
      compare(cpu, ram);
      ++calls;
      stop_ = 0;
    } else if (!stop_ && (pc == strings || pc == vocoder)) {
      start(cpu, ram);
    }
    return calls < calls_per_program;
  }

private:
  std::unique_ptr<uc_engine, decltype(&uc_close)> engine_{nullptr, uc_close};
  std::array<std::byte, ram_size> expected_{};
  unsigned stop_ = 0, offset_ = 0, size_ = 0;

  void write(int id, std::uint32_t value) { require(uc_reg_write(engine_.get(), id, &value)); }

  std::uint32_t read(int id) const {
    std::uint32_t value = 0;
    require(uc_reg_read(engine_.get(), id, &value));
    return value;
  }

  static int general(int index) {
    constexpr int special[] = {UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_PC};
    return index < 13 ? UC_ARM_REG_R0 + index : special[index - 13];
  }

  void start(const armv7::Registers &cpu, std::span<const std::byte> ram) {
    check(cpu.control == 4 && !(cpu.xpsr & 511), "expected FP thread mode");
    stop_ = cpu.r[14] & ~1U;
    const bool short_block = cpu.r[15] == strings;
    offset_ = cpu.r[short_block ? 1 : 2] - ram_base;
    size_ = short_block ? 128 : 1024;
    check(stop_ && offset_ <= ram_size - size_, "invalid renderer arguments");
    for (int i = 0; i < 16; ++i) { write(general(i), cpu.r[i]); }
    for (int i = 0; i < 32; ++i) { write(UC_ARM_REG_S0 + i, cpu.s[i]); }
    write(UC_ARM_REG_XPSR_NZCVQG, cpu.xpsr);
    write(UC_ARM_REG_FPSCR, cpu.fpscr);
    require(uc_mem_write(engine_.get(), ram_base, ram.data(), ram.size()));
    require(uc_emu_start(engine_.get(), cpu.r[15] | 1U, stop_, 0, 2000000));
    check(read(UC_ARM_REG_PC) == stop_, "Unicorn did not return from renderer");
    require(uc_mem_read(engine_.get(), ram_base, expected_.data(), expected_.size()));
  }

  void compare(const armv7::Registers &cpu, std::span<const std::byte> ram) {
    for (int i = 0; i < 16; ++i) { check(read(general(i)) == cpu.r[i], "core register mismatch"); }
    for (int i = 0; i < 32; ++i) {
      check(read(UC_ARM_REG_S0 + i) == cpu.s[i], "FP register mismatch");
    }
    check(read(UC_ARM_REG_XPSR) == cpu.xpsr && read(UC_ARM_REG_FPSCR) == cpu.fpscr &&
              (read(UC_ARM_REG_CONTROL) & 7) == cpu.control,
          "status register mismatch");
    auto output = ram.subspan(offset_, size_);
    check(std::ranges::equal(output, std::span(expected_).subspan(offset_, size_)),
          "renderer PCM differs from Unicorn");
    output_bytes += size_;
    active_calls += std::ranges::any_of(output, [](std::byte b) { return b != std::byte{}; });

    // Only the VM runs nested key scans and live RX DMA during the call.
    // Exclude their time word, the RX ring and the top 2 KiB of IRQ and
    // call-stack scratch. Always check the complete output above.
    for (std::size_t j = 0; j < ram_size - 2048; ++j) {
      if ((j >= 0x13f8 && j < 0x13fc) || (j >= 0x1514 && j < 0x1d14)) { continue; }
      if (ram[j] != expected_[j]) {
        std::cerr << "RAM mismatch at 0x" << std::hex << ram_base + j << std::dec << '\n';
        throw std::runtime_error("renderer state differs from Unicorn");
      }
    }
  }
};

std::vector<Frame> render_case(Instrument &guest, unsigned slot, Replay *probe) {
  guest.boot();
  constexpr std::uint64_t blocks = 80;
  auto load = load_test({blocks * block_frames, slot, 9}, MidiPort::din);
  std::span<const MidiByte> bytes(load.bytes);
  std::uint32_t seed = 1;
  std::vector<Frame> output;
  output.reserve(blocks * block_frames);
  for (std::uint64_t i = 0; i < blocks; ++i) {
    Block in, out;
    noise(in, seed);
    auto events = take_midi(bytes, (i + 1) * block_frames);
    guest.render(out, in, events, i >= 32 ? probe : nullptr);
    output.insert(output.end(), out.begin(), out.end());
  }
  check(bytes.empty() && !guest.metrics().overruns, "incomplete test input");
  return output;
}
}

int main(int argc, char **argv) {
  try {
    check(argc == 3 || (argc == 4 && std::string_view(argv[3]) == "--all"),
          "supply update, local cache and optional --all");
    Firmware firmware(argv[1]);
    auto program = firmware.prepare({argv[2]});
    unsigned calls = 0, bytes = 0, active = 0;
    for (unsigned i = 0; i <= 50; ++i) {
      if (argc == 3 && i != 0 && i != 42 && i != 43 && i != 49 && i != 50) { continue; }
      Storage initial(firmware), repeated(firmware);
      Instrument guest(firmware, program, initial);
      Instrument control(firmware, program, repeated);
      Replay probe(firmware);
      auto captured = render_case(guest, i, &probe);
      check(probe.calls == calls_per_program, "missing renderer return");
      check(captured == render_case(control, i, nullptr) &&
                std::ranges::equal(guest.ram(), control.ram()),
            "single-step probe changed PCM or final RAM");
      std::cout << "slot=" << i << " calls=" << probe.calls << " bytes=" << probe.output_bytes
                << " nonzero_calls=" << probe.active_calls << '\n'
                << std::flush;
      calls += probe.calls;
      bytes += probe.output_bytes;
      active += probe.active_calls;
    }
    check(active > 0, "no nonzero output");
    std::cout << "Unicorn matched " << calls << " calls, " << bytes << " PCM bytes, " << active
              << " active\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
