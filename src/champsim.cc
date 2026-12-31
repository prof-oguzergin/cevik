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

#include "champsim.h"

#include <algorithm>
#include <chrono>
#include <numeric>
#include <vector>
#include <fmt/chrono.h>
#include <fmt/core.h>

#include "event_listeners.h"
#include "modules.h"
#include "ooo_cpu.h"
#include "operable.h"
#include "phase_info.h"
#include "tracereader.h"

const auto start_time = std::chrono::steady_clock::now();

std::chrono::seconds elapsed_time() { return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - start_time); }

namespace champsim
{
namespace
{
struct core_entry {
  champsim::modules::core_module* core;
  O3_CPU* o3; // set for the default core, which is then called directly
  tracereader* trace;
  std::size_t index;
  bool fill_from_trace() const { return o3 != nullptr ? o3->fill_from_trace(*trace) : core->fill_from_trace(*trace); }
  uint64_t sim_instr() const { return o3 != nullptr ? o3->sim_instr() : core->sim_instr(); }
};

long do_cycle(const std::vector<operable*>& units, std::vector<operable*>& sorted_units, const champsim::chrono::clock& global_clock)
{
  auto earlier = [](const operable* lhs, const operable* rhs) { return lhs->current_time < rhs->current_time; };
  // Up to 16 items, std::sort is an insertion sort, which is stable and leaves a sorted array unchanged
  const bool needs_sort = std::size(units) > 16 || !std::is_sorted(std::begin(units), std::end(units), earlier);
  if (needs_sort) {
    sorted_units = units;
    std::sort(std::begin(sorted_units), std::end(sorted_units), earlier);
  }

  // Operate
  long progress{0};
  for (auto* op : (needs_sort ? sorted_units : units))
    progress += op->operate_on(global_clock);
  return progress;
}

// If all units sleep, skips up to n cycles of the main loop in one step. No unit runs in the skipped cycles, so the order of the units does not
// matter. Returns the number of skipped cycles. trailing_idle is the number of cycles at their end that made no progress.
long skip_idle_cycles(const std::vector<operable*>& units, champsim::chrono::clock& clock, champsim::chrono::clock::duration time_quantum, long n,
                      long& trailing_idle)
{
  const auto now = clock.now();
  for (const auto* op : units) {
    if (op->wake_time <= op->current_time + op->clock_period || op->sleep_needs_hook)
      return 0;
    // clock ticks of the unit without work
    const auto idle_steps = (op->wake_time - op->current_time - champsim::chrono::clock::duration{1}) / op->clock_period;
    n = std::min(n, static_cast<long>((op->current_time + idle_steps * op->clock_period - now) / time_quantum));
  }
  if (n <= 0)
    return 0;
  const auto target = now + n * time_quantum;
  trailing_idle = n;
  for (auto* op : units) {
    if (op->current_time >= target)
      continue;
    const auto steps = (target - op->current_time + op->clock_period - champsim::chrono::clock::duration{1}) / op->clock_period;
    if (op->has_sleep_counters)
      op->add_sleep_counters(steps);
    if (op->sleep_is_progress) // the cycle of its last tick counts as progress
      trailing_idle = std::min(trailing_idle, n - 1 - static_cast<long>((op->current_time + (steps - 1) * op->clock_period - now) / time_quantum));
    op->current_time += steps * op->clock_period;
  }
  clock.tick(n * time_quantum);
  return n;
}
} // namespace

phase_stats do_phase(const phase_info& phase, modules::environment_module& env, std::vector<tracereader>& traces, champsim::chrono::clock& global_clock)
{
  // Cache typed views once — these never change during simulation
  auto operables = env.typed_view<champsim::operable>("operable");
  auto cores = env.typed_view<champsim::modules::core_module>("core");

  auto [phase_name, is_warmup, length, trace_index, trace_names] = phase;

  // Initialize phase
  for (champsim::operable& op : operables) {
    op.warmup = is_warmup;
    op.wake_time = {};
    op.begin_phase();
  }

  const auto time_quantum = std::accumulate(std::cbegin(operables), std::cend(operables), champsim::chrono::clock::duration::max(),
                                            [](const auto acc, const operable& y) { return std::min(acc, y.clock_period); });

  const int DEADLOCK_CYCLE = env.get_deadlock_cycles();

  bool livelock_trigger{false};
  uint64_t livelock_period{10000000};
  uint64_t livelock_timer{0};
  //                                   die | critical | warning
  std::vector<double> livelock_threshold{0.01, 0.02, 0.05};
  std::vector<uint64_t> livelock_instr(std::size(cores), 0);

  std::vector<operable*> units, sorted_units;
  for (operable& op : operables)
    units.push_back(&op);
  std::vector<core_entry> core_entries;
  for (modules::core_module& cpu : cores)
    core_entries.push_back({&cpu, dynamic_cast<O3_CPU*>(&cpu), &traces.at(trace_index.at(cpu.get_cpu_num())), cpu.get_cpu_num()});

  // Perform phase
  long stalled_cycle{0};
  std::vector<bool> phase_complete(std::size(cores), false);
  std::vector<bool> next_phase_complete;
  while (!std::accumulate(std::begin(phase_complete), std::end(phase_complete), true, std::logical_and{})) {
    global_clock.tick(time_quantum);

    auto progress = do_cycle(units, sorted_units, global_clock);

    // Read from trace
    bool phase_may_end = false; // has anything happened that can end the phase
    for (const auto& c : core_entries)
      phase_may_end |= c.fill_from_trace();

    if (progress == 0) {
      ++stalled_cycle;
    } else {
      stalled_cycle = 0;
    }

    // Livelock detect, every livelock_period cycles, check progress and alert the user
    livelock_timer++;
    if (livelock_timer >= livelock_period) {
      // for each cpu
      for (champsim::modules::core_module& cpu : cores) {
        // for each threshold
        for (auto thres = std::begin(livelock_threshold); thres != std::end(livelock_threshold); thres++) {
          double livelock_ipc = std::ceil(cpu.sim_instr() - livelock_instr[cpu.get_cpu_num()]) / std::ceil(livelock_period);
          if (livelock_ipc <= *thres) {
            if (std::distance(std::begin(livelock_threshold), thres) == 0) {
              livelock_trigger = true;
              fmt::print("{} CPU {} panic: IPC {:.5g} < {:.5g}\n", phase_name, cpu.get_cpu_num(), livelock_ipc, *thres);
            } else if (std::distance(std::begin(livelock_threshold), thres) == 1)
              fmt::print("{} CPU {} critical: IPC {:.5g} < {:.5g}\n", phase_name, cpu.get_cpu_num(), livelock_ipc, *thres);
            else
              fmt::print("{} CPU {} warning: IPC {:.5g} < {:.5g}\n", phase_name, cpu.get_cpu_num(), livelock_ipc, *thres);

            break;
          }
        }
        livelock_instr[cpu.get_cpu_num()] = cpu.sim_instr();
      }
      livelock_timer = 0;
    }

    if (stalled_cycle >= DEADLOCK_CYCLE || livelock_trigger) {
      std::for_each(std::begin(operables), std::end(operables), [](champsim::operable& c) { c.print_deadlock(); });
      exit(-1); // abort fails to flush which can truncate deadlock printouts, so use exit with -1 to indicate failure
    }

    for (const auto& c : core_entries)
      phase_may_end |= !phase_complete[c.index] && c.sim_instr() >= length;
    if (!phase_may_end) {
      const auto limit = std::min(static_cast<long>(livelock_period - livelock_timer), DEADLOCK_CYCLE - stalled_cycle) - 1;
      long trailing_idle = 0;
      if (const auto n = (operable::shadow_mode || !CHAMPSIM_SLEEP) ? 0 : skip_idle_cycles(units, global_clock, time_quantum, limit, trailing_idle); n > 0) {
        stalled_cycle = trailing_idle == n ? stalled_cycle + n : trailing_idle;
        livelock_timer += static_cast<uint64_t>(n);
      }
      continue;
    }
    next_phase_complete = phase_complete;

    // If any trace reaches EOF, terminate all phases
    if (std::any_of(std::begin(traces), std::end(traces), [](const auto& tr) { return tr.eof(); })) {
      std::fill(std::begin(next_phase_complete), std::end(next_phase_complete), true);
    }

    // Check for phase finish
    for (champsim::modules::core_module& cpu : cores) {
      // Phase complete
      next_phase_complete[cpu.get_cpu_num()] = next_phase_complete[cpu.get_cpu_num()] || (cpu.sim_instr() >= length);
    }

    for (champsim::modules::core_module& cpu : cores) {
      if (next_phase_complete[cpu.get_cpu_num()] != phase_complete[cpu.get_cpu_num()]) {
        for (champsim::operable& op : operables) {
          op.end_phase(cpu.get_cpu_num());
        }

        fmt::print("{} finished CPU {} instructions: {} cycles: {} cumulative IPC: {:.4g} (Simulation time: {:%H hr %M min %S sec})\n", phase_name,
                   cpu.get_cpu_num(), cpu.sim_instr(), cpu.sim_cycle(), std::ceil(cpu.sim_instr()) / std::ceil(cpu.sim_cycle()), elapsed_time());
      }
    }

    phase_complete = next_phase_complete;
  }

  for (champsim::modules::core_module& cpu : cores) {
    fmt::print("{} complete CPU {} instructions: {} cycles: {} cumulative IPC: {:.4g} (Simulation time: {:%H hr %M min %S sec})\n", phase_name,
               cpu.get_cpu_num(), cpu.sim_instr(), cpu.sim_cycle(), std::ceil(cpu.sim_instr()) / std::ceil(cpu.sim_cycle()), elapsed_time());
  }

  phase_stats stats;
  stats.name = phase.name;

  for (std::size_t i = 0; i < std::size(trace_index); ++i) {
    stats.trace_names.push_back(trace_names.at(trace_index.at(i)));
  }

  std::transform(std::begin(cores), std::end(cores), std::back_inserter(stats.sim_cpu_stats),
                 [](const champsim::modules::core_module& cpu) { return cpu.get_sim_stats(); });
  std::transform(std::begin(cores), std::end(cores), std::back_inserter(stats.roi_cpu_stats),
                 [](const champsim::modules::core_module& cpu) { return cpu.get_roi_stats(); });

  auto caches = env.typed_view<champsim::modules::cache_module>("cache");
  std::transform(std::begin(caches), std::end(caches), std::back_inserter(stats.sim_cache_stats),
                 [](const champsim::modules::cache_module& cache) { return cache.get_sim_stats(); });
  std::transform(std::begin(caches), std::end(caches), std::back_inserter(stats.roi_cache_stats),
                 [](const champsim::modules::cache_module& cache) { return cache.get_roi_stats(); });

  for (champsim::modules::memory_controller_module& dram : env.typed_view<champsim::modules::memory_controller_module>("memory_controller")) {
    for (std::size_t chan_no = 0; chan_no < dram.get_num_channels(); ++chan_no) {
      stats.sim_dram_stats.push_back(dram.get_sim_stats(chan_no));
      stats.roi_dram_stats.push_back(dram.get_roi_stats(chan_no));
    }
  }

  return stats;
}

// simulation entry point
std::vector<phase_stats> main(modules::environment_module& env, std::vector<phase_info>& phases, std::vector<tracereader>& traces)
{
  for (champsim::operable& op : env.typed_view<champsim::operable>("operable")) {
    op.initialize();
  }

  champsim::chrono::clock global_clock;
  std::vector<phase_stats> results;
  for (auto phase : phases) {
    // call event listeners
    handle_event<Event::BEGIN_PHASE>(phase.is_warmup);
    // handle_begin_phase(0, phase.is_warmup);

    auto stats = do_phase(phase, env, traces, global_clock);
    if (!phase.is_warmup) {
      results.push_back(stats);
    }
  }

  return results;
}
} // namespace champsim
