// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <llvm/ADT/StringExtras.h>
#include <llvm/Support/SHA256.h>
#include <span>

namespace stvc {
inline std::string digest(std::span<const std::byte> data) {
  return llvm::toHex(
      llvm::SHA256::hash({reinterpret_cast<const std::uint8_t *>(data.data()), data.size()}), true);
}

inline std::string digest(std::string_view data) {
  return digest(std::as_bytes(std::span(data)));
}
} // namespace stvc
