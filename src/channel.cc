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

#include "channel.h"

#include <fmt/core.h>

#include "champsim.h"
#include "defaults.hpp"
#include "util/to_underlying.h" // for to_underlying

champsim::channel::channel() : channel(champsim::modules::ModuleBuilder{"default_channel", "DEFAULT_CHANNEL", champsim::defaults::default_channel()}) {}

champsim::channel::channel(champsim::modules::ModuleBuilder builder)
    : RQ_SIZE(builder.get_parameter<std::size_t>("rq_size", false, 0)), PQ_SIZE(builder.get_parameter<std::size_t>("pq_size", false, 0)),
      WQ_SIZE(builder.get_parameter<std::size_t>("wq_size", false, 0)),
      OFFSET_BITS(builder.get_parameter<champsim::data::bits>("offset_bits", false, champsim::data::bits{0})),
      match_offset_bits(builder.get_parameter<bool>("match_offset_bits", false, false))
{
}

champsim::channel* champsim::channel::from_module(champsim::modules::channel_module* c)
{
  if (c == nullptr) return nullptr;
  auto* r = dynamic_cast<channel*>(c);
  if (r == nullptr) {
    fmt::print("[CHANNEL] ERROR: only the DEFAULT_CHANNEL model is supported in this build\n");
    std::exit(-1);
  }
  return r;
}

namespace
{
bool enqueue(champsim::flat_queue<champsim::request>& q, std::size_t capacity, const champsim::request& p, uint64_t& accesses, uint64_t& accepted,
             uint64_t& rejected, champsim::operable* receiver)
{
  ++accesses;
  if (std::size(q) >= capacity) {
    ++rejected;
    return false;
  }
  q.push_back(p);
  ++accepted;
  if (receiver != nullptr) receiver->wake_time = {};
  return true;
}
} // namespace

bool champsim::channel::add_rq(const request_type& packet)
{
  if constexpr (champsim::debug_print) {
    fmt::print("[channel_rq] {} instr_id: {} address: {} v_address: {} type: {}\n", __func__, packet.instr_id, packet.address, packet.v_address,
               access_type_names.at(champsim::to_underlying(packet.type)));
  }
  return enqueue(RQ, RQ_SIZE, packet, sim_stats.RQ_ACCESS, sim_stats.RQ_TO_CACHE, sim_stats.RQ_FULL, receiver);
}

bool champsim::channel::add_wq(const request_type& packet)
{
  if constexpr (champsim::debug_print) {
    fmt::print("[channel_wq] {} instr_id: {} address: {} v_address: {} type: {}\n", __func__, packet.instr_id, packet.address, packet.v_address,
               access_type_names.at(champsim::to_underlying(packet.type)));
  }
  return enqueue(WQ, WQ_SIZE, packet, sim_stats.WQ_ACCESS, sim_stats.WQ_TO_CACHE, sim_stats.WQ_FULL, receiver);
}

bool champsim::channel::add_pq(const request_type& packet)
{
  if constexpr (champsim::debug_print) {
    fmt::print("[channel_pq] {} instr_id: {} address: {} v_address: {} type: {}\n", __func__, packet.instr_id, packet.address, packet.v_address,
               access_type_names.at(champsim::to_underlying(packet.type)));
  }
  return enqueue(PQ, PQ_SIZE, packet, sim_stats.PQ_ACCESS, sim_stats.PQ_TO_CACHE, sim_stats.PQ_FULL, receiver);
}

champsim::modules::channel_module::register_module<champsim::channel> default_channel_module("DEFAULT_CHANNEL");