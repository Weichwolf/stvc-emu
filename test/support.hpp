// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <span>
#include <stdexcept>
#include <unistd.h>
#include <vector>

namespace test {
namespace fs = std::filesystem;

inline void check(bool ok, const char *message) {
  if (!ok) { throw std::runtime_error(message); }
}

template <typename F> void reject(F operation) {
  try {
    operation();
  } catch (const std::exception &) { return; }
  throw std::runtime_error("expected an error");
}

class Files {
public:
  Files() {
    fs::create_directories("build/local");
    std::string path = "build/local/stvc-test-XXXXXX";
    check(::mkdtemp(path.data()) != nullptr, "cannot create test directory");
    root_ = path;
  }

  Files(const Files &) = delete;
  Files &operator=(const Files &) = delete;

  ~Files() {
    std::error_code ec;
    fs::remove_all(root_, ec);
  }

  [[nodiscard]] fs::path operator()(std::string_view name) const { return root_ / name; }

private:
  fs::path root_;
};

using Bytes = std::vector<std::uint8_t>;

inline Bytes read(const fs::path &path) {
  std::ifstream in(path, std::ios::binary);
  check(in.good(), "cannot read test file");
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

inline void write(const fs::path &path, std::span<const std::uint8_t> data) {
  std::ofstream out(path, std::ios::binary);
  out.write(reinterpret_cast<const char *>(data.data()), std::streamsize(data.size()));
  check(out.good(), "cannot write test file");
}

inline Bytes midi(std::initializer_list<Bytes> tracks) {
  Bytes result{'M',
               'T',
               'h',
               'd',
               0,
               0,
               0,
               6,
               0,
               std::uint8_t(tracks.size() > 1),
               0,
               std::uint8_t(tracks.size()),
               1,
               224};
  for (const auto &track : tracks) {
    check(track.size() < 256, "test track too long");
    result.insert(result.end(), {'M', 'T', 'r', 'k', 0, 0, 0, std::uint8_t(track.size())});
    result.insert(result.end(), track.begin(), track.end());
  }
  return result;
}
}
