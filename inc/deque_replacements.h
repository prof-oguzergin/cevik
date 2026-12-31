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

#ifndef DEQUE_REPLACEMENTS_H
#define DEQUE_REPLACEMENTS_H
#include <cassert>
#include <cstddef>
#include <iterator>
#include <memory>
#include <new>
#include <type_traits>
#include <utility>

namespace champsim
{
// Two replacements for std::deque with the same interface.
// contiguous_deque keeps its items in contiguous memory, and its iterator is a pointer. Items move when the memory is exhausted.
template <typename T>
class contiguous_deque
{
  T* items = nullptr;
  std::size_t head = 0, tail = 0, capacity = 0;
  static T* allocate(std::size_t n) { return static_cast<T*>(::operator new(n * sizeof(T), std::align_val_t{alignof(T)})); }
  static void deallocate(T* p) { ::operator delete(p, std::align_val_t{alignof(T)}); }
  static void relocate(T* to, T* from) { ::new (static_cast<void*>(to)) T(std::move(*from)); from->~T(); }
  __attribute__((noinline)) void make_room()
  {
    const auto n = tail - head;
    if (capacity > 0 && head >= capacity / 2) {
      for (std::size_t i = 0; i < n; ++i) relocate(items + i, items + head + i);
    } else {
      const auto new_capacity = capacity ? 2 * capacity : 32;
      T* new_items = allocate(new_capacity);
      for (std::size_t i = 0; i < n; ++i) relocate(new_items + i, items + head + i);
      if (items) deallocate(items);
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
  contiguous_deque() = default;
  contiguous_deque(const contiguous_deque& o) { for (const auto& x : o) push_back(x); }
  contiguous_deque(contiguous_deque&& o) noexcept
      : items(std::exchange(o.items, nullptr)), head(std::exchange(o.head, 0)), tail(std::exchange(o.tail, 0)), capacity(std::exchange(o.capacity, 0))
  {
  }
  contiguous_deque& operator=(contiguous_deque o) noexcept
  {
    std::swap(items, o.items);
    std::swap(head, o.head);
    std::swap(tail, o.tail);
    std::swap(capacity, o.capacity);
    return *this;
  }
  ~contiguous_deque() { clear(); if (items) deallocate(items); }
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
  void clear() { std::destroy(items + head, items + tail); head = tail = 0; }
  template <typename... A>
  T& emplace_back(A&&... a)
  {
    if (tail == capacity) {
      T temporary(std::forward<A>(a)...);
      make_room();
      return *::new (static_cast<void*>(items + tail++)) T(std::move(temporary));
    }
    return *::new (static_cast<void*>(items + tail++)) T(std::forward<A>(a)...);
  }
  void push_back(const T& x) { emplace_back(x); }
  void push_back(T&& x) { emplace_back(std::move(x)); }
  void pop_front() { std::destroy_at(items + head); if (++head == tail) head = tail = 0; }
  iterator erase(const_iterator first, const_iterator last)
  {
    const auto i = static_cast<size_type>(first - items), n = static_cast<size_type>(last - first);
    if (n == 0) return items + i;
    if (i == head) {
      std::destroy(items + head, items + head + n);
      head += n;
      if (head == tail) head = tail = 0;
      return items + head;
    }
    std::move(items + i + n, items + tail, items + i);
    std::destroy(items + tail - n, items + tail);
    tail -= n;
    return items + i;
  }
  iterator erase(const_iterator x) { return erase(x, x + 1); }
  template <typename I>
  iterator insert(const_iterator x, I first, I last)
  {
    assert(x == cend()); // only at the end
    const auto n = size();
    for (; first != last; ++first) push_back(*first);
    return begin() + n;
  }
};

// ring_deque has a power of two as its capacity, which reserve() sets in advance. Items never move, so pointers to them stay valid. Items are removed
// only from the front.
template <typename T>
class ring_deque
{
  T* items = nullptr;
  std::size_t head = 0, tail = 0, mask_ = 0;

public:
  template <typename U>
  class ring_iterator
  {
    U* items = nullptr;
    std::size_t pos = 0, mask_ = 0;
    friend class ring_deque;

  public:
    using iterator_category = std::random_access_iterator_tag;
    using value_type = std::remove_const_t<U>;
    using difference_type = std::ptrdiff_t;
    using pointer = U*;
    using reference = U&;
    ring_iterator() = default;
    ring_iterator(U* items_in, std::size_t pos_in, std::size_t mask_in) : items(items_in), pos(pos_in), mask_(mask_in) {}
    template <typename V, typename = std::enable_if_t<std::is_same_v<const V, U> && !std::is_same_v<V, U>>>
    ring_iterator(const ring_iterator<V>& o) : items(o.base()), pos(o.position()), mask_(o.mask()) {}
    U* base() const { return items; }
    std::size_t position() const { return pos; }
    std::size_t mask() const { return mask_; }
    U& operator*() const { return items[pos & mask_]; }
    U* operator->() const { return items + (pos & mask_); }
    U& operator[](difference_type n) const { return items[(pos + static_cast<std::size_t>(n)) & mask_]; }
    ring_iterator& operator++() { ++pos; return *this; }
    ring_iterator& operator--() { --pos; return *this; }
    ring_iterator operator++(int) { auto x = *this; ++pos; return x; }
    ring_iterator operator--(int) { auto x = *this; --pos; return x; }
    ring_iterator& operator+=(difference_type n) { pos += static_cast<std::size_t>(n); return *this; }
    ring_iterator& operator-=(difference_type n) { pos -= static_cast<std::size_t>(n); return *this; }
    friend ring_iterator operator+(ring_iterator x, difference_type n) { return x += n; }
    friend ring_iterator operator+(difference_type n, ring_iterator x) { return x += n; }
    friend ring_iterator operator-(ring_iterator x, difference_type n) { return x -= n; }
    friend difference_type operator-(const ring_iterator& x, const ring_iterator& y) { return static_cast<difference_type>(x.pos - y.pos); }
    friend bool operator==(const ring_iterator& x, const ring_iterator& y) { return x.pos == y.pos; }
    friend bool operator!=(const ring_iterator& x, const ring_iterator& y) { return x.pos != y.pos; }
    friend bool operator<(const ring_iterator& x, const ring_iterator& y) { return x.pos < y.pos; }
    friend bool operator>(const ring_iterator& x, const ring_iterator& y) { return x.pos > y.pos; }
    friend bool operator<=(const ring_iterator& x, const ring_iterator& y) { return x.pos <= y.pos; }
    friend bool operator>=(const ring_iterator& x, const ring_iterator& y) { return x.pos >= y.pos; }
  };
  using value_type = T;
  using reference = T&;
  using const_reference = const T&;
  using iterator = ring_iterator<T>;
  using const_iterator = ring_iterator<const T>;
  using size_type = std::size_t;
  using difference_type = std::ptrdiff_t;
  ring_deque() = default;
  ring_deque(const ring_deque&) = delete;
  ring_deque& operator=(const ring_deque&) = delete;
  ~ring_deque() { while (!empty()) pop_front(); if (items) ::operator delete(items, std::align_val_t{alignof(T)}); }
  void reserve(std::size_t min_size)
  {
    assert(items == nullptr);
    std::size_t n = 1;
    while (n < min_size) n *= 2;
    items = static_cast<T*>(::operator new(n * sizeof(T), std::align_val_t{alignof(T)}));
    mask_ = n - 1;
  }
  iterator begin() { return {items, head, mask_}; }
  iterator end() { return {items, tail, mask_}; }
  const_iterator begin() const { return {items, head, mask_}; }
  const_iterator end() const { return {items, tail, mask_}; }
  const_iterator cbegin() const { return begin(); }
  const_iterator cend() const { return end(); }
  size_type size() const { return tail - head; }
  bool empty() const { return tail == head; }
  T& front() { return items[head & mask_]; }
  const T& front() const { return items[head & mask_]; }
  T& back() { return items[(tail - 1) & mask_]; }
  const T& back() const { return items[(tail - 1) & mask_]; }
  template <typename... A>
  T& emplace_back(A&&... a)
  {
    assert(items != nullptr && tail - head <= mask_);
    return *::new (static_cast<void*>(items + (tail++ & mask_))) T(std::forward<A>(a)...);
  }
  void push_back(const T& x) { emplace_back(x); }
  void push_back(T&& x) { emplace_back(std::move(x)); }
  void pop_front() { std::destroy_at(items + (head++ & mask_)); }
  iterator erase([[maybe_unused]] const_iterator x, const_iterator y)
  {
    assert(x == cbegin());
    while (head != y.position()) pop_front();
    return begin();
  }
};
} // namespace champsim
#endif
