// SPDX-License-Identifier: GPL-3.0-only
#include "instrument/instrument.hpp"

namespace stvc {
namespace {
// The scanner combines one inverted and one positive bit for each
// three-position selector. Envelope uses just one inverted bit.
struct Contact {
  unsigned port, bit;
};

struct Switch {
  Contact high, low;
};

constexpr Switch switches[] = {{{2, 15}, {2, 14}},
                               {{1, 13}, {1, 10}},
                               {{1, 14}, {1, 14}},
                               {{1, 8}, {1, 5}},
                               {{1, 15}, {0, 8}},
                               {{0, 15}, {1, 4}}};
}

unsigned Panel::selector(unsigned index) const {
  if (index >= std::size(switches)) { return 0; }
  auto key = [&](Contact c) { return unsigned((gpio[c.port] >> c.bit) & 1); };
  auto sw = switches[index];
  return 1 - key(sw.high) + (index == 2 ? 0 : key(sw.low));
}

void Panel::select(unsigned index, unsigned value) {
  if (index >= std::size(switches) || value > (index == 2 ? 1U : 2U)) { return; }
  auto set = [&](Contact c, bool high) {
    auto bit = 1U << c.bit;
    if (high) {
      gpio[c.port] |= bit;
    } else {
      gpio[c.port] &= ~bit;
    }
  };
  auto sw = switches[index];
  set(sw.high, index == 2 ? !value : value < 2);
  if (index != 2) { set(sw.low, value > 0); }
}
}
