// SPDX-License-Identifier: GPL-3.0-only
// Synthetic peripheral transactions with no update or executable guest.
#include "instrument/bus.hpp"
#include "support.hpp"

#include <algorithm>
#include <cstring>

namespace {
using namespace stvc;
using test::check;

struct Board {
  Storage storage;
  std::array<std::byte, tables_base - config_base> descriptor{};
  Bus bus{storage, descriptor, MidiPort::din};
  armv7::Io io = bus.handlers();

  void store(std::uint32_t address, std::uint32_t value) const {
    check(io.write(io.owner, address, 4, value), "unexpected bus refusal");
  }

  std::uint32_t load(std::uint32_t address) const {
    std::uint32_t value;
    check(io.read(io.owner, address, 4, value), "unexpected read refusal");
    return value;
  }
};

void flash() {
  constexpr unsigned key = 0x40023c04, status = 0x40023c0c, control = 0x40023c10;
  constexpr unsigned journal = flash_base + 0x8000, second = journal + 0x4000;
  constexpr unsigned freeze = flash_base + 0x60000, lock = 1U << 31;
  Board board;
  auto &io = board.io;
  auto refused = [&](unsigned address) { return !io.write(io.owner, address, 4, 0); };
  check(refused(journal) && refused(app_base) && refused(flash_base) && refused(ram_base - 4),
        "unbound or locked storage");
  board.descriptor[1] = std::byte{2};
  check(io.write(io.owner, config_base + 1, 1, 2) && !io.write(io.owner, config_base + 1, 1, 3) &&
            board.load(config_base) == 512 && board.bus.stats.flash_stores == 1 &&
            !board.storage.modified,
        "locked unchanged descriptor store");
  board.store(key, 0xcdef89ab);
  board.store(control, 0x201);
  check(board.load(control) == lock && refused(journal), "wrong flash unlock order");
  board.store(key, 0x45670123);
  board.store(key, 0xcdef89ab);
  check(board.load(control) == 0 && refused(journal), "programming requires PG");
  board.store(control, 0x201);
  check(!io.write(io.owner, journal, 2, 0) && refused(journal + 1) && refused(freeze + 0x20000),
        "bad program width, alignment or address");
  board.store(journal, 0x1234ffff);
  board.store(journal, 0xff00b0c0);
  board.store(second, 0xf0);
  board.store(freeze + 0x1fffc, 0x22);
  check(board.storage.modified && board.load(journal) == 0x1200b0c0 &&
            std::uint8_t(board.storage.contents[1]) == 0xb0,
        "programming can only clear bits");
  auto erase = [&](unsigned sector) { board.store(control, 0x10202 | (sector << 3)); };
  erase(3);
  check(board.load(second) == UINT32_MAX && board.load(journal) == 0x1200b0c0 &&
            board.load(freeze + 0x1fffc) == 0x22,
        "sector isolation");
  erase(7);
  erase(2);
  check(std::ranges::all_of(board.storage.contents, [](auto b) { return b == std::byte{0xff}; }),
        "complete sector erasure");
  erase(4);
  check(board.load(status) & 16, "application erase must report failure");
  board.store(status, 16);
  board.store(control, lock);
  check(board.load(status) == 0 && refused(journal), "clear flash error and relock");
}

void dispatch() {
  Board board;
  auto &bus = board.bus;
  const auto enable = nvic + 0x100 + 4 * (serial_irq / 32);
  const auto bit = 1U << (serial_irq % 32);
  board.store(enable, bit);
  board.store(enable, 1);
  check(bus.enabled(serial_irq) && bus.enabled(32), "NVIC set-enable");
  board.store(enable + 128, bit);
  check(!bus.enabled(serial_irq) && bus.enabled(32), "NVIC clear-enable");
  check(board.io.write(&bus, nvic + 0x400 + serial_irq, 1, 0x8f) &&
            bus.priority(serial_irq) == 0x80,
        "four priority bits");
  board.store(uart + 12, 0x20);
  bus.receive(0x90);
  bus.receive(60);
  check(bus.serial_pending() && bus.stats.received == 1 && bus.stats.overruns == 1 &&
            board.load(uart + 4) == 0x90 && !bus.serial_pending(),
        "UART overrun preserves unread byte");
  board.store(uart + 4, 0xf8);
  check(bus.sent_count == 1 && bus.sent[0] == MidiByte{0, 0xf8}, "timestamped MIDI transmit");
  for (unsigned j = 1; j <= 128; ++j) {
    const auto ready = (std::uint64_t(j) * 44100 + 3124) / 3125;
    bus.stats.frames = ready - 1;
    bus.advance_serial();
    check(!(bus.get(uart) & 0x80), "early transmitter ready");
    bus.stats.frames = ready;
    bus.advance_serial();
    check(bus.get(uart) & 0x80, "late transmitter ready");
    board.store(uart + 4, 0xf8);
  }
  std::uint32_t ignored;
  check(!board.io.read(&bus, 0x40008000, 4, ignored) &&
            !board.io.read(&bus, Usb::base + Usb::size, 4, ignored) &&
            !board.io.write(&bus, Usb::base + 0x1000, 4, 0),
        "absent peripherals or unarmed FIFO");
}

void panel() {
  Board board;
  auto &bus = board.bus;
  board.store(key_dma + 12, ram_base + 64);
  board.store(key_dma, 1);
  board.store(0x4001002c, 1285);
  board.store(0x40010000, 1);
  check(bus.timer_period() == 18004, "TIM1 scan duration");
  bus.panel.keys = 1ULL << 55;
  bus.scan_keys();
  check(bus.ram[76] == std::byte{0xff} && bus.ram[77] == std::byte{0x7f}, "first contact");
  bus.scan_keys();
  check(bus.ram[76] == std::byte{0x7f} && bus.ram[78] == std::byte{}, "second contact and DMA end");
  bus.panel.keys = 0;
  bus.scan_keys();
  check(bus.ram[76] == std::byte{0xff} && bus.ram[77] == std::byte{0xff}, "release both contacts");
  board.store(adc_dma + 12, ram_base + 128);
  board.store(adc_dma + 4, 15);
  board.store(adc_dma, 1);
  bus.panel.adc[14] = 0xabc;
  bus.update_panel();
  check(bus.ram[156] == std::byte{0xbc} && bus.ram[157] == std::byte{0x0a}, "last analog input");
  bus.ram[2048 + 1023] = std::byte{0x80};
  board.store(display_dma + 12, ram_base + 2048);
  board.store(display_dma + 4, 1024);
  board.store(display_dma, 1);
  check(bus.display.lit(127, 63) && !bus.display.lit(127, 62) && !board.load(display_dma + 4) &&
            !(board.load(display_dma) & 1),
        "display DMA order and completion");
}

void audio() {
  Board board;
  auto &bus = board.bus;
  Frame out;
  test::reject([&] { bus.transfer(out, {}); });
  board.store(rx_dma + 12, ram_base);
  board.store(tx_dma + 12, ram_base + 2048);
  for (int i = 0; i < 256; ++i) {
    auto offset = std::size_t(i) * sizeof(Frame);
    Frame tx{-i, i}, rx{256 - i, i - 256};
    std::memcpy(bus.ram.data() + 2048 + offset, &tx, sizeof(tx));
    bus.transfer(out, rx);
    check(out == tx && std::memcmp(bus.ram.data() + offset, &rx, sizeof(rx)) == 0,
          "full duplex DMA");
    const auto count = 512 - 2 * ((i + 1) % 256);
    check(bus.get(rx_dma + 4) == unsigned(count) && bus.get(tx_dma + 4) == unsigned(count),
          "word count or circular wrap");
  }
}
}

int main() {
  try {
    flash();
    dispatch();
    panel();
    audio();
    std::cout << "Device checks passed\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
