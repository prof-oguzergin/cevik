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
// Modified for Cevik. See CEVIK.md.

#ifndef CHANNEL_H
#define CHANNEL_H

#include <cstdint>
#include <limits>
#include <vector>

#include "access_type.h"
#include "address.h"
#include "cache_stats.h"
#include "champsim.h"
#include "flat_queue.h"
#include "modules.h"
#include "packet.h"

namespace champsim
{

class channel final : public champsim::modules::channel_module
{
  std::size_t RQ_SIZE = std::numeric_limits<std::size_t>::max();
  std::size_t PQ_SIZE = std::numeric_limits<std::size_t>::max();
  std::size_t WQ_SIZE = std::numeric_limits<std::size_t>::max();
  champsim::data::bits OFFSET_BITS{};
  bool match_offset_bits = false;

public:
  using response_type = response;
  using request_type = request;
  using stats_type = cache_queue_stats;

  flat_queue<request_type> RQ{}, PQ{}, WQ{};
  flat_queue<response_type> returned{};

  stats_type sim_stats{}, roi_stats{};

  // A channel wakes the receiver when a request arrives. It wakes the senders when a response arrives or when a full queue has space again. A module
  // of an unknown type does not register as the receiver. The units above such a channel never sleep, because nothing may wake them (has_receiver).
  operable* receiver = nullptr;
  std::vector<operable*> senders{};
  bool has_receiver() const { return receiver != nullptr; }
  void wake_senders() { for (auto* v : senders) v->wake_time = {}; }
  void respond(const response_type& r) { returned.push_back(r); wake_senders(); }
  // The receiver took n requests from the front of the queue
  void take(flat_queue<request_type>& q, std::size_t capacity, std::size_t n)
  {
    if (n == 0) return;
    if (q.size() >= capacity) wake_senders();
    q.drop_front(n);
  }
  void take_rq(std::size_t n) { take(RQ, RQ_SIZE, n); }
  void take_wq(std::size_t n) { take(WQ, WQ_SIZE, n); }
  void take_pq(std::size_t n) { take(PQ, PQ_SIZE, n); }
  static channel* from_module(champsim::modules::channel_module* c);

  channel();
  channel(champsim::modules::ModuleBuilder builder);

  bool add_rq(const request_type& packet) final;
  bool add_wq(const request_type& packet) final;
  bool add_pq(const request_type& packet) final;

  [[nodiscard]] std::size_t rq_occupancy() const final { return std::size(RQ); }
  [[nodiscard]] std::size_t wq_occupancy() const final { return std::size(WQ); }
  [[nodiscard]] std::size_t pq_occupancy() const final { return std::size(PQ); }

  [[nodiscard]] std::size_t rq_size() const final { return RQ_SIZE; }
  [[nodiscard]] std::size_t wq_size() const final { return WQ_SIZE; }
  [[nodiscard]] std::size_t pq_size() const final { return PQ_SIZE; }

  flat_queue<request_type>& get_rq() final { return RQ; }
  flat_queue<request_type>& get_wq() final { return WQ; }
  flat_queue<request_type>& get_pq() final { return PQ; }
  flat_queue<response_type>& get_returned() final { return returned; }

  stats_type& get_sim_stats() final { return sim_stats; }
  stats_type& get_roi_stats() final { return roi_stats; }
};
} // namespace champsim

#endif
