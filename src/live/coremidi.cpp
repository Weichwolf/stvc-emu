// SPDX-License-Identifier: GPL-3.0-only
#include "live/coremidi.hpp"

#include "live/ump.hpp"

#include <CoreFoundation/CFString.h>
#include <CoreMIDI/MIDIServices.h>
#include <iostream>
#include <mach/mach_time.h>
#include <thread>

namespace stvc {
namespace {
void require(OSStatus status, const char *task) {
  if (status != noErr) {
    throw std::runtime_error(std::string(task) + " failed (" + std::to_string(status) + ")");
  }
}

MIDIEndpointRef endpoint(std::int32_t id, MIDIObjectType expected) {
  MIDIObjectRef object = 0;
  MIDIObjectType kind{};
  require(MIDIObjectFindByUniqueID(id, &object, &kind), "Find MIDI endpoint");
  if (kind != expected) { throw std::invalid_argument("wrong direction for MIDI endpoint"); }
  return object;
}

struct Receiver {
  std::atomic<Transport *> target{};
  std::atomic<unsigned> busy{};
  double frames_per_tick = 0;

  void receive(const MIDIEventList *list) noexcept STVC_REALTIME {
    busy.fetch_add(1);
    if (auto *io = target.load()) {
      auto *packet = list->packet;
      auto now = mach_absolute_time();
      for (unsigned j = 0; j < list->numPackets; ++j) {
        // CoreMIDI timestamps are host ticks. An immediate or overdue
        // packet starts at the current device head plus the render queue.
        auto ticks = packet->timeStamp > now ? packet->timeStamp - now : 0;
        auto delay = std::min(double(ticks) * frames_per_tick, double(UINT32_MAX));
        receive_ump(*io, {packet->words, packet->wordCount}, unsigned(delay));
        packet = MIDIEventPacketNext(packet);
      }
    }
    busy.fetch_sub(1);
  }
};

class CoreMidi final : public MidiPorts {
public:
  explicit CoreMidi(Transport &io) : io_(io) {}

  void open(const LiveOptions &options) {
    mach_timebase_info_data_t base{};
    require(mach_timebase_info(&base), "Read host timebase");
    receiver_->frames_per_tick = double(sample_rate) * base.numer / base.denom / 1e9;
    receiver_->target = &io_;
    auto mailbox = receiver_;
    auto receive = ^(const MIDIEventList *list, void *) noexcept __attribute__((nonblocking)) {
      mailbox->receive(list);
    };
    require(MIDIClientCreate(CFSTR("STVC VM"), nullptr, nullptr, &client_), "Create MIDI client");
    if (options.source) {
      auto source = endpoint(options.source, kMIDIObjectType_Source);
      require(MIDIInputPortCreateWithProtocol(
                  client_, CFSTR("STVC input"), kMIDIProtocol_1_0, &in_, receive),
              "Create MIDI input");
      require(MIDIPortConnectSource(in_, source, nullptr), "Connect MIDI input");
    } else {
      require(MIDIDestinationCreateWithProtocol(
                  client_, CFSTR("STVC VM In"), kMIDIProtocol_1_0, &input_, receive),
              "Create MIDI destination");
    }
    if (options.destination) {
      destination_ = endpoint(options.destination, kMIDIObjectType_Destination);
      require(MIDIOutputPortCreate(client_, CFSTR("STVC output"), &out_), "Create MIDI output");
    } else {
      require(
          MIDISourceCreateWithProtocol(client_, CFSTR("STVC VM Out"), kMIDIProtocol_1_0, &output_),
          "Create MIDI source");
    }
  }

  ~CoreMidi() override {
    receiver_->target = nullptr;
    if (in_) { MIDIPortDispose(in_); }
    if (out_) { MIDIPortDispose(out_); }
    if (input_) { MIDIEndpointDispose(input_); }
    if (output_) { MIDIEndpointDispose(output_); }
    if (client_) { MIDIClientDispose(client_); }
    while (receiver_->busy.load()) { std::this_thread::yield(); }
  }

  void service() override {
    auto frame = io_.stats.played.load(std::memory_order_acquire);
    while (auto *message = io_.tx.front()) {
      if (message->frame >= frame) { break; }
      std::array<std::uint32_t, 384> words;
      unsigned count = pack_ump(*message, words);
      alignas(MIDIEventList) std::array<std::byte, 2048> buffer;
      auto *list = reinterpret_cast<MIDIEventList *>(buffer.data());
      auto *packet = MIDIEventListInit(list, kMIDIProtocol_1_0);
      auto now = mach_absolute_time();
      if (!count || !MIDIEventListAdd(list, buffer.size(), packet, now, count, words.data()) ||
          (out_ ? MIDISendEventList(out_, destination_, list)
                : MIDIReceivedEventList(output_, list)) != noErr) {
        io_.stats.midi_drops.fetch_add(message->size, std::memory_order_relaxed);
      }
      io_.tx.pop_front();
    }
  }

private:
  Transport &io_;
  std::shared_ptr<Receiver> receiver_ = std::make_shared<Receiver>();
  MIDIClientRef client_{};
  MIDIPortRef in_{}, out_{};
  MIDIEndpointRef input_{}, output_{}, destination_{};
};
}

std::unique_ptr<MidiPorts> open_midi(Transport &io, const LiveOptions &options) {
  auto ports = std::make_unique<CoreMidi>(io);
  ports->open(options);
  return ports;
}

void list_midi() {
  for (auto source : {true, false}) {
    auto count = source ? MIDIGetNumberOfSources() : MIDIGetNumberOfDestinations();
    for (ItemCount j = 0; j < count; ++j) {
      auto port = source ? MIDIGetSource(j) : MIDIGetDestination(j);
      SInt32 id = 0;
      CFStringRef label = nullptr;
      if (MIDIObjectGetIntegerProperty(port, kMIDIPropertyUniqueID, &id) != noErr ||
          MIDIObjectGetStringProperty(port, kMIDIPropertyDisplayName, &label) != noErr || !label) {
        continue;
      }
      std::array<char, 1024> name{};
      if (CFStringGetCString(label, name.data(), name.size(), kCFStringEncodingUTF8)) {
        std::cout << (source ? "source " : "destination ") << id << " " << name.data() << '\n';
      }
      CFRelease(label);
    }
  }
}
}
