// SPDX-License-Identifier: GPL-3.0-only
#include "live/priority.hpp"
#include "live/transport.hpp"
#include "panel/window.hpp"

#include <chrono>
#include <csignal>
#include <exception>
#include <iostream>
#include <optional>
#include <thread>

namespace stvc {
namespace {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
std::atomic<bool> interrupt_requested{};
static_assert(std::atomic<bool>::is_always_lock_free);

void interrupt(int) {
  interrupt_requested.store(true, std::memory_order_relaxed);
}

// Device setup or a panel update can throw while the worker is alive.
// Restore the caller's SIGINT handler on every exit.
class InterruptHandler {
public:
  InterruptHandler() {
    interrupt_requested.store(false, std::memory_order_relaxed);
    previous_ = std::signal(SIGINT, interrupt);
    if (previous_ == SIG_ERR) { throw std::runtime_error("cannot handle SIGINT"); }
  }

  InterruptHandler(const InterruptHandler &) = delete;
  InterruptHandler &operator=(const InterruptHandler &) = delete;

  ~InterruptHandler() { std::signal(SIGINT, previous_); }

private:
  void (*previous_)(int) = nullptr;
};

std::unique_ptr<Backend> select_device(Transport &io, const LiveOptions &options) {
#if defined(STVC_COREAUDIO)
  if (options.backend == "coreaudio" || options.backend.empty()) {
    return open_coreaudio(io, options);
  }
#endif
#if defined(STVC_JACK)
  if (options.backend == "jack" || options.backend.empty()) { return open_jack(io, options); }
#endif
  (void)io;
  (void)options;
  throw std::runtime_error("requested audio backend unavailable in this build");
}

class Comparison {
public:
  Comparison(Transport &io, const LiveOptions &options) : io_(io) {
    if (options.reference.empty()) { return; }
    file_.emplace(options.reference);
    if (!io.muted || !file_->stereo_pcm32() || file_->frames() != options.test_frames) {
      throw std::invalid_argument("reference must be a matching stereo PCM32 live test render");
    }
    io.playback = std::make_unique<Ring<Frame, Transport::capacity>>();
    io.compare_frames = options.test_frames;
  }

  void drain() {
    if (!file_) { return; }
    while (const auto *frame = io_.playback->front()) {
      if (!(checked_ % block_frames)) { file_->next(expected_); }
      if (expected_[checked_ % block_frames] != *frame) {
        if (!differences_) { first_ = checked_; }
        ++differences_;
      }
      ++checked_;
      io_.playback->pop_front();
    }
  }

  [[nodiscard]] bool finish() {
    if (!file_) { return true; }
    drain();
    std::cout << "compared=" << checked_ << " different_frames=" << differences_
              << " comparison_drops=" << io_.stats.comparison_drops;
    if (differences_) { std::cout << " first_difference=" << first_; }
    std::cout << '\n';
    return checked_ == file_->frames() && !differences_ && !io_.stats.comparison_drops;
  }

private:
  Transport &io_;
  std::optional<WaveReader> file_;
  Block expected_{};
  std::uint64_t checked_ = 0, differences_ = 0, first_ = 0;
};

class Player {
public:
  Player(Instrument &guest, Transport &io, const LiveOptions &options, bool capture)
      : guest_(guest),
        io_(io),
        capture_(capture && !io.muted),
        show_(options.display),
        wire_(guest.port()) {
    if (io.muted) {
      load_ = load_test({options.test_frames, options.program, options.keys}, guest.port());
      test_ = load_.bytes;
    }
  }

  std::atomic<bool> ready{}, done{};
  std::exception_ptr error;
  bool realtime = false;
  double longest = 0;
  std::uint64_t slow = 0;

  ~Player() { join(); }

  void start() { worker_ = std::thread(&Player::run, this); }

  void join() {
    stop_.store(true, std::memory_order_release);
    if (worker_.joinable()) { worker_.join(); }
  }

private:
  std::atomic<bool> stop_{};
  std::thread worker_;

  void run() noexcept {
    try {
      while (cursor_ < io_.latency) { produce(false); }
      realtime = request_audio_priority();
      ready.store(true, std::memory_order_release);
      while (!stop_.load(std::memory_order_acquire)) {
        const auto required = io_.stats.played.load(std::memory_order_acquire) + io_.latency;
        if (cursor_ + block_frames > required) {
          std::this_thread::sleep_for(150us);
          continue;
        }
        produce(capture_);
      }
    } catch (...) { error = std::current_exception(); }
    done.store(true, std::memory_order_release);
  }

private:
  Instrument &guest_;
  Transport &io_;
  const bool capture_, show_;
  Sequence load_;
  std::span<const MidiByte> test_;
  MidiClock wire_;
  Framer framer_;
  std::array<MidiByte, 48> input_{};
  std::uint64_t cursor_ = 0;
  std::uint32_t seed_ = 1;
  Display last_;
  bool first_ = true;

  std::span<const MidiByte> receive() {
    const auto end = cursor_ + block_frames;
    if (io_.muted) { return take_midi(test_, end); }
    std::size_t used = 0;
    // One block admits at most ten DIN or 43 USB bytes. Leave the next
    // byte queued until its date belongs to the current grant.
    while (const auto *event = io_.rx.front()) {
      auto next = wire_;
      auto byte = next.send({event->frame, event->data});
      if (byte.frame >= end) { break; }
      if (byte.frame < cursor_) {
        next = wire_;
        byte = next.send({cursor_, event->data});
      }
      if (used == input_.size()) { break; }
      input_[used++] = byte;
      wire_ = next;
      io_.rx.pop_front();
    }
    return std::span(input_).first(used);
  }

  void produce(bool capture) {
    auto start = Clock::now();
    Block input{}, output{};
    if (capture) {
      auto count = io_.input.consume(block_frames, [&](std::size_t i, Frame f) { input[i] = f; });
      if (count != block_frames) { io_.stats.capture_drops.fetch_add(block_frames - count); }
    } else if (io_.muted) {
      noise(input, seed_);
    }
    if (show_ && !io_.muted) { io_.scan_panel(guest_.panel()); }
    guest_.render(output, input, receive());
    if (!io_.output.push(output)) { throw std::logic_error("live buffer capacity exceeded"); }
    if (!io_.muted) {
      for (auto byte : guest_.transmitted()) {
        auto *message = framer_.put(byte);
        if (message && !io_.tx.push_one(*message)) {
          io_.stats.midi_drops.fetch_add(message->size);
        }
      }
      if (framer_.discarded) {
        io_.stats.midi_drops.fetch_add(framer_.discarded);
        framer_.discarded = 0;
      }
    }
    if (show_) {
      auto &screen = guest_.display();
      if ((first_ || screen.leds != last_.leds || screen.pixels != last_.pixels) &&
          io_.displays.push_one(screen)) {
        last_ = screen;
        first_ = false;
      }
    }
    cursor_ += block_frames;
    auto time = std::chrono::duration<double>(Clock::now() - start).count();
    longest = std::max(longest, time);
    slow += time > double(block_frames) / sample_rate;
  }
};
}

bool live(Instrument &instrument, const LiveOptions &options) {
  auto transport = std::make_unique<Transport>(options.test_frames != 0);
  auto &io = *transport;
  Comparison comparison(io, options);
  auto device = select_device(io, options);
  auto period = device->period();
  if (!period || period > Transport::max_period || options.latency > Transport::capacity / 2) {
    throw std::runtime_error("unsupported audio period or latency");
  }
  io.latency =
      ((std::max(2 * period, options.latency) + block_frames - 1) / block_frames) * block_frames;
  std::unique_ptr<Window> panel;
  if (options.display) {
#if defined(STVC_DISPLAY)
    panel = open_panel(io);
#else
    throw std::runtime_error("install SDL3 and SDL3_ttf and rebuild for --display");
#endif
  }
  auto &stats = io.stats;
  InterruptHandler handler;
  Player player(instrument, io, options, device->has_input());
  player.start();
  while (!player.ready.load(std::memory_order_acquire) &&
         !player.done.load(std::memory_order_acquire)) {
    std::this_thread::sleep_for(1ms);
  }
  if (player.done.load(std::memory_order_acquire)) {
    player.join();
    if (player.error) { std::rethrow_exception(player.error); }
    return false;
  }
  device->start();
  std::cerr << (io.muted ? "Muted live test" : "Live MIDI input active") << ", device period "
            << period << ", queue " << io.latency << " frames ("
            << 1000.0 * io.latency / sample_rate << " ms), producer scheduling "
            << (player.realtime ? "realtime" : "normal") << "\n";
  auto last = Clock::now();
  std::uint64_t prev = 0;
  while (!interrupt_requested && !player.done.load(std::memory_order_acquire) &&
         !stats.disconnected.load(std::memory_order_acquire)) {
    device->service();
    comparison.drain();
    if (panel && !panel->update()) { break; }
    auto played = stats.played.load(std::memory_order_acquire);
    if (options.test_frames && played >= options.test_frames) { break; }
    if (played != prev) {
      last = Clock::now();
      prev = played;
    }
    if (Clock::now() - last > 3s) {
      stats.disconnected = true;
      break;
    }
    std::this_thread::sleep_for(1ms);
  }
  device->stop();
  player.join();
  if (player.error) { std::rethrow_exception(player.error); }
  std::cout << "played=" << stats.played << " callbacks=" << stats.callbacks
            << " queue_min=" << stats.remaining << " largest_callback=" << stats.largest
            << " active_frames=" << stats.nonzero << " underruns=" << stats.underruns
            << " missing_frames=" << stats.missing << " device_xruns=" << stats.xruns
            << " capture_drops=" << stats.capture_drops << " midi_drops=" << stats.midi_drops
            << " disconnected=" << stats.disconnected << " worst_block_ms=" << 1000 * player.longest
            << " slow_blocks=" << player.slow << '\n';
  return comparison.finish() && !stats.underruns && !stats.xruns && !stats.capture_drops &&
         !stats.midi_drops && !stats.disconnected && !instrument.metrics().overruns &&
         stats.played >= options.test_frames && (!io.muted || !options.keys || stats.nonzero);
}
} // namespace stvc
