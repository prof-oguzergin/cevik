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

#include "cache.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <iomanip>
#include <numeric>
#include <fmt/core.h>

#include "bandwidth.h"
#include "champsim.h"
#include "chrono.h"
#include "deadlock.h"
#include "instruction.h"
#include "util/algorithm.h"
#include "util/bits.h"
#include "util/span.h"

CACHE::CACHE(CACHE&& /*other*/) : champsim::modules::cache_module(champsim::chrono::picoseconds{})
{
  assert(false && "CACHE move constructor called, but this is not expected to be used in a way that requires moving. Please report this to the developers.");
}

auto CACHE::operator=(CACHE&& /*other*/) -> CACHE&
{
  assert(false
         && "CACHE move assignment operator called, but this is not expected to be used in a way that requires moving. Please report this to the developers.");
  return *this;
}

CACHE::tag_lookup_type::tag_lookup_type(const request_type& req, bool local_pref, bool skip)
    : address(req.address), v_address(req.v_address), data(req.data), ip(req.ip), instr_id(req.instr_id), pf_metadata(req.pf_metadata), cpu(req.cpu),
      type(req.type), prefetch_from_this(local_pref), skip_fill(skip), is_translated(req.is_translated), waiting(req.waiting_ranges())
{
}

CACHE::fill_type::fill_type(const tag_lookup_type& req, champsim::chrono::clock::time_point _time_enqueued)
    : address(req.address), v_address(req.v_address), ip(req.ip), instr_id(req.instr_id), cpu(req.cpu), type(req.type),
      prefetch_from_this(req.prefetch_from_this), time_enqueued(_time_enqueued), waiting(req.waiting), return_mask(req.return_mask)
{
}

CACHE::fill_type CACHE::fill_type::merge(const fill_type& predecessor, const fill_type& successor)
{
  fill_type retval{(successor.type == access_type::PREFETCH) ? predecessor : successor};

  // set the time enqueued to the predecessor unless its a demand into prefetch, in which case we use the successor
  retval.time_enqueued =
      ((successor.type != access_type::PREFETCH && predecessor.type == access_type::PREFETCH)) ? successor.time_enqueued : predecessor.time_enqueued;
  retval.waiting = champsim::instr_range::merge(predecessor.waiting, successor.waiting);
  retval.return_mask = predecessor.return_mask | successor.return_mask;
  retval.returned_data = predecessor.returned_data;
  retval.ready_time = predecessor.ready_time;

  if constexpr (champsim::debug_print) {
    if (successor.type == access_type::PREFETCH) {
      fmt::print("[MSHR] {} address {} type: {} into address {} type: {}\n", __func__, successor.address,
                 access_type_names.at(champsim::to_underlying(successor.type)), predecessor.address,
                 access_type_names.at(champsim::to_underlying(successor.type)));
    } else {
      fmt::print("[MSHR] {} address {} type: {} into address {} type: {}\n", __func__, predecessor.address,
                 access_type_names.at(champsim::to_underlying(predecessor.type)), successor.address,
                 access_type_names.at(champsim::to_underlying(successor.type)));
    }
  }

  return retval;
}

auto CACHE::fill_block(const fill_type& fill, uint32_t metadata) -> BLOCK
{
  CACHE::BLOCK to_fill;
  to_fill.valid = true;
  to_fill.prefetch = fill.prefetch_from_this;
  to_fill.dirty = (fill.type == access_type::WRITE);
  to_fill.address = fill.address;
  to_fill.v_address = fill.v_address;
  to_fill.data = fill.returned_data.data;
  to_fill.pf_metadata = metadata;

  return to_fill;
}

auto CACHE::matches_address(champsim::address addr) const
{
  return [match = addr.slice_upper(OFFSET_BITS), shamt = OFFSET_BITS](const auto& entry) {
    return entry.address.slice_upper(shamt) == match;
  };
}

template <typename T>
champsim::address CACHE::module_address(const T& element) const
{
  auto address = virtual_prefetch ? element.v_address : element.address;
  return champsim::address{address.slice_upper(match_offset_bits ? champsim::data::bits{} : OFFSET_BITS)};
}

bool CACHE::handle_fill(const fill_type& fill)
{
  cpu = fill.cpu;

  // find victim
  const auto base = set_base(fill.address);
  auto* const set_begin = block.raw().data() + base;
  auto* const set_end = set_begin + NUM_WAY;
  auto way = set_begin + find_invalid_way(fill.address);
  if (way == set_end) {
    state_changed = true;
    way = set_begin + impl_find_victim(fill.cpu, fill.instr_id, get_set_index(fill.address), set_begin, fill.ip, fill.address, fill.type);
    if (!replacements_keep_blocks) sync_tags(base); // it may have written through a const_cast
  }
  assert(set_begin <= way);
  assert(way <= set_end);
  assert(way != set_end || fill.type != access_type::WRITE); // Writes may not bypass
  const auto way_idx = std::distance(set_begin, way);        // cast protected by earlier assertion

  if constexpr (champsim::debug_print) {
    fmt::print("[{}] {} instr_id: {} address: {} v_address: {} set: {} way: {} type: {} prefetch_metadata: {} cycle_enqueued: {} cycle: {}\n", NAME, __func__,
               fill.instr_id, fill.address, fill.v_address, get_set_index(fill.address), way_idx, access_type_names.at(champsim::to_underlying(fill.type)),
               fill.returned_data.pf_metadata, (fill.time_enqueued.time_since_epoch()) / clock_period, (current_time.time_since_epoch()) / clock_period);
  }

  if (way != set_end && way->valid && way->dirty) {
    request_type writeback_packet;

    writeback_packet.cpu = fill.cpu;
    writeback_packet.address = way->address;
    writeback_packet.data = way->data;
    writeback_packet.instr_id = fill.instr_id;
    writeback_packet.ip = champsim::address{};
    writeback_packet.type = access_type::WRITE;
    writeback_packet.pf_metadata = way->pf_metadata;
    writeback_packet.response_requested = false;

    if constexpr (champsim::debug_print) {
      fmt::print("[{}] {} evict address: {} v_address: {} prefetch_metadata: {}\n", NAME, __func__, writeback_packet.address, writeback_packet.v_address,
                 fill.returned_data.pf_metadata);
    }

    auto success = lower_channel->add_wq(writeback_packet);
    if (!success) {
      return false;
    }
  }

  champsim::address evicting_address{};
  if (way != set_end && way->valid) {
    evicting_address = module_address(*way);
  }

  auto metadata_thru = impl_prefetcher_cache_fill(module_address(fill), get_set_index(fill.address), way_idx, (fill.type == access_type::PREFETCH),
                                                  evicting_address, fill.returned_data.pf_metadata);
  impl_replacement_cache_fill(fill.cpu, get_set_index(fill.address), way_idx, module_address(fill), fill.ip, evicting_address, fill.type);

  if (way != set_end) {
    if (way->valid && way->prefetch) {
      ++sim_stats.pf_useless;
    }

    if (fill.type == access_type::PREFETCH) {
      ++sim_stats.pf_fill;
    }

    *way = fill_block(fill, metadata_thru);
    tags[base + static_cast<std::size_t>(way_idx)] = tag_of(fill.address);
  }

  // COLLECT STATS
  if (fill.type != access_type::PREFETCH)
    sim_stats.total_miss_latency_cycles += (current_time - (fill.time_enqueued + clock_period)) / clock_period;
  sim_stats.fill.increment(std::pair{fill.type, fill.cpu});

  respond(fill.return_mask, response_type{fill.address, fill.v_address, fill.returned_data.data, metadata_thru, fill.waiting});

  return true;
}

bool CACHE::try_hit(const tag_lookup_type& handle_pkt)
{
  cpu = handle_pkt.cpu;

  // access cache
  state_changed = true; // modules are called below
  auto* const set_begin = block.raw().data() + set_base(handle_pkt.address);
  auto* const set_end = set_begin + NUM_WAY;
  auto way = set_begin + find_way(handle_pkt.address);
  const auto hit = (way != set_end);
  const auto useful_prefetch = (hit && way->prefetch && !handle_pkt.prefetch_from_this);

  if constexpr (champsim::debug_print) {
    fmt::print("[{}] {} instr_id: {} address: {} v_address: {} data: {} set: {} way: {} ({}) type: {} cycle: {}\n", NAME, __func__, handle_pkt.instr_id,
               handle_pkt.address, handle_pkt.v_address, handle_pkt.data, get_set_index(handle_pkt.address), std::distance(set_begin, way),
               hit ? "HIT" : "MISS", access_type_names.at(champsim::to_underlying(handle_pkt.type)), current_time.time_since_epoch() / clock_period);
  }

  auto metadata_thru = handle_pkt.pf_metadata;
  if (should_activate_prefetcher(handle_pkt)) {
    metadata_thru = impl_prefetcher_cache_operate(module_address(handle_pkt), handle_pkt.ip, hit, useful_prefetch, handle_pkt.type, metadata_thru);
  }

  // update replacement policy
  const auto way_idx = std::distance(set_begin, way);
  impl_update_replacement_state(handle_pkt.cpu, get_set_index(handle_pkt.address), way_idx, module_address(handle_pkt), handle_pkt.ip, {}, handle_pkt.type,
                                hit);

  if (hit) {
    sim_stats.hits.increment(std::pair{handle_pkt.type, handle_pkt.cpu});

    respond(handle_pkt.return_mask, response_type{handle_pkt.address, handle_pkt.v_address, way->data, metadata_thru, handle_pkt.waiting});

    way->dirty |= (handle_pkt.type == access_type::WRITE);

    // update prefetch stats and reset prefetch bit
    if (useful_prefetch) {
      ++sim_stats.pf_useful;
      way->prefetch = false;
    }
  }

  return hit;
}

auto CACHE::forward_packet(const tag_lookup_type& handle_pkt) const -> request_type
{
  request_type fwd_pkt;

  fwd_pkt.asid[0] = handle_pkt.asid[0];
  fwd_pkt.asid[1] = handle_pkt.asid[1];
  fwd_pkt.type = (handle_pkt.type == access_type::WRITE) ? access_type::RFO : handle_pkt.type;
  fwd_pkt.pf_metadata = handle_pkt.pf_metadata;
  fwd_pkt.cpu = handle_pkt.cpu;

  fwd_pkt.address = handle_pkt.address;
  fwd_pkt.v_address = handle_pkt.v_address;
  fwd_pkt.data = handle_pkt.data;
  fwd_pkt.instr_id = handle_pkt.instr_id;
  fwd_pkt.ip = handle_pkt.ip;

  fwd_pkt.response_requested = (!handle_pkt.prefetch_from_this || !handle_pkt.skip_fill);

  return fwd_pkt;
}

bool CACHE::handle_miss(const tag_lookup_type& handle_pkt)
{
  if constexpr (champsim::debug_print) {
    fmt::print("[{}] {} instr_id: {} address: {} v_address: {} type: {} local_prefetch: {} cycle: {}\n", NAME, __func__, handle_pkt.instr_id,
               handle_pkt.address, handle_pkt.v_address, access_type_names.at(champsim::to_underlying(handle_pkt.type)), handle_pkt.prefetch_from_this,
               current_time.time_since_epoch() / clock_period);
  }

  cpu = handle_pkt.cpu;

  // check mshr
  const auto tag = tag_of(handle_pkt.address);
  fill_type* fill_entry = nullptr;
  if (auto i = MSHR.find(tag); i < MSHR.size())
    fill_entry = &MSHR.entries[i];
  else if (i = inflight_fills.find(tag); i < inflight_fills.size()) // check inflight fills
    fill_entry = &inflight_fills.entries[i];
  bool mshr_full = (MSHR.size() == MSHR_SIZE);

  if (fill_entry != nullptr) // miss or fill already inflight
  {
    if (fill_entry->type == access_type::PREFETCH && handle_pkt.type != access_type::PREFETCH) {
      // Mark the prefetch as useful
      if (fill_entry->prefetch_from_this) {
        ++sim_stats.pf_useful;
      }
    }

    // COLLECT STATS
    fill_type to_allocate{handle_pkt, current_time};
    sim_stats.miss_merge.increment(std::pair{to_allocate.type, to_allocate.cpu});

    *fill_entry = fill_type::merge(*fill_entry, to_allocate);
  } else {
    if (mshr_full) { // not enough MSHR resource
      return false;  // TODO should we allow prefetches anyway if they will not be filled to this level?
    }

    const bool send_to_rq = (prefetch_as_load || handle_pkt.type != access_type::PREFETCH);
    const auto fwd_pkt = forward_packet(handle_pkt);
    bool success = send_to_rq ? lower_channel->add_rq(fwd_pkt) : lower_channel->add_pq(fwd_pkt);

    if (!success) {
      return false;
    }

    // Allocate an MSHR
    if (fwd_pkt.response_requested) {
      MSHR.push_back(fill_type{handle_pkt, current_time}, tag);
    }
  }

  sim_stats.misses.increment(std::pair{handle_pkt.type, handle_pkt.cpu});

  return true;
}

bool CACHE::handle_write(const tag_lookup_type& handle_pkt)
{
  if constexpr (champsim::debug_print) {
    fmt::print("[{}] {} instr_id: {} address: {} v_address: {} type: {} local_prefetch: {} cycle: {}\n", NAME, __func__, handle_pkt.instr_id,
               handle_pkt.address, handle_pkt.v_address, access_type_names.at(champsim::to_underlying(handle_pkt.type)), handle_pkt.prefetch_from_this,
               current_time.time_since_epoch() / clock_period);
  }

  fill_type to_allocate{handle_pkt, current_time};
  to_allocate.ready_time = current_time + (warmup ? champsim::chrono::clock::duration{} : FILL_LATENCY);
  inflight_fills.push_back(to_allocate, tag_of(to_allocate.address));

  sim_stats.misses.increment(std::pair{handle_pkt.type, handle_pkt.cpu});

  return true;
}

void CACHE::init_channels_and_tags()
{
  // The ends of the channels. upper_levels rotates in every cycle, upper_channels keeps the initial order.
  if (std::size(upper_levels) > 64) {
    fmt::print("[{}] ERROR: more than 64 upper levels\n", NAME);
    std::exit(-1);
  }
  for (auto* ul : upper_levels) {
    upper_channels.push_back(champsim::channel::from_module(ul));
    upper_channels.back()->receiver = this;
  }
  lower_channel = champsim::channel::from_module(lower_level);
  if (lower_channel != nullptr) lower_channel->senders.push_back(this);
  translation_channel = champsim::channel::from_module(lower_translate);
  if (translation_channel != nullptr && translation_channel != lower_channel) translation_channel->senders.push_back(this);

  offset_shift = static_cast<unsigned>(champsim::to_underlying(OFFSET_BITS));
  set_mask = (uint64_t{1} << champsim::lg2(NUM_SET)) - 1;
  tags.assign(static_cast<std::size_t>(NUM_SET) * NUM_WAY, INVALID_TAG);
  replacements_keep_blocks = std::all_of(repl_module_pimpl.begin(), repl_module_pimpl.end(), [](const auto* r) { return r->replacement_keeps_blocks(); });
  for (auto t : pref_activate_mask) pref_activate_bits |= 1u << champsim::to_underlying(t);
}

void CACHE::sync_tags(std::size_t base)
{
  for (std::size_t i = base; i < base + NUM_WAY; ++i) {
    const auto& b = block.raw()[i];
    tags[i] = b.valid ? tag_of(b.address) : INVALID_TAG;
  }
}

void CACHE::check_tags_in_shadow(std::size_t base)
{
  for (std::size_t i = base; i < base + NUM_WAY; ++i) {
    const auto& b = block.raw()[i];
    if (tags[i] != (b.valid ? tag_of(b.address) : INVALID_TAG)) {
      report_shadow_violation(NAME, "a block was changed without notice", static_cast<long>(current_time.time_since_epoch() / clock_period));
      sync_tags(base);
      return;
    }
  }
}

long CACHE::find_way(champsim::address a)
{
  const auto base = set_base(a);
  if (__builtin_expect(block.exposed, 0)) sync_tags(base);
  if (shadow_mode) check_tags_in_shadow(base);
  const auto tag = tag_of(a);
  long i = 0;
#if !CHAMPSIM_TAG_ARRAY
  const auto* blocks = block.raw().data() + base;
  while (i < static_cast<long>(NUM_WAY) && !(blocks[i].valid && tag_of(blocks[i].address) == tag)) ++i;
  return i;
#endif
  const auto* set_tags = tags.data() + base;
  while (i < static_cast<long>(NUM_WAY) && set_tags[i] != tag) ++i;
  return i;
}

long CACHE::find_invalid_way(champsim::address a)
{
  const auto base = set_base(a);
  if (__builtin_expect(block.exposed, 0)) sync_tags(base);
  if (shadow_mode) check_tags_in_shadow(base);
  long i = 0;
#if !CHAMPSIM_TAG_ARRAY
  const auto* blocks = block.raw().data() + base;
  while (i < static_cast<long>(NUM_WAY) && blocks[i].valid) ++i;
  return i;
#endif
  const auto* set_tags = tags.data() + base;
  while (i < static_cast<long>(NUM_WAY) && set_tags[i] != INVALID_TAG) ++i;
  return i;
}

void CACHE::respond(uint64_t return_mask, const response_type& r)
{
  if (return_mask == 0) {
    champsim::instr_range::release(r.waiting);
    return;
  }
  for (; return_mask & (return_mask - 1); return_mask &= return_mask - 1) { // all but the last one get a copy
    auto copied = r;
    copied.waiting = champsim::instr_range::copy(r.waiting);
    upper_channels[static_cast<std::size_t>(__builtin_ctzll(return_mask))]->respond(copied);
  }
  upper_channels[static_cast<std::size_t>(__builtin_ctzll(return_mask))]->respond(r);
}

long CACHE::operate()
{
  if (CHAMPSIM_EARLY_RETURN && !CHAMPSIM_SLEEP && (lower_channel == nullptr || lower_channel->returned.empty())
      && (translation_channel == nullptr || translation_channel->returned.empty())
      && (inflight_fills.empty() || inflight_fills.entries.front().ready_time > current_time) && translation_stash.empty() && internal_PQ.empty()
      && (inflight_tag_check.empty() || inflight_tag_check.front().event_cycle > current_time)
      && std::all_of(std::begin(upper_channels), std::end(upper_channels), [](const auto* ul) { return ul->RQ.empty() && ul->WQ.empty() && ul->PQ.empty(); })) {
    if (std::size(upper_levels) > 1) {
      std::rotate(upper_levels.begin(), upper_levels.begin() + 1, upper_levels.end());
      if (++upper_rotation == std::size(upper_channels)) upper_rotation = 0;
    }
    impl_prefetcher_cycle_operate();
    return 0;
  }

  long progress{0};
  state_changed = false;
  const auto now = current_time;

  // Finish returns
  if (lower_channel != nullptr && !lower_channel->returned.empty()) {
    for (const auto& pkt : lower_channel->returned) finish_packet(pkt);
    progress += static_cast<long>(lower_channel->returned.size());
    lower_channel->returned.clear();
  }

  // Finish translations
  if (translation_channel != nullptr && !translation_channel->returned.empty()) {
    for (const auto& pkt : translation_channel->returned) finish_translation(pkt);
    progress += static_cast<long>(translation_channel->returned.size());
    translation_channel->returned.clear();
  }

  // Perform fills
  {
    std::size_t n = 0;
    const auto max_fills = static_cast<std::size_t>(champsim::to_underlying(MAX_FILL));
    while (n < max_fills && n < inflight_fills.size() && inflight_fills.entries[n].ready_time <= now && handle_fill(inflight_fills.entries[n])) ++n;
    inflight_fills.drop_front(n);
    progress += static_cast<long>(n);
  }

  // Initiate tag checks
  const auto max_tag = champsim::to_underlying(MAX_TAG);
  long bandwidth_left = std::clamp(max_tag * static_cast<long>(HIT_LATENCY / clock_period) - static_cast<long>(std::size(inflight_tag_check)), 0l, max_tag);

  if (std::size(upper_levels) > 1) {
    std::rotate(upper_levels.begin(), upper_levels.begin() + 1, upper_levels.end());
    if (++upper_rotation == std::size(upper_channels)) upper_rotation = 0;
  }

  // Admission throttle: cap in-flight untranslated tag checks at MSHR_SIZE. New untranslated requests go directly to the end of the stash.
  const auto old_stash_size = std::size(translation_stash);
  const auto tag_check_time = now + (warmup ? champsim::chrono::clock::duration{} : HIT_LATENCY);
  auto admit = [&](auto& q, long max_requests, uint64_t bit) {
    const bool accepts_untranslated = translation_channel == nullptr || std::size(translation_stash) < MSHR_SIZE;
    std::size_t n = 0;
    for (; static_cast<long>(n) < max_requests && n < std::size(q); ++n) {
      if (!q[n].is_translated && !accepts_untranslated) break;
      tag_lookup_type x{q[n]};
      x.event_cycle = tag_check_time;
      if constexpr (std::is_same_v<std::decay_t<decltype(q[n])>, request_type>)
        x.return_mask = q[n].response_requested ? bit : 0;
      (x.is_translated ? inflight_tag_check : translation_stash).push_back(x);
    }
    bandwidth_left -= static_cast<long>(n);
    progress += static_cast<long>(n);
    return n;
  };

  if (bandwidth_left > 0) {
    // upper levels get an equal portion of the remaining bandwidth
    const long share = std::empty(upper_channels) ? 0 : std::max(bandwidth_left / static_cast<long>(std::size(upper_channels)), 1l);
    for (std::size_t i = 0; i < std::size(upper_channels); ++i) {
      auto j = upper_rotation + i;
      if (j >= std::size(upper_channels)) j -= std::size(upper_channels);
      auto& ul = *upper_channels[j];
      const auto bit = uint64_t{1} << j;
      if (!ul.WQ.empty()) ul.take_wq(admit(ul.WQ, std::min(share, bandwidth_left), bit));
      if (!ul.RQ.empty()) ul.take_rq(admit(ul.RQ, std::min(share, bandwidth_left), bit));
      if (!ul.PQ.empty()) ul.take_pq(admit(ul.PQ, std::min(share, bandwidth_left), bit));
    }
    if (!internal_PQ.empty()) internal_PQ.drop_front(admit(internal_PQ, bandwidth_left, 0));
  }

  // Issue translations: first the new requests, then those that could not be issued before
  if (const auto stash_size = std::size(translation_stash); stash_size > old_stash_size || unissued_translations > 0) {
    for (auto i = old_stash_size; i < stash_size; ++i) {
      issue_translation(translation_stash[i]);
      unissued_translations += !translation_stash[i].translate_issued;
    }
    progress += static_cast<long>(stash_size - old_stash_size);
    if (unissued_translations > 0)
      for (std::size_t i = 0; i < old_stash_size; ++i)
        if (!translation_stash[i].translate_issued) {
          issue_translation(translation_stash[i]);
          if (translation_stash[i].translate_issued) {
            --unissued_translations;
            state_changed = true;
          }
        }
  }

  // Perform tag checks
  if (!inflight_tag_check.empty() && inflight_tag_check.front().event_cycle <= now) {
    std::size_t n = 0;
    tag_misses.clear();
    unfinished.clear();
    while (n < static_cast<std::size_t>(max_tag) && n < std::size(inflight_tag_check) && inflight_tag_check[n].event_cycle <= now) ++n;
    for (std::size_t i = 0; i < n; ++i)
      if (!try_hit(inflight_tag_check[i])) tag_misses.push_back(static_cast<uint32_t>(i));
    for (auto i : tag_misses) {
      const auto& pkt = inflight_tag_check[i];
      // Treat writes (that is, writebacks) like fills; treat writes (that is, stores) like reads
      if (!((pkt.type == access_type::WRITE && !match_offset_bits) ? handle_write(pkt) : handle_miss(pkt))) unfinished.push_back(i);
    }
    const auto num_finished = n - std::size(unfinished);
    if (num_finished > 0) {
      for (std::size_t j = std::size(unfinished); j-- > 0;)
        if (unfinished[j] != num_finished + j) inflight_tag_check[num_finished + j] = inflight_tag_check[unfinished[j]];
      inflight_tag_check.drop_front(num_finished);
    }
    progress += static_cast<long>(num_finished);
  }

  const auto pq_size_before = std::size(internal_PQ);
  impl_prefetcher_cycle_operate();
  hook_issued_request = std::size(internal_PQ) != pq_size_before;
  compute_wake_time(progress);
  return progress;
}

void CACHE::compute_wake_time(long progress)
{
  wake_time = {};
  if (!CHAMPSIM_SLEEP || progress != 0 || state_changed || hook_issued_request || !may_sleep) return;
  sleep_needs_hook = !std::all_of(pref_module_pimpl.begin(), pref_module_pimpl.end(), [](const auto* p) { return p->prefetcher_cycle_is_idle(); });
  auto earliest = time_point::max();
  if (!inflight_fills.empty()) earliest = std::min(earliest, inflight_fills.entries.front().ready_time);
  if (!inflight_tag_check.empty()) earliest = std::min(earliest, inflight_tag_check.front().event_cycle);
  blocked_translations = static_cast<long>(unissued_translations);
  has_sleep_counters = blocked_translations > 0 || std::size(upper_channels) > 1;
  wake_time = earliest;
}

void CACHE::add_sleep_counters(long n)
{
  if (blocked_translations > 0) {
    translation_channel->sim_stats.RQ_ACCESS += static_cast<uint64_t>(n * blocked_translations);
    translation_channel->sim_stats.RQ_FULL += static_cast<uint64_t>(n * blocked_translations);
  }
  if (const auto num_upper = std::size(upper_channels); num_upper > 1) {
    const auto steps = static_cast<std::size_t>(n) % num_upper;
    std::rotate(upper_levels.begin(), upper_levels.begin() + static_cast<long>(steps), upper_levels.end());
    upper_rotation = (upper_rotation + steps) % num_upper;
  }
}

void CACHE::run_cycle_hook() { impl_prefetcher_cycle_operate(); }

bool CACHE::promises_hold() const
{
  return sleep_needs_hook || std::all_of(pref_module_pimpl.begin(), pref_module_pimpl.end(), [](const auto* p) { return p->prefetcher_cycle_is_idle(); });
}

// LCOV_EXCL_START exclude deprecated function
uint64_t CACHE::get_set(uint64_t address) const { return static_cast<uint64_t>(get_set_index(champsim::address{address})); }
// LCOV_EXCL_STOP

long CACHE::get_set_index(champsim::address address) const { return address.slice(champsim::dynamic_extent{OFFSET_BITS, champsim::lg2(NUM_SET)}).to<long>(); }

// LCOV_EXCL_START exclude deprecated function
uint64_t CACHE::get_way(uint64_t address, uint64_t /*unused set index*/) const
{
  champsim::address intern_addr{address};
  auto begin = block.raw().begin() + static_cast<long>(set_base(intern_addr));
  auto end = begin + NUM_WAY;
  return static_cast<uint64_t>(std::distance(begin, std::find_if(begin, end, matches_address(champsim::address{address}))));
}
// LCOV_EXCL_STOP

long CACHE::invalidate_entry(champsim::address inval_addr)
{
  // As in ChampSim, this is the first way that matches, valid or not
  auto begin = block.raw().begin() + static_cast<long>(set_base(inval_addr));
  auto end = begin + NUM_WAY;
  auto inv_way = std::find_if(begin, end, matches_address(inval_addr));

  if (inv_way != end) {
    inv_way->valid = false;
    tags[set_base(inval_addr) + static_cast<std::size_t>(std::distance(begin, inv_way))] = INVALID_TAG;
  }

  return std::distance(begin, inv_way);
}

bool CACHE::prefetch_line(champsim::address pf_addr, bool fill_this_level, uint32_t prefetch_metadata)
{
  ++sim_stats.pf_requested;

  if (std::size(internal_PQ) >= PQ_SIZE) {
    return false;
  }

  request_type pf_packet;
  pf_packet.type = access_type::PREFETCH;
  pf_packet.pf_metadata = prefetch_metadata;
  pf_packet.cpu = cpu;
  pf_packet.address = pf_addr;
  pf_packet.v_address = virtual_prefetch ? pf_addr : champsim::address{};
  pf_packet.is_translated = !virtual_prefetch;

  internal_PQ.emplace_back(pf_packet, true, !fill_this_level);
  wake_time = {};
  ++sim_stats.pf_issued;

  return true;
}

// LCOV_EXCL_START exclude deprecated function
bool CACHE::prefetch_line(uint64_t pf_addr, bool fill_this_level, uint32_t prefetch_metadata)
{
  return prefetch_line(champsim::address{pf_addr}, fill_this_level, prefetch_metadata);
}

bool CACHE::prefetch_line(uint64_t /*deprecated*/, uint64_t /*deprecated*/, uint64_t pf_addr, bool fill_this_level, uint32_t prefetch_metadata)
{
  return prefetch_line(champsim::address{pf_addr}, fill_this_level, prefetch_metadata);
}
// LCOV_EXCL_STOP

void CACHE::finish_packet(const response_type& packet)
{
  // check MSHR information
  const auto i = MSHR.find(tag_of(packet.address));

  // sanity check
  if (i == MSHR.size()) {
    fmt::print(stderr, "[{}_MSHR] {} cannot find a matching entry! address: {} v_address: {}\n", NAME, __func__, packet.address, packet.v_address);
    assert(0);
  }

  // MSHR holds the most updated information about this request
  auto& mshr_entry = MSHR.entries[i];
  mshr_entry.returned_data = {packet.data, packet.pf_metadata};
  mshr_entry.ready_time = current_time + (warmup ? champsim::chrono::clock::duration{} : FILL_LATENCY);
  if constexpr (champsim::debug_print) {
    fmt::print("[{}_MSHR] finish_packet instr_id: {} address: {} data: {} type: {} current: {}\n", this->NAME, mshr_entry.instr_id, mshr_entry.address,
               mshr_entry.returned_data.data, access_type_names.at(champsim::to_underlying(mshr_entry.type)), current_time.time_since_epoch() / clock_period);
  }

  inflight_fills.push_back(mshr_entry, MSHR.tags[i]);
  if (i != 0) {
    mshr_entry = MSHR.entries.front();
    MSHR.tags[i] = MSHR.tags.front();
  }
  MSHR.drop_front(1);
  champsim::instr_range::release(packet.waiting);
}

void CACHE::finish_translation(const response_type& packet)
{
  auto matches_vpage = [page_num = champsim::page_number{packet.v_address}](const auto& entry) {
    return (champsim::page_number{entry.v_address} == page_num) && !entry.is_translated;
  };
  // A physically-indexed tag check cannot begin until translation resolves the
  // physical set index, so time it from translation completion, not admission.
  const auto tag_check_ready = current_time + (warmup ? champsim::chrono::clock::duration{} : HIT_LATENCY);
  auto mark_translated = [p_page = champsim::page_number{packet.data}, tag_check_ready, this](auto& entry) {
    [[maybe_unused]] auto old_address = entry.address;
    entry.address = champsim::address{champsim::splice(p_page, champsim::page_offset{entry.v_address})}; // translated address
    entry.is_translated = true;                                                                          // This entry is now translated
    entry.event_cycle = tag_check_ready;                                                                 // serialize: tag check waits for translation

    if constexpr (champsim::debug_print) {
      fmt::print("[{}_TRANSLATE] finish_translation old: {} paddr: {} vaddr: {} type: {} cycle: {}\n", this->NAME, old_address, entry.address, entry.v_address,
                 access_type_names.at(champsim::to_underlying(entry.type)), this->current_time.time_since_epoch() / this->clock_period);
    }
  };

  // Move every stash entry whose translation just resolved into the timed
  // tag-check pipeline. Re-admission happens here, not in operate(), so it does
  // not compete for tag-check bandwidth with newly-admitted entries. Every
  // untranslated entry is parked, so inflight_tag_check holds only translated
  // entries and there is nothing left to mark there.
  auto* kept = translation_stash.begin();
  for (auto* x = translation_stash.begin(); x != translation_stash.end(); ++x) {
    if (matches_vpage(*x)) {
      if (!x->translate_issued) --unissued_translations;
      mark_translated(*x);
      inflight_tag_check.push_back(*x);
    } else {
      if (kept != x) *kept = *x;
      ++kept;
    }
  }
  if (kept != translation_stash.end()) {
    if (translation_stash.size() == MSHR_SIZE) state_changed = true;
    translation_stash.erase(kept, translation_stash.end());
  }
  champsim::instr_range::release(packet.waiting);
}

void CACHE::issue_translation(tag_lookup_type& q_entry) const
{
  if (!q_entry.translate_issued && !q_entry.is_translated) {
    request_type fwd_pkt;
    fwd_pkt.asid[0] = q_entry.asid[0];
    fwd_pkt.asid[1] = q_entry.asid[1];
    fwd_pkt.type = access_type::LOAD;
    fwd_pkt.cpu = q_entry.cpu;

    fwd_pkt.address = q_entry.address;
    fwd_pkt.v_address = q_entry.v_address;
    fwd_pkt.data = q_entry.data;
    fwd_pkt.instr_id = q_entry.instr_id;
    fwd_pkt.ip = q_entry.ip;

    fwd_pkt.is_translated = true;

    q_entry.translate_issued = translation_channel->add_rq(fwd_pkt);
    if constexpr (champsim::debug_print) {
      if (q_entry.translate_issued) {
        fmt::print("[TRANSLATE] do_issue_translation instr_id: {} paddr: {} vaddr: {} type: {}\n", q_entry.instr_id, q_entry.address, q_entry.v_address,
                   access_type_names.at(champsim::to_underlying(q_entry.type)));
      }
    }
  }
}

std::size_t CACHE::get_mshr_occupancy() const { return std::size(MSHR); }

std::vector<std::size_t> CACHE::get_rq_occupancy() const
{
  std::vector<std::size_t> retval;
  std::transform(std::begin(upper_levels), std::end(upper_levels), std::back_inserter(retval), [](auto ulptr) { return ulptr->rq_occupancy(); });
  return retval;
}

std::vector<std::size_t> CACHE::get_wq_occupancy() const
{
  std::vector<std::size_t> retval;
  std::transform(std::begin(upper_levels), std::end(upper_levels), std::back_inserter(retval), [](auto ulptr) { return ulptr->wq_occupancy(); });
  return retval;
}

std::vector<std::size_t> CACHE::get_pq_occupancy() const
{
  std::vector<std::size_t> retval;
  std::transform(std::begin(upper_levels), std::end(upper_levels), std::back_inserter(retval), [](auto ulptr) { return ulptr->pq_occupancy(); });
  retval.push_back(std::size(internal_PQ));
  return retval;
}

// LCOV_EXCL_START exclude deprecated function
std::size_t CACHE::get_occupancy(uint8_t queue_type, uint64_t /*deprecated*/) const
{
  if (queue_type == 0) {
    return get_mshr_occupancy();
  }
  return 0;
}

std::size_t CACHE::get_occupancy(uint8_t queue_type, champsim::address /*deprecated*/) const
{
  if (queue_type == 0) {
    return get_mshr_occupancy();
  }
  return 0;
}
// LCOV_EXCL_STOP

std::size_t CACHE::get_mshr_size() const { return MSHR_SIZE; }
std::vector<std::size_t> CACHE::get_rq_size() const
{
  std::vector<std::size_t> retval;
  std::transform(std::begin(upper_levels), std::end(upper_levels), std::back_inserter(retval), [](auto ulptr) { return ulptr->rq_size(); });
  return retval;
}

std::vector<std::size_t> CACHE::get_wq_size() const
{
  std::vector<std::size_t> retval;
  std::transform(std::begin(upper_levels), std::end(upper_levels), std::back_inserter(retval), [](auto ulptr) { return ulptr->wq_size(); });
  return retval;
}

std::vector<std::size_t> CACHE::get_pq_size() const
{
  std::vector<std::size_t> retval;
  std::transform(std::begin(upper_levels), std::end(upper_levels), std::back_inserter(retval), [](auto ulptr) { return ulptr->pq_size(); });
  retval.push_back(PQ_SIZE);
  return retval;
}

// LCOV_EXCL_START exclude deprecated function
std::size_t CACHE::get_size(uint8_t queue_type, champsim::address /*deprecated*/) const
{
  if (queue_type == 0) {
    return get_mshr_size();
  }
  return 0;
}

std::size_t CACHE::get_size(uint8_t queue_type, uint64_t /*deprecated*/) const
{
  if (queue_type == 0) {
    return get_mshr_size();
  }
  return 0;
}
// LCOV_EXCL_STOP

namespace
{
double occupancy_ratio(std::size_t occ, std::size_t sz) { return std::ceil(occ) / std::ceil(sz); }

std::vector<double> occupancy_ratio_vec(std::vector<std::size_t> occ, std::vector<std::size_t> sz)
{
  std::vector<double> retval;
  std::transform(std::begin(occ), std::end(occ), std::begin(sz), std::back_inserter(retval), occupancy_ratio);
  return retval;
}
} // namespace

double CACHE::get_mshr_occupancy_ratio() const { return ::occupancy_ratio(get_mshr_occupancy(), get_mshr_size()); }

std::vector<double> CACHE::get_rq_occupancy_ratio() const { return ::occupancy_ratio_vec(get_rq_occupancy(), get_rq_size()); }

std::vector<double> CACHE::get_wq_occupancy_ratio() const { return ::occupancy_ratio_vec(get_wq_occupancy(), get_wq_size()); }

std::vector<double> CACHE::get_pq_occupancy_ratio() const { return ::occupancy_ratio_vec(get_pq_occupancy(), get_pq_size()); }

void CACHE::impl_prefetcher_initialize() const
{
  std::for_each(pref_module_pimpl.begin(), pref_module_pimpl.end(), [](const auto pref) { pref->prefetcher_initialize(); });
}

uint32_t CACHE::impl_prefetcher_cache_operate(champsim::address addr, champsim::address ip, bool cache_hit, bool useful_prefetch, access_type type,
                                              uint32_t metadata_in) const
{
  uint32_t metadata_out = metadata_in;
  std::for_each(pref_module_pimpl.begin(), pref_module_pimpl.end(),
                [&](const auto pref) { metadata_out = pref->prefetcher_cache_operate(addr, ip, cache_hit, useful_prefetch, type, metadata_out); });
  return (metadata_out);
}

uint32_t CACHE::impl_prefetcher_cache_fill(champsim::address addr, long set, long way, bool prefetch, champsim::address evicted_addr,
                                           uint32_t metadata_in) const
{
  uint32_t metadata_out = metadata_in;
  std::for_each(pref_module_pimpl.begin(), pref_module_pimpl.end(),
                [&](const auto pref) { metadata_out = pref->prefetcher_cache_fill(addr, set, way, prefetch, evicted_addr, metadata_out); });
  return (metadata_out);
}

void CACHE::impl_prefetcher_cycle_operate() const
{
  std::for_each(pref_module_pimpl.begin(), pref_module_pimpl.end(), [](const auto pref) { pref->prefetcher_cycle_operate(); });
}

void CACHE::impl_prefetcher_final_stats() const
{
  std::for_each(pref_module_pimpl.begin(), pref_module_pimpl.end(), [](const auto pref) { pref->prefetcher_final_stats(); });
}

void CACHE::impl_prefetcher_branch_operate(champsim::address ip, uint8_t branch_type, champsim::address branch_target) const
{
  std::for_each(pref_module_pimpl.begin(), pref_module_pimpl.end(), [&](const auto pref) { pref->prefetcher_branch_operate(ip, branch_type, branch_target); });
  if (std::any_of(pref_module_pimpl.begin(), pref_module_pimpl.end(), [](const auto* p) { return !p->prefetcher_cycle_is_idle(); }))
    const_cast<CACHE*>(this)->wake_time = {}; // the hook may have changed state
}

void CACHE::impl_initialize_replacement() const
{
  std::for_each(repl_module_pimpl.begin(), repl_module_pimpl.end(), [](const auto repl) { repl->initialize_replacement(); });
}

long CACHE::impl_find_victim(uint32_t triggering_cpu, uint64_t instr_id, long set, const BLOCK* current_set, champsim::address ip, champsim::address full_addr,
                             access_type type) const
{
  long victim = -1;

  std::for_each(repl_module_pimpl.begin(), repl_module_pimpl.end(), [&](const auto repl) {
    long temp_victim = repl->find_victim(triggering_cpu, instr_id, set, current_set, ip, full_addr, type);
    if (temp_victim != -1)
      victim = temp_victim;
  });

  assert(victim >= 0);
  return (victim);
}

void CACHE::impl_update_replacement_state(uint32_t triggering_cpu, long set, long way, champsim::address full_addr, champsim::address ip,
                                          champsim::address victim_addr, access_type type, bool hit) const
{
  std::for_each(repl_module_pimpl.begin(), repl_module_pimpl.end(),
                [&](const auto repl) { repl->update_replacement_state(triggering_cpu, set, way, full_addr, ip, victim_addr, type, hit); });
}

void CACHE::impl_replacement_cache_fill(uint32_t triggering_cpu, long set, long way, champsim::address full_addr, champsim::address ip,
                                        champsim::address victim_addr, access_type type) const
{
  std::for_each(repl_module_pimpl.begin(), repl_module_pimpl.end(),
                [&](const auto repl) { repl->replacement_cache_fill(triggering_cpu, set, way, full_addr, ip, victim_addr, type); });
}

void CACHE::impl_replacement_final_stats() const
{
  std::for_each(repl_module_pimpl.begin(), repl_module_pimpl.end(), [](const auto repl) { repl->replacement_final_stats(); });
}

void CACHE::initialize()
{
  impl_prefetcher_initialize();
  impl_initialize_replacement();
}

void CACHE::begin_phase()
{
  may_sleep = (lower_channel == nullptr || lower_channel->has_receiver()) && (translation_channel == nullptr || translation_channel->has_receiver());
  stats_type new_roi_stats;
  stats_type new_sim_stats;

  new_roi_stats.name = NAME;
  new_sim_stats.name = NAME;

  roi_stats = new_roi_stats;
  sim_stats = new_sim_stats;

  for (auto* ul : upper_levels) {
    channel_type::stats_type ul_new_roi_stats;
    channel_type::stats_type ul_new_sim_stats;
    ul->get_roi_stats() = ul_new_roi_stats;
    ul->get_sim_stats() = ul_new_sim_stats;
  }
}

void CACHE::end_phase(unsigned finished_cpu)
{
  finished_cpu = finished_cpu;
  roi_stats.total_miss_latency_cycles = sim_stats.total_miss_latency_cycles;

  roi_stats.hits = sim_stats.hits;
  roi_stats.misses = sim_stats.misses;
  roi_stats.miss_merge = sim_stats.miss_merge;
  roi_stats.fill = sim_stats.fill;

  roi_stats.pf_requested = sim_stats.pf_requested;
  roi_stats.pf_issued = sim_stats.pf_issued;
  roi_stats.pf_useful = sim_stats.pf_useful;
  roi_stats.pf_useless = sim_stats.pf_useless;
  roi_stats.pf_fill = sim_stats.pf_fill;

  for (auto* ul : upper_levels) {
    ul->get_roi_stats().RQ_ACCESS = ul->get_sim_stats().RQ_ACCESS;
    ul->get_roi_stats().RQ_FULL = ul->get_sim_stats().RQ_FULL;
    ul->get_roi_stats().RQ_TO_CACHE = ul->get_sim_stats().RQ_TO_CACHE;

    ul->get_roi_stats().PQ_ACCESS = ul->get_sim_stats().PQ_ACCESS;
    ul->get_roi_stats().PQ_FULL = ul->get_sim_stats().PQ_FULL;
    ul->get_roi_stats().PQ_TO_CACHE = ul->get_sim_stats().PQ_TO_CACHE;

    ul->get_roi_stats().WQ_ACCESS = ul->get_sim_stats().WQ_ACCESS;
    ul->get_roi_stats().WQ_FULL = ul->get_sim_stats().WQ_FULL;
    ul->get_roi_stats().WQ_TO_CACHE = ul->get_sim_stats().WQ_TO_CACHE;
  }
}

void CACHE::end_simulation()
{
  impl_prefetcher_final_stats();
  impl_replacement_final_stats();
}

template <typename T>
bool CACHE::should_activate_prefetcher(const T& pkt) const
{
  return !pkt.prefetch_from_this && ((pref_activate_bits >> champsim::to_underlying(pkt.type)) & 1);
}

// LCOV_EXCL_START Exclude the following function from LCOV
void CACHE::print_deadlock()
{
  std::string_view mshr_write{"instr_id: {} address: {} v_addr: {} type: {} ready: {}"};
  auto mshr_pack = [time = current_time](const auto& entry) {
    return std::tuple{entry.instr_id, entry.address, entry.v_address, access_type_names.at(champsim::to_underlying(entry.type)),
                      entry.ready_time <= time};
  };

  std::string_view tag_check_write{"instr_id: {} address: {} v_addr: {} is_translated: {} translate_issued: {} event_cycle: {}"};
  auto tag_check_pack = [period = clock_period](const auto& entry) {
    return std::tuple{entry.instr_id,      entry.address,          entry.v_address,
                      entry.is_translated, entry.translate_issued, entry.event_cycle.time_since_epoch() / period};
  };

  champsim::range_print_deadlock(MSHR.entries, NAME + "_MSHR", mshr_write, mshr_pack);
  champsim::range_print_deadlock(inflight_tag_check, NAME + "_tags", tag_check_write, tag_check_pack);
  champsim::range_print_deadlock(translation_stash, NAME + "_translation", tag_check_write, tag_check_pack);

  std::string_view q_writer{"instr_id: {} address: {} v_addr: {} type: {} translated: {}"};
  auto q_entry_pack = [](const auto& entry) {
    return std::tuple{entry.instr_id, entry.address, entry.v_address, access_type_names.at(champsim::to_underlying(entry.type)), entry.is_translated};
  };

  for (auto* ul : upper_levels) {
    champsim::range_print_deadlock(ul->get_rq(), NAME + "_RQ", q_writer, q_entry_pack);
    champsim::range_print_deadlock(ul->get_wq(), NAME + "_WQ", q_writer, q_entry_pack);
    champsim::range_print_deadlock(ul->get_pq(), NAME + "_PQ", q_writer, q_entry_pack);
  }
}
// LCOV_EXCL_STOP

champsim::modules::cache_module::register_module<CACHE> default_cache_module("DEFAULT_CACHE");