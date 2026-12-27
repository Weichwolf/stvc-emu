// SPDX-License-Identifier: GPL-3.0-only
#include "panel/layout.hpp"
#include "panel/window.hpp"
#include "support.hpp"

namespace {
using namespace stvc;
using namespace stvc::panel;
using test::check;

void key(SDL_Scancode code, bool down) {
  SDL_Event e{};
  e.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
  e.key.scancode = code;
  e.key.down = down;
  check(SDL_PushEvent(&e), "key event");
}

void click(SDL_Point where, bool down) {
  SDL_Event event{};
  event.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
  event.button.x = float(where.x);
  event.button.y = float(where.y);
  event.button.button = SDL_BUTTON_LEFT;
  event.button.down = down;
  check(SDL_PushEvent(&event), "mouse event");
}

void exercise() {
  auto io = std::make_unique<Transport>(false);
  io->latency = 512;
  auto ui = open_panel(*io);
  Panel panel;
  check(!io->controls.available() && panel.selector(0) == 1, "opening the panel moved a control");
  auto tick = [&] {
    check(ui->update(), "unexpected quit");
    io->scan_panel(panel);
  };
  Display display;
  display.pixels[0] = std::byte{1};
  check(io->displays.push_one(display), "publish LCD");
  tick();
  check(!io->displays.available() && panel.selector(0) == 1, "panel initialization");
  key(SDL_SCANCODE_A, true);
  key(SDL_SCANCODE_W, true);
  constexpr auto left = 1ULL << 16, sharp = left << 1;
  tick();
  check(panel.keys == (left | sharp), "computer keyboard chord");
  key(SDL_SCANCODE_Z, true);
  tick();
  check(!panel.keys, "changing octave releases old keys");
  key(SDL_SCANCODE_A, true);
  key(SDL_SCANCODE_A, false);
  key(SDL_SCANCODE_SPACE, true);
  tick();
  check(panel.keys == 16 && !(panel.gpio[3] & 0x2000), "tap between polls and pedal");
  tick();
  check(!panel.keys, "tap release");
  key(SDL_SCANCODE_SPACE, false);

  for (auto &slider : sliders) {
    SDL_Point end{slider.x + slider.lead + slider.length, slider.y};
    click(end, true);
    tick();
    check(panel.adc[slider.index] == (slider.index == 14 ? 0 : 4095), "slider polarity");
    click(end, false);
    tick();
    check(panel.adc[slider.index] == (slider.index == 11 ? 2048 : 4095), "return to center");
  }
  for (auto &button : buttons) {
    key(button.key, true);
    key(button.key, false);
    tick();
    check(!(panel.gpio[4] & (1U << button.bit)), "active-low click");
    tick();
    check(panel.gpio[4] & (1U << button.bit), "button released");
  }
  SDL_Point octave{selector_x + 155, selector_y + 16};
  click(octave, true);
  click(octave, false);
  for (int j = 0; j < 20; ++j) {
    tick();
    check(panel.selector(0) == 2, "octave debounce");
  }
  tick();
  check(panel.selector(0) == 1, "octave return");
  for (unsigned j = 1; j < std::size(selectors); ++j) {
    auto current = panel.selector(j);
    SDL_Point selector{selector_x + int(j) * selector_stride + 2, selector_y + 12};
    click(selector, true);
    click(selector, false);
    tick();
    check(panel.selector(j) == (current + 1) % (j == 2 ? 2 : 3), "selector step");
  }
  SDL_Point note{keyboard_x + white_width, keyboard_y + 3};
  click(note, true);
  key(SDL_SCANCODE_SPACE, true);
  key(SDL_SCANCODE_2, true);
  tick();
  check(panel.keys == 32, "black key");
  SDL_Event e{};
  e.type = SDL_EVENT_WINDOW_FOCUS_LOST;
  check(SDL_PushEvent(&e), "focus event");
  tick();
  check(!panel.keys && (panel.gpio[3] & 0x2000) && panel.gpio[4] == 0x7e0b,
        "release on focus loss");
  key(SDL_SCANCODE_ESCAPE, true);
  check(!ui->update(), "escape closes the panel");
}
}

int main() {
  try {
    exercise();
    std::cout << "Headless panel events passed\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
