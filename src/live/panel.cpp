// SPDX-License-Identifier: GPL-3.0-only
#include "live/transport.hpp"

namespace stvc {
// Apply host changes at a guest audio block boundary. A complete click
// between two blocks must still reach the guest's switch scanner.
void Transport::scan_panel(Panel &panel) {
  constexpr auto buttons = 0x7e0bU;
  using Kind = PanelChange::Kind;
  std::uint64_t pressed = 0;
  unsigned clicked = 0;
  bool pedal_down = false;
  controls.consume(256, [&](std::size_t, const PanelChange &change) {
    unsigned index = change.index;
    switch (change.kind) {
      case Kind::keys:
        pressed |= change.value & ~keys_;
        keys_ = change.value;
        break;
      case Kind::adc:
        if (index < panel.adc.size()) {
          panel.adc[index] = std::min<std::uint64_t>(change.value, 4095);
        }
        break;
      case Kind::button:
        if (index < 16 && ((1U << index) & buttons)) {
          if (change.value) {
            clicked |= 1U << index;
            buttons_ |= 1U << index;
          } else {
            buttons_ &= ~(1U << index);
          }
        }
        break;
      case Kind::pedal:
        pedal_ = bool(change.value);
        pedal_down |= pedal_;
        break;
      case Kind::selector:
        // The octave switch is debounced over 16 panel polls. A click
        // holds it for at least 20 blocks before returning to neutral.
        if (index == 0 && change.value <= 2) {
          center_ = change.value == 1;
          if (!center_) {
            panel.select(0, unsigned(change.value));
            octave_blocks_ = 20;
          }
        } else {
          panel.select(index, unsigned(change.value));
        }
        break;
      case Kind::encoder:
        panel.gpio[3] = (panel.gpio[3] & 0x3fff) | ((change.value & 3) << 14);
        break;
    }
  });
  if (octave_blocks_) {
    --octave_blocks_;
  } else if (center_) {
    panel.select(0, 1);
    center_ = false;
  }
  panel.keys = keys_ | pressed;
  panel.gpio[4] = (panel.gpio[4] | buttons) & ~(buttons_ | clicked);
  if (pedal_ || pedal_down) {
    panel.gpio[3] &= ~(1U << 13);
  } else {
    panel.gpio[3] |= 1U << 13;
  }
}
}
