// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "live/transport.hpp"

namespace stvc {
class MidiPorts {
public:
  virtual ~MidiPorts() = default;
  virtual void service() = 0;
};

[[nodiscard]] std::unique_ptr<MidiPorts> open_midi(Transport &io, const LiveOptions &options);
void list_midi();
}
