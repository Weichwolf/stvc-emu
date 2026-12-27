// SPDX-License-Identifier: GPL-3.0-only
#include "host/midi.hpp"

#include <fstream>
#include <stdexcept>

namespace stvc {
namespace {
using Data = std::span<const std::uint8_t>;
constexpr std::size_t max_file = std::size_t{16} * 1024 * 1024;
constexpr std::size_t max_events = 1U << 20;
constexpr std::size_t max_wire_bytes = std::size_t{8} * 1024 * 1024;
constexpr std::uint64_t max_frames = (0xffffffffU - 36) / sizeof(Frame);

void check(bool ok, const char *reason) {
  if (!ok) { throw std::runtime_error(std::string("MIDI file: ") + reason); }
}

class Reader {
public:
  explicit Reader(Data data) : remaining_(data) {}

  [[nodiscard]] bool empty() const { return remaining_.empty(); }

  Data take(std::size_t count) {
    check(count <= remaining_.size(), "truncated data");
    auto result = remaining_.first(count);
    remaining_ = remaining_.subspan(count);
    return result;
  }

  std::uint8_t byte() { return take(1)[0]; }

  unsigned number(unsigned count) {
    unsigned value = 0;
    for (auto next : take(count)) { value = value * 256 + next; }
    return value;
  }

  unsigned vlq() {
    unsigned value = 0;
    for (unsigned j = 0; j < 4; ++j) {
      auto next = byte();
      value = (value << 7) | (next & 127);
      if (next < 128) { return value; }
    }
    throw std::runtime_error("MIDI file: oversized variable-length quantity");
  }

private:
  Data remaining_;
};

struct Event {
  std::uint64_t tick;
  unsigned offset, length, tempo;
};

class Tracks {
public:
  void read(Reader track) {
    std::uint64_t tick = 0;
    std::uint8_t running = 0;
    bool sysex = false;
    while (!track.empty()) {
      tick += track.vlq();
      auto first = track.byte();
      const auto start = unsigned(payload_.size());
      if (first == 0xff) {
        running = 0;
        auto kind = track.byte();
        Reader meta(track.take(track.vlq()));
        if (kind == 0x2f) {
          check(!sysex && meta.empty() && track.empty(), "invalid end of track");
          event(tick, start);
          return;
        }
        if (kind == 0x51) {
          auto tempo = meta.number(3);
          check(meta.empty() && tempo, "invalid tempo");
          event(tick, start, tempo);
        }
        continue;
      }
      if (first == 0xf0 || first == 0xf7) {
        running = 0;
        auto data = track.take(track.vlq());
        if (first == 0xf0) {
          check(!sysex, "nested SysEx");
          payload_.push_back(first);
          sysex = true;
        }
        // A standalone F7 escapes raw data. A continuation carries no
        // extra status byte on the wire.
        if (sysex && !data.empty() && data.back() == 0xf7) { sysex = false; }
        payload_.insert(payload_.end(), data.begin(), data.end());
      } else {
        check(!sysex && first < 0xf0, "invalid status or interrupted SysEx");
        if (first >= 128) { running = first; }
        check(running != 0, "missing running status");
        payload_.push_back(running);
        auto data = first < 128 ? first : track.byte();
        check(data < 128, "invalid channel data");
        payload_.push_back(data);
        if ((running & 0xe0) != 0xc0) {
          data = track.byte();
          check(data < 128, "invalid channel data");
          payload_.push_back(data);
        }
      }
      event(tick, start);
    }
    throw std::runtime_error("MIDI file: missing end of track");
  }

  Sequence timeline(unsigned division, MidiPort port) {
    std::stable_sort(events_.begin(), events_.end(), [](const auto &a, const auto &b) {
      return a.tick < b.tick;
    });
    Sequence result;
    result.bytes.reserve(payload_.size());
    MidiClock wire(port);
    std::uint64_t tick = 0;
    unsigned tempo = 500000;
    // Sum elapsed tick * microseconds/quarter * samples/s exactly. A
    // four-byte delta with a three-byte tempo can exceed a 64-bit product.
    __uint128_t elapsed = 0;
    const auto scale = std::uint64_t(division) * 1000000;
    for (const auto &e : events_) {
      elapsed += __uint128_t(e.tick - tick) * tempo * sample_rate;
      tick = e.tick;
      check(elapsed <= __uint128_t(max_frames) * scale, "track exceeds WAV capacity");
      const auto frame = std::uint64_t((elapsed + scale - 1) / scale);
      if (e.tempo) { tempo = e.tempo; }
      for (auto b : std::span(payload_).subspan(e.offset, e.length)) {
        result.bytes.push_back(wire.send({frame, b}));
      }
      result.frames = frame;
    }
    if (!result.bytes.empty()) {
      result.frames = std::max(result.frames, result.bytes.back().frame + 1);
    }
    check(result.frames <= max_frames, "serialized events exceed WAV capacity");
    return result;
  }

private:
  std::vector<std::uint8_t> payload_;
  std::vector<Event> events_;

  void event(std::uint64_t tick, unsigned start, unsigned tempo = 0) {
    check(events_.size() < max_events && payload_.size() <= max_wire_bytes,
          "event budget exceeded");
    events_.push_back({tick, start, unsigned(payload_.size()) - start, tempo});
  }
};
}

Sequence decode_midi(Data file, MidiPort port) {
  check(file.size() <= max_file, "file exceeds 16 MiB");
  Reader src(file);
  check(src.number(4) == 0x4d546864, "expected MThd");
  Reader header(src.take(src.number(4)));
  auto format = header.number(2);
  auto count = header.number(2);
  auto division = header.number(2);
  check((format == 0 && count == 1) || (format == 1 && count), "expected SMF format 0 or 1");
  check(division && division < 32768, "expected positive PPQN division");
  Tracks tracks;
  while (!src.empty()) {
    auto kind = src.number(4);
    auto chunk = src.take(src.number(4));
    if (kind != 0x4d54726b) { continue; }
    check(count != 0, "extra track");
    tracks.read(Reader(chunk));
    --count;
  }
  check(!count, "missing track");
  return tracks.timeline(division, port);
}

Sequence read_midi(const std::filesystem::path &file, MidiPort port) {
  std::ifstream in(file, std::ios::binary | std::ios::ate);
  check(in && in.tellg() >= 0 && in.tellg() <= std::streamoff(max_file),
        "cannot open file or size exceeds 16 MiB");
  std::vector<std::uint8_t> bytes(static_cast<std::size_t>(in.tellg()));
  in.seekg(0);
  in.read(reinterpret_cast<char *>(bytes.data()), std::streamsize(bytes.size()));
  check(in.good(), "read failed");
  return decode_midi(bytes, port);
}

std::span<const MidiByte> take_midi(std::span<const MidiByte> &input, std::uint64_t end) noexcept {
  auto n = std::size_t{};
  while (n < input.size() && input[n].frame < end) { ++n; }
  auto result = input.first(n);
  input = input.subspan(n);
  return result;
}
} // namespace stvc
