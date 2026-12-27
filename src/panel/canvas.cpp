// SPDX-License-Identifier: GPL-3.0-only
#include "panel/canvas.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <stdexcept>

namespace stvc::panel {
namespace {
void check(bool ok) {
  if (!ok) { throw std::runtime_error(std::string("STVC panel: ") + SDL_GetError()); }
}

std::string font_path() {
  if (auto *configured = SDL_getenv("STVC_FONT")) { return configured; }
  for (auto *path : {"/System/Library/Fonts/Supplemental/Arial.ttf",
                     "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
                     "/usr/share/fonts/truetype/liberation2/LiberationSans-Regular.ttf",
                     "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf"}) {
    if (std::filesystem::is_regular_file(path)) { return path; }
  }
  throw std::runtime_error("set STVC_FONT to a local TrueType font for --display");
}
}

Canvas::~Canvas() {
  if (engine_) { TTF_DestroyRendererTextEngine(engine_); }
  for (auto *font : fonts_) {
    if (font) { TTF_CloseFont(font); }
  }
  if (renderer_) { SDL_DestroyRenderer(renderer_); }
  if (window_) { SDL_DestroyWindow(window_); }
  if (TTF_WasInit()) { TTF_Quit(); }
  SDL_QuitSubSystem(SDL_INIT_VIDEO);
}

void Canvas::open() {
  check(SDL_Init(SDL_INIT_VIDEO));
  check(TTF_Init());
  check(SDL_CreateWindowAndRenderer("STVC | Firmware monitor",
                                    width,
                                    height,
                                    SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY,
                                    &window_,
                                    &renderer_));
  check(SDL_SetRenderLogicalPresentation(
      renderer_, width, height, SDL_LOGICAL_PRESENTATION_LETTERBOX));
  engine_ = TTF_CreateRendererTextEngine(renderer_);
  check(engine_);
  auto path = font_path();
  constexpr float sizes[] = {13, 16, 27};
  for (std::size_t j = 0; j < std::size(sizes); ++j) {
    fonts_[j] = TTF_OpenFont(path.c_str(), sizes[j]);
    check(fonts_[j]);
  }
  TTF_SetFontStyle(fonts_[2], TTF_STYLE_BOLD);
}

void Canvas::map(SDL_Event &event) const {
  SDL_ConvertEventToRenderCoordinates(renderer_, &event);
}

void Canvas::start() {
  tint(base);
  check(SDL_RenderClear(renderer_));
}

void Canvas::present() {
  check(SDL_RenderPresent(renderer_));
}

void Canvas::tint(Color color) {
  SDL_SetRenderDrawColor(renderer_, Uint8(color >> 16), Uint8(color >> 8), Uint8(color), 255);
}

void Canvas::rect(Rect r) {
  const SDL_FRect bounds{float(r.x), float(r.y), float(r.w), float(r.h)};
  SDL_RenderFillRect(renderer_, &bounds);
}

void Canvas::fill(Rect area, Color color) {
  tint(color);
  auto r = std::min({area.radius, area.w / 2, area.h / 2});
  if (!r) {
    rect(area);
    return;
  }
  rect({area.x, area.y + r, area.w, area.h - 2 * r});
  for (int j = 0; j < r; ++j) {
    auto offset = int(std::round(r - std::sqrt(r * r - (r - j - 0.5) * (r - j - 0.5))));
    rect({area.x + offset, area.y + j, area.w - 2 * offset, 1});
    rect({area.x + offset, area.y + area.h - 1 - j, area.w - 2 * offset, 1});
  }
}

void Canvas::text(Point at, Label value, Color color, Font font, bool centered) {
  auto *entry = TTF_CreateText(engine_, fonts_[unsigned(font)], value.data(), value.size());
  check(entry);
  TTF_SetTextColor(entry, Uint8(color >> 16), Uint8(color >> 8), Uint8(color), 255);
  int w = 0, h = 0;
  TTF_GetTextSize(entry, &w, &h);
  // Align the text to whole pixels at the reference window size.
  const int x = at.x - (centered ? w / 2 : 0);
  const int y = at.y - h / 2;
  bool drawn = TTF_DrawRendererText(entry, float(x), float(y));
  TTF_DestroyText(entry);
  check(drawn);
}

void Canvas::lcd(const Display &screen) {
  fill({screen_x - 13, screen_y - 13, 410, 218, 10}, line);
  fill({screen_x - 12, screen_y - 12, 408, 216, 9}, 0x030c12);
  tint(0xb3fff1);
  for (int y = 0; y < 64; ++y) {
    int x = 0;
    auto lit = [&]() { return screen.lit(unsigned(x), unsigned(y)); };
    while (x < 128) {
      if (!lit()) {
        ++x;
        continue;
      }
      int start = x;
      while (lit()) { ++x; }
      rect({screen_x + start * pixel, screen_y + y * pixel, (x - start) * pixel, pixel});
    }
  }
}
}
