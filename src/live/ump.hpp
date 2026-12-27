// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "live/transport.hpp"

namespace stvc {
// USB MIDI 1.0 protocol on a CoreMIDI universal packet transport. All
// groups feed the same serial port. Outgoing packets select group zero.
[[nodiscard]] unsigned pack_ump(const Message &message,
                                std::span<std::uint32_t> words) noexcept STVC_REALTIME;
void receive_ump(Transport &io,
                 std::span<const std::uint32_t> words,
                 unsigned offset = 0) noexcept STVC_REALTIME;
}
