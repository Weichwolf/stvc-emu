// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "instrument/instrument.hpp"

#include <algorithm>
#include <filesystem>
#include <span>
#include <vector>

namespace stvc {
// The event date is the arrival time of its first byte. Keep the fractional
// frame across contiguous bytes and simultaneous messages on one cable.
class MidiClock {
public:
  // Reserve at most one USB event per three frames, even for a stream
  // of one-byte messages. The virtual host groups up to 16 event words
  // for each bulk transaction. Channel messages can span several bytes.
  explicit MidiClock(MidiPort port = MidiPort::din)
      : rate_(port == MidiPort::usb ? sample_rate / 3 : midi_bytes_per_second) {}

  [[nodiscard]] MidiByte send(MidiByte event) noexcept {
    auto start = std::max(next_, event.frame * rate_);
    next_ = start + sample_rate;
    return {(start + rate_ - 1) / rate_, event.data};
  }

private:
  unsigned rate_;
  std::uint64_t next_ = 0;
};

struct Sequence {
  std::vector<MidiByte> bytes;
  std::uint64_t frames = 0;
};

[[nodiscard]] Sequence decode_midi(std::span<const std::uint8_t> file,
                                   MidiPort port = MidiPort::din);
[[nodiscard]] Sequence read_midi(const std::filesystem::path &file, MidiPort port = MidiPort::din);
// Move just the bytes belonging to the next render interval.
[[nodiscard]] std::span<const MidiByte> take_midi(std::span<const MidiByte> &input,
                                                  std::uint64_t end) noexcept;
} // namespace stvc
