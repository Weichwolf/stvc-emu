// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "instrument/instrument.hpp"

namespace stvc {
// A single MIDI 1.0 cable. At most 16 four-byte events fit in a
// full-speed bulk transaction. Preserve real-time interleaving and
// running status on the byte stream at the VM boundary.
class Cable {
public:
  [[nodiscard]] bool put(std::uint8_t value) noexcept;
  [[nodiscard]] unsigned take(std::span<std::uint32_t> packet) noexcept;

  [[nodiscard]] unsigned pending() const noexcept { return write_ - read_; }

  [[nodiscard]] static unsigned length(unsigned cin) noexcept;

private:
  bool emit(unsigned cin, std::uint32_t data) noexcept;
  std::array<std::uint32_t, 64> events_{};
  unsigned read_ = 0, write_ = 0, used_ = 0, cin_ = 0;
  std::uint32_t data_ = 0;
  std::uint8_t running_ = 0;
};

// One attached software host. Endpoint transactions are visible through
// the guest's full-speed registers and IRQ, never through its private RAM.
class Usb {
public:
  static constexpr std::uint32_t base = 0x50000000, size = 0x4000;
  static constexpr unsigned irq = 67;
  Cable input;
  bool read(std::uint32_t address, unsigned width, std::uint32_t &value) noexcept;
  bool write(std::uint32_t address, unsigned width, std::uint32_t value) noexcept;
  void attach();
  void step(std::uint64_t frame, std::span<MidiByte> sent, unsigned &used, Metrics &stats);
  [[nodiscard]] bool ready() const noexcept;
  [[nodiscard]] bool pending() const noexcept;

  [[nodiscard]] unsigned stage() const noexcept { return unsigned(phase_); }

private:
  enum class Phase : std::uint8_t {
    detached,
    reset,
    speed,
    request,
    control_setup,
    control_in,
    control_status,
    status_in,
    configured,
    midi_out
  };
  std::array<std::uint32_t, 1024> registers_{};
  std::array<std::uint32_t, 16> receive_{}, transmit_{};
  std::array<std::byte, 128> response_{};
  Phase phase_ = Phase::detached;
  unsigned request_ = 0, response_size_ = 0, rx_words_ = 0, rx_position_ = 0;
  unsigned tx_bytes_ = 0, tx_words_ = 0, tx_ep_ = 0;
  std::uint64_t next_out_ = 0;

  std::uint32_t &reg(unsigned offset) noexcept { return registers_[offset / 4]; }

  [[nodiscard]] std::uint32_t reg(unsigned offset) const noexcept { return registers_[offset / 4]; }

  void interrupt(unsigned endpoint, unsigned bits);
  void acknowledge(unsigned endpoint, unsigned mask) noexcept;
  void receive(unsigned endpoint, unsigned count, bool setup);
  void setup();
  void check_response() const;
  bool transmit(unsigned number);
  void deliver(std::uint64_t frame, std::span<MidiByte> sent, unsigned &used, Metrics &stats);
};
}
