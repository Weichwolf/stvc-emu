// SPDX-License-Identifier: GPL-3.0-only
#include "panel/monitor.hpp"

namespace stvc::panel {
using Font = Canvas::Font;

void Monitor::keyboard() {
  auto &c = canvas_;
  c.text({keyboard_x, keyboard_y - 20}, "KEYS", green, Font::small);
  c.text({110, keyboard_y - 20}, "Z / X   Change range", label, Font::small);
  c.text({290, keyboard_y - 20}, "1 – 7   Panel buttons", label, Font::small);
  c.text({476, keyboard_y - 20}, "← / →   Program", label, Font::small);
  c.text({628, keyboard_y - 20}, "Scroll   Encoder", label, Font::small);
  c.text({802, keyboard_y - 20}, "Hold Tweak + A   Globals", label, Font::small);
  c.text({1025, keyboard_y - 20}, "Esc   Close", label, Font::small);
  auto active = panel_.keys >> 4;
  for (bool dark : {false, true}) {
    for (int j = 0; j < 29; ++j) {
      if (dark && !black_after(j)) { continue; }
      auto note = pitch(j) + int(dark);
      bool down = (active >> note) & 1;
      auto x = keyboard_x + j * white_width + (dark ? white_width - black_width / 2 : 0);
      auto w = dark ? black_width : white_width - 1;
      auto h = dark ? black_height : white_height;
      auto lower = down ? 0x3f9884U : dark ? ink : 0x85939dU;
      auto top = down ? green : dark ? 0x182632U : 0xe5edf0U;
      c.fill({x, keyboard_y, w, h, 4}, lower);
      c.fill({x, keyboard_y, w, h - 5, 4}, top);
      if (dark) { c.fill({x + 3, keyboard_y + 1, w - 6, 3}, line); }
      auto hint = note - octave_ * 12;
      if (hint >= 0 && unsigned(hint) < std::size(hints)) {
        c.center({x + w / 2, keyboard_y + h - 21},
                 hints[hint],
                 dark && !down ? bright : ink,
                 Font::small);
      } else if (note % 12 == 0) {
        c.center({x + w / 2, keyboard_y + h - 21},
                 "C" + std::to_string(2 + note / 12),
                 0x47606e,
                 Font::small);
      }
    }
  }
}

void Monitor::paint() {
  auto &c = canvas_;
  c.start();
  c.fill({0, 0, width, 60}, strip);
  constexpr int levels[] = {8, 19, 29, 14, 24, 11};
  for (int j = 0; j < 6; ++j) { c.fill({40 + j * 5, 30 - levels[j] / 2, 3, levels[j], 1}, green); }
  c.text({84, 30}, "STVC", bright, Font::title);
  c.text({181, 31}, "OS 1.30", label);
  c.text({394, 31}, "44.1 kHz", bright);
  c.text({489, 31}, "STEREO", label, Font::small);
  c.text({606, 31}, std::to_string(io_.latency) + " frames", bright);
  c.text({722, 31}, "QUEUE", label, Font::small);
  auto errors = io_.stats.underruns.load() + io_.stats.xruns.load();
  auto status = errors ? gold : green;
  c.fill({950, 25, 10, 10, 5}, status);
  c.text({974, 31},
         errors      ? "Audio drop detected"
         : io_.muted ? "Live test · muted"
                     : "Live",
         status);
  c.lcd(display_);
  for (auto slider : sliders) {
    int value = panel_.adc[slider.index];
    if (slider.index == 14) { value = 4095 - value; }
    auto x = slider.x + slider.lead, y = slider.y;
    auto fill = value * slider.length / 4095;
    auto accent = slider.index == 10 ? gold : green;
    c.text({slider.x, y}, slider.name, bright);
    c.fill({x, y - 3, slider.length, 6, 3}, line);
    c.fill({x, y - 3, fill, 6, 3}, accent);
    c.fill({x + fill - 3, y - 9, 7, 18, 3}, bright);
    c.center({x + slider.length + 31, y},
             std::to_string((value >> 5) - (slider.index == 11 ? 64 : 0)),
             label,
             Font::small);
  }
  for (unsigned j = 0; j < std::size(buttons); ++j) {
    auto &b = buttons[j];
    int x = button_x + int(j) * button_stride;
    auto on = (panel_.gpio[4] & (1U << b.bit)) == 0;
    c.fill({x, button_y, button_width, button_height, 6}, on ? green : line);
    c.center({x + button_width / 2, button_y + 20}, b.name, on ? ink : bright);
    if (b.lamp && (display_.leds & b.lamp)) { c.fill({x + 31, button_y + 2, 30, 3, 1}, gold); }
  }
  for (int j = 0; j < 2; ++j) {
    int x = encoder_x + j * (encoder_width + 8);
    c.fill({x, button_y, encoder_width, button_height, 6}, strip);
    c.center({x + encoder_width / 2, button_y + 20}, j ? "Dial +" : "Dial −", green);
  }
  for (unsigned j = 0; j < std::size(selectors); ++j) {
    auto x = selector_x + int(j) * selector_stride;
    auto pos = panel_.selector(j);
    c.fill({x, selector_y, selector_width, 35, 5}, strip);
    c.text({x + 11, selector_y + 18}, selectors[j].name, label, Font::small);
    if (!j) {
      for (int i = 0; i < 5; ++i) {
        c.fill({x + 73 + i * 7, selector_y + 16, 4, 4, 2}, display_.leds & (1 << i) ? gold : line);
      }
      c.center({x + 123, selector_y + 17}, "−", green);
      c.center({x + 154, selector_y + 17}, "+", green);
    } else {
      c.center({x + 124, selector_y + 17}, selectors[j].values[pos], green);
    }
  }
  bool held = pedal_key_ || pedal_mouse_;
  c.fill({pedal_x, pedal_y, pedal_w, pedal_h, 6}, held ? green : strip);
  c.center({pedal_x + pedal_w / 2, pedal_y + pedal_h / 2}, "Space    Sustain", held ? ink : green);
  keyboard();
  c.present();
}
}
