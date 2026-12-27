// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "host/render.hpp"
#include "live/ring.hpp"

#if __has_cpp_attribute(clang::nonblocking)
#define STVC_REALTIME [[clang::nonblocking]]
#else
#define STVC_REALTIME
#endif

namespace stvc {
struct Message {
  std::uint64_t frame{};
  std::array<std::uint8_t, 1024> data{};
  unsigned size{};
};

// The firmware writes individual DIN bytes. JACK and CoreMIDI receive
// complete messages, including explicit status after running status.
class Framer {
public:
  [[nodiscard]] const Message *put(MidiByte byte) noexcept STVC_REALTIME;
  unsigned discarded = 0;

private:
  Message current_{}, realtime_{};
  unsigned need_ = 0, used_ = 0;
  std::uint8_t running_ = 0;
  bool system_ = false;
};

struct LiveOptions {
  std::string backend, server;
  std::filesystem::path reference;
  std::int32_t source = 0, destination = 0;
  unsigned latency = 512, program = 0, keys = 49;
  std::uint64_t test_frames = 0;
  bool display = false;
};

struct AudioStats {
  std::atomic<std::uint64_t> played{}, callbacks{}, underruns{}, missing{}, xruns{},
      capture_drops{}, midi_drops{}, nonzero{}, largest{}, comparison_drops{};
  std::atomic<std::uint64_t> remaining{UINT64_MAX};
  std::atomic<bool> disconnected{};
};

struct PanelChange {
  enum class Kind : std::uint8_t { keys, adc, button, selector, encoder, pedal };
  Kind kind;
  unsigned index;
  std::uint64_t value;
};

class Transport {
public:
  static constexpr unsigned capacity = 32768;
  static constexpr unsigned max_period = 8192;

  explicit Transport(bool mute) : muted(mute) {}

  Ring<Frame, capacity> output, input;
  // Optional callback-to-main-thread queue for exact offline comparison.
  std::unique_ptr<Ring<Frame, capacity>> playback;
  std::uint64_t compare_frames = 0;
  Ring<MidiByte, 16384> rx;
  Ring<Message, 256> tx;
  Ring<Display, 8> displays;
  Ring<PanelChange, 256> controls;
  AudioStats stats;
  unsigned latency = 0;
  const bool muted;

  void scan_panel(Panel &panel);

  // The device callback owns playback time. Input must be visible to the
  // guest worker before the read of output frees the corresponding space.
  void audio(unsigned count,
             float *left,
             float *right,
             unsigned stride,
             const float *first = nullptr,
             const float *second = nullptr) noexcept STVC_REALTIME;
  void midi(std::span<const std::uint8_t> bytes, unsigned offset = 0) noexcept STVC_REALTIME;

private:
  // Accessed only by the emulation thread.
  std::uint64_t keys_ = 0;
  unsigned buttons_ = 0, octave_blocks_ = 0;
  bool pedal_ = false, center_ = false;

  // A concurrent delivery must never wait or publish a partial packet.
  std::atomic_flag receiving_{};
};

class Backend {
public:
  virtual ~Backend() = default;
  [[nodiscard]] virtual unsigned period() const = 0;
  [[nodiscard]] virtual bool has_input() const = 0;
  virtual void start() = 0;
  virtual void service() = 0;
  virtual void stop() = 0;
};

[[nodiscard]] std::unique_ptr<Backend> open_jack(Transport &io, const LiveOptions &options);
[[nodiscard]] std::unique_ptr<Backend> open_coreaudio(Transport &io, const LiveOptions &options);
[[nodiscard]] bool live(Instrument &instrument, const LiveOptions &options);
}
