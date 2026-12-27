// SPDX-License-Identifier: GPL-3.0-only
#include "live/ump.hpp"

namespace stvc {
namespace {
unsigned length(unsigned status) noexcept STVC_REALTIME {
  if (status < 0x80) { return 0; }
  if (status < 0xf0) { return (status & 0xe0) == 0xc0 ? 2 : 3; }
  if (status == 0xf1 || status == 0xf3) { return 2; }
  if (status == 0xf2) { return 3; }
  return status > 0xf3 ? 1 : 0;
}
}

unsigned pack_ump(const Message &message, std::span<std::uint32_t> words) noexcept STVC_REALTIME {
  const auto &data = message.data;
  if (!message.size || message.size > data.size() || words.empty()) { return 0; }
  auto status = unsigned(data[0]);
  if (status != 0xf0) {
    if (length(status) != message.size) { return 0; }
    auto word = status < 0xf0 ? 0x20000000U : 0x10000000U;
    word |= status << 16;
    if (message.size >= 2) { word |= unsigned(data[1]) << 8; }
    if (message.size == 3) { word |= unsigned(data[2]); }
    words[0] = word;
    return 1;
  }
  if (message.size < 2 || data[message.size - 1] != 0xf7) { return 0; }
  unsigned remaining = message.size - 2, used = 0, pos = 1;
  do {
    if (used + 2 > words.size()) { return 0; }
    const auto count = std::min(remaining, 6U);
    remaining -= count;
    // 0 complete, 1 start, 2 continuation, 3 end.
    unsigned flag = used ? (remaining ? 2 : 3) : (remaining ? 1 : 0);
    words[used] = 0x30000000U | (flag << 20) | (count << 16);
    words[used + 1] = 0;
    for (unsigned j = 0; j < count; ++j) {
      auto byte = j + 2;
      words[used + byte / 4] |= std::uint32_t(data[pos++]) << (24 - 8 * (byte % 4));
    }
    used += 2;
  } while (remaining);
  return used;
}

void receive_ump(Transport &io,
                 std::span<const std::uint32_t> words,
                 unsigned offset) noexcept STVC_REALTIME {
  constexpr unsigned widths[] = {1, 1, 1, 2, 2, 4, 1, 1, 2, 2, 2, 3, 3, 4, 4, 4};
  while (!words.empty()) {
    auto head = words[0];
    auto type = head >> 28;
    auto count = widths[type];
    if (count > words.size()) {
      io.stats.midi_drops.fetch_add(1, std::memory_order_relaxed);
      return;
    }
    std::array<std::uint8_t, 8> bytes{};
    unsigned size = 0;
    if (type == 1 || type == 2) {
      auto status = std::uint8_t(head >> 16);
      size = length(status);
      bytes[0] = status;
      bytes[1] = std::uint8_t(head >> 8);
      bytes[2] = std::uint8_t(head);
    } else if (type == 3) {
      auto flag = (head >> 20) & 15, n = (head >> 16) & 15;
      if (flag < 4 && n <= 6) {
        if (flag < 2) { bytes[size++] = 0xf0; }
        for (unsigned j = 2; j < n + 2; ++j) {
          bytes[size++] = std::uint8_t(words[j / 4] >> (24 - 8 * (j % 4)));
        }
        if (!flag || flag == 3) { bytes[size++] = 0xf7; }
      } else {
        io.stats.midi_drops.fetch_add(1, std::memory_order_relaxed);
      }
    }
    if (size) { io.midi(std::span(bytes).first(size), offset); }
    words = words.subspan(count);
  }
}
}
