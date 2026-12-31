// Modified for Cevik. See CEVIK.md.
#ifndef CHAMPSIM_PACKET_H
#define CHAMPSIM_PACKET_H

#include <cstdint>
#include <limits>
#include <vector>

#include "util/small_vector.h"

#include "access_type.h"
#include "address.h"

namespace champsim
{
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

  champsim::small_vector<uint64_t, 6> instr_depend_on_me{};
};

struct response {
  champsim::address address{};
  champsim::address v_address{};
  champsim::address data{};
  uint32_t pf_metadata = 0;
  champsim::small_vector<uint64_t, 6> instr_depend_on_me{};

  response(champsim::address addr, champsim::address v_addr, champsim::address data_, uint32_t pf_meta, const champsim::small_vector<uint64_t, 6>& deps)
      : address(addr), v_address(v_addr), data(data_), pf_metadata(pf_meta), instr_depend_on_me(deps)
  {
  }
  explicit response(const request& req) : response(req.address, req.v_address, req.data, req.pf_metadata, req.instr_depend_on_me) {}
};
}; // namespace champsim

#endif // CHAMPSIM_PACKET_H