// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "instrument/usb.hpp"

namespace stvc {
constexpr std::uint32_t hclk = 180006400;
constexpr std::uint32_t dma2 = 0x40026400, display_dma = dma2 + 0x28, adc_dma = dma2 + 0x40,
                        rx_dma = dma2 + 0x58, tx_dma = dma2 + 0x70, key_dma = dma2 + 0x88;
constexpr std::uint32_t uart = 0x40005000, rcc = 0x40023800, dwt = 0xe0001000, nvic = 0xe000e000;
constexpr unsigned serial_irq = 53, key_irq = 68;

class Bus {
public:
  Bus(Storage &storage, std::span<const std::byte> descriptor, MidiPort port);
  const MidiPort port;
  Usb usb;
  armv7::Core *core = nullptr;
  Panel panel;
  Display display;
  Metrics stats;
  std::array<std::byte, ram_size> ram{};
  std::array<MidiByte, 256> sent{};
  unsigned sent_count = 0;
  bool audio = false, unmuted = false;
  unsigned position = 0;

  [[nodiscard]] armv7::Io handlers() noexcept;

  [[nodiscard]] std::uint32_t vector_base() const noexcept { return get(nvic + 0xd08); }

  [[nodiscard]] bool enabled(unsigned irq) const noexcept;
  [[nodiscard]] int priority(unsigned irq) const noexcept;
  [[nodiscard]] bool serial_pending() const noexcept;
  void receive(std::uint8_t data) noexcept;
  void update_panel();
  void scan_keys();
  void transfer(Frame &output, const Frame &input);
  void advance_serial() noexcept;
  [[nodiscard]] std::uint32_t timer_period() const noexcept;
  [[nodiscard]] std::uint32_t get(std::uint32_t address) const noexcept;

private:
  // Only the register files used by the guest are present. Holes have
  // no backing and return a precise access failure to the processor.
  std::array<std::uint32_t, 0x27000 / 4> peripherals_{};
  std::array<std::uint32_t, 0x1000 / 4> system_{}, debug_{};
  Storage &storage_;
  std::span<const std::byte> descriptor_;
  std::uint32_t dwt_origin_ = 0;
  std::uint64_t tx_ready_ = 0, early_contacts_ = 0, late_contacts_ = 0;
  unsigned flash_key_ = 0, codec_index_ = 0, i2c_phase_ = 0;
  std::array<std::uint8_t, 32> codec_{};
  std::uint8_t received_ = 0;
  bool receiving_ = false;
  std::span<std::byte> storage(std::uint32_t address, unsigned width) noexcept;
  std::uint32_t *reg(std::uint32_t address) noexcept;
  bool read(std::uint32_t address, unsigned width, std::uint32_t &value) noexcept;
  bool write(std::uint32_t address, unsigned width, std::uint32_t value) noexcept;
  void update_dma(std::uint32_t stream) noexcept;
  void codec_byte(unsigned data) noexcept;
  void flash_control(std::uint32_t value) noexcept;
  std::uint32_t cycles() const noexcept;
};
} // namespace stvc
