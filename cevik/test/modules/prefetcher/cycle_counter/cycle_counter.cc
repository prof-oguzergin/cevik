// Test module: a prefetcher that counts the calls of prefetcher_cycle_operate() and wrongly promises that this function has no work.
// The shadow mode cannot report this error, because only the module knows its counter. The output of the shadow mode is still that of the original, so
// a comparison of the output with and without the shadow mode finds the error.
#include <fmt/core.h>

#include "cache.h"
#include "modules.h"

struct cycle_counter : champsim::modules::prefetcher {
  uint64_t cycles = 0;

  explicit cycle_counter(champsim::modules::ModuleBuilder) {}

  void prefetcher_initialize() override {}
  uint32_t prefetcher_cache_operate(champsim::address, champsim::address, bool, bool, access_type, uint32_t metadata) override { return metadata; }
  uint32_t prefetcher_cache_fill(champsim::address, long, long, bool, champsim::address, uint32_t metadata) override { return metadata; }
  void prefetcher_cycle_operate() override { ++cycles; }
  bool prefetcher_cycle_is_idle() const { return true; } // no "override": the original ChampSim does not have this function
  void prefetcher_final_stats() override { fmt::print("cycle_counter {}\n", cycles); }
  void prefetcher_branch_operate(champsim::address, uint8_t, champsim::address) override {}
};

static champsim::modules::prefetcher::register_module<cycle_counter> reg("cycle_counter");
