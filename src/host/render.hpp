// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "host/midi.hpp"
#include "host/wave.hpp"

namespace stvc {
struct Offline {
  std::filesystem::path midi, wave, input;
  std::uint64_t tail = 2ULL * sample_rate;
  std::uint64_t benchmark = 0;
  unsigned program = 0, keys = 49;
};

struct Report {
  std::uint64_t frames = 0, peak = 0, instructions = 0;
  double seconds = 0, slowest = 0;
  unsigned long_blocks = 0;

  [[nodiscard]] double speed() const { return double(frames) / sample_rate / seconds; }
};

// Technical load, one simultaneous key cluster held for the whole test.
struct TestLoad {
  std::uint64_t frames;
  unsigned program, keys;
};

[[nodiscard]] Sequence load_test(TestLoad request, MidiPort port = MidiPort::din);
void noise(Block &input, std::uint32_t &state) noexcept;
[[nodiscard]] Report render(Instrument &instrument, const Offline &request);
} // namespace stvc
