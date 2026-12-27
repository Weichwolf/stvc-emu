// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "instrument/instrument.hpp"

#include <cstdio>

namespace stvc {
// A partial render or a failed state save must never leave a truncated
// destination. Only a state file opened and verified for this run may change.
class Output {
public:
  explicit Output(std::filesystem::path destination, bool replace = false);
  Output(const Output &) = delete;
  Output &operator=(const Output &) = delete;
  ~Output();
  void write(std::span<const std::byte> bytes);
  void finish();

private:
  std::filesystem::path destination_;
  std::string temporary_;
  bool replace_;
  std::FILE *file_ = nullptr;
};

class StateFile {
public:
  explicit StateFile(std::filesystem::path path);
  void load(Storage &storage);
  void save(const Storage &storage) const;

private:
  std::filesystem::path path_;
  std::string original_;
};

void save_screen(const std::filesystem::path &file, const Display &display);
} // namespace stvc
