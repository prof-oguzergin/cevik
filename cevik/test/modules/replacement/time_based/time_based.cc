// Test module: a replacement policy whose victim depends on the cycle. It sometimes bypasses the cache.
#include <vector>

#include "cache.h"
#include "modules.h"

struct time_based : champsim::modules::replacement {
  CACHE* cache;
  long ways;
  std::vector<uint64_t> last_use;

  explicit time_based(champsim::modules::ModuleBuilder b)
      : cache(dynamic_cast<CACHE*>(b.get_parent<champsim::modules::cache_module>())), ways(static_cast<long>(cache->num_ways())),
        last_use(cache->num_sets() * cache->num_ways())
  {
  }

  uint64_t now() const { return static_cast<uint64_t>(cache->current_time.time_since_epoch() / cache->clock_period); }
  void touch(long set, long way)
  {
    if (way < ways)
      last_use[static_cast<std::size_t>(set * ways + way)] = now();
  }

  void initialize_replacement() override {}
  long find_victim(uint32_t, uint64_t, long set, const champsim::cache_block* current_set, champsim::address, champsim::address, access_type type) override
  {
    if (type != access_type::WRITE && (now() + static_cast<uint64_t>(set)) % 29 == 0)
      return ways;
    long victim = 0;
    uint64_t best = 0;
    for (long w = 0; w < ways; ++w) {
      const auto& b = current_set[w];
      const uint64_t age = now() - last_use[static_cast<std::size_t>(set * ways + w)] + 50 * b.prefetch + 9 * b.dirty + (b.pf_metadata & 3);
      if (age >= best) {
        best = age;
        victim = w;
      }
    }
    return victim;
  }
  void replacement_cache_fill(uint32_t, long set, long way, champsim::address, champsim::address, champsim::address, access_type) override { touch(set, way); }
  void update_replacement_state(uint32_t, long set, long way, champsim::address, champsim::address, champsim::address, access_type, bool) override
  {
    touch(set, way);
  }
  void replacement_final_stats() override {}
};

static champsim::modules::replacement::register_module<time_based> reg("time_based");
