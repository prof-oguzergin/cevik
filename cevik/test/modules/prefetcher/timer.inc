// Test module: a prefetcher that acts by itself in every 1000th cycle. PROMISE selects how it answers prefetcher_cycle_is_idle():
//   0  correct: false while a future cycle has work, which is always the case after the first access
//   1  wrong: true if the current cycle has no work
//   2  wrong: true if the next cycle has no work
#include <fmt/core.h>

#include "cache.h"
#include "modules.h"

struct MODULE_NAME : champsim::modules::prefetcher {
  CACHE* cache;
  uint64_t last = 0, count = 0;

  explicit MODULE_NAME(champsim::modules::ModuleBuilder b) : cache(dynamic_cast<CACHE*>(b.get_parent<champsim::modules::cache_module>())) {}

  uint64_t now() const { return static_cast<uint64_t>(cache->current_time.time_since_epoch() / cache->clock_period); }

  void prefetcher_initialize() override {}
  uint32_t prefetcher_cache_operate(champsim::address addr, champsim::address, bool, bool, access_type, uint32_t metadata) override
  {
    last = addr.to<uint64_t>();
    return metadata;
  }
  uint32_t prefetcher_cache_fill(champsim::address, long, long, bool, champsim::address, uint32_t metadata) override { return metadata; }
  void prefetcher_cycle_operate() override
  {
    if (last == 0 || now() % 1000 != 0)
      return;
    ++count;
    prefetch_line(champsim::address{last + 64 * (1 + count % 13)}, true, 0);
  }
  bool prefetcher_cycle_is_idle() const // no "override": the original ChampSim does not have this function
  {
    if (last == 0)
      return true;
    return PROMISE == 0 ? false : (now() + (PROMISE == 2)) % 1000 != 0;
  }
  void prefetcher_final_stats() override { fmt::print("{} timer {}\n", cache->NAME, count); }
  void prefetcher_branch_operate(champsim::address, uint8_t, champsim::address) override {}
};

static champsim::modules::prefetcher::register_module<MODULE_NAME> reg(MODULE_STRING);
