/*
 *    Copyright 2023 The ChampSim Contributors
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 * http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#ifndef FLAT_QUEUE_H
#define FLAT_QUEUE_H
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <new>
#include <type_traits>
#include <utility>
#include <vector>

#include "build_switches.h"

namespace champsim
{
// A queue in contiguous memory for trivially copyable items, with the part of the std::deque interface that is needed. Removing items from the front
// only advances a cursor. Memory is allocated only when the capacity is exhausted.
template <typename T>
class flat_queue
{
  static_assert(std::is_trivially_copyable_v<T>);
  T* items = nullptr;
  std::size_t head = 0, tail = 0, capacity = 0;
  __attribute__((noinline)) void make_room()
  {
    const auto n = tail - head;
    if (capacity > 0 && head >= capacity / 2) {
      std::memmove(static_cast<void*>(items), static_cast<const void*>(items + head), n * sizeof(T));
    } else {
      const auto new_capacity = capacity ? 2 * capacity : 32;
      T* new_items = static_cast<T*>(std::malloc(new_capacity * sizeof(T)));
      if (new_items == nullptr) throw std::bad_alloc{};
      if (n) std::memcpy(static_cast<void*>(new_items), static_cast<const void*>(items + head), n * sizeof(T));
      std::free(items);
      items = new_items;
      capacity = new_capacity;
    }
    head = 0;
    tail = n;
  }

public:
  using value_type = T;
  using reference = T&;
  using const_reference = const T&;
  using iterator = T*;
  using const_iterator = const T*;
  using size_type = std::size_t;
  using difference_type = std::ptrdiff_t;
  flat_queue() = default;
  flat_queue(const flat_queue& o) { for (const auto& x : o) push_back(x); }
  flat_queue(flat_queue&& o) noexcept
      : items(std::exchange(o.items, nullptr)), head(std::exchange(o.head, 0)), tail(std::exchange(o.tail, 0)), capacity(std::exchange(o.capacity, 0))
  {
  }
  flat_queue& operator=(flat_queue o) noexcept
  {
    std::swap(items, o.items);
    std::swap(head, o.head);
    std::swap(tail, o.tail);
    std::swap(capacity, o.capacity);
    return *this;
  }
  ~flat_queue() { std::free(items); }
  iterator begin() { return items + head; }
  iterator end() { return items + tail; }
  const_iterator begin() const { return items + head; }
  const_iterator end() const { return items + tail; }
  const_iterator cbegin() const { return items + head; }
  const_iterator cend() const { return items + tail; }
  size_type size() const { return tail - head; }
  bool empty() const { return tail == head; }
  T& front() { return items[head]; }
  const T& front() const { return items[head]; }
  T& back() { return items[tail - 1]; }
  const T& back() const { return items[tail - 1]; }
  T& operator[](size_type i) { return items[head + i]; }
  const T& operator[](size_type i) const { return items[head + i]; }
  void clear() { head = tail = 0; }
  void push_back(const T& x)
  {
    if (tail == capacity) {
      const T copy = x;
      make_room();
      ::new (static_cast<void*>(items + tail++)) T(copy);
    } else {
      ::new (static_cast<void*>(items + tail++)) T(x);
    }
  }
  template <typename... A>
  T& emplace_back(A&&... a)
  {
    push_back(T(std::forward<A>(a)...));
    return back();
  }
  void drop_front(size_type n) { head += n; if (head == tail) head = tail = 0; }
  void pop_front() { drop_front(1); }
  iterator erase(const_iterator first, const_iterator last)
  {
    const auto i = static_cast<size_type>(first - items), n = static_cast<size_type>(last - first);
    if (n == 0) return items + i;
    if (i == head) { drop_front(n); return items + head; }
    std::memmove(static_cast<void*>(items + i), static_cast<const void*>(items + i + n), (tail - i - n) * sizeof(T));
    tail -= n;
    return items + i;
  }
  iterator erase(const_iterator x) { return erase(x, x + 1); }
};

// A bitmap over a ring. A position is an ever increasing sequence number, and the mask maps it into the ring.
struct ring_bitmap {
  std::vector<uint64_t> words;
  uint64_t mask = 0;
  long count = 0;
#if !CHAMPSIM_BITMAPS
  mutable std::vector<uint32_t> list;
  bool keep_list = true;
#endif
  explicit ring_bitmap(std::size_t min_size)
  {
    std::size_t n = 64;
    while (n < min_size) n *= 2;
    words.assign(n / 64, 0);
    mask = n - 1;
  }
  bool contains(uint64_t pos) const { pos &= mask; return (words[pos >> 6] >> (pos & 63)) & 1; }
#if !CHAMPSIM_BITMAPS
  void insert(uint64_t pos)
  {
    pos &= mask;
    const auto bit = 1ull << (pos & 63);
    if (words[pos >> 6] & bit) return;
    ++count;
    words[pos >> 6] |= bit;
    if (keep_list) list.push_back(static_cast<uint32_t>(pos));
  }
  void remove(uint64_t pos)
  {
    pos &= mask;
    const auto bit = 1ull << (pos & 63);
    if (!(words[pos >> 6] & bit)) return;
    --count;
    words[pos >> 6] &= ~bit;
    if (keep_list)
      for (std::size_t i = 0; i < list.size(); ++i)
        if (list[i] == pos) {
          list.erase(list.begin() + static_cast<long>(i));
          break;
        }
  }
#else
  void insert(uint64_t pos) { pos &= mask; const auto bit = 1ull << (pos & 63); count += !(words[pos >> 6] & bit); words[pos >> 6] |= bit; }
  void remove(uint64_t pos) { pos &= mask; const auto bit = 1ull << (pos & 63); count -= !!(words[pos >> 6] & bit); words[pos >> 6] &= ~bit; }
#endif
  uint64_t first() const
  {
    for (std::size_t i = 0; i < words.size(); ++i)
      if (words[i]) return (i << 6) | static_cast<uint64_t>(__builtin_ctzll(words[i]));
    return mask + 1;
  }
  uint64_t first_clear() const
  {
    for (std::size_t i = 0; i < words.size(); ++i)
      if (~words[i]) return (i << 6) | static_cast<uint64_t>(__builtin_ctzll(~words[i]));
    return mask + 1;
  }
  // Visits all members in increasing order, beginning at start, until f returns false. f may remove only the member that it is called with.
  template <typename F>
  void for_each_from(uint64_t start, F&& f) const
  {
    long remaining = count;
    if (remaining <= 0) return;
#if !CHAMPSIM_BITMAPS
    for (std::size_t i = 1; i < list.size(); ++i) {
      const auto x = list[i];
      std::size_t j = i;
      for (; j > 0 && ((list[j - 1] - start) & mask) > ((x - start) & mask); --j) list[j] = list[j - 1];
      list[j] = x;
    }
    for (std::size_t i = 0; i < list.size() && remaining-- > 0;) {
      const auto x = list[i];
      if (!f(x)) return;
      if (i < list.size() && list[i] == x) ++i;
    }
    return;
#endif
    const uint64_t first_bit = start & mask, n = words.size(), first_word = first_bit >> 6;
    for (uint64_t i = 0; i <= n; ++i) {
      const uint64_t word = (first_word + i) & (n - 1);
      uint64_t bits = words[word];
      if (i == 0) bits &= ~0ull << (first_bit & 63);
      if (i == n) bits &= (first_bit & 63) ? ~(~0ull << (first_bit & 63)) : 0;
      while (bits) {
        const uint64_t pos = (word << 6) | static_cast<uint64_t>(__builtin_ctzll(bits));
        bits &= bits - 1;
        if (!f(pos) || --remaining == 0) return;
      }
    }
  }
};
} // namespace champsim
#endif
