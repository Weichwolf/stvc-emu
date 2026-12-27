// SPDX-License-Identifier: GPL-3.0-only
#include "host/wave.hpp"

#include <algorithm>
#include <bit>
#include <cstring>
#include <stdexcept>

namespace stvc {
namespace {
static_assert(std::endian::native == std::endian::little);

void require(bool ok, const char *message) {
  if (!ok) { throw std::runtime_error(std::string("WAV: ") + message); }
}

using Bytes = std::span<const std::uint8_t>;

void read(std::ifstream &file, std::span<std::uint8_t> data) {
  file.read(reinterpret_cast<char *>(data.data()), std::streamsize(data.size()));
  require(file.good(), "incomplete read");
}

bool tag(Bytes bytes, std::string_view text) {
  return bytes.size() >= text.size() && std::memcmp(bytes.data(), text.data(), text.size()) == 0;
}

unsigned number(Bytes data, unsigned offset, unsigned width = 4) {
  unsigned value = 0;
  std::memcpy(&value, data.data() + offset, width);
  return value;
}
}

WaveReader::WaveReader(const std::filesystem::path &path)
    : file_(path, std::ios::binary | std::ios::ate) {
  require(file_ && file_.tellg() >= 12, "cannot open file or missing header");
  auto size = std::uint64_t(file_.tellg());
  file_.seekg(0);
  std::array<std::uint8_t, 12> header{};
  read(file_, header);
  require(tag(header, "RIFF") && tag(Bytes(header).subspan(8), "WAVE"), "expected RIFF WAVE");
  std::uint64_t end = 8ULL + number(header, 4);
  require(end >= 12 && end <= size, "invalid RIFF length");

  std::uint64_t offset = 0;
  unsigned bytes = 0;
  for (std::uint64_t pos = 12; pos < end;) {
    require(end - pos >= 8, "truncated chunk");
    file_.seekg(std::streamoff(pos));
    std::array<std::uint8_t, 8> chunk{};
    read(file_, chunk);
    auto length = number(chunk, 4);
    pos += 8;
    require(length <= end - pos, "chunk exceeds RIFF");
    if (tag(chunk, "fmt ")) {
      require(!width_ && length >= 16, "invalid format chunk");
      std::array<std::uint8_t, 40> fmt{};
      read(file_, std::span(fmt).first(std::min<std::size_t>(length, fmt.size())));
      unsigned code = number(fmt, 0, 2);
      if (code == 0xfffe) {
        constexpr std::uint8_t suffix[] = {0, 0, 16, 0, 128, 0, 0, 170, 0, 56, 155, 113};
        require(length >= 40 && number(fmt, 16, 2) >= 22 &&
                    std::memcmp(fmt.data() + 28, suffix, sizeof(suffix)) == 0 &&
                    number(fmt, 18, 2) <= number(fmt, 14, 2),
                "unknown extended format");
        code = number(fmt, 24);
      }
      channels_ = number(fmt, 2, 2);
      require(channels_ == 1 || channels_ == 2, "expected mono or stereo");
      require(number(fmt, 4) == sample_rate, "input must be 44100 Hz");
      auto bits = number(fmt, 14, 2);
      floating_ = code == 3;
      require((code == 1 && (bits == 16 || bits == 24 || bits == 32)) || (floating_ && bits == 32),
              "expected PCM16/24/32 or float32");
      width_ = bits / 8;
      require(number(fmt, 12, 2) == width_ * channels_ &&
                  number(fmt, 8) == sample_rate * width_ * channels_,
              "inconsistent block alignment or byte rate");
    } else if (tag(chunk, "data")) {
      require(!offset, "multiple data chunks");
      offset = pos;
      bytes = length;
    }
    pos += length;
    if (pos < end) { pos += length & 1; }
  }
  require(width_ && offset && bytes % (channels_ * width_) == 0,
          "missing format, data or fractional frame");
  frames_ = left_ = bytes / (channels_ * width_);
  file_.seekg(std::streamoff(offset));
}

void WaveReader::next(Block &input) {
  std::array<std::uint8_t, sizeof(Block)> data;
  input.fill({});
  auto count = std::min<std::uint64_t>(left_, input.size());
  if (!count) { return; }
  read(file_, std::span(data).first(count * channels_ * width_));
  unsigned at = 0;
  auto sample = [&]() {
    auto raw = number(data, at, width_);
    at += width_;
    if (floating_) { return from_float(std::bit_cast<float>(raw)); }
    return std::bit_cast<std::int32_t>(raw << (32 - 8 * width_));
  };
  for (std::size_t j = 0; j < count; ++j) {
    auto left = sample();
    input[j] = {left, channels_ == 2 ? sample() : left};
  }
  left_ -= count;
}

WaveWriter::WaveWriter(const std::filesystem::path &path, std::uint64_t frames)
    : file_(path), left_(frames) {
  require(frames <= wav_frame_limit, "output too long for RIFF");
  auto bytes = std::uint32_t(frames * sizeof(Frame));
  std::array<std::uint8_t, 44> header{};
  auto put = [&](unsigned at, std::uint32_t value, unsigned n = 4) {
    std::memcpy(header.data() + at, &value, n);
  };
  std::memcpy(header.data(), "RIFF", 4);
  put(4, 36 + bytes);
  std::memcpy(header.data() + 8, "WAVEfmt ", 8);
  put(16, 16);
  put(20, 1, 2);
  put(22, 2, 2);
  put(24, sample_rate);
  put(28, sample_rate * sizeof(Frame));
  put(32, sizeof(Frame), 2);
  put(34, 32, 2);
  std::memcpy(header.data() + 36, "data", 4);
  put(40, bytes);
  file_.write(std::as_bytes(std::span(header)));
}

void WaveWriter::write(std::span<const Frame> data) {
  require(data.size() <= left_, "too many output frames");
  file_.write(std::as_bytes(data));
  left_ -= data.size();
}

void WaveWriter::finish() {
  require(!left_, "incomplete output");
  file_.finish();
}
} // namespace stvc
