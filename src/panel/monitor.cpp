// SPDX-License-Identifier: GPL-3.0-only
#include "panel/monitor.hpp"

#include <algorithm>
#include <stdexcept>

namespace stvc::panel {
Monitor::Monitor(Transport &io) : io_(io) {
  canvas_.open();
}

void Monitor::publish(PanelChange change) {
  if (!io_.muted && !io_.controls.push_one(change)) {
    throw std::runtime_error("panel queue overflow");
  }
  dirty_ = true;
}

void Monitor::tap() {
  // A direct matrix key n produces MIDI pitch 32+n before transposition.
  // Present C2..C6 as positions 4..52.
  auto mouse = mouse_ >= 0 ? 1ULL << mouse_ : 0;
  auto keys = (typed_ | mouse) << 4;
  if (keys != panel_.keys) {
    panel_.keys = keys;
    publish({Kind::keys, 0, keys});
  }
}

void Monitor::press(unsigned bit, bool down) {
  if (down) {
    panel_.gpio[4] &= ~(1U << bit);
  } else {
    panel_.gpio[4] |= 1U << bit;
  }
  publish({Kind::button, bit, down});
}

void Monitor::position(unsigned index, unsigned value) {
  panel_.select(index, value);
  publish({Kind::selector, index, value});
}

void Monitor::pedal() {
  publish({Kind::pedal, 0, pedal_key_ || pedal_mouse_});
}

void Monitor::set_slider(unsigned index, unsigned value) {
  panel_.adc[index] = std::uint16_t(value);
  publish({Kind::adc, index, value});
}

void Monitor::key(SDL_Scancode code, bool down) {
  if (code == SDL_SCANCODE_SPACE) {
    pedal_key_ = down;
    pedal();
    return;
  }
  for (auto &button : buttons) {
    if (button.key == code) {
      press(button.bit, down);
      return;
    }
  }
  if (down && (code == SDL_SCANCODE_Z || code == SDL_SCANCODE_X)) {
    typed_ = 0;
    octave_ = std::clamp(octave_ + (code == SDL_SCANCODE_Z ? -1 : 1), 0, 3);
    dirty_ = true;
    tap();
    return;
  }
  for (unsigned i = 0; i < std::size(keys); ++i) {
    auto pitch = octave_ * 12 + int(i);
    if (keys[i] != code || pitch > 48) { continue; }
    auto bit = 1ULL << pitch;
    if (down) {
      typed_ |= bit;
    } else {
      typed_ &= ~bit;
    }
    tap();
  }
}

void Monitor::click(Point p) {
  if (p.in({pedal_x, pedal_y, pedal_w, pedal_h})) {
    pedal_mouse_ = true;
    pedal();
    return;
  }
  for (unsigned index = 0; index < std::size(sliders); ++index) {
    auto &s = sliders[index];
    if (p.in({s.x + s.lead - 7, s.y - 13, s.length + 14, 26})) {
      drag_ = int(index);
      motion(p);
      return;
    }
  }
  for (int j = 0; j < int(std::size(buttons)); ++j) {
    if (p.in({button_x + j * button_stride, button_y, button_width, button_height})) {
      button_ = j;
      press(buttons[j].bit, true);
      return;
    }
  }
  for (int j = 0; j < 2; ++j) {
    if (p.in({encoder_x + j * (encoder_width + 8), button_y, encoder_width, button_height})) {
      steps_ = std::clamp(steps_ + (j ? 1 : -1), -12, 12);
      return;
    }
  }
  for (unsigned j = 0; j < std::size(selectors); ++j) {
    int x = selector_x + int(j) * selector_stride;
    if (!p.in({x, selector_y, selector_width, 35})) { continue; }
    if (j) {
      position(j, (panel_.selector(j) + 1) % (j == 2 ? 2 : 3));
    } else {
      position(0, p.x - x < 139 ? 0 : 2);
      octave_press_ = true;
    }
    return;
  }
  mouse_ = hit(p.x, p.y);
  glissando_ = mouse_ >= 0;
  tap();
}

void Monitor::motion(Point p) {
  if (drag_ >= 0) {
    auto &s = sliders[drag_];
    auto value = std::clamp(p.x - s.x - s.lead, 0, s.length) * 4095 / s.length;
    set_slider(s.index, unsigned(s.index == 14 ? 4095 - value : value));
  } else if (glissando_) {
    mouse_ = hit(p.x, p.y);
    tap();
  }
}

void Monitor::release() {
  if (pedal_mouse_) {
    pedal_mouse_ = false;
    pedal();
  }
  if (drag_ >= 0) {
    if (sliders[drag_].index == 11) { set_slider(11, 2048); }
    if (sliders[drag_].index == 14) { set_slider(14, 4095); }
  }
  glissando_ = false;
  if (button_ >= 0) { press(buttons[button_].bit, false); }
  if (octave_press_) { position(0, 1); }
  octave_press_ = false;
  drag_ = button_ = mouse_ = -1;
  tap();
}

void Monitor::focus_lost() {
  if (pedal_key_) {
    pedal_key_ = false;
    pedal();
  }
  typed_ = 0;
  release();
  for (auto &button : buttons) {
    if (!(panel_.gpio[4] & (1U << button.bit))) { press(button.bit, false); }
  }
}

void Monitor::turn(std::uint64_t now) {
  if (!phase_ && steps_) {
    phase_ = steps_ > 0 ? 1 : -1;
    steps_ -= phase_;
  }
  if (!phase_ || now < next_step_) { return; }
  // Deliver each of four quadrature edges at a separate panel sample.
  constexpr unsigned states[] = {0, 2, 3, 1, 0};
  auto index = phase_ > 0 ? phase_ : 4 + phase_;
  publish({Kind::encoder, 0, states[index]});
  if (phase_ == 4 || phase_ == -4) {
    phase_ = 0;
  } else {
    phase_ += phase_ > 0 ? 1 : -1;
  }
  next_step_ = now + 16;
}

bool Monitor::update() {
  SDL_Event e;
  while (SDL_PollEvent(&e)) {
    canvas_.map(e);
    switch (e.type) {
      case SDL_EVENT_QUIT:
      case SDL_EVENT_WINDOW_CLOSE_REQUESTED: return false;
      case SDL_EVENT_WINDOW_FOCUS_LOST: focus_lost(); break;
      case SDL_EVENT_WINDOW_EXPOSED:
      case SDL_EVENT_WINDOW_RESIZED: dirty_ = true; break;
      case SDL_EVENT_KEY_DOWN:
      case SDL_EVENT_KEY_UP:
        if (e.key.scancode == SDL_SCANCODE_ESCAPE) { return false; }
        if (!e.key.repeat) { key(e.key.scancode, e.key.down); }
        break;
      case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (e.button.button == SDL_BUTTON_LEFT) { click({int(e.button.x), int(e.button.y)}); }
        break;
      case SDL_EVENT_MOUSE_BUTTON_UP:
        if (e.button.button == SDL_BUTTON_LEFT) { release(); }
        break;
      case SDL_EVENT_MOUSE_MOTION: motion({int(e.motion.x), int(e.motion.y)}); break;
      case SDL_EVENT_MOUSE_WHEEL:
        if (e.wheel.y != 0.0F) { steps_ = std::clamp(steps_ + (e.wheel.y > 0 ? 1 : -1), -12, 12); }
        break;
      default: break;
    }
  }
  auto now = SDL_GetTicks();
  turn(now);
  io_.displays.consume(8, [&](std::size_t, const Display &display) {
    display_ = display;
    dirty_ = true;
  });
  if (now >= next_paint_ && (dirty_ || now >= next_paint_ + 1000)) {
    paint();
    dirty_ = false;
    next_paint_ = now + 16;
  }
  return true;
}
}

namespace stvc {
std::unique_ptr<Window> open_panel(Transport &io) {
  return std::make_unique<panel::Monitor>(io);
}
}
