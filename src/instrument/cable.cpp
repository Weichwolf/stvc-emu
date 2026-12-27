// SPDX-License-Identifier: GPL-3.0-only
#include "instrument/usb.hpp"

namespace stvc {
unsigned Cable::length(unsigned cin) noexcept {
  constexpr unsigned bytes[] = {0, 0, 2, 3, 3, 1, 2, 3, 3, 3, 3, 3, 2, 2, 3, 1};
  return bytes[cin & 15];
}

bool Cable::emit(unsigned cin, std::uint32_t data) noexcept {
  if (pending() == events_.size()) { return false; }
  events_[write_++ % events_.size()] = cin | (data << 8);
  return true;
}

bool Cable::put(std::uint8_t value) noexcept {
  if (value >= 0xf8) { return emit(15, value); }
  if (value >= 0x80 && value != 0xf7) {
    data_ = 0;
    used_ = 0;
    running_ = value < 0xf0 ? value : 0;
    if (running_) {
      cin_ = value >> 4;
    } else if (value == 0xf0) {
      cin_ = 4;
    } else if (value == 0xf1 || value == 0xf3) {
      cin_ = 2;
    } else if (value == 0xf2) {
      cin_ = 3;
    } else {
      cin_ = 5;
    }
  } else if (value == 0xf7) {
    if (cin_ != 4) { data_ = used_ = running_ = 0; }
    cin_ = 5 + used_;
  } else if (!cin_) {
    if (!running_) { return false; }
    cin_ = running_ >> 4;
    used_ = 1;
    data_ = running_;
  }
  data_ |= std::uint32_t{value} << (used_ * 8);
  if (++used_ < length(cin_)) { return true; }
  bool ok = emit(cin_, data_);
  if (cin_ != 4) { cin_ = 0; }
  data_ = used_ = 0;
  return ok;
}

unsigned Cable::take(std::span<std::uint32_t> packet) noexcept {
  unsigned n = 0;
  while (n < packet.size() && pending()) { packet[n++] = events_[read_++ % events_.size()]; }
  return n;
}
}
