// SPDX-License-Identifier: GPL-3.0-only
#include "instrument/usb.hpp"
#include "live/ump.hpp"
#include "support.hpp"

#include <thread>

namespace {
using namespace stvc;
using namespace test;

void ring() {
  Ring<unsigned, 8> queue;
  const unsigned initial[] = {4, 5, 6, 7, 8, 9};
  check(queue.push(initial) && queue.available() == 6 && queue.free() == 2, "ring initial");
  check(!queue.push(initial) && queue.available() == 6, "refuse partial ring write");
  check(queue.consume(4, [](auto, auto) {}) == 4, "consume ring");
  check(queue.push(initial) && queue.free() == 0, "wrapped write");
  for (unsigned item : {8, 9, 4, 5, 6, 7, 8, 9}) {
    check(queue.front() && *queue.front() == item, "ring order");
    queue.pop_front();
  }
  check(!queue.front() && queue.free() == 8, "empty");
  constexpr unsigned iterations = 500000;
  std::thread writer([&]() {
    for (unsigned j = 0; j < iterations;) {
      if (queue.push_one(j)) {
        ++j;
      } else {
        std::this_thread::yield();
      }
    }
  });
  bool ok = true;
  for (unsigned j = 0; j < iterations;) {
    if (auto *item = queue.front()) {
      ok &= *item == j;
      ++j;
      queue.pop_front();
    } else {
      std::this_thread::yield();
    }
  }
  writer.join();
  check(ok && !queue.available(), "two-thread ring");
}

void audio() {
  for (bool muted : {true, false}) {
    auto io = std::make_unique<Transport>(muted);
    io->latency = 512;
    auto block = Block{};
    block.fill({0x40000000, INT32_MIN});
    check(io->output.push(block), "audio publication");
    std::array<float, 260> output{};
    std::array<float, 130> mic{};
    mic.fill(0.25F);
    io->audio(130, output.data(), output.data() + 1, 2, mic.data(), mic.data());
    check(io->stats.played == 130 && io->stats.nonzero == 128 && io->stats.missing == 2 &&
              io->stats.underruns == 1 && io->stats.callbacks == 1,
          "callback counters");
    check(output[0] == (muted ? 0 : 0.5F) && output[255] == (muted ? 0.0F : -1.0F) &&
              output[256] == 0 && output[259] == 0,
          "interleaved output");
    check(io->input.available() == (muted ? 0 : 130), "microphone frame count");
    if (!muted) { check(*io->input.front() == Frame{1 << 29, 1 << 29}, "captured input"); }
    io->midi(Bytes{0xb0, 64, 0}, 8);
    if (muted) {
      check(!io->rx.front(), "test isolation");
      continue;
    }
    check(io->rx.available() == 3 && io->rx.front()->frame == 650, "input date");
    io->midi(Bytes(16384));
    check(io->stats.midi_drops == 16384 && io->rx.available() == 3, "atomic packet loss");
    io->audio(64, output.data(), output.data() + 64, 1);
    check(io->stats.missing == 66 && io->stats.underruns == 2, "underrun recovery");
  }
}

void cable() {
  Cable wire;
  const Bytes messages{0x90, 60,   0xf8, 100,  61,   64,   0xc0, 16, 17,   0xe2, 0,
                       64,   0xd0, 15,   0xf1, 2,    0xf2, 3,    4,  0xf6, 0xf0, 1,
                       2,    3,    4,    0xf7, 0xf0, 0xf7, 0xf0, 7,  8,    0xf7};
  for (auto value : messages) { check(wire.put(value), "USB-MIDI enqueue"); }
  constexpr std::uint32_t expected[] = {0x0000f80f,
                                        0x643c9009,
                                        0x403d9009,
                                        0x0010c00c,
                                        0x0011c00c,
                                        0x4000e20e,
                                        0x000fd00d,
                                        0x0002f102,
                                        0x0403f203,
                                        0x0000f605,
                                        0x0201f004,
                                        0xf7040307,
                                        0x00f7f006,
                                        0x0807f004,
                                        0x0000f705};
  std::array<std::uint32_t, 16> packet{};
  check(wire.pending() == std::size(expected) && wire.take(packet) == std::size(expected) &&
            std::ranges::equal(std::span(packet).first(std::size(expected)), expected) &&
            !wire.pending(),
        "USB-MIDI code index numbers, lengths and padding");
  for (unsigned j = 0; j < 64; ++j) { check(wire.put(0xfa), "USB full queue"); }
  check(!wire.put(0xfb) && wire.take(packet) == 16 && wire.put(0xfb) && wire.pending() == 49,
        "USB overflow");
  MidiClock usb(MidiPort::usb);
  check(usb.send({100, 1}).frame == 100 && usb.send({100, 2}).frame == 103 &&
            usb.send({120, 3}).frame == 120,
        "USB scheduling");
}

void midi() {
  auto io = std::make_unique<Transport>(false);
  Framer framer;
  std::uint64_t frame = 0;
  std::vector<Message> messages;
  for (auto b :
       Bytes{0xc0, 42, 0x90, 51, 0xf8, 64, 51, 0, 0xf0, 0x7e, 0x7f, 6, 1, 0xf7, 0xf2, 3, 4}) {
    if (auto *v = framer.put({frame++, b})) { messages.push_back(*v); }
  }
  check(framer.discarded == 0 && messages.size() == 6 && messages[1].data[0] == 0xf8 &&
            messages[3].data[0] == 0x90 && messages[3].data[2] == 0 && messages[4].size == 6 &&
            messages[4].frame == 13,
        "DIN framing and real-time interleaving");
  for (unsigned n : {2, 3, 7, 8, 9, 14, 15, 1024}) {
    Message msg;
    msg.size = n;
    msg.data[0] = 0xf0;
    msg.data[n - 1] = 0xf7;
    for (unsigned j = 1; j < n - 1; ++j) { msg.data[j] = std::uint8_t(j % 128); }
    messages.push_back(msg);
  }
  for (const auto &msg : messages) {
    std::array<std::uint32_t, 384> words{};
    auto n = pack_ump(msg, words);
    check(n && n <= words.size(), "packed MIDI 1.0 message");
    receive_ump(*io, std::span(words).first(n));
    check(io->rx.available() == msg.size, "UMP decoded size");
    for (unsigned j = 0; j < msg.size; ++j) {
      check(io->rx.front()->data == msg.data[j], "UMP round trip");
      io->rx.pop_front();
    }
  }
  const std::uint32_t raw[] = {0x20903c7f, 0x20b04040, 0x30132a2b, 0x2c000000, 0x30310000, 0};
  receive_ump(*io, raw);
  for (auto b : Bytes{0x90, 60, 127, 0xb0, 64, 64, 0xf0, 42, 43, 44, 0, 0xf7}) {
    check(io->rx.front() && io->rx.front()->data == b, "independent UMP words");
    io->rx.pop_front();
  }
  check(io->stats.midi_drops == 0 && !io->rx.available(), "packet accounting");
  receive_ump(*io, std::span(raw).last(2).first(1));
  check(io->stats.midi_drops == 1 && !io->rx.available(), "truncated UMP");
}
}

int main() {
  try {
    ring();
    audio();
    midi();
    cable();
    std::cout << "Queues, callback and DIN/USB/UMP framing passed\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
