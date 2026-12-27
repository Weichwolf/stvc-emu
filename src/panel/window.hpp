// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "live/transport.hpp"

namespace stvc {
class Window {
public:
  virtual ~Window() = default;
  [[nodiscard]] virtual bool update() = 0;
};

[[nodiscard]] std::unique_ptr<Window> open_panel(Transport &io);
}
