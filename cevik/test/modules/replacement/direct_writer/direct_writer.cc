// Test module: a replacement policy that writes to the public array CACHE::block. On a fill, it sometimes invalidates the neighbor block or changes its tag.
// It makes no promise, so the cache must not trust its separate tag array.
#include <vector>

#include "cache.h"
#include "modules.h"

struct direct_writer : champsim::modules::replacement {
  CACHE* cache;
  long ways;
  std::vector<uint64_t> last_use;

  explicit direct_writer(champsim::modules::ModuleBuilder b)
      : cache(dynamic_cast<CACHE*>(b.get_parent<champsim::modules::cache_module>())), ways(static_cast<long>(cache->num_ways())),
        last_use(cache->num_sets() * cache->num_ways())
  {
  }

  uint64_t now() const { return static_cast<uint64_t>(cache->current_time.time_since_epoch() / cache->clock_period); }
  void touch(long set, long way, champsim::address addr, bool hit)
  {
    if (way >= ways)
      return;
    last_use[static_cast<std::size_t>(set * ways + way)] = now();
    if (hit)
      return;
    auto& neighbor = cache->block[static_cast<std::size_t>(set * ways + (way + 1) % ways)];
    const auto line = addr.to<uint64_t>() >> 6;
    if (line % 13 == 0 && !neighbor.dirty)
      neighbor.valid = false;
    if (line % 101 == 0 && !neighbor.dirty)
      neighbor.address = champsim::address{neighbor.address.to<uint64_t>() ^ (uint64_t{1} << 40)};
  }

  void initialize_replacement() override {}
  long find_victim(uint32_t, uint64_t, long set, const champsim::cache_block* current_set, champsim::address, champsim::address, access_type) override
  {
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
  void replacement_cache_fill(uint32_t, long set, long way, champsim::address addr, champsim::address, champsim::address, access_type) override
  {
    touch(set, way, addr, false);
  }
  void update_replacement_state(uint32_t, long set, long way, champsim::address addr, champsim::address, champsim::address, access_type, bool hit) override
  {
    touch(set, way, addr, hit);
  }
  void replacement_final_stats() override {}
};

static champsim::modules::replacement::register_module<direct_writer> reg("direct_writer");
