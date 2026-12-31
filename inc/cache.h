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

#ifndef CACHE_H
#define CACHE_H

#ifdef CHAMPSIM_MODULE
#define SET_ASIDE_CHAMPSIM_MODULE
#undef CHAMPSIM_MODULE
#endif

#include <array>
#include <cstddef> // for size_t
#include <cstdint> // for uint64_t, uint32_t, uint8_t
#include <iterator> // for size
#include <limits>   // for numeric_limits
#include <memory>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

#include "address.h"
#include "bandwidth.h"
#include "block.h"
#include "cache_stats.h"
#include "champsim.h"
#include "channel.h"
#include "chrono.h"
#include "flat_queue.h"
#include "modules.h"
#include "operable.h"
#include "util/to_underlying.h" // for to_underlying

class CACHE : public champsim::modules::cache_module
{
  enum [[deprecated(
      "Prefetchers may not specify arbitrary fill levels. Use CACHE::prefetch_line(pf_addr, fill_this_level, prefetch_metadata) instead.")]] FILL_LEVEL{
      FILL_L1 = 1, FILL_L2 = 2, FILL_LLC = 4, FILL_DRC = 8, FILL_DRAM = 16};

  using channel_type = champsim::modules::channel_module;
  using request_type = typename channel_type::request_type;
  using response_type = typename channel_type::response_type;

  struct tag_lookup_type {
    champsim::address address;
    champsim::address v_address;
    champsim::address data;
    champsim::address ip;
    uint64_t instr_id;

    uint32_t pf_metadata;
    uint32_t cpu;

    access_type type;
    bool prefetch_from_this;
    bool skip_fill;
    bool is_translated;
    bool translate_issued = false;

    uint8_t asid[2] = {std::numeric_limits<uint8_t>::max(), std::numeric_limits<uint8_t>::max()};

    champsim::chrono::clock::time_point event_cycle = champsim::chrono::clock::time_point::max();

    champsim::instr_range* waiting = nullptr;
    uint64_t return_mask = 0; // the upper channels that get the response, one bit per entry of upper_channels

    explicit tag_lookup_type(const request_type& req) : tag_lookup_type(req, false, false) {}
    tag_lookup_type(const request_type& req, bool local_pref, bool skip);
  };

public:
  struct fill_type {
    champsim::address address;
    champsim::address v_address;
    champsim::address ip;
    uint64_t instr_id;

    struct returned_value {
      champsim::address data;
      uint32_t pf_metadata;
    };
    returned_value returned_data{};
    champsim::chrono::clock::time_point ready_time = champsim::chrono::clock::time_point::max();
    uint32_t cpu;

    access_type type;
    bool prefetch_from_this;

    uint8_t asid[2] = {std::numeric_limits<uint8_t>::max(), std::numeric_limits<uint8_t>::max()};

    champsim::chrono::clock::time_point time_enqueued;

    champsim::instr_range* waiting = nullptr;
    uint64_t return_mask = 0;

    fill_type(const tag_lookup_type& req, champsim::chrono::clock::time_point _time_enqueued);
    static fill_type merge(const fill_type& predecessor, const fill_type& successor);
  };

private:
  bool try_hit(const tag_lookup_type& handle_pkt);
  bool handle_fill(const fill_type& fill);
  bool handle_miss(const tag_lookup_type& handle_pkt);
  bool handle_write(const tag_lookup_type& handle_pkt);
  void finish_packet(const response_type& packet);
  void finish_translation(const response_type& packet);

  void issue_translation(tag_lookup_type& q_entry) const;
  void respond(uint64_t return_mask, const response_type& r);

public:
  using BLOCK = champsim::cache_block;

private:
  static BLOCK fill_block(const fill_type& fill, uint32_t metadata);

public:
  // The blocks. The cache itself uses raw(). Every non-const access from outside sets exposed. From then on the tags of a set are copied from the
  // blocks before each lookup.
  class block_array
  {
    std::vector<BLOCK> blocks;
    friend class CACHE;
    std::vector<BLOCK>& raw() { return blocks; }
    const std::vector<BLOCK>& raw() const { return blocks; }

  public:
    bool exposed = false;
    using value_type = BLOCK;
    explicit block_array(std::size_t n) : blocks(n) {}
    BLOCK& operator[](std::size_t i) { exposed = true; return blocks[i]; }
    const BLOCK& operator[](std::size_t i) const { return blocks[i]; }
    BLOCK& at(std::size_t i) { exposed = true; return blocks.at(i); }
    const BLOCK& at(std::size_t i) const { return blocks.at(i); }
    auto begin() { exposed = true; return blocks.begin(); }
    auto end() { exposed = true; return blocks.end(); }
    auto begin() const { return blocks.begin(); }
    auto end() const { return blocks.end(); }
    BLOCK* data() { exposed = true; return blocks.data(); }
    const BLOCK* data() const { return blocks.data(); }
    std::size_t size() const { return blocks.size(); }
  };

private:

  [[nodiscard]] long get_set_index(champsim::address address) const;

  template <typename T>
  bool should_activate_prefetcher(const T& pkt) const;

  template <bool>
  auto initiate_tag_check(champsim::modules::channel_module* ul = nullptr);

  template <typename T>
  champsim::address module_address(const T& element) const;

  auto matches_address(champsim::address address) const;
  request_type forward_packet(const tag_lookup_type& handle_pkt) const;

  champsim::flat_queue<tag_lookup_type> internal_PQ{};
  champsim::flat_queue<tag_lookup_type> inflight_tag_check{};
  champsim::flat_queue<tag_lookup_type> translation_stash{}; // untranslated requests
  std::size_t unissued_translations = 0;                     // entries of the stash whose translation could not be requested yet

  // Tag array: the block address of each way, or INVALID_TAG. It is a copy that makes lookups fast. The blocks remain authoritative.
  static constexpr uint64_t INVALID_TAG = ~uint64_t{0};
  std::vector<uint64_t> tags;
  unsigned offset_shift = 0;
  uint64_t set_mask = 0;
  uint64_t tag_of(champsim::address a) const { return a.to<uint64_t>() >> offset_shift; }
  std::size_t set_base(champsim::address a) const { return static_cast<std::size_t>((tag_of(a) & set_mask) * NUM_WAY); }
  void sync_tags(std::size_t base);
  long find_way(champsim::address a);         // the first valid way that matches, or NUM_WAY
  long find_invalid_way(champsim::address a); // the first invalid way, or NUM_WAY
  void check_tags_in_shadow(std::size_t base);

  std::vector<champsim::channel*> upper_channels; // the upper channels in a fixed order
  champsim::channel* lower_channel = nullptr;
  champsim::channel* translation_channel = nullptr;
  bool may_sleep = false;                // the units at both ends of every channel are known
  bool replacements_keep_blocks = false; // all replacement policies promise not to write to the blocks
  uint32_t pref_activate_bits = 0;
  std::size_t upper_rotation = 0;   // rotation of the order in which the upper channels are served
  std::vector<uint32_t> tag_misses; // scratch space of the tag check
  std::vector<uint32_t> unfinished;
  long blocked_translations = 0;
  void init_channels_and_tags();
  void compute_wake_time(long progress);

  std::vector<champsim::modules::prefetcher*> pref_module_pimpl;
  std::vector<champsim::modules::replacement*> repl_module_pimpl;

public:
  mutable std::vector<channel_type*> upper_levels;
  channel_type* lower_level;
  channel_type* lower_translate;

  uint32_t cpu = 0;
  std::string NAME;
  uint32_t NUM_SET, NUM_WAY, MSHR_SIZE;
  std::size_t PQ_SIZE;
  champsim::chrono::clock::duration HIT_LATENCY;
  champsim::chrono::clock::duration FILL_LATENCY;
  champsim::data::bits OFFSET_BITS;
  block_array block{static_cast<std::size_t>(NUM_SET * NUM_WAY)};
  champsim::bandwidth::maximum_type MAX_TAG, MAX_FILL;
  bool prefetch_as_load;
  bool match_offset_bits;
  bool virtual_prefetch;
  std::vector<access_type> pref_activate_mask;

  using stats_type = cache_stats;

  stats_type sim_stats, roi_stats;

  // The block addresses are in a separate contiguous column, so a search does not touch the records.
  struct fill_queue {
    champsim::flat_queue<fill_type> entries;
    champsim::flat_queue<uint64_t> tags;
    std::size_t size() const { return entries.size(); }
    bool empty() const { return entries.empty(); }
    void push_back(const fill_type& x, uint64_t tag) { entries.push_back(x); tags.push_back(tag); }
    void drop_front(std::size_t n) { entries.drop_front(n); tags.drop_front(n); }
    std::size_t find(uint64_t tag) const { std::size_t i = 0; const auto* first = tags.begin(); while (i < tags.size() && first[i] != tag) ++i; return i; }
  };
  fill_queue MSHR;
  fill_queue inflight_fills;

  void add_sleep_counters(long n) final;
  void run_cycle_hook() final;
  bool promises_hold() const final;
  std::string shadow_name() const final { return NAME; }

  long operate() final;
  void initialize() final;
  void begin_phase() final;
  void end_phase(unsigned cpu) final;
  void end_simulation() final;

  [[deprecated]] std::size_t get_occupancy(uint8_t queue_type, champsim::address address) const;
  [[deprecated]] std::size_t get_size(uint8_t queue_type, champsim::address address) const;

  champsim::bandwidth::maximum_type get_max_tag_bandwidth() const { return MAX_TAG; }
  stats_type get_sim_stats() const final { return sim_stats; }
  stats_type get_roi_stats() const final { return roi_stats; }

  bool is_virtual_prefetch() const final { return virtual_prefetch; }

  // NOLINTBEGIN
  [[deprecated("get_occupancy() returns 0 for every input except 0 (MSHR). Use get_mshr_occupancy() instead.")]] std::size_t
  get_occupancy(uint8_t queue_type, uint64_t address) const;
  [[deprecated("get_size() returns 0 for every input except 0 (MSHR). Use get_mshr_size() instead.")]] std::size_t get_size(uint8_t queue_type,
                                                                                                                            uint64_t address) const;
  // NOLINTEND

  [[nodiscard]] std::size_t get_mshr_occupancy() const;
  [[nodiscard]] std::size_t get_mshr_size() const;
  [[nodiscard]] double get_mshr_occupancy_ratio() const;

  [[nodiscard]] std::vector<std::size_t> get_rq_occupancy() const;
  [[nodiscard]] std::vector<std::size_t> get_rq_size() const;
  [[nodiscard]] std::vector<double> get_rq_occupancy_ratio() const;

  [[nodiscard]] std::vector<std::size_t> get_wq_occupancy() const;
  [[nodiscard]] std::vector<std::size_t> get_wq_size() const;
  [[nodiscard]] std::vector<double> get_wq_occupancy_ratio() const;

  [[nodiscard]] std::vector<std::size_t> get_pq_occupancy() const;
  [[nodiscard]] std::vector<std::size_t> get_pq_size() const;
  [[nodiscard]] std::vector<double> get_pq_occupancy_ratio() const;

  [[nodiscard]] std::size_t num_sets() const { return NUM_SET; }
  [[nodiscard]] std::size_t num_ways() const { return NUM_WAY; }
  [[nodiscard]] champsim::data::bits get_offset_bits() const final { return OFFSET_BITS; }

  [[deprecated("Use get_set_index() instead.")]] [[nodiscard]] uint64_t get_set(uint64_t address) const;
  [[deprecated("This function should not be used to access the blocks directly.")]] [[nodiscard]] uint64_t get_way(uint64_t address, uint64_t set) const;

  long invalidate_entry(champsim::address inval_addr);
  bool prefetch_line(champsim::address pf_addr, bool fill_this_level, uint32_t prefetch_metadata);

  [[deprecated]] bool prefetch_line(uint64_t pf_addr, bool fill_this_level, uint32_t prefetch_metadata);

  [[deprecated("Use CACHE::prefetch_line(pf_addr, fill_this_level, prefetch_metadata) instead.")]] bool
  prefetch_line(uint64_t ip, uint64_t base_addr, uint64_t pf_addr, bool fill_this_level, uint32_t prefetch_metadata);

  void print_deadlock() final;

  void impl_prefetcher_initialize() const;
  [[nodiscard]] uint32_t impl_prefetcher_cache_operate(champsim::address addr, champsim::address ip, bool cache_hit, bool useful_prefetch, access_type type,
                                                       uint32_t metadata_in) const;
  [[nodiscard]] uint32_t impl_prefetcher_cache_fill(champsim::address addr, long set, long way, bool prefetch, champsim::address evicted_addr,
                                                    uint32_t metadata_in) const;
  void impl_prefetcher_cycle_operate() const;
  void impl_prefetcher_final_stats() const;
  void impl_prefetcher_branch_operate(champsim::address ip, uint8_t branch_type, champsim::address branch_target) const;
  void impl_initialize_replacement() const;
  [[nodiscard]] long impl_find_victim(uint32_t triggering_cpu, uint64_t instr_id, long set, const BLOCK* current_set, champsim::address ip,
                                      champsim::address full_addr, access_type type) const;
  void impl_update_replacement_state(uint32_t triggering_cpu, long set, long way, champsim::address full_addr, champsim::address ip,
                                     champsim::address victim_addr, access_type type, bool hit) const;
  void impl_replacement_cache_fill(uint32_t triggering_cpu, long set, long way, champsim::address full_addr, champsim::address ip,
                                   champsim::address victim_addr, access_type type) const;
  void impl_replacement_final_stats() const;
  // NOLINTEND(readability-make-member-function-const)

  explicit CACHE(champsim::modules::ModuleBuilder builder)
      : champsim::modules::cache_module(builder.get_parameter<champsim::chrono::picoseconds>("clock_period")),
        upper_levels(builder.get_parameter<std::vector<champsim::modules::channel_module*>>("upper_levels")),
        lower_level(builder.get_parameter<champsim::modules::channel_module*>("lower_level")),
        lower_translate(builder.get_parameter<champsim::modules::channel_module*>("lower_translate")), NAME(builder.get_name()),
        NUM_SET(builder.get_parameter<uint32_t>("num_sets")), NUM_WAY(builder.get_parameter<uint32_t>("num_ways")),
        MSHR_SIZE(builder.get_parameter<uint32_t>("mshr_size")), PQ_SIZE(builder.get_parameter<std::size_t>("pq_size")),
        HIT_LATENCY(builder.get_parameter<uint64_t>("hit_latency") * builder.get_parameter<champsim::chrono::picoseconds>("clock_period")),
        FILL_LATENCY(builder.get_parameter<uint64_t>("fill_latency") * builder.get_parameter<champsim::chrono::picoseconds>("clock_period")),
        OFFSET_BITS(builder.get_parameter<champsim::data::bits>("offset_bits")),
        MAX_TAG(builder.get_parameter<champsim::bandwidth::maximum_type>("max_tag_bandwidth")),
        MAX_FILL(builder.get_parameter<champsim::bandwidth::maximum_type>("max_fill_bandwidth")),
        prefetch_as_load(builder.get_parameter<bool>("prefetch_as_load")), match_offset_bits(builder.get_parameter<bool>("match_offset_bits")),
        virtual_prefetch(builder.get_parameter<bool>("virtual_prefetch")),
        pref_activate_mask(builder.get_parameter<std::vector<access_type>>("pref_activate_mask"))
  {
    // Construct prefetcher submodules
    for (const auto& sub : builder.get_submodules("prefetcher", true))
      pref_module_pimpl.push_back(champsim::modules::prefetcher::create_instance(sub, static_cast<champsim::modules::cache_module*>(this)));

    // Construct replacement submodules
    for (const auto& sub : builder.get_submodules("replacement"))
      repl_module_pimpl.push_back(champsim::modules::replacement::create_instance(sub, static_cast<champsim::modules::cache_module*>(this)));
    init_channels_and_tags();
  }

  CACHE(const CACHE&) = delete;
  CACHE(CACHE&&);
  CACHE& operator=(const CACHE&) = delete;
  CACHE& operator=(CACHE&&);
};

#ifdef SET_ASIDE_CHAMPSIM_MODULE
#undef SET_ASIDE_CHAMPSIM_MODULE
#define CHAMPSIM_MODULE
#endif

#endif
