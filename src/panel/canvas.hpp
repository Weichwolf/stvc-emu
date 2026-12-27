// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "instrument/instrument.hpp"
#include "panel/layout.hpp"

#include <SDL3_ttf/SDL_ttf.h>
#include <string>

namespace stvc::panel {
using Color = std::uint32_t;
constexpr Color base = 0x10171f, strip = 0x17232d, line = 0x30404c, label = 0xadc1ce,
                bright = 0xf2f6f8, green = 0x76e6c3, gold = 0xffbf76, ink = 0x071119;

struct Rect {
  int x, y, w, h, radius = 0;
};

struct Point {
  int x, y;

  [[nodiscard]] bool in(Rect r) const {
    return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
  }
};

class Canvas {
public:
  Canvas() = default;
  Canvas(const Canvas &) = delete;
  Canvas &operator=(const Canvas &) = delete;
  ~Canvas();
  void open();
  void map(SDL_Event &event) const;
  void start();
  void present();
  void fill(Rect area, Color color);
  enum class Font : std::uint8_t { small, normal, title };
  void
  text(Point at, Label text, Color color = bright, Font font = Font::normal, bool centered = false);

  void center(Point at, Label text, Color color = bright, Font font = Font::normal) {
    this->text(at, text, color, font, true);
  }

  void lcd(const Display &screen);

private:
  SDL_Window *window_ = nullptr;
  SDL_Renderer *renderer_ = nullptr;
  TTF_TextEngine *engine_ = nullptr;
  std::array<TTF_Font *, 3> fonts_{};
  void rect(Rect r);
  void tint(Color color);
};
}
