// SPDX-License-Identifier: GPL-3.0-only
#include "instrument/firmware.hpp"

#include "host/digest.hpp"

#include <algorithm>
#include <bit>
#include <cstring>
#include <fstream>
#include <stdexcept>

namespace stvc {
namespace {
constexpr auto midi_hash = "786b82c9330d4a62d7f1a4d3d2c16c559c884ba9e80c88d57843bc3414fc2533";
constexpr auto image_hash = "c2426ebd2bdcaad33eda0bbad025843b405af209a79f3eec628a9f5f5e30abc7";
constexpr auto boot_hash = "f7bf3d1413113d0913be15cff4061989378677d2cec0fdeed01b9e3d4935b687";
constexpr unsigned midi_size = 187365, image_size = 144304;
constexpr unsigned pages = 1128, payload = 128, boot_offset = 123700, boot_size = 20476;

struct Interval {
  std::uint32_t begin, end;
};

constexpr Interval executable[] = {
#include "code.inc"
};

void require(bool valid, std::string_view message) {
  if (!valid) { throw std::runtime_error(std::string(message)); }
}

std::uint32_t word(const std::byte *address) {
  static_assert(std::endian::native == std::endian::little);
  std::uint32_t value = 0;
  std::memcpy(&value, address, sizeof(value));
  return value;
}

void page(std::span<const std::byte> bytes, unsigned number, std::span<std::byte> out) {
  const auto at = [&](unsigned i) { return std::to_integer<unsigned>(bytes[i]); };
  require(number < pages && bytes.size() == 162 && at(161) == 0xf7, "invalid page length");
  require(at(0) == 0x3e && at(1) == 0x1e && at(2) == 0x7f && at(4) == 0 &&
              at(3) == (number + 1 == pages ? 0x75U : 0x70U),
          "invalid page header");
  require(at(5) == number % 128 && (at(6) << 7 | at(7)) == number + 512, "out of order page");
  unsigned sum = 0;
  for (unsigned j = 0; j <= 160; ++j) {
    require(at(j) < 128, "invalid septet");
    sum += at(j);
  }
  require(!(sum & 127), "invalid SysEx checksum");
  std::array<std::byte, 133> data{};
  for (unsigned group = 0; group < 19; ++group) {
    const auto first = 8 + group * 8;
    const auto low = at(first + 7);
    for (unsigned j = 0; j < 7; ++j) {
      data[group * 7 + j] = std::byte((at(first + j) << 1) | ((low >> j) & 1));
    }
  }
  std::uint32_t inner = 0;
  for (unsigned j = 0; j < payload; j += 4) { inner += word(data.data() + j); }
  require(inner == word(data.data() + payload) && data.back() == std::byte{0xfe},
          "invalid flash checksum");
  std::copy_n(data.begin(), payload, out.begin());
}

std::vector<std::byte> decode(const std::filesystem::path &path) {
  std::ifstream file(path, std::ios::binary | std::ios::ate);
  require(file.is_open(), "cannot open firmware, supply the original stvc130.mid");
  require(file.tellg() == midi_size, "expected the 187365-byte OS 1.30 MIDI file");
  std::vector<std::byte> raw(midi_size);
  file.seekg(0);
  file.read(reinterpret_cast<char *>(raw.data()), midi_size);
  require(file.good() && digest(raw) == midi_hash, "OS 1.30 MIDI SHA-256 mismatch");
  // The pinned, single-track file has meta events, SysEx, then two note events.
  std::size_t pos = 22;
  auto next = [&] { return std::to_integer<unsigned>(raw.at(pos++)); };
  auto vlq = [&] {
    unsigned value = 0;
    for (unsigned j = 0; j < 4; ++j) {
      auto v = next();
      value = (value << 7) | (v & 127);
      if (!(v & 128)) { return value; }
    }
    throw std::runtime_error("overlong SMF length");
  };
  std::vector<std::byte> image(std::size_t(pages) * payload);
  unsigned count = 0;
  while (pos < raw.size()) {
    (void)vlq();
    auto status = next();
    if (status == 0x80 || status == 0x90) {
      pos += 2;
      continue;
    }
    require(status == 0xff || status == 0xf0, "unexpected update event");
    if (status == 0xff) { (void)next(); }
    auto size = vlq();
    require(size <= raw.size() - pos, "truncated SMF event");
    if (status == 0xf0 && size == 162) {
      require(count < pages, "excess update page");
      page(std::span(raw).subspan(pos, size),
           count,
           std::span(image).subspan(std::size_t(count) * payload, payload));
      ++count;
    }
    pos += size;
  }
  require(count == pages && std::ranges::all_of(std::span(image).subspan(image_size),
                                                [](auto b) { return b == std::byte{}; }),
          "page count or padding mismatch");
  image.resize(image_size);
  require(digest(image) == image_hash &&
              digest(std::span(image).subspan(boot_offset, boot_size)) == boot_hash,
          "decoded image SHA-256 mismatch");
  return image;
}
}

Firmware::Firmware(const std::filesystem::path &path) : app_(decode(path)) {
  loader_.assign(app_.begin() + boot_offset, app_.begin() + boot_offset + boot_size);
  loader_.resize(0x8000, std::byte{0xff});
  app_.resize(0x30000, std::byte{0xff});
}

Program Firmware::prepare(const Prepare &options) const {
  std::vector<armv7::CodeSpan> code;
  for (auto [begin, end] : executable) {
    auto bytes = begin < app_base ? std::span(loader_) : std::span(app_);
    const auto offset = begin - (begin < app_base ? flash_base : app_base);
    require(begin < end && offset < bytes.size() && end - begin <= bytes.size() - offset,
            "code interval outside flash");
    code.push_back({begin, bytes.subspan(offset, end - begin)});
  }
  const std::array entries{word(loader_.data() + 4) & ~1U, word(app_.data() + 4) & ~1U};
  const armv7::CodeVariant variant{0, code, entries};
  // The boot region uses the ordinary checked bus loan. Specialize the
  // intervals used in the render loop, including the read-only tables.
  const std::array regions{
      armv7::RegionLayout{app_base, config_base - app_base, true, false, true},
      armv7::RegionLayout{tables_base, app_.size() - (tables_base - app_base), true, false, false},
      armv7::RegionLayout{ram_base, ram_size, true, true}};
  const armv7::VariantLayout fixed{0, regions};
  const armv7::CodeImage image{"STVC OS 1.30", {&variant, 1}, {&fixed, 1}, {}, {}};
  return stvc::compile(image, options);
}
} // namespace stvc
