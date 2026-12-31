// Test module: a prefetcher whose requests depend on the cycle, on the occupancy of the MSHR and the queues, and on the statistics of the lower level.
// A single wrong cycle or counter changes its requests.
#include <fmt/core.h>

#include "cache.h"
#include "modules.h"

struct occupancy_aware : champsim::modules::prefetcher {
  CACHE* cache;
  uint64_t hash = 0;

  explicit occupancy_aware(champsim::modules::ModuleBuilder b) : cache(dynamic_cast<CACHE*>(b.get_parent<champsim::modules::cache_module>())) {}

  uint64_t now() const { return static_cast<uint64_t>(cache->current_time.time_since_epoch() / cache->clock_period); }

  void prefetcher_initialize() override {}
  uint32_t prefetcher_cache_operate(champsim::address addr, champsim::address, bool hit, bool useful, access_type type, uint32_t metadata) override
  {
    const auto a = addr.to<uint64_t>();
    uint64_t sum = cache->get_mshr_occupancy() * 3 + now() % 7 + cache->lower_level->rq_occupancy() + cache->lower_level->get_sim_stats().RQ_FULL
                   + cache->sim_stats.pf_useful + useful + 2 * hit;
    for (auto x : cache->get_rq_occupancy())
      sum += x;
    for (auto x : cache->get_pq_occupancy())
      sum += 5 * x;
    for (auto x : cache->get_wq_occupancy())
      sum += 7 * x;
    hash = hash * 31 + sum;
    if (hash % 3 != 0 && type != access_type::PREFETCH)
      prefetch_line(champsim::address{a + 64 * (1 + hash % 11)}, cache->get_mshr_occupancy_ratio() < 0.5, static_cast<uint32_t>(sum & 15));
    if (hash % 97 == 0)
      cache->invalidate_entry(champsim::address{a + 128});
    return metadata ^ static_cast<uint32_t>(sum & 3);
  }
  uint32_t prefetcher_cache_fill(champsim::address addr, long, long way, bool prefetch, champsim::address evicted, uint32_t metadata) override
  {
    const auto a = addr.to<uint64_t>();
    if (!prefetch && (a ^ evicted.to<uint64_t>() ^ now()) % 5 == 0 && a)
      prefetch_line(champsim::address{a + 2048}, false, metadata + static_cast<uint32_t>(way));
    return metadata + 1;
  }
  void prefetcher_cycle_operate() override {}
  void prefetcher_final_stats() override { fmt::print("{} occupancy_aware {} {}\n", cache->NAME, hash, now()); }
  void prefetcher_branch_operate(champsim::address, uint8_t, champsim::address) override {}
};

static champsim::modules::prefetcher::register_module<occupancy_aware> reg("occupancy_aware");
