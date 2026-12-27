// SPDX-License-Identifier: GPL-3.0-only
#include "live/coremidi.hpp"

#include <AudioToolbox/AudioToolbox.h>
#include <CoreAudio/AudioHardware.h>
#include <CoreAudio/HostTime.h>
#include <cmath>
#include <iostream>

namespace stvc {
namespace {
void require(OSStatus status, const char *task) {
  if (status != noErr) {
    throw std::runtime_error(std::string(task) + " failed (" + std::to_string(status) + ")");
  }
}

template <typename T, AudioObjectPropertySelector selector> T property(AudioDeviceID device) {
  T result{};
  UInt32 bytes = sizeof(T);
  const AudioObjectPropertyAddress key{
      selector, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
  require(AudioObjectGetPropertyData(device, &key, 0, nullptr, &bytes, &result),
          "Read audio property");
  return result;
}

class CoreAudio final : public Backend {
public:
  CoreAudio(Transport &io, const LiveOptions &options) : io_(io), options_(options) {}

  void open() {
    AudioComponentDescription desc{
        kAudioUnitType_Output, kAudioUnitSubType_DefaultOutput, kAudioUnitManufacturer_Apple, 0, 0};
    auto component = AudioComponentFindNext(nullptr, &desc);
    if (!component) { throw std::runtime_error("default output audio unit is unavailable"); }
    require(AudioComponentInstanceNew(component, &unit_), "Open default audio output");
    // The audio unit performs rate conversion at the device boundary.
    // Leave the system sample rate and hardware buffer size untouched.
    const AudioStreamBasicDescription client{sample_rate,
                                             kAudioFormatLinearPCM,
                                             kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked |
                                                 kAudioFormatFlagsNativeEndian,
                                             8,
                                             1,
                                             8,
                                             2,
                                             32,
                                             0};
    require(AudioUnitSetProperty(unit_,
                                 kAudioUnitProperty_StreamFormat,
                                 kAudioUnitScope_Input,
                                 0,
                                 &client,
                                 sizeof(client)),
            "Bind stereo PCM");
    AURenderCallbackStruct callback{play, this};
    require(AudioUnitSetProperty(unit_,
                                 kAudioUnitProperty_SetRenderCallback,
                                 kAudioUnitScope_Input,
                                 0,
                                 &callback,
                                 sizeof(callback)),
            "Bind audio callback");
    require(AudioUnitInitialize(unit_), "Initialize audio output");
    UInt32 bytes = sizeof(device_);
    require(AudioUnitGetProperty(unit_,
                                 kAudioOutputUnitProperty_CurrentDevice,
                                 kAudioUnitScope_Global,
                                 0,
                                 &device_,
                                 &bytes),
            "Read output device");
    AudioStreamBasicDescription actual{};
    bytes = sizeof(actual);
    require(AudioUnitGetProperty(
                unit_, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &actual, &bytes),
            "Check audio format");
    if (actual.mSampleRate != sample_rate || actual.mFormatID != kAudioFormatLinearPCM ||
        !(actual.mFormatFlags & kAudioFormatFlagIsFloat) ||
        (actual.mFormatFlags & kAudioFormatFlagIsNonInterleaved) || actual.mBitsPerChannel != 32 ||
        actual.mChannelsPerFrame != 2 || actual.mBytesPerFrame != 8) {
      throw std::runtime_error("device rejected interleaved 44100 Hz float stereo");
    }
    auto rate = property<Float64, kAudioDevicePropertyNominalSampleRate>(device_);
    auto buffer = property<UInt32, kAudioDevicePropertyBufferFrameSize>(device_);
    auto frames = std::ceil(double(buffer) * sample_rate / rate);
    if (!std::isfinite(frames) || frames < 1 || frames > Transport::max_period) {
      throw std::runtime_error("invalid default audio device period");
    }
    period_ = unsigned(frames);
    period_ms_ = 1000 * double(buffer) / rate;
    std::cerr << "CoreAudio hardware " << rate << " Hz, " << buffer << " frames\n";
  }

  ~CoreAudio() override {
    stop();
    if (unit_) {
      AudioUnitUninitialize(unit_);
      AudioComponentInstanceDispose(unit_);
    }
  }

  unsigned period() const override { return period_; }

  bool has_input() const override { return false; }

  void start() override {
    if (!io_.muted) { ports_ = open_midi(io_, options_); }
    require(AudioObjectAddPropertyListener(device_, &overload_, overload, this),
            "Monitor audio overloads");
    listening_ = true;
    require(AudioOutputUnitStart(unit_), "Start audio output");
    active_ = true;
  }

  void service() override {
    if (ports_) { ports_->service(); }
  }

  void stop() override {
    bool report = active_;
    if (active_) {
      AudioOutputUnitStop(unit_);
      active_ = false;
    }
    if (listening_) {
      AudioObjectRemovePropertyListener(device_, &overload_, overload, this);
      listening_ = false;
    }
    ports_.reset();
    if (report) {
      std::cout << "coreaudio_period_ms=" << period_ms_ << " coreaudio_max_callback_ms="
                << double(AudioConvertHostTimeToNanos(longest_.load())) / 1e6;
      if (io_.stats.xruns) {
        std::cout << " first_overload_after_frames=" << first_overload_.load();
      }
      std::cout << '\n';
    }
  }

private:
  Transport &io_;
  const LiveOptions &options_;
  AudioUnit unit_{};
  AudioDeviceID device_{};
  unsigned period_ = 0;
  double period_ms_ = 0;
  std::atomic<std::uint64_t> longest_{}, first_overload_{};
  bool listening_ = false, active_ = false;
  std::unique_ptr<MidiPorts> ports_;
  const AudioObjectPropertyAddress overload_{kAudioDeviceProcessorOverload,
                                             kAudioObjectPropertyScopeGlobal,
                                             kAudioObjectPropertyElementMain};

  static OSStatus overload(AudioObjectID,
                           UInt32 count,
                           const AudioObjectPropertyAddress *changes,
                           void *p) noexcept STVC_REALTIME {
    auto &driver = *static_cast<CoreAudio *>(p);
    auto &stats = driver.io_.stats;
    for (UInt32 i = 0; i < count; ++i) {
      if (changes[i].mSelector != kAudioDeviceProcessorOverload) { continue; }
      if (!stats.xruns.fetch_add(1, std::memory_order_relaxed)) {
        driver.first_overload_.store(stats.played.load(std::memory_order_relaxed),
                                     std::memory_order_relaxed);
      }
      break;
    }
    return noErr;
  }

  static OSStatus play(void *p,
                       AudioUnitRenderActionFlags *flags,
                       const AudioTimeStamp *,
                       UInt32,
                       UInt32 count,
                       AudioBufferList *data) noexcept STVC_REALTIME {
    // The device can report an overload even when the VM queue is full.
    // Measure just this client's callback with the real-time host clock.
    const auto start = AudioGetCurrentHostTime();
    auto &driver = *static_cast<CoreAudio *>(p);
    auto &io = driver.io_;
    if (!count) { return noErr; }
    if (!data || data->mNumberBuffers != 1 || !data->mBuffers[0].mData ||
        data->mBuffers[0].mNumberChannels != 2 || count > Transport::max_period ||
        data->mBuffers[0].mDataByteSize < 8 * count) {
      io.stats.disconnected.store(true, std::memory_order_release);
      return kAudio_ParamError;
    }
    auto *samples = static_cast<float *>(data->mBuffers[0].mData);
    io.audio(count, samples, samples + 1, 2);
    if (io.muted && flags) { *flags |= kAudioUnitRenderAction_OutputIsSilence; }
    const auto elapsed = AudioGetCurrentHostTime() - start;
    if (elapsed > driver.longest_.load(std::memory_order_relaxed)) {
      driver.longest_.store(elapsed, std::memory_order_relaxed);
    }
    return noErr;
  }
};
}

std::unique_ptr<Backend> open_coreaudio(Transport &io, const LiveOptions &options) {
  auto output = std::make_unique<CoreAudio>(io, options);
  output->open();
  return output;
}
}
