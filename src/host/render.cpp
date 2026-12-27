// SPDX-License-Identifier: GPL-3.0-only
#include "host/render.hpp"

#include <chrono>
#include <cmath>
#include <optional>

namespace stvc {
namespace {
using Clock = std::chrono::steady_clock;

double elapsed(Clock::time_point first) {
  return std::chrono::duration<double>(Clock::now() - first).count();
}
}

Sequence load_test(TestLoad request, MidiPort port) {
  const auto [frames, program, keys] = request;
  if (program > 127 || keys > 49) {
    throw std::invalid_argument("invalid test program or key count");
  }
  MidiClock wire(port);
  Sequence result;
  result.frames = frames;
  auto push = [&](unsigned value) { result.bytes.push_back(wire.send({0, std::uint8_t(value)})); };
  push(0xc0);
  push(program);
  for (unsigned j = 0; j < keys; ++j) {
    push(0x90);
    push(36 + j);
    push(99);
  }
  if (result.bytes.back().frame >= frames) {
    throw std::invalid_argument("test duration too short");
  }
  return result;
}

void noise(Block &input, std::uint32_t &state) noexcept {
  for (auto &frame : input) {
    state = state * 1664525 + 1013904223;
    auto sample = std::int32_t(state) / 3;
    frame = {sample, sample};
  }
}

Report render(Instrument &instrument, const Offline &request) {
  auto before = instrument.metrics();
  if (before.frames) { throw std::logic_error("offline render requires a fresh boot"); }
  auto begin = Clock::now();
  Sequence sequence;
  std::optional<WaveReader> input;
  if (!request.input.empty()) { input.emplace(request.input); }
  if (request.benchmark) {
    sequence = load_test({request.benchmark, request.program, request.keys}, instrument.port());
  } else {
    sequence = read_midi(request.midi, instrument.port());
    if (input) { sequence.frames = std::max(sequence.frames, input->frames()); }
    if (request.tail > wav_frame_limit || sequence.frames > wav_frame_limit - request.tail) {
      throw std::runtime_error("render exceeds RIFF duration");
    }
    sequence.frames += request.tail;
  }
  if (!sequence.frames || sequence.frames > wav_frame_limit) {
    throw std::runtime_error("invalid render duration");
  }
  std::optional<WaveWriter> output;
  if (!request.wave.empty()) { output.emplace(request.wave, sequence.frames); }
  auto events = std::span<const MidiByte>(sequence.bytes);
  std::uint32_t random = 1;
  Block in{}, out{};
  Report result;
  result.frames = sequence.frames;
  for (std::uint64_t frame = 0; frame < result.frames; frame += block_frames) {
    auto start = Clock::now();
    if (input) {
      input->next(in);
    } else if (request.benchmark) {
      noise(in, random);
    }
    instrument.render(out, in, take_midi(events, frame + block_frames));
    auto used = std::span(out).first(std::min<std::uint64_t>(block_frames, result.frames - frame));
    if (output) { output->write(used); }
    for (const auto &sample : used) {
      auto peak =
          std::max(std::abs(std::int64_t(sample.left)), std::abs(std::int64_t(sample.right)));
      result.peak = std::max(result.peak, std::uint64_t(peak));
    }
    auto duration = elapsed(start);
    result.slowest = std::max(result.slowest, duration);
    result.long_blocks += duration > double(block_frames) / sample_rate;
  }
  auto after = instrument.metrics();
  if (!events.empty() || after.overruns != before.overruns ||
      after.received - before.received != sequence.bytes.size()) {
    throw std::runtime_error("MIDI overrun or incomplete playback");
  }
  if (output) { output->finish(); }
  result.seconds = elapsed(begin);
  result.instructions = after.work.instructions - before.work.instructions;
  return result;
}
} // namespace stvc
