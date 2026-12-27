// SPDX-License-Identifier: GPL-3.0-only
#include "bus.hpp"

#include <algorithm>
#include <cstring>
#include <stdexcept>

namespace stvc {
namespace {
constexpr std::uint32_t gpio = 0x40020000, i2c = 0x40005400, flash = 0x40023c00, spi3 = 0x40003c00,
                        spi4 = 0x40013400, timer = 0x40010000;
constexpr std::uint32_t journal = flash_base + 0x8000, freeze = flash_base + 0x60000;
constexpr std::size_t journal_size = 0x8000, freeze_size = 0x20000;
constexpr std::uint32_t lock = 1U << 31;

bool valid_ram(std::uint32_t address, std::size_t count) {
  return count <= ram_size && address - ram_base <= ram_size - count;
}
}

Storage::Storage() : contents(journal_size + freeze_size, std::byte{0xff}) {}

Storage::Storage(Firmware &firmware) : Storage() {
  // Full journal records seed the 51 populated user slots from the
  // supplied update. The guest itself replays and upgrades the records.
  constexpr auto factory = 0x0802d670 - app_base;
  for (std::size_t j = 0; j < 51; ++j) {
    auto *record = contents.data() + 68 * j;
    record[0] = std::byte{0};
    record[1] = std::byte(j);
    record[2] = std::byte{16};
    record[3] = std::byte{0};
    std::memcpy(record + 4, firmware.application().data() + factory + 64 * j, 64);
  }
}

Bus::Bus(Storage &storage, std::span<const std::byte> descriptor, MidiPort selected)
    : port(selected), storage_(storage), descriptor_(descriptor) {
  if (descriptor.size() != tables_base - config_base) {
    throw std::invalid_argument("invalid descriptor extent");
  }
  if (storage_.contents.size() != journal_size + freeze_size) {
    throw std::invalid_argument("invalid flash size");
  }
  *reg(rcc) = 3;
  *reg(dwt + 0xfb4) = 1;
  *reg(flash + 16) = lock;
  *reg(spi3 + 8) = *reg(spi4 + 8) = 2;
  *reg(i2c + 20) = 0xcf;
  *reg(uart) = 0xc0;
}

armv7::Io Bus::handlers() noexcept {
  // The callback parameter order is fixed by the public armv7::Io ABI.
  // NOLINTBEGIN(bugprone-easily-swappable-parameters)
  return {this,
          [](void *p, std::uint32_t a, unsigned n, std::uint32_t &v) noexcept {
            return static_cast<Bus *>(p)->read(a, n, v);
          },
          [](void *p, std::uint32_t a, unsigned n, std::uint32_t v) noexcept {
            return static_cast<Bus *>(p)->write(a, n, v);
          }};
  // NOLINTEND(bugprone-easily-swappable-parameters)
}

std::span<std::byte> Bus::storage(std::uint32_t address, unsigned width) noexcept {
  if (address - journal <= journal_size - width) {
    return std::span(storage_.contents).subspan(address - journal, width);
  }
  if (address - freeze <= freeze_size - width) {
    return std::span(storage_.contents).subspan(journal_size + address - freeze, width);
  }
  return {};
}

std::uint32_t *Bus::reg(std::uint32_t a) noexcept {
  if (a - 0x40000000 < 0x27000) {
    switch ((a - 0x40000000) >> 10) {
      case 0x3c00 / 1024:
      case 0x5000 / 1024:
      case 0x5400 / 1024:
      case 0x7000 / 1024:
      case 0x10000 / 1024:
      case 0x11000 / 1024:
      case 0x12000 / 1024:
      case 0x13400 / 1024:
      case 0x13800 / 1024:
      case 0x13c00 / 1024:
      case 0x15800 / 1024:
      case 0x20000 / 1024:
      case 0x20400 / 1024:
      case 0x20800 / 1024:
      case 0x20c00 / 1024:
      case 0x21000 / 1024:
      case 0x23800 / 1024:
      case 0x23c00 / 1024:
      case 0x26000 / 1024:
      case 0x26400 / 1024: return &peripherals_[(a - 0x40000000) / 4];
      default: return nullptr;
    }
  }
  if (a - nvic < 4096) { return &system_[(a - nvic) / 4]; }
  if (a - dwt < 4096) { return &debug_[(a - dwt) / 4]; }
  return nullptr;
}

std::uint32_t Bus::get(std::uint32_t address) const noexcept {
  const auto *location = const_cast<Bus *>(this)->reg(address);
  return location ? *location : 0;
}

std::uint32_t Bus::cycles() const noexcept {
  return std::uint32_t(core->state().progress.base_cycles);
}

bool Bus::read(std::uint32_t address, unsigned width, std::uint32_t &value) noexcept {
  if (auto bytes = storage(address, width); !bytes.empty()) {
    value = 0;
    std::memcpy(&value, bytes.data(), width);
    return true;
  }
  if (address - Usb::base < Usb::size) { return usb.read(address, width, value); }
  if (address - config_base <= descriptor_.size() - width) {
    value = 0;
    std::memcpy(&value, descriptor_.data() + (address - config_base), width);
    return true;
  }
  if (address - 0x1fff7a10 < 12) {
    value = 0;
    return true;
  }
  auto *ptr = reg(address);
  if (!ptr || (address & 3) + width > 4) { return false; }
  const auto base = address & ~3U;
  value = *ptr;
  switch (base) {
    case dwt + 4:
      if (get(dwt) & 1) { value = cycles() - dwt_origin_; }
      break;
    case i2c + 16: value = codec_[codec_index_++ % codec_.size()]; break;
    case uart + 4:
      value = received_;
      *reg(uart) &= ~0x20U;
      break;
    default: break;
  }
  value >>= 8 * (address & 3);
  return true;
}

void Bus::flash_control(std::uint32_t value) noexcept {
  auto &control = *reg(flash + 16);
  if (control & lock) { return; }
  control = value;
  if ((value & 0x10002) != 0x10002) { return; }
  const unsigned sector = (value >> 3) & 15;
  if (sector == 2 || sector == 3 || sector == 7) {
    auto start = sector == 7 ? journal_size : std::size_t(sector - 2) * 0x4000;
    std::fill_n(
        storage_.contents.data() + start, sector == 7 ? freeze_size : 0x4000, std::byte{0xff});
    storage_.modified = true;
  } else {
    *reg(flash + 12) |= 16;
  }
  control &= ~0x10000U;
}

void Bus::codec_byte(unsigned data) noexcept {
  if (i2c_phase_ == 0) {
    receiving_ = data & 1;
    i2c_phase_ = 1;
  } else if (i2c_phase_ == 1) {
    codec_index_ = data % codec_.size();
    i2c_phase_ = 2;
  } else if (!receiving_) {
    codec_[codec_index_] = std::uint8_t(data);
    if (audio && codec_index_ == 2 && (data & 0x80) && !unmuted) {
      unmuted = true;
      core->request_yield();
    }
    i2c_phase_ = 0;
  }
}

void Bus::update_dma(std::uint32_t stream) noexcept {
  if (!(get(stream) & 1)) { return; }
  const auto count = get(stream + 4), source = get(stream + 12);
  if (stream == display_dma) {
    if (count == display.pixels.size() && valid_ram(source, count)) {
      std::memcpy(display.pixels.data(), ram.data() + (source - ram_base), count);
      ++stats.screen_transfers;
    }
    *reg(stream) &= ~1U;
    *reg(stream + 4) = 0;
  } else if (stream == adc_dma && count == panel.adc.size() &&
             valid_ram(source, sizeof(panel.adc))) {
    std::memcpy(ram.data() + (source - ram_base), panel.adc.data(), sizeof(panel.adc));
  } else if ((stream == rx_dma || stream == tx_dma) && (get(tx_dma) & get(rx_dma) & 1) && !audio) {
    audio = true;
    core->request_yield();
  }
}

// Match the public bus callback and the corresponding read endpoint.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
bool Bus::write(std::uint32_t address, unsigned width, std::uint32_t value) noexcept {
  if (auto bytes = storage(address, width); !bytes.empty()) {
    if ((get(flash + 16) & (lock | 1)) != 1 || width != 4 || (address & 3)) { return false; }
    for (unsigned j = 0; j < width; ++j) { bytes[j] &= std::byte(value >> (8 * j)); }
    storage_.modified = true;
    return true;
  }
  if (address - Usb::base < Usb::size) { return usb.write(address, width, value); }
  if (address - config_base <= descriptor_.size() - width) {
    // The stack assigns the descriptor type even though that byte
    // already holds the same value in locked flash.
    if (!(get(flash + 16) & lock) ||
        std::memcmp(&value, descriptor_.data() + (address - config_base), width) != 0) {
      return false;
    }
    ++stats.flash_stores;
    return true;
  }
  if (address >= 0x42470000 && address < 0x42472000 && width == 4) {
    const auto bit = (address - 0x42470000) / 4;
    auto *ptr = reg(rcc + 4 * (bit / 32));
    if (!ptr) { return false; }
    auto mask = 1U << (bit % 32);
    *ptr = value ? (*ptr | mask) : (*ptr & ~mask);
    if (bit < 32) { *ptr = (*ptr & ~0x2a020002U) | ((*ptr & 0x15010001U) << 1); }
    return true;
  }
  auto *ptr = reg(address);
  if (!ptr || (address & 3) + width > 4) { return false; }
  const auto base = address & ~3U;
  const auto offset = 8 * (address & 3);
  const auto mask = (~0U >> (32 - width * 8)) << offset;
  const auto old = *ptr;
  value = (old & ~mask) | ((value << offset) & mask);
  if (base == flash + 16) {
    flash_control(value);
    return true;
  }
  *ptr = value;
  switch (base) {
    case rcc: *ptr = (value & ~0x2a020002U) | ((value & 0x15010001U) << 1); break;
    case rcc + 8: *ptr = (value & ~12U) | ((value & 3) << 2); break;
    case dwt:
      if ((value & 1) && !(old & 1)) { dwt_origin_ = cycles() - get(dwt + 4); }
      break;
    case dwt + 4: dwt_origin_ = cycles() - value; break;
    case flash + 4:
      if (flash_key_ == 1 && value == 0xcdef89ab) { *reg(flash + 16) &= ~lock; }
      flash_key_ = unsigned(value == 0x45670123);
      break;
    case flash + 12: *ptr = old & ~value; break;
    case i2c:
      if (value & 256) { i2c_phase_ = 0; }
      *ptr &= ~0x300U;
      break;
    case i2c + 16: codec_byte(value & 255); break;
    case uart + 4: {
      // Carry the fractional 14.112 frames through a continuous DIN burst.
      // A later transfer after an idle interval starts its own clock.
      const auto now = stats.frames * midi_bytes_per_second;
      if (!tx_ready_ || now > tx_ready_ + std::uint64_t(dma_frames) * midi_bytes_per_second) {
        tx_ready_ = now;
      }
      if (port == MidiPort::din) {
        if (sent_count < sent.size()) {
          sent[sent_count++] = {stats.frames, std::uint8_t(value)};
        } else {
          ++stats.overruns;
        }
        ++stats.transmitted;
      }
      *reg(uart) &= ~0xc0U;
      tx_ready_ += sample_rate;
      break;
    }
    case spi3 + 12: display.leds = std::uint16_t(value); break;
    case display_dma:
    case adc_dma:
    case rx_dma:
    case tx_dma: update_dma(base); break;
    default:
      if (base - nvic >= 0x100 && base - nvic < 0x180) { *ptr |= old; }
      if (base - nvic >= 0x180 && base - nvic < 0x200) { *reg(base - 128) &= ~value; }
      if (base - gpio < 5 * 1024 && (base & 1023) == 24) {
        auto *odr = reg(base - 4);
        *odr = (*odr & ~(value >> 16)) | (value & 65535);
      }
      break;
  }
  return true;
}

bool Bus::enabled(unsigned irq) const noexcept {
  return (get(nvic + 0x100 + (irq / 32) * 4) & (1U << (irq % 32))) != 0;
}

int Bus::priority(unsigned irq) const noexcept {
  return int((get(nvic + 0x400 + irq) >> (8 * (irq & 3))) & 0xf0);
}

std::uint32_t Bus::timer_period() const noexcept {
  if (!(get(timer) & 1) || !(get(key_dma) & 1)) { return 0; }
  return 14 * (get(timer + 44) + 1) * (get(timer + 40) + 1);
}

bool Bus::serial_pending() const noexcept {
  return (get(uart) & get(uart + 12) & 0xa0) != 0;
}

void Bus::receive(std::uint8_t data) noexcept {
  if (port == MidiPort::usb) {
    if (usb.input.put(data)) {
      ++stats.received;
    } else {
      ++stats.overruns;
    }
    return;
  }
  if (get(uart) & 0x20) {
    ++stats.overruns;
    return;
  }
  received_ = data;
  *reg(uart) |= 0x20;
  ++stats.received;
}

void Bus::advance_serial() noexcept {
  if (stats.frames * midi_bytes_per_second >= tx_ready_) { *reg(uart) |= 0xc0; }
}

void Bus::update_panel() {
  for (unsigned j = 0; j < panel.gpio.size(); ++j) { *reg(gpio + 1024 * j + 16) = panel.gpio[j]; }
  update_dma(adc_dma);
}

// The upper byte of each pair closes first. Never write the guest's
// contact history. Only the 14 bytes selected by its DMA are device input.
void Bus::scan_keys() {
  const auto first = panel.keys & ((1ULL << 56) - 1);
  const auto second = panel.simultaneous_contacts ? first : first & early_contacts_;
  if (first == early_contacts_ && second == late_contacts_) { return; }
  const auto destination = get(key_dma + 12);
  if (!valid_ram(destination, 14)) { throw std::runtime_error("invalid keyboard DMA"); }
  for (std::size_t j = 0; j < 7; ++j) {
    auto *p = ram.data() + (destination - ram_base) + j * 2;
    p[0] = std::byte(~(second >> (j * 8)));
    p[1] = std::byte(~(first >> (j * 8)));
  }
  early_contacts_ = first;
  late_contacts_ = second;
}

void Bus::transfer(Frame &output, const Frame &input) {
  const auto tx = get(tx_dma + 12), rx = get(rx_dma + 12);
  if (!valid_ram(tx, 2048) || !valid_ram(rx, 2048)) {
    throw std::runtime_error("invalid audio DMA");
  }
  const auto offset = position * sizeof(Frame);
  std::memcpy(&output, ram.data() + (tx - ram_base) + offset, sizeof(Frame));
  std::memcpy(ram.data() + (rx - ram_base) + offset, &input, sizeof(Frame));
  position = (position + 1) % 256;
  *reg(tx_dma + 4) = *reg(rx_dma + 4) = 512 - 2 * position;
}
} // namespace stvc
