// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <armv7/core.hpp>
#include <filesystem>

namespace stvc {
struct Prepare {
  std::filesystem::path cache;
  unsigned threads = 0;
  bool verbose = false;
};

struct Program {
  armv7::NativeImage code;
  unsigned reused;
  unsigned compiled;
};

[[nodiscard]] Program compile(const armv7::CodeImage &image, const Prepare &options);
} // namespace stvc
