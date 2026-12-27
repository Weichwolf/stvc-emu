// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <SDL3/SDL.h>
#include <array>
#include <string_view>

namespace stvc::panel {
constexpr int width = 1184, height = 674;
constexpr int keyboard_x = 41, keyboard_y = 507, white_width = 38, white_height = 135;
constexpr int black_width = 24, black_height = 82;
constexpr int screen_x = 400, screen_y = 93, pixel = 3;

using Label = std::string_view;

struct Slider {
  Label name;
  int x, y;
  unsigned index;
  int lead = 118, length = 155;
};

constexpr Slider sliders[] = {{"Registration", 40, 104, 5},
                              {"Crescendo", 40, 140, 6},
                              {"Release", 40, 176, 7},
                              {"Balance", 40, 212, 4},
                              {"Mod wheel", 40, 248, 12},
                              {"Master volume", 40, 284, 10},
                              {"Tone", 824, 104, 0},
                              {"Tremolo", 824, 140, 1},
                              {"Attack", 824, 176, 2},
                              {"Decay / release", 824, 212, 3},
                              {"FX depth", 824, 248, 8},
                              {"FX rate", 824, 284, 9},
                              {"Pitch bend", 40, 445, 11, 105, 128},
                              {"Foot CC4", 330, 445, 13, 105, 128},
                              {"Pressure", 620, 445, 14, 105, 128}};
constexpr int pedal_x = 915, pedal_y = 426, pedal_w = 226, pedal_h = 38;

struct Button {
  Label name;
  unsigned bit;
  unsigned lamp;
  SDL_Scancode key;
};

constexpr Button buttons[] = {{"Ensemble", 0, 0x20, SDL_SCANCODE_1},
                              {"Vocoder", 1, 0x40, SDL_SCANCODE_2},
                              {"Freeze", 3, 0x80, SDL_SCANCODE_3},
                              {"Tweak", 9, 0x100, SDL_SCANCODE_4},
                              {"A", 10, 0x200, SDL_SCANCODE_5},
                              {"B", 11, 0x400, SDL_SCANCODE_6},
                              {"C", 12, 0x800, SDL_SCANCODE_7},
                              {"−  No", 14, 0, SDL_SCANCODE_LEFT},
                              {"+  Yes", 13, 0, SDL_SCANCODE_RIGHT}};
constexpr int button_x = 40, button_y = 321, button_stride = 100, button_width = 92,
              button_height = 39;
constexpr int encoder_x = 955, encoder_width = 90;
constexpr int selector_x = 40, selector_y = 380, selector_width = 176, selector_stride = 185;

struct Selector {
  Label name;
  std::array<Label, 3> values;
};

constexpr Selector selectors[] = {{"Octave", {"−", "·", "+"}},
                                  {"Split", {"Lower", "Both", "Upper"}},
                                  {"Envelope", {"I", "II", ""}},
                                  {"Ensemble", {"I", "II", "III"}},
                                  {"Strings", {"Low", "Mid", "High"}},
                                  {"Effect", {"Animate", "Phaser", "Reverb"}}};
constexpr SDL_Scancode keys[] = {SDL_SCANCODE_A,
                                 SDL_SCANCODE_W,
                                 SDL_SCANCODE_S,
                                 SDL_SCANCODE_E,
                                 SDL_SCANCODE_D,
                                 SDL_SCANCODE_F,
                                 SDL_SCANCODE_T,
                                 SDL_SCANCODE_G,
                                 SDL_SCANCODE_Y,
                                 SDL_SCANCODE_H,
                                 SDL_SCANCODE_U,
                                 SDL_SCANCODE_J,
                                 SDL_SCANCODE_K,
                                 SDL_SCANCODE_O,
                                 SDL_SCANCODE_L,
                                 SDL_SCANCODE_P,
                                 SDL_SCANCODE_SEMICOLON};
constexpr Label hints[] = {
    "A", "W", "S", "E", "D", "F", "T", "G", "Y", "H", "U", "J", "K", "O", "L", "P", ";"};
constexpr int semitones[] = {0, 2, 4, 5, 7, 9, 11};

constexpr bool black_after(int white) {
  return white < 28 && white % 7 != 2 && white % 7 != 6;
}

constexpr int pitch(int white) {
  return (white / 7) * 12 + semitones[white % 7];
}

constexpr int hit(int x, int y) {
  x -= keyboard_x;
  y -= keyboard_y;
  if (y < 0 || y >= white_height || x < 0 || x >= 29 * white_width) { return -1; }
  if (y < black_height) {
    auto preceding = (x + black_width / 2) / white_width - 1;
    if (preceding >= 0 && black_after(preceding) &&
        x < (preceding + 1) * white_width + black_width / 2) {
      return pitch(preceding) + 1;
    }
  }
  return pitch(x / white_width);
}

static_assert(hit(keyboard_x, keyboard_y) == 0);
static_assert(hit(keyboard_x + white_width, keyboard_y) == 1);
static_assert(hit(keyboard_x + white_width, keyboard_y + black_height) == 2);
static_assert(hit(keyboard_x + white_width * 29 - 1, keyboard_y) == 48);
}
