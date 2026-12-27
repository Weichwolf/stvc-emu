// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "panel/canvas.hpp"
#include "panel/window.hpp"

namespace stvc::panel {
class Monitor final : public Window {
public:
  explicit Monitor(Transport &io);
  [[nodiscard]] bool update() override;

private:
  using Kind = PanelChange::Kind;
  Transport &io_;
  Canvas canvas_;
  Display display_;
  Panel panel_;
  std::uint64_t typed_ = 0, next_paint_ = 0, next_step_ = 0;
  int mouse_ = -1, drag_ = -1, button_ = -1, octave_ = 1;
  int steps_ = 0, phase_ = 0;
  bool dirty_ = true, octave_press_ = false, glissando_ = false;
  bool pedal_key_ = false, pedal_mouse_ = false;
  void pedal();
  void set_slider(unsigned index, unsigned value);
  void paint();
  void keyboard();
  void press(unsigned bit, bool down);
  void publish(PanelChange change);
  void tap();
  void position(unsigned index, unsigned value);
  void key(SDL_Scancode code, bool down);
  void click(Point point);
  void motion(Point point);
  void release();
  void focus_lost();
  void turn(std::uint64_t now);
};
}
