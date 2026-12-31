// Modified for Cevik. See CEVIK.md.
#ifndef CHAMPSIM_PACKET_H
#define CHAMPSIM_PACKET_H

#include <cstdint>
#include <limits>
#include <vector>

#include "access_type.h"
#include "address.h"

namespace champsim
{
// Instructions that wait for a fetch: a sorted list of disjoint intervals [begin, end) of instruction numbers. A list has exactly one owner.
struct instr_range {
  uint64_t begin, end;
  instr_range* next;
  static instr_range* allocate(uint64_t begin_, uint64_t end_, instr_range* next_ = nullptr)
  {
    if (free_list == nullptr) return new instr_range{begin_, end_, next_};
    auto* range = free_list;
    free_list = range->next;
    *range = {begin_, end_, next_};
    return range;
  }
  static instr_range* release_one(instr_range* range)
  {
    auto* next_ = range->next;
    range->next = free_list;
    free_list = range;
    return next_;
  }
  static void release(instr_range* range) { while (range != nullptr) range = release_one(range); }
  static instr_range* copy(const instr_range* range) { return range == nullptr ? nullptr : allocate(range->begin, range->end, copy(range->next)); }
  // Union of two lists. Takes ownership of both.
  static instr_range* merge(instr_range* a, instr_range* b)
  {
    if (a == nullptr) return b;
    if (b == nullptr) return a;
    instr_range head{0, 0, nullptr};
    auto* tail = &head;
    while (a != nullptr || b != nullptr) {
      auto*& source = (b == nullptr || (a != nullptr && a->begin <= b->begin)) ? a : b;
      if (tail != &head && source->begin <= tail->end) {
        tail->end = tail->end < source->end ? source->end : tail->end;
        source = release_one(source);
      } else {
        tail->next = source;
        tail = source;
        source = source->next;
        tail->next = nullptr;
      }
    }
    return head.next;
  }

private:
  static inline instr_range* free_list = nullptr;
  friend struct request;

public:
  instr_range(uint64_t begin_, uint64_t end_, instr_range* next_) : begin(begin_), end(end_), next(next_) {}
};

struct request {
  bool is_translated = true;
  bool response_requested = true;

  uint8_t asid[2] = {std::numeric_limits<uint8_t>::max(), std::numeric_limits<uint8_t>::max()};
  access_type type{access_type::LOAD};

  uint32_t pf_metadata = 0;
  uint32_t cpu = std::numeric_limits<uint32_t>::max();

  champsim::address address{};
  champsim::address v_address{};
  champsim::address data{};
  uint64_t instr_id = 0;
  champsim::address ip{};

  // The instructions [waiting_begin, waiting_end) that wait for this fetch. They are stored by value, so a request can be copied freely. The unit
  // that accepts the request turns them into a list.
  uint64_t waiting_begin = 0, waiting_end = 0;
  instr_range* waiting_ranges() const { return waiting_begin == waiting_end ? nullptr : instr_range::allocate(waiting_begin, waiting_end); }
};

struct response {
  champsim::address address{};
  champsim::address v_address{};
  champsim::address data{};
  uint32_t pf_metadata = 0;
  instr_range* waiting = nullptr;

  response(champsim::address addr, champsim::address v_addr, champsim::address data_, uint32_t pf_meta, instr_range* ranges = nullptr)
      : address(addr), v_address(v_addr), data(data_), pf_metadata(pf_meta), waiting(ranges)
  {
  }
  explicit response(const request& req) : response(req.address, req.v_address, req.data, req.pf_metadata, req.waiting_ranges()) {}
};
}; // namespace champsim

#endif // CHAMPSIM_PACKET_H