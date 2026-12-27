// SPDX-License-Identifier: GPL-3.0-only
#include "live/transport.hpp"
#if defined(__APPLE__)
#include "live/coremidi.hpp"
#endif

#include <charconv>
#include <cmath>
#include <iostream>
#include <set>

namespace {
using namespace stvc;
namespace fs = std::filesystem;
constexpr std::string_view help = R"(Usage: stvc-headless [options]
  --firmware PATH      Original OS 1.30 MIDI (default build/local/stvc130.mid)
  --cache DIR          Private native object cache (default build/local/native)
  --threads N          Compiler workers, 1..256 (default host concurrency)
  --prepare            Verify and compile the local update, then exit
  --verbose            Report compilation progress
  --state PATH         Open or initialize persistent user flash
  --blank              Start with erased flash instead of the 51 factory slots
  --usb                Use the firmware USB-MIDI cable instead of DIN
  --screen PATH        Write a PBM snapshot of the last completed LCD frame
  --midi PATH          Render an SMF type 0 or 1 file with PPQN timing
  --wav PATH           New stereo PCM32 output at 44100 Hz
  --input PATH         Optional mono or stereo WAV at 44100 Hz for the vocoder
  --tail SECONDS       Extra release time after MIDI and WAV input (default 2)
  --live               Play until Ctrl+C (default when no batch mode selected)
  --display            Interactive live panel and firmware LCD (SDL3)
  --live-test SECONDS   Exercise playback with all device outputs muted
  --compare PATH       Compare every live test frame to a PCM32 reference WAV
  --backend NAME        coreaudio on macOS or jack with a 44100 Hz server
  --list-midi          List CoreMIDI endpoint IDs on macOS
  --midi-source ID     Connect a CoreMIDI source instead of the virtual input
  --midi-destination ID  Send to this CoreMIDI destination on macOS
  --server NAME         Named JACK server without automatically starting one
  --buffer FRAMES       Queue target, 128..16384, rounded up to whole blocks
  --benchmark SECONDS  Timed technical load with optional WAV output
  --program N          Zero-based test program, 0..127 (default 0)
  --keys N             Simultaneous test keys, 0..49 (default 49)
  --help               Show this help
)";

struct Options {
  fs::path firmware = "build/local/stvc130.mid", state, screen;
  Prepare build{"build/local/native"};
  Offline offline;
  LiveOptions playback;
  bool prepare = false, blank = false;
  MidiPort port = MidiPort::din;
};

unsigned number(std::string_view text, unsigned low, unsigned high) {
  unsigned n{};
  auto result = std::from_chars(text.data(), text.data() + text.size(), n);
  if (result.ec != std::errc{} || result.ptr != text.data() + text.size() || n < low || n > high) {
    throw std::invalid_argument("invalid number: " + std::string(text));
  }
  return n;
}

std::int32_t endpoint(std::string_view text) {
  std::int32_t n{};
  auto result = std::from_chars(text.data(), text.data() + text.size(), n);
  if (result.ec != std::errc{} || result.ptr != text.data() + text.size() || !n) {
    throw std::invalid_argument("invalid nonzero CoreMIDI ID: " + std::string(text));
  }
  return n;
}

std::uint64_t duration(std::string_view value) {
  std::string text(value);
  std::size_t consumed = 0;
  double seconds = std::stod(text, &consumed);
  if (consumed != text.size() || !std::isfinite(seconds) || seconds < 0 ||
      seconds * sample_rate > wav_frame_limit) {
    throw std::invalid_argument("invalid duration in seconds: " + text);
  }
  return std::uint64_t(std::llround(seconds * sample_rate));
}

Options parse(std::span<char *> args) {
  Options options;
  auto &render = options.offline;
  std::set<std::string_view> seen;
  while (!args.empty()) {
    std::string_view flag = args.front();
    args = args.subspan(1);
    if (!seen.insert(flag).second) {
      throw std::invalid_argument("repeated option: " + std::string(flag));
    }
    auto next = [&]() -> std::string_view {
      if (args.empty() || !*args.front() || std::string_view(args.front()).starts_with("--")) {
        throw std::invalid_argument("missing value for " + std::string(flag));
      }
      std::string_view value = args.front();
      args = args.subspan(1);
      return value;
    };
    if (flag == "--usb") {
      options.port = MidiPort::usb;
      continue;
    }
    if (flag == "--display") {
      options.playback.display = true;
      continue;
    }
    if (flag == "--live") { continue; }
    if (flag == "--compare") {
      options.playback.reference = next();
    } else if (flag == "--midi-source") {
      options.playback.source = endpoint(next());
    } else if (flag == "--midi-destination") {
      options.playback.destination = endpoint(next());
    } else if (flag == "--backend") {
      options.playback.backend = next();
    } else if (flag == "--server") {
      options.playback.server = next();
    } else if (flag == "--buffer") {
      options.playback.latency = number(next(), 128, 16384);
    } else if (flag == "--live-test") {
      options.playback.test_frames = duration(next());
      if (options.playback.test_frames < sample_rate / 10) {
        throw std::invalid_argument("live test must run for at least 0.1 s");
      }
    } else if (flag == "--firmware") {
      options.firmware = next();
    } else if (flag == "--cache") {
      options.build.cache = next();
    } else if (flag == "--threads") {
      options.build.threads = number(next(), 1, 256);
    } else if (flag == "--prepare") {
      options.prepare = true;
    } else if (flag == "--verbose") {
      options.build.verbose = true;
    } else if (flag == "--blank") {
      options.blank = true;
    } else if (flag == "--state") {
      options.state = next();
    } else if (flag == "--screen") {
      options.screen = next();
    } else if (flag == "--midi") {
      render.midi = next();
    } else if (flag == "--wav") {
      render.wave = next();
    } else if (flag == "--input") {
      render.input = next();
    } else if (flag == "--tail") {
      render.tail = duration(next());
    } else if (flag == "--benchmark") {
      render.benchmark = duration(next());
      if (!render.benchmark) { throw std::invalid_argument("benchmark duration must be positive"); }
    } else if (flag == "--program") {
      render.program = number(next(), 0, 127);
    } else if (flag == "--keys") {
      render.keys = number(next(), 0, 49);
    } else {
      throw std::invalid_argument("unknown option: " + std::string(flag));
    }
  }
  if (options.prepare && (seen.contains("--usb") || render.benchmark || !render.midi.empty() ||
                          !render.wave.empty() || !options.state.empty() ||
                          !options.screen.empty() || options.blank || !render.input.empty())) {
    throw std::invalid_argument("--prepare only accepts firmware and compiler options");
  }
  if (!render.midi.empty() && (render.benchmark || render.wave.empty())) {
    throw std::invalid_argument("--midi requires --wav and excludes --benchmark");
  }
  if (!options.playback.test_frames && !render.benchmark &&
      (seen.contains("--program") || seen.contains("--keys"))) {
    throw std::invalid_argument("supply program and key count only for test loads");
  }
  if (seen.contains("--tail") && render.midi.empty()) {
    throw std::invalid_argument("--tail requires --midi");
  }
  auto &live = options.playback;
  if (!live.reference.empty() && !live.test_frames) {
    throw std::invalid_argument("--compare requires --live-test");
  }
  if (!live.server.empty()) {
    if (!live.backend.empty() && live.backend != "jack") {
      throw std::invalid_argument("--server requires JACK");
    }
    live.backend = "jack";
  }
  if (!live.backend.empty() && live.backend != "jack" && live.backend != "coreaudio") {
    throw std::invalid_argument("unknown live audio backend");
  }
  if (live.source || live.destination) {
    if (live.backend == "jack" || live.test_frames) {
      throw std::invalid_argument("CoreMIDI IDs require unmuted CoreAudio playback");
    }
    live.backend = "coreaudio";
  }
  bool batch = options.prepare || !render.midi.empty() || render.benchmark;
  if (batch && (live.display || seen.contains("--live") || live.test_frames ||
                !live.backend.empty() || seen.contains("--buffer"))) {
    throw std::invalid_argument("live options conflict with batch mode");
  }
  if (!batch && (!render.wave.empty() || !render.input.empty())) {
    throw std::invalid_argument("WAV input and output require --midi or --benchmark");
  }
  live.program = render.program;
  live.keys = render.keys;
  if (options.blank && !options.state.empty() && fs::exists(options.state)) {
    throw std::invalid_argument("--blank requires new or temporary state");
  }
  return options;
}

int run(const Options &options) {
  Firmware firmware(options.firmware);
  auto program = firmware.prepare(options.build);
  const auto &report = program.code.report();
  std::cerr << "AOT preparation complete in " << report.seconds << " s, " << program.compiled
            << " compiled, " << program.reused << " reused, " << report.native_bytes
            << " native bytes\n";
  if (options.prepare) { return 0; }

  StateFile state(options.state);
  auto storage = options.blank ? Storage() : Storage(firmware);
  state.load(storage);
  Instrument instrument(firmware, program, storage, options.port);
  auto start = std::chrono::steady_clock::now();
  instrument.boot();
  auto boot = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  std::cerr << "Booted in " << boot << " s, codec warm-up " << instrument.metrics().warmup_frames
            << " frames\n";
  bool ok = true;
  if (options.offline.benchmark || !options.offline.midi.empty()) {
    auto result = render(instrument, options.offline);
    std::cout << "frames=" << result.frames << " seconds=" << result.seconds
              << " realtime=" << result.speed() << " peak=" << result.peak
              << " instructions=" << result.instructions
              << " worst_block_ms=" << 1000 * result.slowest
              << " slow_blocks=" << result.long_blocks << '\n';
  } else {
    ok = live(instrument, options.playback);
  }
  auto stats = instrument.metrics();
  std::cout << "rx=" << stats.received << " tx=" << stats.transmitted
            << " overruns=" << stats.overruns << " scans=" << stats.scan_interrupts
            << " screens=" << stats.screen_transfers << '\n';
  if (options.port == MidiPort::usb) {
    std::cout << "usb_interrupts=" << stats.usb_interrupts << " usb_in=" << stats.usb_in
              << " usb_out=" << stats.usb_out << '\n';
  }
  state.save(storage);
  save_screen(options.screen, instrument.display());
  return ok ? 0 : 2;
}
}

int main(int argc, char **argv) {
  try {
    auto args = std::span(argv, std::size_t(argc)).subspan(1);
    if (std::ranges::any_of(args, [](std::string_view x) { return x == "--help" || x == "-h"; })) {
      std::cout << help;
      return 0;
    }
#if defined(__APPLE__)
    if (args.size() == 1 && std::string_view(args[0]) == "--list-midi") {
      stvc::list_midi();
      return 0;
    }
#endif
    return run(parse(args));
  } catch (const std::exception &e) {
    std::cerr << "stvc-headless: " << e.what() << '\n';
    return 1;
  }
}
