// SPDX-License-Identifier: GPL-3.0-only
#include "host/render.hpp"
#include "support.hpp"

#include <limits>

namespace {
using namespace stvc;
using namespace test;

void messages(const Files &files) {
  // Two quarter notes at 120 and 60 BPM, a tempo track and two channel
  // tracks. The simultaneous program change precedes key down on the wire.
  auto dual = midi({{0x83, 0x60, 0xff, 0x51, 3, 0x0f, 0x42, 0x40, 0x83, 0x60, 0xff, 0x2f, 0},
                    {0, 0xc0, 0, 0, 0xff, 0x2f, 0},
                    {0, 0x90, 60, 100, 0x83, 0x60, 60, 0, 0, 0xff, 0x2f, 0}});
  write(files("tempo.mid"), dual);
  auto music = read_midi(files("tempo.mid"));
  check(music.frames == 66150, "tempo map and end of track");
  check(music.bytes == std::vector<MidiByte>{{0, 0xc0},
                                             {15, 0},
                                             {29, 0x90},
                                             {43, 60},
                                             {57, 100},
                                             {22050, 0x90},
                                             {22065, 60},
                                             {22079, 0}},
        "track merge, fractional clock and running status");
  auto events = std::span<const MidiByte>(music.bytes);
  check(take_midi(events, 22050).size() == 5 && events.front().frame == 22050 &&
            take_midi(events, 22080).size() == 3 && events.empty(),
        "event boundary");

  auto split =
      midi({{0, 0xf0, 2, 0x7e, 0x7f, 1, 0xf7, 3, 6, 1, 0xf7, 0, 0xf7, 1, 0xf8, 0, 0xff, 0x2f, 0}});
  auto system = decode_midi(split);
  check(system.bytes ==
                std::vector<MidiByte>{
                    {0, 0xf0}, {15, 0x7e}, {29, 0x7f}, {46, 6}, {61, 1}, {75, 0xf7}, {89, 0xf8}} &&
            system.frames == 90,
        "SysEx fragments and escape");
  MidiClock wire;
  for (unsigned j = 0; j <= 312500; ++j) {
    auto byte = wire.send({0, 0});
    check(byte.frame == (std::uint64_t(j) * 44100 + 3124) / 3125, "serial drift");
  }

  for (std::size_t n = 0; n < dual.size(); ++n) {
    reject([&]() { (void)decode_midi(std::span(dual).first(n)); });
  }
  for (const Bytes &bad :
       std::initializer_list<Bytes>{{},
                                    {0, 64, 0, 0, 0xff, 47, 0},
                                    {0, 0xf0, 1, 2, 0, 0xff, 47, 0},
                                    {0, 0x90, 64, 0x81, 0, 0xff, 47, 0},
                                    {0x80, 0x80, 0x80, 0x80, 0, 0xff, 47, 0},
                                    {0, 0xff, 81, 3, 0, 0, 0, 0, 0xff, 47, 0},
                                    {0, 0xff, 47, 0, 0},
                                    {0, 0x90, 60, 1, 0, 0xff, 1, 0, 0, 60, 0, 0, 0xff, 47, 0}}) {
    reject([&]() { (void)decode_midi(midi({bad})); });
  }
  dual[12] = 128;
  reject([&]() { (void)decode_midi(dual); });
}

void audio(const Files &files) {
  check(from_float(std::numeric_limits<float>::quiet_NaN()) == 0 &&
            from_float(-1.5F) == INT32_MIN && from_float(1.0F) == INT32_MAX &&
            to_float(INT32_MIN) == -1 && from_float(0.5F) == 0x40000000,
        "float endpoints");
  Block block{};
  std::uint32_t seed = 1;
  noise(block, seed);
  block[0] = {INT32_MAX, INT32_MIN};
  auto path = files("capture.wav");
  WaveWriter output(path, 129);
  output.write(block);
  check(!fs::exists(path), "partial WAV visible");
  reject([&]() { output.finish(); });
  reject([&]() { output.write(block); });
  output.write(std::span(block).first(1));
  output.finish();
  check(fs::file_size(path) == 44 + 129 * 8, "WAV length");
  reject([&]() { WaveWriter existing(path, 0); });
  WaveReader reader(path);
  check(reader.frames() == 129, "WAV frame count");
  Block input{};
  reader.next(input);
  check(input == block, "stereo PCM32 round trip");
  reader.next(input);
  check(input[0] == block[0], "last input frame");
  input[0] = {};
  check(input == Block{}, "zero padding after end");
  auto data = read(path);
  data[24] = 0;
  write(files("bad.wav"), data);
  reject([&]() { WaveReader bad(files("bad.wav")); });
  auto mono = [&](unsigned code, unsigned bits, Bytes samples, std::int32_t expected) {
    auto bytes = bits / 8;
    auto size = unsigned(samples.size());
    struct Field {
      unsigned pos, width;
    };
    auto put = [&](Field field, std::uint32_t value) {
      auto [p, width] = field;
      for (unsigned j = 0; j < width; ++j) { data[p + j] = std::uint8_t(value >> (8 * j)); }
    };
    data.resize(44);
    put({4, 4}, 36 + size);
    put({20, 2}, code);
    put({22, 2}, 1);
    put({24, 4}, 44100);
    put({28, 4}, 44100 * bytes);
    put({32, 2}, bytes);
    put({34, 2}, bits);
    put({40, 4}, size);
    data.insert(data.end(), samples.begin(), samples.end());
    write(files("mic.wav"), data);
    WaveReader mic(files("mic.wav"));
    mic.next(input);
    check(input[0] == Frame{expected, expected}, "mono sample conversion");
  };
  mono(1, 24, {0x34, 0x12, 0x80}, std::int32_t(0x80123400));
  mono(1, 16, {0, 0x80}, INT32_MIN);
  mono(3, 32, {0, 0, 0, 0x3f}, 0x40000000);
  reject([&]() { mono(1, 16, {1}, 0); });
  reject([&]() { mono(7, 16, {0, 0}, 0); });
}

void persistent(const Files &files) {
  auto path = files("flash");
  StateFile first(path);
  Storage storage;
  first.load(storage);
  first.save(storage);
  auto baseline = read(path);
  StateFile second(path);
  second.load(storage);
  storage.contents[0] = std::byte{7};
  storage.modified = true;
  second.save(storage);
  check(read(path) != baseline, "unchanged flash");
  StateFile third(path);
  Storage copy;
  third.load(copy);
  check(copy.contents == storage.contents && !copy.modified, "state round trip");
  reject([&]() { second.save(storage); });
  baseline.back() ^= 1;
  write(path, baseline);
  reject([&]() { third.save(storage); });
  reject([&]() { third.load(copy); });
  check(read(path) == baseline, "corrupt state overwritten");
  Display screen;
  screen.pixels[0] = std::byte{3};
  screen.pixels[8 * 19 + 4] = std::byte{8};
  screen.pixels.back() = std::byte{128};
  save_screen(files("screen.pbm"), screen);
  auto bits = read(files("screen.pbm"));
  check(bits.size() == 1034 && bits[10] == 128 && bits[26] == 128 && bits[10 + 35 * 16 + 2] == 16 &&
            bits.back() == 1,
        "OLED layout");
}
}

int main() {
  try {
    Files files;
    messages(files);
    audio(files);
    persistent(files);
    std::cout << "MIDI, WAV, display and state checks passed\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
