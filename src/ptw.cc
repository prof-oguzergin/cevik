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

#include "ptw.h"

#include <cmath>
#include <numeric>
#include <fmt/chrono.h>
#include <fmt/core.h>

#include "champsim.h"
#include "deadlock.h"
#include "instruction.h"
#include "util/bits.h" // for bitmask, lg2, splice_bits
#include "vmem.h"

PageTableWalker::PageTableWalker(champsim::modules::ModuleBuilder builder)
    : champsim::modules::page_table_walker_module(builder.get_parameter<champsim::chrono::picoseconds>("clock_period")),
      upper_levels(builder.get_parameter<std::vector<champsim::modules::channel_module*>>("upper_levels")),
      lower_level(builder.get_parameter<champsim::modules::channel_module*>("lower_level")), NAME(builder.get_name()),
      MSHR_SIZE(builder.get_parameter<uint32_t>("mshr_size")), MAX_READ(builder.get_parameter<champsim::bandwidth::maximum_type>("max_tag_check")),
      MAX_FILL(builder.get_parameter<champsim::bandwidth::maximum_type>("max_fill")),
      HIT_LATENCY(builder.get_parameter<unsigned>("latency") * builder.get_parameter<champsim::chrono::picoseconds>("clock_period")),
      vmem(builder.get_parameter<champsim::modules::vmem_module*>("vmem")),
      CR3_addr(vmem->get_pte_pa(builder.get_parameter<uint32_t>("cpu"), champsim::page_number{}, vmem->get_pt_levels()).first)
{
  for (auto* ul : upper_levels) {
    if (auto* c = champsim::channel::from_module(ul); c != nullptr) {
      upper_channels.push_back(c);
      c->receiver = this;
    }
  }
  lower_channel = champsim::channel::from_module(lower_level);
  if (lower_channel != nullptr) // null only in test configurations
    lower_channel->senders.push_back(this);
  auto local_pscl_dims = builder.get_parameter<std::vector<std::array<uint32_t, 3>>>("pscl_dims");
  auto pt_levels = vmem->get_pt_levels();
  // Valid PSCL levels are [2, pt_levels]. Level 1 is never cached (handle_fill
  // at level 1 produces the final va_to_pa lookup, not another intermediate
  // step). Levels > pt_levels don't exist in this table.
  local_pscl_dims.erase(
      std::remove_if(std::begin(local_pscl_dims), std::end(local_pscl_dims), [pt_levels](auto x) { return std::get<0>(x) > pt_levels || std::get<0>(x) < 2; }),
      std::end(local_pscl_dims));

  // Ensure every level in [2, pt_levels] has a PSCL entry. Missing levels get
  // a 0-way stub that always misses and silently ignores fills, preserving the
  // invariant std::size(pscl) == pt_levels - 1 so the walk always starts at
  // the correct level and no walk steps are silently skipped.
  for (std::size_t level = 2; level <= pt_levels; ++level) {
    bool configured = std::any_of(std::begin(local_pscl_dims), std::end(local_pscl_dims), [level](const auto& x) { return std::get<0>(x) == level; });
    if (!configured) {
      local_pscl_dims.push_back({static_cast<uint32_t>(level), 1, 0});
    }
  }

  std::sort(std::begin(local_pscl_dims), std::end(local_pscl_dims), std::greater{});

  for (auto [level, sets, ways] : local_pscl_dims) {
    pscl.emplace_back(sets, ways, pscl_indexer{vmem->shamt(level)}, pscl_indexer{vmem->shamt(level)});
  }
}

PageTableWalker::mshr_type::mshr_type(const request_type& req, std::size_t level)
    : address(req.address), v_address(req.v_address), waiting(req.waiting_ranges()), pf_metadata(req.pf_metadata), cpu(req.cpu),
      translation_level(level)
{
  asid[0] = req.asid[0];
  asid[1] = req.asid[1];
}

auto PageTableWalker::handle_read(const request_type& handle_pkt, champsim::channel* ul) -> std::optional<mshr_type>
{
  pscl_entry walk_init = {handle_pkt.v_address, CR3_addr, std::size(pscl)};
  const auto lookup = walk_init;
  for (auto& x : pscl)
    if (auto found = x.check_hit(lookup); found.has_value())
      walk_init = *found;

  champsim::address_slice walk_offset{
      champsim::dynamic_extent{champsim::data::bits{LOG2_PAGE_SIZE}, champsim::data::bits{champsim::lg2(pte_entry::byte_multiple)}},
      vmem->get_offset(handle_pkt.address, walk_init.level)};

  mshr_type fwd_mshr{handle_pkt, walk_init.level};
  fwd_mshr.address = champsim::address{champsim::splice(champsim::page_number{walk_init.ptw_addr}, champsim::page_offset{walk_offset})};
  fwd_mshr.v_address = handle_pkt.address;
  if (handle_pkt.response_requested) {
    fwd_mshr.return_channel = ul;
  }

  if constexpr (champsim::debug_print) {
    fmt::print("[{}] {} address: {} v_address: {} pt_page_offset: {} translation_level: {} cycle: {}\n", NAME, __func__, fwd_mshr.address, handle_pkt.v_address,
               walk_offset.to<int>(), walk_init.level, current_time.time_since_epoch() / clock_period);
  }

  auto result = step_translation(fwd_mshr);
  if (!result.has_value()) champsim::instr_range::release(fwd_mshr.waiting); // the request stays in the queue and is tried again
  return result;
}

auto PageTableWalker::handle_fill(const mshr_type& fill_mshr) -> std::optional<mshr_type>
{
  if constexpr (champsim::debug_print) {
    champsim::dynamic_extent pte_offset_extent{champsim::data::bits{LOG2_PAGE_SIZE}, champsim::data::bits{champsim::lg2(pte_entry::byte_multiple)}};
    fmt::print("[{}] {} address: {} v_address: {} data: {} pt_page_offset: {} translation_level: {} cycle: {}\n", NAME, __func__, fill_mshr.address,
               fill_mshr.v_address, fill_mshr.data, champsim::address_slice{pte_offset_extent, fill_mshr.data}.to<int>(), fill_mshr.translation_level,
               current_time.time_since_epoch() / clock_period);
  }

  const auto pscl_idx = std::size(pscl) - fill_mshr.translation_level;
  pscl.at(pscl_idx).fill({fill_mshr.v_address, fill_mshr.data, fill_mshr.translation_level});

  mshr_type fwd_mshr = fill_mshr;
  fwd_mshr.address = fill_mshr.data;
  fwd_mshr.translation_level = fill_mshr.translation_level - 1;

  return step_translation(fwd_mshr);
}

auto PageTableWalker::step_translation(const mshr_type& source) -> std::optional<mshr_type>
{
  request_type packet;
  packet.address = source.address;
  packet.v_address = source.v_address;
  packet.pf_metadata = source.pf_metadata;
  packet.cpu = source.cpu;
  packet.asid[0] = source.asid[0];
  packet.asid[1] = source.asid[1];
  packet.is_translated = true;
  packet.type = access_type::TRANSLATION;

  bool success = lower_channel->add_rq(packet);
  if (success) {
    return source;
  }

  return std::nullopt;
}

long PageTableWalker::operate()
{
  if (CHAMPSIM_EARLY_RETURN && !CHAMPSIM_SLEEP && lower_channel->returned.empty() && (completed.empty() || completed.front().ready_time > current_time)
      && (finished.empty() || finished.front().ready_time > current_time)
      && std::all_of(std::begin(upper_channels), std::end(upper_channels), [](const auto* ul) { return ul->RQ.empty(); }))
    return 0;

  long progress{0};
  state_changed = false;

  if (!lower_channel->returned.empty()) {
    for (const auto& pkt : lower_channel->returned) finish_packet(pkt);
    progress += static_cast<long>(lower_channel->returned.size());
    lower_channel->returned.clear();
  }

  next_steps.clear();
  const auto now = current_time;
  auto fill_bw = champsim::to_underlying(MAX_FILL);
  std::size_t n = 0;
  for (; fill_bw > 0 && n < completed.size() && completed[n].ready_time <= now; ++n, --fill_bw, ++progress) {
    const auto& x = completed[n];
    if (x.return_channel != nullptr)
      x.return_channel->respond({x.v_address, x.v_address, x.data, x.pf_metadata, x.waiting});
  }
  completed.drop_front(n);

  for (n = 0; fill_bw > 0 && n < finished.size() && finished[n].ready_time <= now; ++n, --fill_bw, ++progress) {
    state_changed = true; // the order of the paging structure caches changes even if this fails
    auto result = handle_fill(finished[n]);
    if (!result.has_value()) break;
    next_steps.push_back(*result);
  }
  finished.drop_front(n);

  auto tag_bw = champsim::to_underlying(MAX_READ);
  for (auto* ul : upper_channels) {
    for (n = 0; tag_bw > 0 && n < ul->RQ.size(); ++n, --tag_bw, ++progress) {
      state_changed = true;
      auto result = handle_read(ul->RQ[n], ul);
      if (!result.has_value()) break;
      next_steps.push_back(*result);
    }
    ul->take_rq(n);
  }

  for (const auto& x : next_steps) MSHR.push_back(x);

  if constexpr (champsim::debug_print) {
    if (progress > 0) {
      std::vector<champsim::address> mshr_addresses{};
      std::transform(std::begin(MSHR), std::end(MSHR), std::back_inserter(mshr_addresses), [](const auto& x) { return x.address; });
      fmt::print("[{}] {} MSHR contents: {} cycle: {}\n", NAME, __func__, mshr_addresses, current_time.time_since_epoch() / clock_period);
    }
  }

  wake_time = {};
  if (CHAMPSIM_SLEEP && progress == 0 && !state_changed && may_sleep) {
    auto earliest = time_point::max();
    if (!completed.empty()) earliest = std::min(earliest, completed.front().ready_time);
    if (!finished.empty()) earliest = std::min(earliest, finished.front().ready_time);
    wake_time = earliest;
  }
  return progress;
}

void PageTableWalker::finish_packet(const response_type& packet)
{
  auto finish_step = [this](const auto& mshr_entry) {
    auto [ppage, penalty] = this->vmem->get_pte_pa(mshr_entry.cpu, champsim::page_number{mshr_entry.v_address}, mshr_entry.translation_level);

    if constexpr (champsim::debug_print) {
      fmt::print("[{}] finish_packet address: {} v_address: {} data: {} translation_level: {} cycle: {} penalty: {}\n", NAME, mshr_entry.address,
                 mshr_entry.v_address, ppage, mshr_entry.translation_level, this->current_time.time_since_epoch() / this->clock_period,
                 penalty / this->clock_period);
    }

    return std::pair{ppage, this->current_time + penalty + (this->warmup ? champsim::chrono::clock::duration{} : HIT_LATENCY)};
  };

  auto finish_last_step = [this](const auto& mshr_entry) {
    auto [ppage, penalty] = this->vmem->va_to_pa(mshr_entry.cpu, champsim::page_number{mshr_entry.v_address});

    if constexpr (champsim::debug_print) {
      fmt::print("[{}] complete_packet address: {} v_address: {} data: {} translation_level: {} clock: {} penalty: {}\n", NAME, mshr_entry.address,
                 mshr_entry.v_address, ppage, mshr_entry.translation_level, this->current_time.time_since_epoch() / this->clock_period,
                 penalty / this->clock_period);
    }

    return std::pair{champsim::address{ppage}, this->current_time + penalty + (this->warmup ? champsim::chrono::clock::duration{} : HIT_LATENCY)};
  };

  auto matches_addr = [block = champsim::block_number{packet.address}](const auto& x) {
    return champsim::block_number{x.address} == block;
  };
  auto is_last_step = [](const auto& x) {
    return x.translation_level <= 0;
  };
  auto last_finished = std::partition(std::begin(MSHR), std::end(MSHR), matches_addr);

  std::for_each(std::begin(MSHR), last_finished, [is_last_step, finish_step, finish_last_step](auto& mshr_entry) {
    std::tie(mshr_entry.data, mshr_entry.ready_time) = is_last_step(mshr_entry) ? finish_last_step(mshr_entry) : finish_step(mshr_entry);
  });
  champsim::instr_range::release(packet.waiting);

  std::partition_copy(std::begin(MSHR), last_finished, std::back_inserter(completed), std::back_inserter(finished), is_last_step);
  MSHR.erase(std::begin(MSHR), last_finished);
}

void PageTableWalker::begin_phase()
{
  may_sleep = lower_channel == nullptr || lower_channel->has_receiver();
  for (auto* ul : upper_levels) {
    channel_type::stats_type ul_new_roi_stats;
    channel_type::stats_type ul_new_sim_stats;
    ul->get_roi_stats() = ul_new_roi_stats;
    ul->get_sim_stats() = ul_new_sim_stats;
  }
}

// LCOV_EXCL_START Exclude the following function from LCOV
void PageTableWalker::print_deadlock()
{
  champsim::range_print_deadlock(MSHR, NAME + "_MSHR", "address: {} v_address: {} translation_level: {}", [](const auto& entry) {
    return std::tuple{entry.address, entry.v_address, entry.translation_level};
  });
}
// LCOV_EXCL_STOP

champsim::modules::page_table_walker_module::register_module<PageTableWalker> ptw_module("DEFAULT_PTW");