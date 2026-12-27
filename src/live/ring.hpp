// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstdint>
#include <span>
#include <type_traits>

namespace stvc {
// One producer owns tail and one consumer owns head. Each side publishes a
// whole transfer only after finishing the corresponding storage access.
template <typename T, std::size_t N> class Ring {
  static_assert(std::has_single_bit(N));
  static_assert(std::is_trivially_copyable_v<T>);
  static_assert(std::atomic<std::uint64_t>::is_always_lock_free);

public:
  [[nodiscard]] std::size_t available() const noexcept {
    const auto head = head_.load(std::memory_order_relaxed);
    return tail_.load(std::memory_order_acquire) - head;
  }

  [[nodiscard]] std::size_t free() const noexcept {
    const auto tail = tail_.load(std::memory_order_relaxed);
    return N - (tail - head_.load(std::memory_order_acquire));
  }

  template <class Generator> bool generate(std::size_t count, Generator get) noexcept {
    auto pos = tail_.load(std::memory_order_relaxed);
    if (count > N - (pos - head_.load(std::memory_order_acquire))) { return false; }
    for (std::size_t j = 0; j < count; ++j) { data_[(pos + j) & (N - 1)] = get(j); }
    tail_.store(pos + count, std::memory_order_release);
    return true;
  }

  [[nodiscard]] bool push(std::span<const T> values) noexcept {
    return generate(values.size(), [&](std::size_t j) -> const T & { return values[j]; });
  }

  [[nodiscard]] bool push_one(const T &value) noexcept { return push({&value, 1}); }

  template <class Operation> std::size_t consume(std::size_t count, Operation accept) noexcept {
    auto pos = head_.load(std::memory_order_relaxed);
    count = std::min<std::size_t>(count, tail_.load(std::memory_order_acquire) - pos);
    for (std::size_t j = 0; j < count; ++j) { accept(j, data_[(pos + j) & (N - 1)]); }
    head_.store(pos + count, std::memory_order_release);
    return count;
  }

  [[nodiscard]] const T *front() const noexcept {
    auto pos = head_.load(std::memory_order_relaxed);
    return pos == tail_.load(std::memory_order_acquire) ? nullptr : &data_[pos & (N - 1)];
  }

  void pop_front() noexcept {
    head_.store(head_.load(std::memory_order_relaxed) + 1, std::memory_order_release);
  }

private:
  alignas(128) std::atomic<std::uint64_t> head_{};
  alignas(128) std::atomic<std::uint64_t> tail_{};
  alignas(128) std::array<T, N> data_{};
};
}
