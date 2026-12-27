// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "host/files.hpp"

#include <fstream>

namespace stvc {
constexpr auto wav_frame_limit = (0xffffffffU - 36) / sizeof(Frame);

[[nodiscard]] inline float to_float(std::int32_t sample) noexcept {
  return static_cast<float>(sample) * 0x1p-31F;
}

[[nodiscard]] inline std::int32_t from_float(float sample) noexcept {
  if (!(sample == sample)) { return 0; }
  if (sample >= 1.0F) { return INT32_MAX; }
  if (sample <= -1.0F) { return INT32_MIN; }
  return static_cast<std::int32_t>(sample * 0x1p31F);
}

class WaveReader {
public:
  explicit WaveReader(const std::filesystem::path &path);

  [[nodiscard]] std::uint64_t frames() const { return frames_; }

  [[nodiscard]] bool stereo_pcm32() const noexcept {
    return channels_ == 2 && !floating_ && width_ == 4;
  }

  void next(Block &input);

private:
  std::ifstream file_;
  unsigned channels_ = 0, width_ = 0;
  bool floating_ = false;
  std::uint64_t frames_ = 0, left_ = 0;
};

class WaveWriter {
public:
  WaveWriter(const std::filesystem::path &path, std::uint64_t frames);
  void write(std::span<const Frame> data);
  void finish();

private:
  Output file_;
  std::uint64_t left_;
};
} // namespace stvc
