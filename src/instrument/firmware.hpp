// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "host/compiler.hpp"

#include <filesystem>

namespace stvc {
constexpr std::uint32_t flash_base = 0x08000000;
constexpr std::uint32_t app_base = 0x08010000;
constexpr std::uint32_t ram_base = 0x20000000;
// The USB configuration descriptor resides in locked flash. Route its
// complete words through the bus so even a store of the unchanged type
// byte is observable without lending writable executable storage.
constexpr std::uint32_t config_base = 0x08026f08, tables_base = 0x08026f70;
constexpr std::size_t ram_size = 0x20000;

class Firmware {
public:
  // Verify the complete SMF and both decoded images before any preparation.
  explicit Firmware(const std::filesystem::path &update);
  [[nodiscard]] Program prepare(const Prepare &options) const;

  [[nodiscard]] std::span<std::byte> loader() { return loader_; }

  [[nodiscard]] std::span<std::byte> application() { return app_; }

  [[nodiscard]] std::span<std::byte> text() { return application().first(config_base - app_base); }

  [[nodiscard]] std::span<std::byte> tables() {
    return application().subspan(tables_base - app_base);
  }

  [[nodiscard]] std::span<const std::byte> descriptor() {
    return application().subspan(config_base - app_base, tables_base - config_base);
  }

private:
  std::vector<std::byte> loader_, app_;
};
} // namespace stvc
