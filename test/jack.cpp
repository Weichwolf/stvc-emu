// SPDX-License-Identifier: GPL-3.0-only
// Connect only the private dummy server created by tools/jack_check.py.
#include "support.hpp"

#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <jack/jack.h>
#include <jack/midiport.h>
#include <thread>

namespace {
using test::check;
using namespace std::chrono_literals;
constexpr int rate = 44100;
using Frames = jack_nframes_t;

class Client {
public:
  explicit Client(const char *name) {
    jack_status_t status{};
    client_ = jack_client_open(name, JackNoStartServer, &status);
    check(client_ && jack_get_sample_rate(client_) == rate, "private JACK client");
  }

  Client(const Client &) = delete;
  Client &operator=(const Client &) = delete;

  ~Client() { jack_client_close(client_); }

  jack_client_t *get() const { return client_; }

  jack_port_t *port(const char *name, const char *type, unsigned flags) const {
    auto *result = jack_port_register(client_, name, type, flags, 0);
    check(result != nullptr, "JACK probe port");
    return result;
  }

  void start(JackProcessCallback callback, void *context) const {
    check(!jack_set_process_callback(client_, callback, context) && !jack_activate(client_),
          "activate JACK probe");
  }

  void connect(const char *source, const char *sink) const {
    check(!jack_connect(client_, source, sink), "connect JACK probe");
  }

private:
  jack_client_t *client_ = nullptr;
};

float *samples(jack_port_t *port, Frames size) noexcept {
  return static_cast<float *>(jack_port_get_buffer(port, size));
}

enum class Pattern : std::uint8_t { single, stress, sweep };

struct Probe {
  Probe(unsigned seconds, Pattern pattern)
      : frames(seconds * rate),
        release(int(frames) - rate),
        first_key(pattern == Pattern::single ? 60 : 36),
        last_key(pattern == Pattern::single ? 60 : 84),
        control_interval(pattern == Pattern::single ? 221 : 32),
        sweep(pattern == Pattern::sweep),
        capture(std::size_t(frames) * 2) {}

  const unsigned frames;
  const int release;
  const unsigned first_key, last_key;
  const int control_interval;
  const bool sweep;
  std::vector<float> capture;
  std::atomic<Frames> start{};
  std::atomic<bool> failure{}, finished{};
  unsigned identity = 0, early = 0, left = 0, right = 0, received = 0;
  unsigned onset = 0;
  std::uint32_t state = 1;
  Client source{"stvc-source"}, sink{"stvc-sink"};
  jack_port_t *audio = source.port("signal", JACK_DEFAULT_AUDIO_TYPE, JackPortIsOutput);
  jack_port_t *transmit = source.port("events", JACK_DEFAULT_MIDI_TYPE, JackPortIsOutput);
  jack_port_t *l = sink.port("left", JACK_DEFAULT_AUDIO_TYPE, JackPortIsInput);
  jack_port_t *r = sink.port("right", JACK_DEFAULT_AUDIO_TYPE, JackPortIsInput);
  jack_port_t *reply = sink.port("events", JACK_DEFAULT_MIDI_TYPE, JackPortIsInput);

  static int send(Frames count, void *owner) noexcept {
    auto &probe = *static_cast<Probe *>(owner);
    auto *signal = samples(probe.audio, count);
    auto *events = jack_port_get_buffer(probe.transmit, count);
    jack_midi_clear_buffer(events);
    auto origin = probe.start.load();
    auto time = origin ? int(jack_last_frame_time(probe.source.get()) - origin) : -rate;
    auto packet = [&](int at, std::initializer_list<std::uint8_t> data) {
      if (at >= time && unsigned(at - time) < count &&
          jack_midi_event_write(events, unsigned(at - time), data.begin(), data.size())) {
        probe.failure = true;
      }
    };
    auto keys = [&](int at, bool down) {
      if (at < time || at >= time + int(count)) { return; }
      for (unsigned key = probe.first_key; key <= probe.last_key; ++key) {
        packet(
            at,
            {std::uint8_t(down ? 0x90 : 0x80), std::uint8_t(key), std::uint8_t(down ? 100 : 64)});
      }
    };
    packet(0, {0xf0, 0x7e, 0x7f, 6, 1, 0xf7});
    packet(rate / 10, {0xc0, 42});
    keys(rate / 4, true);
    // Long tests add modulation changes during sustained input. Keep the
    // three-second smoke test limited to the single note and identity request.
    if (probe.release > 2 * rate && time + int(count) > rate && time < probe.release) {
      const auto spacing = probe.control_interval;
      int index = std::max(0, (time - rate + spacing - 1) / spacing);
      for (int at = rate + index * spacing; at < time + int(count) && at < probe.release;
           at += spacing, ++index) {
        // Switch with all keys down. A stride of 13 visits each of 51 slots,
        // moving in and out of the vocoder bank throughout the run.
        if (probe.sweep && index >= 1024) {
          const int phase = index % 1024;
          if (!phase) {
            packet(at, {0xc0, std::uint8_t((42 + 13 * (index / 1024)) % 51)});
          } else if (phase == 128 && at + 64 * spacing < probe.release) {
            keys(at, false);
          } else if (phase == 192) {
            keys(at, true);
          }
        }
        packet(at, {0xb0, 1, std::uint8_t(index & 127)});
      }
    }
    keys(probe.release, false);
    for (unsigned j = 0; j < count; ++j) {
      const auto position = time + int(j);
      if (position >= rate && position < probe.release) {
        probe.state = 1664525 * probe.state + 1013904223;
        signal[j] = static_cast<float>(std::int32_t(probe.state)) * 0x1p-33F;
      } else {
        signal[j] = 0;
      }
    }
    return 0;
  }

  static int monitor(Frames count, void *owner) noexcept {
    auto &probe = *static_cast<Probe *>(owner);
    auto origin = probe.start.load();
    if (!origin || probe.finished.load()) { return 0; }
    const auto time = int(jack_last_frame_time(probe.sink.get()) - origin);
    auto *events = jack_port_get_buffer(probe.reply, count);
    for (unsigned j = 0; j < jack_midi_get_event_count(events); ++j) {
      jack_midi_event_t event{};
      if (jack_midi_event_get(&event, events, j)) {
        probe.failure = true;
        continue;
      }
      const auto *p = event.buffer;
      if (event.size == 15 && p[0] == 0xf0 && p[1] == 0x7e && p[3] == 6 && p[4] == 2 &&
          p[5] == 0x3e && p[10] == '1' && p[11] == '.' && p[12] == '3' && p[13] == '0' &&
          p[14] == 0xf7) {
        ++probe.identity;
      }
    }
    const auto *first = samples(probe.l, count), *second = samples(probe.r, count);
    for (unsigned j = 0; j < count; ++j) {
      const auto pos = time + int(j);
      if (pos < 0) { continue; }
      if (unsigned(pos) >= probe.frames) {
        probe.finished = true;
        break;
      }
      if (unsigned(pos) != probe.received++ || !std::isfinite(first[j]) ||
          !std::isfinite(second[j])) {
        probe.failure = true;
      }
      probe.capture[2 * std::size_t(pos)] = first[j];
      probe.capture[2 * std::size_t(pos) + 1] = second[j];
      if (first[j] != 0 || second[j] != 0) {
        if (pos < rate) {
          ++probe.early;
        } else if (!probe.onset) {
          probe.onset = unsigned(pos);
        }
      }
      if (pos > rate + rate / 4 && pos < probe.release) {
        probe.left += first[j] != 0;
        probe.right += second[j] != 0;
      }
    }
    return 0;
  }

  void run(const char *path) {
    source.start(send, this);
    sink.start(monitor, this);
    source.connect(jack_port_name(audio), "stvc-emu:input_l");
    source.connect(jack_port_name(audio), "stvc-emu:input_r");
    source.connect(jack_port_name(transmit), "stvc-emu:midi_in");
    sink.connect("stvc-emu:audio_l", jack_port_name(l));
    sink.connect("stvc-emu:audio_r", jack_port_name(r));
    sink.connect("stvc-emu:midi_out", jack_port_name(reply));
    start.store(jack_frame_time(source.get()) + rate / 4);
    auto deadline = std::chrono::steady_clock::now() + 10s + std::chrono::seconds(frames / rate);
    while (!finished.load() && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(10ms);
    }
    check(finished.load(), "JACK probe timeout");
    std::cout << "origin=" << start.load() << " monitored=" << received << " early=" << early
              << " active_l=" << left << " active_r=" << right << " identity=" << identity << '\n';
    check(!failure.load() && received == frames && identity == 1 && !early && left > rate / 2 &&
              right > rate / 2,
          "JACK timing, USB identity or vocoder signal");
    // Digital onset from the first noise sample through the VM and the
    // firmware's analysis window. The note has already been held for 750 ms.
    std::cout << "input_to_first_nonzero_frames=" << onset - rate << '\n';
    auto *out = std::fopen(path, "wbx");
    check(out != nullptr, "cannot create private JACK capture");
    auto written = std::fwrite(capture.data(), sizeof(float), capture.size(), out);
    check(std::fclose(out) == 0 && written == capture.size(), "cannot save JACK capture");
  }
};
}

int main(int argc, char **argv) {
  try {
    // Read the environment before constructing either JACK client.
    // NOLINTNEXTLINE(concurrency-mt-unsafe)
    const char *server = std::getenv("JACK_DEFAULT_SERVER");
    Pattern pattern = Pattern::single;
    if (argc == 5 && std::string_view(argv[4]) == "--stress") { pattern = Pattern::stress; }
    if (argc == 5 && std::string_view(argv[4]) == "--sweep") { pattern = Pattern::sweep; }
    check((argc == 4 || pattern != Pattern::single) && server &&
              std::string_view(server).starts_with("stvc-") && std::string_view(server) == argv[1],
          "run through tools/jack_check.py");
    unsigned seconds = 0;
    auto end = argv[2] + std::string_view(argv[2]).size();
    auto result = std::from_chars(argv[2], end, seconds);
    check(result.ec == std::errc{} && result.ptr == end && seconds >= 3 && seconds <= 120,
          "use 3..120 seconds");
    check(pattern != Pattern::stress || seconds > 3, "the stress run needs at least four seconds");
    check(pattern != Pattern::sweep || seconds >= 40,
          "the program sweep needs at least 40 seconds");
    Probe test(seconds, pattern);
    test.run(argv[3]);
    return 0;
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
