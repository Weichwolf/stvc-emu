// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "instrument/firmware.hpp"

#include <array>
#include <cstdint>
#include <span>

namespace stvc {
constexpr unsigned sample_rate = 44100;
constexpr unsigned block_frames = 128;
constexpr unsigned midi_bytes_per_second = 31250 / 10;
constexpr unsigned dma_frames = 4;

struct Frame {
  std::int32_t left{}, right{};
  bool operator==(const Frame &) const = default;
};

static_assert(sizeof(Frame) == 8);
using Block = std::array<Frame, block_frames>;

// Absolute frame on the 44.1 kHz timeline of the unmuted instrument.
struct MidiByte {
  std::uint64_t frame{};
  std::uint8_t data{};
  bool operator==(const MidiByte &) const = default;
};

struct Panel {
  std::array<std::uint16_t, 15> adc{
      2048, 2048, 2048, 2048, 2048, 2048, 2048, 2048, 2048, 2048, 3584, 2048, 0, 0, 4095};
  // The momentary octave switch rests in the center (PC14 and PC15 both high).
  std::array<std::uint16_t, 5> gpio{0, 0, 0xc000, 0x2000, 0x7e0b};
  // One bit per matrix position, low to high. The second contact normally
  // closes one scan later. Closing both together exposes the guest's first
  // scan behavior without changing any guest state.
  std::uint64_t keys = 0;
  bool simultaneous_contacts = false;
  [[nodiscard]] unsigned selector(unsigned index) const;
  void select(unsigned index, unsigned value);
};

struct Display {
  std::array<std::byte, 1024> pixels{};
  std::uint16_t leds = 0;

  // Vertical addressing. SPI sends all 64 bits of one column before
  // advancing to the next. Bit zero is the top row.
  [[nodiscard]] bool lit(unsigned x, unsigned y) const noexcept {
    return x < 128 && y < 64 &&
           (std::to_integer<unsigned>(pixels[8 * x + y / 8]) & (1U << (y % 8)));
  }
};

class Storage {
public:
  Storage();
  explicit Storage(Firmware &firmware);
  std::vector<std::byte> contents;
  bool modified = false;
};

enum class MidiPort : std::uint8_t { din, usb };

struct Metrics {
  std::uint64_t frames = 0, scan_interrupts = 0, serial_interrupts = 0;
  std::uint64_t received = 0, transmitted = 0, overruns = 0;
  std::uint64_t screen_transfers = 0, warmup_frames = 0;
  std::uint64_t usb_interrupts = 0, usb_in = 0, usb_out = 0, flash_stores = 0;
  armv7::Progress work{};
};

// Optional read-only probe for an offline block. Return true to observe
// the next instruction, false to resume ordinary deadline grants. Both
// views expire when the callback returns.
struct InstructionProbe {
  virtual ~InstructionProbe() = default;
  virtual bool before(const armv7::Registers &cpu, std::span<const std::byte> ram) = 0;
};

class Instrument {
public:
  Instrument(Firmware &firmware,
             const Program &program,
             Storage &storage,
             MidiPort port = MidiPort::din);
  ~Instrument();
  Instrument(const Instrument &) = delete;
  Instrument &operator=(const Instrument &) = delete;
  void boot();
  void render(Block &output,
              const Block &input,
              std::span<const MidiByte> midi = {},
              InstructionProbe *probe = nullptr);
  [[nodiscard]] MidiPort port() const noexcept;
  [[nodiscard]] Metrics metrics() const;
  [[nodiscard]] const Display &display() const;
  [[nodiscard]] Panel &panel();
  [[nodiscard]] std::span<const MidiByte> transmitted() const;
  [[nodiscard]] std::span<const std::byte> ram() const;

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};
} // namespace stvc
