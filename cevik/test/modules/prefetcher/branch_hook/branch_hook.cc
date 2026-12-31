// Test module: a prefetcher with work in its branch function and in its cycle function. It makes no promise.
#include <deque>
#include <fmt/core.h>

#include "cache.h"
#include "modules.h"

struct branch_hook : champsim::modules::prefetcher {
  CACHE* cache;
  std::deque<uint64_t> queue;
  uint64_t hash = 0, calls = 0;

  explicit branch_hook(champsim::modules::ModuleBuilder b) : cache(dynamic_cast<CACHE*>(b.get_parent<champsim::modules::cache_module>())) {}

  void prefetcher_initialize() override {}
  uint32_t prefetcher_cache_operate(champsim::address addr, champsim::address, bool hit, bool, access_type type, uint32_t metadata) override
  {
    if (!hit && type != access_type::PREFETCH)
      queue.push_back(addr.to<uint64_t>() + 64);
    return metadata;
  }
  uint32_t prefetcher_cache_fill(champsim::address, long, long, bool, champsim::address, uint32_t metadata) override { return metadata; }
  void prefetcher_cycle_operate() override
  {
    ++calls;
    if (!queue.empty() && prefetch_line(champsim::address{queue.front()}, true, 0))
      queue.pop_front();
    if (queue.size() > 32)
      queue.clear();
  }
  void prefetcher_final_stats() override { fmt::print("{} branch_hook {} {}\n", cache->NAME, hash, calls); }
  void prefetcher_branch_operate(champsim::address ip, uint8_t type, champsim::address target) override
  {
    const auto t = target.to<uint64_t>();
    hash = hash * 17 + (ip.to<uint64_t>() ^ t) + type;
    if (t)
      queue.push_back(t + 64 * static_cast<uint64_t>((cache->current_time.time_since_epoch() / cache->clock_period) % 3));
  }
};

static champsim::modules::prefetcher::register_module<branch_hook> reg("branch_hook");
