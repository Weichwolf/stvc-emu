// SPDX-License-Identifier: GPL-3.0-only
#include "instrument/usb.hpp"

#include <algorithm>
#include <cstring>
#include <stdexcept>

namespace stvc {
namespace {
constexpr unsigned ahb = 0x08, status = 0x14, mask = 0x18, rx_status = 0x20, fifo = 0x1000;
constexpr unsigned device = 0x800, device_status = 0x808, summary = 0x818, enabled = 0x81c,
                   empty_mask = 0x834;
constexpr unsigned in0 = 0x900, in1 = 0x920, out0 = 0xb00, out1 = 0xb20;
constexpr unsigned rx_ready = 1U << 4, reset_bus = 1U << 12, enumerated = 1U << 13;
constexpr unsigned input_irq = 1U << 18, output_irq = 1U << 19, active = 1U << 31;
constexpr unsigned complete = 1, setup_done = 8, empty = 128;

// Standard host requests, in bus order. No descriptor contents are
// supplied by the host. The guest constructs every response.
struct Request {
  unsigned type, request, value, length;
};

constexpr Request requests[] = {
    {0x80, 6, 0x100, 8}, {0, 5, 1, 0}, {0x80, 6, 0x100, 18}, {0x80, 6, 0x200, 101}, {0, 9, 1, 0}};

void ensure(bool condition, const char *description) {
  if (!condition) { throw std::runtime_error(description); }
}
}

bool Usb::pending() const noexcept {
  return (reg(ahb) & 1) && (reg(status) & reg(mask));
}

// Keep bus argument order identical to the armv7::Io callbacks.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
bool Usb::read(std::uint32_t address, unsigned width, std::uint32_t &value) noexcept {
  if (width != 1 && width != 2 && width != 4) { return false; }
  auto offset = address - base;
  if (offset == fifo && width == 4 && rx_position_ < rx_words_) {
    value = receive_[rx_position_++];
    return true;
  }
  if (offset >= fifo || (offset & 3) + width > 4) { return false; }
  value = reg(offset);
  if (offset == 0x10) { value = 1U << 31; } // AHB idle, reset and FIFO flush complete
  if (offset == rx_status) { reg(status) &= ~rx_ready; }
  value >>= 8 * (offset & 3);
  return true;
}

// Endpoint register offset followed by its write-one-to-clear mask.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
void Usb::acknowledge(unsigned endpoint, unsigned bits) noexcept {
  auto &flags = reg(endpoint + 8);
  flags &= ~bits;
  if (flags) { return; }
  auto &pending_bits = reg(summary);
  pending_bits &= ~(1U << ((endpoint - in0) / 32));
  if (!(pending_bits & 0xffff)) { reg(status) &= ~input_irq; }
  if (!(pending_bits >> 16)) { reg(status) &= ~output_irq; }
}

// Width and value follow the synchronous armv7::Io convention.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
bool Usb::write(std::uint32_t address, unsigned width, std::uint32_t value) noexcept {
  if (width != 1 && width != 2 && width != 4) { return false; }
  auto offset = address - base;
  if (offset >= fifo) {
    if (width != 4 || offset != fifo * (1 + tx_ep_) || tx_words_ * 4 >= tx_bytes_) { return false; }
    transmit_[tx_words_++] = value;
    if (tx_words_ * 4 >= tx_bytes_) { acknowledge(in0 + 32 * tx_ep_, empty); }
    return true;
  }
  if ((offset & 3) + width > 4) { return false; }
  const auto first = offset & ~3U;
  const auto shift = (offset & 3) * 8;
  auto bitmask = (~0U >> (32 - width * 8)) << shift;
  value = (value << shift) & bitmask;
  // DAINT summarizes endpoint state. The reset handler writes all
  // ones to it. Only an endpoint interrupt can assert a summary bit.
  if (first == summary) { return true; }
  if (first == status) {
    reg(status) &= ~value;
  } else if (first >= in0 && first < out0 + 0x200 && (first & 31) == 8) {
    acknowledge(first - 8, value);
  } else {
    reg(first) = (reg(first) & ~bitmask) | value;
  }
  return true;
}

void Usb::interrupt(unsigned endpoint, unsigned bits) {
  const auto bit = 1U << ((endpoint - in0) / 32);
  ensure(reg(enabled) & bit, "USB endpoint interrupt is masked");
  reg(endpoint + 8) |= bits;
  reg(summary) |= bit;
  reg(status) |= endpoint < out0 ? input_irq : output_irq;
}

void Usb::receive(unsigned endpoint, unsigned count, bool setup_packet) {
  ensure(count <= sizeof(receive_) && rx_position_ == rx_words_, "USB receive FIFO overrun");
  rx_position_ = 0;
  rx_words_ = (count + 3) / 4;
  reg(rx_status) = ((setup_packet ? 6U : 2U) << 17) | (count << 4) | endpoint;
  reg(status) |= rx_ready;
}

void Usb::setup() {
  if (request_ == std::size(requests)) {
    ensure((reg(device) & 0x7f0) == 0x10 && (reg(out1) & active) && (reg(in1) & 0x8000) &&
               (reg(out1 + 16) & 0x7ffff) == 64,
           "USB configuration did not enable MIDI endpoints");
    phase_ = Phase::configured;
    return;
  }
  const auto &request = requests[request_];
  response_size_ = 0;
  receive_[0] = request.type | (request.request << 8) | (request.value << 16);
  receive_[1] = request.length << 16;
  receive(0, 8, true);
  phase_ = Phase::control_setup;
}

void Usb::check_response() const {
  auto byte = [&](unsigned index) { return std::to_integer<unsigned>(response_[index]); };
  auto word = [&](unsigned index) { return byte(index) | (byte(index + 1) << 8); };
  if (requests[request_].value == 0x100) {
    ensure(byte(0) == 18 && byte(1) == 1 && byte(7) == 64, "unexpected USB device descriptor");
    if (response_size_ == 18) {
      ensure(word(8) == 0x12e6 && word(10) == 0x1e && word(12) == 0x130, "unexpected USB identity");
    }
    return;
  }
  ensure(byte(1) == 2 && word(2) == response_size_, "invalid USB configuration");
  unsigned ports = 0;
  for (unsigned j = 0; j < response_size_;) {
    auto n = byte(j);
    ensure(n >= 2 && j + n <= response_size_, "invalid USB descriptor length");
    if (byte(j + 1) == 5 && n >= 7 && byte(j + 3) == 2 && word(j + 4) == 64) {
      if (byte(j + 2) == 1) { ports |= 1; }
      if (byte(j + 2) == 0x81) { ports |= 2; }
    }
    j += n;
  }
  ensure(ports == 3, "missing USB-MIDI endpoints");
}

bool Usb::transmit(unsigned number) {
  const unsigned endpoint = in0 + 32 * number;
  if (!(reg(endpoint) & active)) { return false; }
  if (!tx_bytes_) {
    auto length = reg(endpoint + 16) & 0x7ffff;
    ensure(length <= sizeof(transmit_), "invalid USB transmit length");
    if (length) {
      if (!(reg(empty_mask) & (1U << number))) { return false; }
      tx_ep_ = number;
      tx_bytes_ = length;
      tx_words_ = 0;
      // The guest tests for strictly more free words than this packet.
      reg(endpoint + 24) = 64;
      interrupt(endpoint, empty);
      return false;
    }
  }
  ensure(!tx_bytes_ || (tx_ep_ == number && tx_words_ == (tx_bytes_ + 3) / 4),
         "incomplete USB packet");
  reg(endpoint) &= ~active;
  reg(endpoint + 16) = 0;
  interrupt(endpoint, complete);
  return true;
}

void Usb::deliver(std::uint64_t frame, std::span<MidiByte> sent, unsigned &used, Metrics &stats) {
  ensure((tx_bytes_ & 3) == 0, "truncated USB-MIDI event");
  for (unsigned j = 0; j < tx_bytes_ / 4; ++j) {
    auto word = transmit_[j];
    auto size = Cable::length(word);
    if (size < 1 || size > 3 || used + size > sent.size()) {
      throw std::runtime_error("invalid or oversized USB-MIDI packet");
    }
    for (unsigned k = 0; k < size; ++k) {
      sent[used++] = {frame, std::uint8_t(word >> (8 * (k + 1)))};
    }
    stats.transmitted += size;
  }
  ++stats.usb_in;
  tx_bytes_ = 0;
}

void Usb::attach() {
  ensure((reg(ahb) & 1) && !(reg(device + 4) & 2), "USB controller did not connect");
  phase_ = Phase::reset;
}

bool Usb::ready() const noexcept {
  return phase_ == Phase::configured || phase_ == Phase::midi_out;
}

void Usb::step(std::uint64_t frame, std::span<MidiByte> sent, unsigned &used, Metrics &stats) {
  if (pending()) { return; }
  switch (phase_) {
    case Phase::detached: break;
    case Phase::reset:
      reg(status) |= reset_bus;
      phase_ = Phase::speed;
      break;
    case Phase::speed:
      reg(device_status) = 6;
      reg(status) |= enumerated;
      phase_ = Phase::request;
      break;
    case Phase::request: setup(); break;
    case Phase::control_setup:
      ensure(rx_position_ == rx_words_, "USB SETUP not consumed");
      interrupt(out0, setup_done);
      phase_ = requests[request_].length ? Phase::control_in : Phase::status_in;
      break;
    case Phase::control_in:
      if (transmit(0)) {
        auto length = requests[request_].length;
        ensure(tx_bytes_ && response_size_ + tx_bytes_ <= length, "invalid USB control transfer");
        std::memcpy(response_.data() + response_size_, transmit_.data(), tx_bytes_);
        response_size_ += tx_bytes_;
        tx_bytes_ = 0;
        if (response_size_ == length) {
          check_response();
          phase_ = Phase::control_status;
        }
      }
      break;
    case Phase::control_status:
      interrupt(out0, complete);
      ++request_;
      phase_ = Phase::request;
      break;
    case Phase::status_in:
      if (transmit(0)) {
        ensure(!tx_bytes_, "expected empty USB status packet");
        ++request_;
        phase_ = Phase::request;
      }
      break;
    case Phase::configured:
      if (transmit(1)) {
        deliver(frame, sent, used, stats);
      } else if (!pending() && input.pending() && (reg(out1) & active) &&
                 frame * 1000 >= next_out_) {
        auto count = input.take(receive_);
        receive(1, 4 * count, false);
        next_out_ = frame * 1000 + sample_rate;
        phase_ = Phase::midi_out;
      }
      break;
    case Phase::midi_out:
      ensure(rx_position_ == rx_words_, "USB MIDI not consumed");
      reg(out1) &= ~active;
      interrupt(out1, complete);
      ++stats.usb_out;
      phase_ = Phase::configured;
      break;
  }
}
}
