// SPDX-License-Identifier: GPL-3.0-only
#include "host/digest.hpp"
#include "host/render.hpp"
#include "support.hpp"

#include <cstring>

namespace {
using namespace stvc;
using namespace test;
constexpr std::size_t name_address = 0x1e570, factory_offset = 0x1d670;
constexpr auto pcm_sha = "74a41a56bb76255917bd92083518240ef70218c1a0883a72c63851517fede0a6";
constexpr auto ram_sha = "b5d3b9822b34c0e2be870a7cdb2d88f375403d01d58584a2efe80b8f3027e18d";

struct Capture {
  std::vector<MidiByte> events;
  std::uint64_t peak = 0;
};

Capture play(Instrument &instrument,
             const Bytes &input,
             unsigned blocks = 128,
             InstructionProbe *probe = nullptr) {
  MidiClock clock(instrument.port());
  std::vector<MidiByte> scheduled;
  for (auto b : input) { scheduled.push_back(clock.send({instrument.metrics().frames, b})); }
  std::span<const MidiByte> pending(scheduled);
  Capture out;
  for (unsigned j = 0; j < blocks; ++j) {
    Block buffer;
    instrument.render(
        buffer, {}, take_midi(pending, instrument.metrics().frames + block_frames), probe);
    auto sent = instrument.transmitted();
    out.events.insert(out.events.end(), sent.begin(), sent.end());
    for (auto frame : buffer) {
      out.peak = std::max(out.peak, std::uint64_t(std::abs(std::int64_t(frame.left))));
    }
  }
  check(pending.empty() && !instrument.metrics().overruns, "serial delivery");
  return out;
}

bool contains(const Capture &capture, const Bytes &message) {
  auto match = std::ranges::search(capture.events, message, {}, &MidiByte::data);
  return !match.empty();
}

bool selected(Instrument &instrument, Firmware &firmware, unsigned program) {
  return std::ranges::equal(
      instrument.ram().subspan(name_address, 16),
      firmware.application().subspan(factory_offset + std::size_t{64} * program + 48, 16));
}

void verify_pcm(Firmware &firmware, const Program &program, const Files &files) {
  Storage storage(firmware);
  Instrument device(firmware, program, storage);
  Block block;
  reject([&]() { device.render(block, {}); });
  device.boot();
  reject([&]() { device.boot(); });
  check(device.metrics().warmup_frames == 43908 && selected(device, firmware, 0), "boot path");
  // Reject a future byte before advancing any state.
  MidiByte future{128, 0x90};
  reject([&]() { device.render(block, {}, {&future, 1}); });
  check(!device.metrics().frames, "rejected MIDI had side effects");
  auto start = device.metrics();
  auto score = midi({{0, 0x90, 60, 100, 0x87, 0x40, 0xff, 0x2f, 0}});
  write(files("held.mid"), score);
  Offline request{.midi = files("held.mid"), .wave = files("held.wav"), .input = {}, .tail = 60};
  auto report = render(device, request);
  auto wave = read(request.wave);
  check(report.frames == 44160 && wave.size() == 44 + 44160 * 8, "SMF and final frame");
  auto pcm = digest(std::as_bytes(std::span(wave).subspan(44)));
  auto ram = digest(device.ram());
  std::cout << "PCM " << pcm << "\nRAM " << ram << '\n';
  check(pcm == pcm_sha && ram == ram_sha, "complete PCM or SRAM regression");
  check(device.panel().selector(0) == 1 && (std::uint8_t(device.ram()[0x1074]) & 0xc0) == 0xc0,
        "octave switch must start in neutral");
  check(start.work.instructions + report.instructions == device.metrics().work.instructions &&
            device.metrics().received == 3 && device.metrics().screen_transfers >= 2 &&
            device.metrics().scan_interrupts > start.scan_interrupts,
        "device progress");

  // The first downward motion is indistinguishable from the guest's
  // zero-initialized selector history. Returning to center arms it.
  auto octave = [&](unsigned position, unsigned expected) {
    device.panel().select(0, position);
    (void)play(device, {}, 50);
    check((device.display().leds & 31) == expected, "firmware octave indicator");
  };
  octave(0, 4);
  octave(1, 4);
  octave(0, 2);
  octave(1, 2);
  octave(2, 4);
  octave(1, 4);
}

void finish_packet(Bytes &packet) {
  unsigned sum = 0;
  for (auto b : std::span(packet).subspan(1)) { sum += b; }
  packet.push_back((-sum) & 127);
  packet.push_back(0xf7);
}

Bytes sound_packet(std::span<const std::byte> sound) {
  Bytes packet{0xf0, 0x3e, 0x1e, 0x7f, 0x10, 80};
  for (auto x : sound) { packet.push_back(std::uint8_t(x) & 127); }
  finish_packet(packet);
  return packet;
}

// The firmware replays a record only if its header starts below the
// cutoff. A single edit can generate two records straddling that point.
void verify_compaction(Firmware &firmware, const Program &program) {
  Storage flash;
  auto old = firmware.application().subspan(factory_offset + std::size_t{64} * 5, 64);
  auto contents = std::span(flash.contents);
  // 238 complete records then a 15-word update of the same sound.
  std::size_t pos = 0;
  for (unsigned j = 0; j <= 238; ++j) {
    const std::size_t words = j < 238 ? 16 : 15;
    std::array<std::byte, 4> header{std::byte{0}, std::byte{80}, std::byte(words), std::byte{0}};
    std::memcpy(contents.data() + pos, header.data(), header.size());
    std::memcpy(contents.data() + pos + 4, old.data(), 4 * words);
    pos += 4 + 4 * words;
  }
  check(pos + 8 == 0x4000 - 128, "journal prefix before cutoff");
  std::array<std::byte, 64> edited;
  std::ranges::copy(old, edited.begin());
  edited[48] ^= std::byte{1};
  edited[60] ^= std::byte{1};
  {
    Instrument device(firmware, program, flash);
    device.boot();
    (void)play(device, {0xc0, 80});
    check(selected(device, firmware, 5) && !flash.modified, "journal before append");
    (void)play(device, sound_packet(edited), 512);
    check(flash.modified &&
              std::ranges::all_of(contents.first(0x4000),
                                  [](std::byte x) { return x == std::byte{0xff}; }) &&
              contents[0x4000] == std::byte{0},
          "journal sector swap");
  }
  // The second header was exactly at the cutoff. Its edit disappears
  // during compaction even though the input SysEx checksum was valid.
  Instrument restart(firmware, program, flash);
  restart.boot();
  (void)play(restart, {0xc0, 80});
  edited[60] = old[60];
  check(std::ranges::equal(restart.ram().subspan(name_address, 16), std::span(edited).subspan(48)),
        "partial edit at the journal cutoff");
}

void verify_ports(Firmware &firmware, const Program &program, const Files &files) {
  Storage storage(firmware);
  {
    Instrument device(firmware, program, storage);
    device.boot();
    auto screen = device.display().pixels;
    auto before = play(device, {0xc0, 80});
    check(!before.peak && !selected(device, firmware, 0) && screen != device.display().pixels,
          "program selection and screen update");
    (void)play(device, {0xc0, 0});
    check(selected(device, firmware, 0), "factory recall");
    auto id = play(device, {0xf0, 0x7e, 0x7f, 6, 1, 0xf7});
    auto version = device.ram().subspan(0x10e4 + 10, 4);
    check(!std::memcmp(version.data(), "1.30", 4) && !contains(id, {0xf0, 0x7e}),
          "inquiry reply belongs to the USB queue");
    device.panel().keys = 1ULL << 24;
    auto attack = play(device, {});
    check(attack.peak && contains(attack, {0x90, 56, 127}), "first two-contact key press");
    device.panel().keys = 0;
    check(contains(play(device, {}), {0x80, 56, 64}), "matrix release");
    device.panel().gpio[3] ^= 1U << 13;
    check(contains(play(device, {}), {0xb0, 64, 64}), "pedal polarity");

    // Ask the original serial parser to save one sound, then select the
    // slot. All sound data comes from the locally supplied image.
    auto packet =
        sound_packet(firmware.application().subspan(factory_offset + std::size_t{64} * 5, 64));
    auto wrong = packet;
    wrong[wrong.size() - 2] ^= 1;
    (void)play(device, wrong);
    check(!storage.modified, "bad checksum wrote user flash");
    (void)play(device, packet);
    check(storage.modified, "sound store");
    (void)play(device, {0xc0, 80});
    check(selected(device, firmware, 5), "immediate user sound recall");
  }
  StateFile state(files("user.flash"));
  state.save(storage);
  Storage copy;
  state.load(copy);
  Instrument restored(firmware, program, copy);
  restored.boot();
  restored.panel().simultaneous_contacts = true;
  restored.panel().keys = 1ULL << 24;
  check(!play(restored, {}).peak, "first simultaneous contact behavior");
  restored.panel().keys = 0;
  (void)play(restored, {});
  restored.panel().keys = 1ULL << 24;
  check(play(restored, {}).peak, "subsequent simultaneous contact behavior");
  (void)play(restored, {0xc0, 80});
  check(selected(restored, firmware, 5), "journal replay after reboot");
}

void verify_usb(Firmware &firmware, const Program &program) {
  Storage storage(firmware);
  Instrument device(firmware, program, storage, MidiPort::usb);
  device.boot();
  auto boot = device.metrics();
  check(boot.warmup_frames == 44012 && boot.usb_interrupts == 25 && boot.flash_stores == 1 &&
            !boot.transmitted && !storage.modified,
        "full-speed enumeration and locked flash");
  auto identity = play(device, {0xf0, 0x7e, 0x7f, 6, 1, 0xf7}, 64);
  check(identity.events.size() == 15 && contains(identity, {0xf0, 0x7e, 0, 6, 2, 0x3e}) &&
            contains(identity, {'1', '.', '3', '0', 0xf7}),
        "USB identity from the guest");
  auto message = device.metrics();
  check(message.usb_in == 1 && message.usb_out == 2 && message.received == 6 &&
            message.transmitted == 15 && message.usb_interrupts == boot.usb_interrupts + 6,
        "two OUT packets and one IN packet");
  auto note = play(device, {0xc0, 2, 0x90, 60, 97});
  check(note.peak && selected(device, firmware, 2), "USB program and note");
  (void)play(device, {0x80, 60, 64});
  device.panel().keys = 1ULL << 24;
  check(contains(play(device, {}), {0x90, 56, 127}), "USB key press");
  device.panel().keys = 0;
  check(contains(play(device, {}), {0x80, 56, 64}), "USB key release");
  // More than one full bulk packet. The last change must reach the
  // application and leave the selected name in its edit buffer.
  Bytes burst;
  for (unsigned i = 0; i < 51; ++i) {
    burst.push_back(0xc0);
    burst.push_back(std::uint8_t(i));
  }
  (void)play(device, burst);
  check(selected(device, firmware, 50) && !storage.modified, "USB burst and program order");
}

void verify_vocoder(Firmware &firmware, const Program &program, const Files &files) {
  constexpr unsigned frames = 128 * 192;
  auto score = midi({{0, 0xc0, 42, 0, 0x90, 60, 100, 0x83, 0x60, 0xff, 0x2f, 0}});
  write(files("carrier.mid"), score);
  WaveWriter mic(files("noise.wav"), frames);
  WaveWriter zero(files("silence.wav"), frames);
  std::uint32_t seed = 1;
  for (unsigned j = 0; j < frames / block_frames; ++j) {
    Block signal;
    noise(signal, seed);
    mic.write(signal);
    zero.write(Block{});
  }
  mic.finish();
  zero.finish();
  auto run = [&](bool signal) {
    Storage storage(firmware);
    Instrument device(firmware, program, storage);
    device.boot();
    Offline request{.midi = files("carrier.mid"),
                    .wave = files(signal ? "wet.wav" : "dry.wav"),
                    .input = files(signal ? "noise.wav" : "silence.wav"),
                    .tail = 0};
    auto report = render(device, request);
    check(report.frames == frames && selected(device, firmware, 42), "vocoder duration or program");
    auto wav = read(request.wave);
    auto hash = digest(std::as_bytes(std::span(wav).subspan(44)));
    std::cout << "vocoder " << signal << " peak " << report.peak << " PCM " << hash << '\n';
    return hash;
  };
  auto dry = run(false), wet = run(true);
  check(dry == "3381de4ca9f3a477f25989dfc8b744e7916046b7aa369f61a9a2f7dc0963ec9e",
        "vocoder silence regression");
  check(wet == "3d840e9c8c344f038a157717a2e10b036a51917ade572ad29c412a386e951b49",
        "vocoder microphone regression");
}

// A program change can land inside an eight-call strings group. The
// firmware finishes the group even after its current sound has changed.
void verify_transition(Firmware &firmware, const Program &program) {
  struct Watch final : InstructionProbe {
    std::span<const std::byte> target;
    unsigned previous = 0, current = 0;
    bool vocoder = false;

    bool before(const armv7::Registers &cpu, std::span<const std::byte> ram) override {
      if (vocoder) { return false; }
      if (cpu.r[15] == 0x0801edf0) {
        vocoder = true;
        return false;
      }
      if (cpu.r[15] == 0x0801ff6c) {
        if (std::ranges::equal(target, ram.subspan(name_address, target.size()))) {
          ++current;
        } else {
          ++previous;
        }
      }
      return true;
    }
  } watch;

  watch.target = firmware.application().subspan(factory_offset + std::size_t{64} * 42 + 48, 16);
  auto run = [&](InstructionProbe *probe) {
    Storage storage(firmware);
    Instrument device(firmware, program, storage);
    device.boot();
    (void)play(device, {}, 32);
    auto result = play(device, {0xc0, 42, 0x90, 60, 100}, 64, probe);
    check(selected(device, firmware, 42) && result.peak == 127064264,
          "transition with a silent vocoder input");
    return digest(device.ram());
  };
  auto unobserved = run(nullptr);
  check(run(&watch) == unobserved && watch.vocoder && watch.previous == 1 && watch.current == 8,
        "strings group at the program change");
}

// Feed the original global-settings receiver, leaving every field except
// Line in at its just-booted value. The three modes select different words
// of the same stereo DMA stream. No guest state is written by this test.
void verify_inputs(Firmware &firmware, const Program &program) {
  enum class Mode : std::uint8_t { off, speech, carrier };
  auto render_inputs = [&](Mode mode) {
    Storage flash(firmware);
    Instrument device(firmware, program, flash);
    device.boot();
    auto globals = device.ram().subspan(0x1e584, 17);
    constexpr unsigned line_in = 11;
    check(globals[line_in] == std::byte{}, "default input mode");
    Bytes packet{0xf0, 0x3e, 0x1e, 0x7f, 0x11};
    for (auto b : globals) { packet.push_back(std::uint8_t(b) & 127); }
    packet[5 + line_in] = std::uint8_t(mode);
    packet.resize(37);
    finish_packet(packet);
    (void)play(device, packet, 32);
    check(globals[line_in] == std::byte(mode), "global line input SysEx");

    // The external carrier gets no key events. First give it only the
    // right input, with no speech. In the other two modes deliberately
    // feed only the unselected input before enabling speech.
    (void)play(device, {0xc0, 42}, 64);
    check(selected(device, firmware, 42), "input routing program");
    Bytes keys;
    if (mode != Mode::carrier) { keys = {0x90, 60, 100}; }
    check(!play(device, keys, 64).peak, "audible before the input test");
    std::uint32_t seed = 1, external = 7;
    std::vector<Frame> pcm;
    constexpr std::size_t split = 96;
    for (unsigned j = 0; j < 3 * split; ++j) {
      Block signal, other, out;
      noise(signal, seed);
      noise(other, external);
      for (unsigned k = 0; k < block_frames; ++k) {
        auto level = signal[k].left;
        signal[k] = j < split ? Frame{0, level} : Frame{level, 0};
        if (mode == Mode::speech) { std::swap(signal[k].left, signal[k].right); }
        if (mode == Mode::carrier) { signal[k].right = other[k].right; }
      }
      device.render(out, signal);
      pcm.insert(pcm.end(), out.begin(), out.end());
    }
    auto active = std::ranges::find_if(pcm, [](auto f) { return f != Frame{}; });
    auto onset = std::size_t(active - pcm.begin());
    std::cout << "Line input " << unsigned(mode) << " onset " << onset << " PCM "
              << digest(std::as_bytes(std::span(pcm))) << '\n';
    check(onset == split * block_frames + 252, "wrong input lane or input onset");
    check(!flash.modified && !device.metrics().overruns, "global packet or input overrun");
    return pcm;
  };
  auto microphone = render_inputs(Mode::off);
  check(microphone == render_inputs(Mode::speech), "lane selection changed internal carrier");
  check(microphone != render_inputs(Mode::carrier), "external carrier did not change output");
}

void tap(Instrument &device, unsigned mask) {
  device.panel().gpio[4] &= ~mask;
  (void)play(device, {}, 32);
  device.panel().gpio[4] |= mask;
  (void)play(device, {}, 32);
}

void clockwise(Instrument &device) {
  auto &gpio = device.panel().gpio[3];
  for (unsigned phase : {2, 3, 1, 0}) {
    gpio = (gpio & 0x3fff) | (phase << 14);
    (void)play(device, {}, 8);
  }
}

void verify_settings(Firmware &firmware, const Program &program) {
  constexpr auto tweak = 1U << 9, bank_a = 1U << 10, yes = 1U << 13;
  constexpr auto page = 0x11e4, row = 0x10d8, timer = 0x1240, input_mode = 0x1e584 + 11;
  Storage flash(firmware);
  {
    Instrument device(firmware, program, flash);
    device.boot();
    (void)play(device, {}, 320);
    auto ram = device.ram();
    auto display = device.display().pixels;
    device.panel().gpio[4] &= ~tweak;
    (void)play(device, {}, 32);
    tap(device, bank_a);
    device.panel().gpio[4] |= tweak;
    (void)play(device, {}, 32);
    check(ram[page] == std::byte{2} && ram[row] == std::byte{} &&
              display != device.display().pixels,
          "Tweak plus bank A must enter Globals");
    for (int i = 0; i < 11; ++i) { tap(device, yes); }
    check(ram[row] == std::byte{11}, "select Line in");
    clockwise(device);
    check(ram[input_mode] == std::byte{1} && ram[timer] != std::byte{} && !flash.modified,
          "Line in Speech must defer its save");
    (void)play(device, {}, 160);
    check(flash.modified && ram[timer] == std::byte{}, "settings were not saved");
  }
  flash.modified = false;
  Instrument restored(firmware, program, flash);
  restored.boot();
  check(restored.ram()[input_mode] == std::byte{1} && !flash.modified,
        "global input mode must survive a cold boot");
}

void verify_freeze(Firmware &firmware, const Program &program, const Files &files) {
  constexpr auto panel_lock = 0x10e3, state = 0x502c, frames = 0x5550;
  constexpr auto freeze = 1U << 3, vocoder = 1U << 1, yes = 1U << 13;
  StateFile saved(files("freeze.flash"));
  auto read_word = [](std::span<const std::byte> data, unsigned offset) {
    std::uint32_t value = 0;
    std::memcpy(&value, data.data() + offset, sizeof(value));
    return value;
  };
  const Bytes carrier{0xc0, 42, 0x90, 60, 100};
  {
    Storage storage(firmware);
    Instrument device(firmware, program, storage);
    device.boot();
    auto ram = device.ram();
    check(!play(device, carrier, 100).peak && ram[panel_lock] != std::byte{},
          "initial panel lock or vocoder silence");
    tap(device, freeze);
    (void)play(device, {}, 256);
    check(ram[panel_lock] == std::byte{} && !read_word(ram, frames),
          "premature freeze during the firmware's startup lock");

    // Hold Freeze while the guest receives broadband input, then remove
    // that input and release the key to enter the loop editor.
    auto &gpio = device.panel().gpio;
    gpio[4] &= ~freeze;
    std::uint32_t seed = 1;
    for (unsigned i = 0; i < 256; ++i) {
      Block in, out;
      noise(in, seed);
      device.render(out, in);
    }
    check(ram[state] == std::byte{1} && read_word(ram, frames), "spectral capture");
    gpio[4] |= freeze;
    (void)play(device, {}, 64);
    check(play(device, {}, 256).peak && ram[state] == std::byte{2} && read_word(ram, frames) == 32,
          "frozen playback without input");

    // Yes twice selects Memory. A clockwise quadrature cycle selects
    // Save, and a third Yes commits it through the flash controller.
    tap(device, yes);
    tap(device, yes);
    clockwise(device);
    check(!storage.modified, "unconfirmed freeze store");
    tap(device, yes);
    auto sector = std::span(storage.contents).subspan(0x8000);
    std::size_t length = read_word(sector, 16);
    check(storage.modified && read_word(sector, 0) == 0xc01dfeed && read_word(sector, 4) == 32 &&
              read_word(sector, 8) == 0 && read_word(sector, 12) == 32 && length > 0 &&
              length <= 0x3800,
          "flash freeze header");
    check(
        std::ranges::equal(sector.subspan(20, 0x7000), ram.subspan(0x5554, 0x7000)) &&
            std::ranges::equal(sector.subspan(0x7014, length * 4), ram.subspan(0x5d54, length * 4)),
        "overlapping freeze prefix and packed spectra");
    saved.save(storage);
  }
  Storage copy;
  saved.load(copy);
  Instrument restored(firmware, program, copy);
  restored.boot();
  check(!play(restored, carrier, 420).peak && read_word(restored.ram(), frames) == 32,
        "restore freeze without automatic playback");
  restored.panel().gpio[4] &= ~vocoder;
  (void)play(restored, {}, 32);
  tap(restored, freeze);
  restored.panel().gpio[4] |= vocoder;
  check(play(restored, {}, 256).peak && restored.ram()[state] == std::byte{2} && !copy.modified,
        "recalled freeze should play from flash with a silent microphone");
}
}

int main(int argc, char **argv) {
  try {
    check(argc == 3, "supply user firmware and private cache");
    Files files;
    auto original = read(argv[1]);
    auto invalid = original;
    invalid.at(4096) ^= 1;
    write(files("broken.mid"), invalid);
    reject([&]() { Firmware broken(files("broken.mid")); });
    Firmware firmware(argv[1]);
    const auto loader_hash = digest(firmware.loader()),
               application_hash = digest(firmware.application());
    auto program = firmware.prepare({argv[2]});
    const auto units = program.compiled + program.reused;
    check(units > 0 && program.code.report().native_bytes, "no prepared units");
    {
      auto warm = firmware.prepare({argv[2]});
      check(!warm.compiled && warm.reused == units &&
                warm.code.report().native_bytes == program.code.report().native_bytes,
            "second preparation must reuse the complete native image");
    }
    verify_pcm(firmware, program, files);
    verify_ports(firmware, program, files);
    verify_vocoder(firmware, program, files);
    verify_transition(firmware, program);
    verify_inputs(firmware, program);
    verify_settings(firmware, program);
    verify_usb(firmware, program);
    verify_freeze(firmware, program, files);
    verify_compaction(firmware, program);
    check(digest(firmware.loader()) == loader_hash &&
              digest(firmware.application()) == application_hash,
          "read-only guest flash changed");
    check(read(argv[1]) == original, "update modified");
    std::cout << "Firmware tests passed\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
