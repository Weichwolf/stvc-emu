// SPDX-License-Identifier: GPL-3.0-only
#include "live/transport.hpp"

namespace stvc {
const Message *Framer::put(MidiByte byte) noexcept STVC_REALTIME {
  const auto value = byte.data;
  if (value >= 0xf8) {
    realtime_.frame = byte.frame;
    realtime_.size = 1;
    realtime_.data[0] = value;
    return &realtime_;
  }
  if (value >= 128 && !(system_ && value == 0xf7)) {
    if (used_) { ++discarded; }
    used_ = 0;
    current_.frame = byte.frame;
    running_ = value < 0xf0 ? value : 0;
    system_ = value == 0xf0;
    if (running_) {
      need_ = (value & 0xe0) == 0xc0 ? 2 : 3;
    } else if (value == 0xf1 || value == 0xf3) {
      need_ = 2;
    } else if (value == 0xf2) {
      need_ = 3;
    } else {
      need_ = 1;
    }
  } else if (!used_) {
    if (!running_) {
      ++discarded;
      return nullptr;
    }
    current_.data[used_++] = running_;
    current_.frame = byte.frame;
  }
  if (used_ == current_.data.size()) {
    ++discarded;
    used_ = 0;
    system_ = false;
    return nullptr;
  }
  current_.data[used_++] = value;
  if (system_ ? value != 0xf7 : used_ < need_) { return nullptr; }
  system_ = false;
  current_.frame = byte.frame;
  current_.size = used_;
  used_ = 0;
  return &current_;
}

void Transport::audio(unsigned count,
                      float *left,
                      float *right,
                      unsigned stride,
                      const float *first,
                      const float *second) noexcept STVC_REALTIME {
  if (first && second && !muted) {
    if (!input.generate(count, [&](std::size_t j) {
          return Frame{from_float(first[j]), from_float(second[j])};
        })) {
      stats.capture_drops.fetch_add(count, std::memory_order_relaxed);
    }
  }
  std::uint64_t active = 0;
  const auto frame = stats.played.load(std::memory_order_relaxed);
  const auto queued = output.available();
  auto read = output.consume(count, [&](std::size_t j, const Frame &sample) {
    if (frame + j < compare_frames && !playback->push_one(sample)) {
      stats.comparison_drops.fetch_add(1, std::memory_order_relaxed);
    }
    active += bool(sample.left || sample.right);
    left[j * stride] = muted ? 0 : to_float(sample.left);
    right[j * stride] = muted ? 0 : to_float(sample.right);
  });
  const auto remaining = queued > count ? queued - count : 0;
  if (remaining < stats.remaining.load(std::memory_order_relaxed)) {
    stats.remaining.store(remaining, std::memory_order_relaxed);
  }
  if (read < count) {
    for (auto j = read; j < count; ++j) { left[j * stride] = right[j * stride] = 0; }
    stats.underruns.fetch_add(1, std::memory_order_relaxed);
    stats.missing.fetch_add(count - read, std::memory_order_relaxed);
  }
  if (count > stats.largest.load(std::memory_order_relaxed)) {
    stats.largest.store(count, std::memory_order_relaxed);
  }
  stats.nonzero.fetch_add(active, std::memory_order_relaxed);
  stats.callbacks.fetch_add(1, std::memory_order_relaxed);
  stats.played.fetch_add(count, std::memory_order_release);
}

void Transport::midi(std::span<const std::uint8_t> bytes, unsigned offset) noexcept STVC_REALTIME {
  if (muted || bytes.empty()) { return; }
  if (receiving_.test_and_set(std::memory_order_acquire)) {
    stats.midi_drops.fetch_add(bytes.size(), std::memory_order_relaxed);
    return;
  }
  auto frame = stats.played.load(std::memory_order_acquire) + latency + offset;
  if (!rx.generate(bytes.size(), [&](std::size_t j) { return MidiByte{frame, bytes[j]}; })) {
    stats.midi_drops.fetch_add(bytes.size(), std::memory_order_relaxed);
  }
  receiving_.clear(std::memory_order_release);
}
}
