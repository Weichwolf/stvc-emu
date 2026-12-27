// SPDX-License-Identifier: GPL-3.0-only
#include "live/transport.hpp"

#include <iostream>
#include <jack/jack.h>
#include <jack/midiport.h>
#include <stdexcept>

namespace stvc {
namespace {
class Jack final : public Backend {
public:
  explicit Jack(Transport &io) : io_(io) {}

  ~Jack() override {
    if (client_) {
      if (active_) { jack_deactivate(client_); }
      jack_client_close(client_);
    }
  }

  void open(const std::string &server) {
    jack_status_t status{};
    auto flags = JackNoStartServer;
    if (!server.empty()) {
      // jack_options_t is a bit mask. The combined flags do not name an enumerator.
      // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
      flags = jack_options_t(flags | JackServerName);
    }
    client_ = jack_client_open("stvc-emu", flags, &status, server.c_str());
    if (!client_) { throw std::runtime_error("cannot connect to running JACK server"); }
    if (jack_get_sample_rate(client_) != sample_rate) {
      throw std::runtime_error("JACK must run at 44100 Hz");
    }
    period_ = jack_get_buffer_size(client_);
    audio_left_ = port("audio_l", false, false);
    audio_right_ = port("audio_r", false, false);
    mic_left_ = port("input_l", false, true);
    mic_right_ = port("input_r", false, true);
    receive_ = port("midi_in", true, true);
    send_ = port("midi_out", true, false);
    if (jack_set_process_callback(client_, process, this) != 0 ||
        jack_set_xrun_callback(client_, xrun, this) != 0 ||
        jack_set_sample_rate_callback(client_, rate, this) != 0 ||
        jack_set_buffer_size_callback(client_, resize, this) != 0) {
      throw std::runtime_error("cannot register JACK callbacks");
    }
    jack_on_shutdown(client_, shutdown, this);
  }

  unsigned period() const override { return period_; }

  bool has_input() const override { return true; }

  void start() override {
    if (jack_activate(client_) != 0) { throw std::runtime_error("cannot activate JACK client"); }
    active_ = true;
  }

  void service() override {}

  void stop() override {
    if (active_ && !io_.stats.disconnected.load()) { jack_deactivate(client_); }
    if (active_) { std::cout << "jack_first_frame=" << first_frame_.load() << '\n'; }
    active_ = false;
  }

private:
  Transport &io_;
  jack_client_t *client_ = nullptr;
  jack_port_t *audio_left_{}, *audio_right_{}, *mic_left_{}, *mic_right_{}, *receive_{}, *send_{};
  unsigned period_ = 0;
  std::atomic<std::uint64_t> first_frame_{UINT64_MAX};
  bool active_ = false;

  jack_port_t *port(const char *name, bool midi, bool input) {
    auto *p = jack_port_register(client_,
                                 name,
                                 midi ? JACK_DEFAULT_MIDI_TYPE : JACK_DEFAULT_AUDIO_TYPE,
                                 input ? JackPortIsInput : JackPortIsOutput,
                                 0);
    if (!p) { throw std::runtime_error(std::string("cannot register JACK port ") + name); }
    return p;
  }

  static int xrun(void *context) noexcept {
    static_cast<Jack *>(context)->io_.stats.xruns.fetch_add(1, std::memory_order_relaxed);
    return 0;
  }

  static void shutdown(void *context) noexcept {
    static_cast<Jack *>(context)->io_.stats.disconnected.store(true, std::memory_order_release);
  }

  static int rate(jack_nframes_t hz, void *context) noexcept {
    if (hz != sample_rate) { shutdown(context); }
    return 0;
  }

  static int resize(jack_nframes_t size, void *context) noexcept {
    if (size != static_cast<Jack *>(context)->period_) { shutdown(context); }
    return 0;
  }

  static int process(jack_nframes_t count, void *context) noexcept {
    auto &driver = *static_cast<Jack *>(context);
    auto &io = driver.io_;
    auto *midi_in = jack_port_get_buffer(driver.receive_, count);
    auto *midi_out = jack_port_get_buffer(driver.send_, count);
    jack_midi_clear_buffer(midi_out);
    const auto frame = io.stats.played.load(std::memory_order_relaxed);
    // Correlate the guest timeline with connected JACK clients, including
    // any silent callbacks before the first port connection.
    if (!frame) { driver.first_frame_.store(jack_last_frame_time(driver.client_)); }
    if (!io.muted) {
      auto events = jack_midi_get_event_count(midi_in);
      for (unsigned j = 0; j < events; ++j) {
        jack_midi_event_t event{};
        if (jack_midi_event_get(&event, midi_in, j) == 0) {
          io.midi({event.buffer, event.size}, event.time);
        } else {
          io.stats.midi_drops.fetch_add(1, std::memory_order_relaxed);
        }
      }
      for (unsigned j = 0; j < 256; ++j) {
        auto *msg = io.tx.front();
        if (!msg || msg->frame >= frame + count) { break; }
        auto offset = msg->frame > frame ? unsigned(msg->frame - frame) : 0;
        if (jack_midi_event_write(midi_out, offset, msg->data.data(), msg->size) != 0) {
          io.stats.midi_drops.fetch_add(msg->size, std::memory_order_relaxed);
        }
        io.tx.pop_front();
      }
    }
    auto samples = [&](jack_port_t *port) {
      return static_cast<float *>(jack_port_get_buffer(port, count));
    };
    io.audio(count,
             samples(driver.audio_left_),
             samples(driver.audio_right_),
             1,
             samples(driver.mic_left_),
             samples(driver.mic_right_));
    return 0;
  }
};
}

std::unique_ptr<Backend> open_jack(Transport &io, const LiveOptions &options) {
  auto client = std::make_unique<Jack>(io);
  client->open(options.server);
  return client;
}
} // namespace stvc
