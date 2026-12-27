// SPDX-License-Identifier: GPL-3.0-only
#include "instrument/instrument.hpp"

#include "bus.hpp"

#include <algorithm>
#include <limits>
#include <sstream>
#include <stdexcept>

namespace stvc {
namespace {
constexpr unsigned slice = dma_frames;
static_assert(block_frames % slice == 0);
constexpr std::uint64_t never = std::numeric_limits<std::uint64_t>::max();
}

struct Instrument::Impl {
  Bus bus;
  std::array<armv7::Memory::Region, 4> regions;
  armv7::Core core;
  std::uint64_t epoch = 0, next_key = never, audio_frames = 0;
  bool key_pending = false, booted = false;

  Impl(Firmware &firmware, const Program &program, Storage &storage, MidiPort port)
      : bus(storage, firmware.descriptor(), port),
        regions{{{flash_base, firmware.loader(), true, false, true},
                 {app_base, firmware.text(), true, false, true},
                 {tables_base, firmware.tables(), true, false, false},
                 {ram_base, bus.ram}}},
        core({regions}, bus.handlers()) {
    bus.core = &core;
    (void)core.install(program.code, 0);
  }

  [[noreturn]] void failure(std::string_view description) const {
    const auto state = core.state();
    std::ostringstream log;
    log << description << " at PC 0x" << std::hex << state.registers.r[15] << " vector base 0x"
        << bus.vector_base();
    if (state.fault.kind != armv7::Fault::Kind::none) {
      log << ", " << state.fault.reason << (state.fault.writing ? " writing" : " reading") << " 0x"
          << state.fault.address;
    }
    log << std::dec << ", cycles " << state.progress.base_cycles << ", audio frames "
        << audio_frames;
    throw std::runtime_error(log.str());
  }

  void interrupt(unsigned irq, bool pending) {
    if (!pending || !bus.enabled(irq)) { return; }
    const armv7::InterruptRequest request{irq + 16, bus.priority(irq), bus.vector_base()};
    if (!core.interrupt_ready(request)) { return; }
    core.interrupt(request);
    if (irq == key_irq) {
      key_pending = false;
      ++bus.stats.scan_interrupts;
    } else if (irq == Usb::irq) {
      ++bus.stats.usb_interrupts;
    } else {
      ++bus.stats.serial_interrupts;
    }
  }

  void advance(std::uint64_t deadline, InstructionProbe *probe = nullptr) {
    for (;;) {
      const auto now = core.state().progress.base_cycles;
      const auto period = bus.timer_period();
      if (!period) {
        next_key = never;
        key_pending = false;
      } else if (next_key == never) {
        next_key = now + period;
      }
      if (now >= next_key && period) {
        bus.scan_keys();
        key_pending = true;
        next_key += period;
      }
      if (now >= deadline) { return; }
      interrupt(key_irq, key_pending);
      interrupt(serial_irq, bus.serial_pending());
      if (bus.port == MidiPort::usb) { interrupt(Usb::irq, bus.usb.pending()); }
      const bool step = probe && probe->before(core.registers(), bus.ram);
      const auto result = step ? core.run(1) : core.run_until(std::min(deadline, next_key));
      if (result.execution == armv7::ExecutionState::yielded) { return; }
      if (result.execution != armv7::ExecutionState::ready) { failure("processor stopped"); }
    }
  }

  void tick(InstructionProbe *probe = nullptr) {
    bus.advance_serial();
    if (bus.port == MidiPort::usb && (core.state().registers.xpsr & 511) == 0) {
      bus.usb.step(bus.stats.frames, bus.sent, bus.sent_count, bus.stats);
    }
    audio_frames += slice;
    const auto deadline = epoch + audio_frames * hclk / sample_rate;
    advance(deadline, probe);
  }

  void boot() {
    if (booted) { throw std::logic_error("instrument is already running"); }
    bus.update_panel();
    core.reset(flash_base);
    while (!bus.audio) {
      const auto now = core.state().progress.base_cycles;
      if (now > 2ULL * hclk) { failure("no audio DMA"); }
      advance(now + 100000);
    }
    epoch = core.state().progress.base_cycles;
    if (bus.vector_base() != app_base || bus.get(rx_dma + 4) != 512 || bus.get(tx_dma + 4) != 512) {
      failure("unexpected DMA configuration");
    }
    while (!bus.unmuted) {
      if (audio_frames > sample_rate * 2ULL) { failure("codec stayed muted"); }
      tick();
      if (bus.unmuted) { break; }
      for (unsigned j = 0; j < slice; ++j) {
        Frame muted;
        bus.transfer(muted, {});
      }
    }
    if (bus.port == MidiPort::usb) {
      bus.usb.attach();
      const auto attached = audio_frames;
      while (!bus.usb.ready()) {
        if (audio_frames - attached > sample_rate / 2) {
          failure("USB enumeration stalled at stage " + std::to_string(bus.usb.stage()));
        }
        tick();
        for (unsigned j = 0; j < slice; ++j) {
          Frame muted;
          bus.transfer(muted, {});
        }
      }
    }
    bus.stats.warmup_frames = audio_frames - slice;
    audio_frames = 0;
    epoch = core.state().progress.base_cycles;
    bus.sent_count = 0;
    booted = true;
  }

  void render(Block &output,
              const Block &input,
              std::span<const MidiByte> midi,
              InstructionProbe *probe) {
    if (!booted) { throw std::logic_error("boot the instrument first"); }
    const auto end = bus.stats.frames + block_frames;
    if (!midi.empty() && (midi.front().frame < bus.stats.frames || midi.back().frame >= end ||
                          !std::ranges::is_sorted(midi, {}, &MidiByte::frame))) {
      throw std::invalid_argument("unordered MIDI or event outside block");
    }
    bus.sent_count = 0;
    bus.update_panel();
    for (unsigned first = 0; first < block_frames; first += slice) {
      while (!midi.empty() && midi.front().frame < bus.stats.frames + slice) {
        bus.receive(midi.front().data);
        midi = midi.subspan(1);
      }
      tick(probe);
      for (unsigned j = first; j < first + slice; ++j) { bus.transfer(output[j], input[j]); }
      bus.stats.frames += slice;
    }
  }
};

Instrument::Instrument(Firmware &firmware, const Program &program, Storage &storage, MidiPort port)
    : impl_(std::make_unique<Impl>(firmware, program, storage, port)) {}

MidiPort Instrument::port() const noexcept {
  return impl_->bus.port;
}

Instrument::~Instrument() = default;

void Instrument::boot() {
  impl_->boot();
}

void Instrument::render(Block &output,
                        const Block &input,
                        std::span<const MidiByte> midi,
                        InstructionProbe *probe) {
  impl_->render(output, input, midi, probe);
}

Metrics Instrument::metrics() const {
  auto result = impl_->bus.stats;
  result.work = impl_->core.state().progress;
  return result;
}

const Display &Instrument::display() const {
  return impl_->bus.display;
}

Panel &Instrument::panel() {
  return impl_->bus.panel;
}

std::span<const MidiByte> Instrument::transmitted() const {
  return std::span(impl_->bus.sent).first(impl_->bus.sent_count);
}

std::span<const std::byte> Instrument::ram() const {
  return impl_->bus.ram;
}
} // namespace stvc
