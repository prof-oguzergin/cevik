#!/usr/bin/env python3
"""Add counters for updates without progress to a COPY of the source tree (x86 only).

idle_counter.py TREE

The main loop calls every unit in every cycle. A call updates the unit, unless the clock of the unit is slower and has no tick in this cycle, or the unit
sleeps. The changed simulator prints one line on stderr: [idle] followed by
  the ticks in updates without progress, the number of these updates, the number of all updates,
  the ticks in calls without an update, the number of these calls,
  the ticks outside the updates in cycles without progress, the number of calls without an update in these cycles, the number of these cycles,
  the number of all cycles, the ticks of the main loop, and the ticks that one read of the time-stamp counter takes.
The counter is read once after each call and twice more in each cycle.
"""
import sys


def change(path, *replacements):
    source = open(path).read()
    for old, new in replacements:
        assert source.count(old) == 1, (path, source.count(old), old)
        source = source.replace(old, new)
    open(path, "w").write(source)


change(sys.argv[1] + "/inc/operable.h",
       ("    return operate();\n  }\n", "    updated = true;\n    return operate();\n  }\n  static inline bool updated = false; // set by every update, for the counters\n"))
change(sys.argv[1] + "/src/champsim.cc",
       ("#include \"champsim.h\"\n", "#include \"champsim.h\"\n\n#include <cstdio>\n#include <x86intrin.h>\n"),
       ("long do_cycle(const", """struct idle_counters {
  unsigned long long idle_ticks = 0, idle_updates = 0, updates = 0, other_ticks = 0, other_calls = 0, outside_ticks = 0, outside_calls = 0, idle_cycles = 0,
                     cycles = 0, all_ticks = 0;
  ~idle_counters()
  {
    unsigned long long a = __rdtsc(), b = a;
    for (int i = 0; i < 1000000; ++i)
      b = __rdtsc();
    std::fprintf(stderr, "[idle] %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %.2f\\n", idle_ticks, idle_updates, updates, other_ticks, other_calls,
                 outside_ticks, outside_calls, idle_cycles, cycles, all_ticks, double(b - a) / 1e6);
  }
} counters;
unsigned long long last_tick = 0;

long do_cycle(const"""),
       ("  for (auto* op : (needs_sort ? sorted_units : units))\n    progress += op->operate_on(global_clock);\n", """  auto t = __rdtsc();
  for (auto* op : (needs_sort ? sorted_units : units)) {
    operable::updated = false;
    const auto p = op->operate_on(global_clock);
    const auto u = __rdtsc();
    if (!operable::updated) {
      counters.other_ticks += u - t;
      ++counters.other_calls;
    } else {
      ++counters.updates;
      if (p == 0) {
        counters.idle_ticks += u - t;
        ++counters.idle_updates;
      }
    }
    t = u;
    progress += p;
  }
"""),
       ("    auto progress = do_cycle(units, sorted_units, global_clock);\n", """    if (last_tick == 0)
      last_tick = __rdtsc();
    const auto idle_before = counters.idle_ticks, calls_before = counters.other_calls;
    auto progress = do_cycle(units, sorted_units, global_clock);
    {
      const auto end_tick = __rdtsc();
      ++counters.cycles;
      counters.all_ticks += end_tick - last_tick;
      if (progress == 0) {
        counters.outside_ticks += (end_tick - last_tick) - (counters.idle_ticks - idle_before);
        counters.outside_calls += counters.other_calls - calls_before;
        ++counters.idle_cycles;
      }
      last_tick = end_tick;
    }
"""))
