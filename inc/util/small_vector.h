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

#ifndef UTIL_SMALL_VECTOR_H
#define UTIL_SMALL_VECTOR_H
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <type_traits>
#include <vector>
namespace champsim
{
// Small array with a fixed upper bound (the trace format has at most N slots)
template <typename T, std::size_t N>
struct bounded_array {
  using value_type = T;
  using iterator = T*;
  using const_iterator = const T*;
  using reference = T&;
  using const_reference = const T&;
  using size_type = std::size_t;
  using difference_type = std::ptrdiff_t;
  T items[N];
  uint8_t count = 0;
  void push_back(const T& x) { assert(count < N); items[count++] = x; }
  iterator begin() { return items; }
  iterator end() { return items + count; }
  const_iterator begin() const { return items; }
  const_iterator end() const { return items + count; }
  size_type size() const { return count; }
  bool empty() const { return count == 0; }
  void clear() { count = 0; }
  T& front() { return items[0]; }
  T& back() { return items[count - 1]; }
  T& operator[](size_type i) { return items[i]; }
  const T& operator[](size_type i) const { return items[i]; }
  iterator erase(iterator first, iterator last)
  {
    iterator result = first;
    while (last != end())
      *first++ = *last++;
    count = static_cast<uint8_t>(first - items);
    return result;
  }
};
// Vector that stores up to N items inside the object. A longer one moves to the heap.
template <typename T, std::size_t N>
class small_vector
{
  static_assert(std::is_trivially_copyable_v<T>);
  T inline_items[N];
  uint32_t count = 0;
  std::vector<T>* overflow = nullptr;

public:
  using value_type = T;
  using iterator = T*;
  using const_iterator = const T*;
  using reference = T&;
  using const_reference = const T&;
  using size_type = std::size_t;
  using difference_type = std::ptrdiff_t;
  small_vector() = default;
  small_vector(std::initializer_list<T> l) { for (const auto& x : l) push_back(x); }
  small_vector(const std::vector<T>& l) { for (const auto& x : l) push_back(x); }
  small_vector(const small_vector& o) : count(o.count), overflow(o.overflow ? new std::vector<T>(*o.overflow) : nullptr)
  {
    if (!overflow)
      for (uint32_t i = 0; i < count; ++i) inline_items[i] = o.inline_items[i];
  }
  small_vector(small_vector&& o) noexcept : count(o.count), overflow(o.overflow)
  {
    if (!overflow)
      for (uint32_t i = 0; i < count; ++i) inline_items[i] = o.inline_items[i];
    o.overflow = nullptr;
    o.count = 0;
  }
  small_vector& operator=(const small_vector& o) { if (this != &o) { small_vector copy(o); *this = static_cast<small_vector&&>(copy); } return *this; }
  small_vector& operator=(small_vector&& o) noexcept
  {
    if (this != &o) {
      delete overflow;
      count = o.count;
      overflow = o.overflow;
      if (!overflow) for (uint32_t i = 0; i < count; ++i) inline_items[i] = o.inline_items[i];
      o.overflow = nullptr;
      o.count = 0;
    }
    return *this;
  }
  ~small_vector() { if (overflow) delete overflow; }
  void push_back(const T& x)
  {
    if (overflow) { overflow->push_back(x); return; }
    if (count < N) { inline_items[count++] = x; return; }
    const T copy = x;
    overflow = new std::vector<T>(inline_items, inline_items + count);
    overflow->push_back(copy);
  }
  iterator begin() { return overflow ? overflow->data() : inline_items; }
  iterator end() { return begin() + size(); }
  const_iterator begin() const { return overflow ? overflow->data() : inline_items; }
  const_iterator end() const { return begin() + size(); }
  size_type size() const { return overflow ? overflow->size() : count; }
  bool empty() const { return size() == 0; }
  void clear() { delete overflow; overflow = nullptr; count = 0; }
  T& front() { return *begin(); }
  const T& front() const { return *begin(); }
  T& back() { return *(end() - 1); }
  T& operator[](size_type i) { return begin()[i]; }
  const T& operator[](size_type i) const { return begin()[i]; }
  iterator erase(iterator a)
  {
    if (overflow) return overflow->data() + (overflow->erase(overflow->begin() + (a - overflow->data())) - overflow->begin());
    for (auto x = a; x + 1 != inline_items + count; ++x) *x = *(x + 1);
    --count;
    return a;
  }
};
} // namespace champsim
#endif
