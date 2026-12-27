// SPDX-License-Identifier: GPL-3.0-only
// Opt-in loopback using only the private endpoints of this process.
#include "live/coremidi.hpp"

#include "live/ump.hpp"
#include "support.hpp"

#include <CoreMIDI/MIDIServices.h>
#include <chrono>
#include <thread>

namespace {
using namespace stvc;
using test::check;
using namespace std::chrono_literals;

SInt32 identify(MIDIEndpointRef endpoint) {
  SInt32 id = 0;
  check(MIDIObjectSetIntegerProperty(endpoint, kMIDIPropertyPrivate, 1) == noErr &&
            MIDIObjectGetIntegerProperty(endpoint, kMIDIPropertyUniqueID, &id) == noErr && id != 0,
        "cannot hide and identify private CoreMIDI port");
  return id;
}

void expect(Transport &io, const Message &message) {
  auto deadline = std::chrono::steady_clock::now() + 2s;
  while (io.rx.available() < message.size && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(1ms);
  }
  check(io.rx.available() == message.size && !io.stats.midi_drops, "CoreMIDI byte count");
  for (unsigned i = 0; i < message.size; ++i) {
    auto event = *io.rx.front();
    check(event.data == message.data[i] && event.frame == io.latency + io.stats.played.load(),
          "CoreMIDI message or host timestamp");
    io.rx.pop_front();
  }
}

class Probe {
public:
  Probe() {
    check(MIDIClientCreate(CFSTR("STVC loopback"), nullptr, nullptr, &client_) == noErr,
          "CoreMIDI client");
  }

  Probe(const Probe &) = delete;
  Probe &operator=(const Probe &) = delete;

  ~Probe() { MIDIClientDispose(client_); }

  void connect() {
    auto sink = sink_;
    auto deliver = ^(const MIDIEventList *list, void *) noexcept __attribute__((nonblocking)) {
      auto *packet = list->packet;
      for (unsigned j = 0; j < list->numPackets; ++j) {
        receive_ump(*sink, {packet->words, packet->wordCount});
        packet = MIDIEventPacketNext(packet);
      }
    };
    check(MIDISourceCreateWithProtocol(
              client_, CFSTR("STVC test signal"), kMIDIProtocol_1_0, &source_) == noErr,
          "private source");
    LiveOptions options;
    options.source = identify(source_);
    MIDIEndpointRef destination{};
    check(MIDIDestinationCreateWithProtocol(
              client_, CFSTR("STVC test monitor"), kMIDIProtocol_1_0, &destination, deliver) ==
              noErr,
          "private sink");
    options.destination = identify(destination);
    io_->latency = 512;
    io_->stats.played = 100;
    ports_ = open_midi(*io_, options);
  }

  void roundtrip(Message message) {
    alignas(MIDIEventList) std::array<std::byte, 2048> buffer;
    auto *list = reinterpret_cast<MIDIEventList *>(buffer.data());
    auto *packet = MIDIEventListInit(list, kMIDIProtocol_1_0);
    std::array<std::uint32_t, 384> words;
    auto count = pack_ump(message, words);
    check(count && MIDIEventListAdd(list, buffer.size(), packet, 0, count, words.data()) &&
              MIDIReceivedEventList(source_, list) == noErr,
          "send private event");
    expect(*io_, message);
    message.frame = io_->stats.played.load();
    check(io_->tx.push_one(message), "queue outbound MIDI");
    ports_->service();
    check(io_->tx.available() == 1, "sent future event early");
    ++io_->stats.played;
    ports_->service();
    check(!io_->stats.midi_drops && !io_->tx.available(), "outbound message dropped");
    expect(*sink_, message);
  }

private:
  MIDIClientRef client_{};
  MIDIEndpointRef source_{};
  std::unique_ptr<Transport> io_ = std::make_unique<Transport>(false);
  std::shared_ptr<Transport> sink_ = std::make_shared<Transport>(false);
  std::unique_ptr<MidiPorts> ports_;
};
}

int main() {
  try {
    Probe probe;
    probe.connect();
    probe.roundtrip({0, {0x90, 60, 99}, 3});
    probe.roundtrip({0, {0x80, 60, 64}, 3});
    probe.roundtrip({0, {0xc0, 13}, 2});
    probe.roundtrip({0, {0xf8}, 1});
    for (unsigned n : {2, 8, 9, 180, 1024}) {
      Message message{0, {0xf0}, n};
      for (unsigned i = 1; i + 1 < n; ++i) { message.data[i] = (i * 29) & 127; }
      message.data[1] = 0x7d;
      message.data[n - 1] = 0xf7;
      probe.roundtrip(message);
    }
    std::cout << "CoreMIDI input and output passed, including 1024-byte SysEx\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
