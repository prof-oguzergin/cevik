// Test module: a prefetcher that issues one request 1 to 4 cycles after each access and then promises that it is idle.
// The promise is correct. A sleeping cache must not forget the request that the last call left in the queue.
#include <fmt/core.h>

#include "cache.h"
#include "modules.h"

struct one_shot : champsim::modules::prefetcher {
  uint64_t last = 0, issued = 0;
  int remaining = 0;

  explicit one_shot(champsim::modules::ModuleBuilder) {}

  void prefetcher_initialize() override {}
  uint32_t prefetcher_cache_operate(champsim::address addr, champsim::address, bool, bool, access_type, uint32_t metadata) override
  {
    last = addr.to<uint64_t>();
    remaining = 1 + static_cast<int>((last >> 6) % 4);
    return metadata;
  }
  uint32_t prefetcher_cache_fill(champsim::address, long, long, bool, champsim::address, uint32_t metadata) override { return metadata; }
  void prefetcher_cycle_operate() override
  {
    if (remaining > 0 && --remaining == 0)
      issued += prefetch_line(champsim::address{last + 192}, true, 0);
  }
  bool prefetcher_cycle_is_idle() const { return remaining == 0; } // no "override": the original ChampSim does not have this function
  void prefetcher_final_stats() override { fmt::print("one_shot {}\n", issued); }
  void prefetcher_branch_operate(champsim::address, uint8_t, champsim::address) override {}
};

static champsim::modules::prefetcher::register_module<one_shot> reg("one_shot");
