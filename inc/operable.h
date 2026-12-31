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

#ifndef OPERABLE_H
#define OPERABLE_H

#include <cstdint>
#include <cstdlib>
#include <string>

#include "build_switches.h"
#include "chrono.h"

namespace champsim
{
class operable
{
public:
  using time_point = champsim::chrono::clock::time_point;
  champsim::chrono::picoseconds clock_period{};
  time_point current_time{};
  bool warmup = true;

  // Sleeping. If operate() returns without progress and without any other change of state, the unit has reached a fixed point. With the same inputs,
  // the next update would only increase the same counters again (add_sleep_counters). wake_time is the time of the first event that is due in the
  // unit itself. A message from another unit resets it to 0. A unit that does not know this protocol, such as a core or cache written by a user,
  // never sets wake_time and is updated in every cycle.
  time_point wake_time{};
  bool has_sleep_counters = false;  // some counters increase in every cycle of the sleep
  bool sleep_is_progress = false;   // ChampSim counts these cycles as progress (DRAM refresh)
  bool sleep_needs_hook = false;    // a module hook has to be called in every cycle
  bool hook_issued_request = false; // the hook issued a request in this cycle
  bool state_changed = false;       // operate() changed state or called a module without counting progress
  // Adds the counters of the n cycles after current_time
  virtual void add_sleep_counters(long /*n*/) {}
  virtual void run_cycle_hook() {}
  virtual bool promises_hold() const { return true; } // during sleep: do the modules still say that their hooks are idle
  virtual std::string shadow_name() const { return "unit"; }

  // Shadow mode (CHAMPSIM_SHADOW=1): a sleeping unit is updated anyway. If it had work, the sleep was not justified, and this is reported. The output
  // is correct even then.
  static inline const bool shadow_mode = [] { const char* c = std::getenv("CHAMPSIM_SHADOW"); return c != nullptr && *c == '1'; }();
  static inline uint64_t shadow_updates = 0, shadow_violations = 0;
  long operate_in_shadow();
  static void report_shadow_violation(const std::string& name, const char* what, long cycle);

  operable();
  virtual ~operable() = default;
  explicit operable(champsim::chrono::picoseconds clock_period);

  long _operate();
  long operate_on(const champsim::chrono::clock& clock)
  {
    const auto now = clock.now();
    long progress = 0;
    while (current_time < now)
      progress += step();
    return progress;
  }
  long step()
  {
    const auto t = current_time + clock_period;
    if (CHAMPSIM_SLEEP && __builtin_expect(t < wake_time && !shadow_mode, 1)) {
      if (has_sleep_counters) add_sleep_counters(1);
      current_time = t;
      if (sleep_needs_hook) run_cycle_hook();
      return sleep_is_progress;
    }
    current_time = t;
    if (CHAMPSIM_SLEEP && shadow_mode && t < wake_time) return operate_in_shadow();
    return operate();
  }

  virtual void initialize() {} // LCOV_EXCL_LINE
  virtual long operate() = 0;
  virtual void begin_phase() {}                     // LCOV_EXCL_LINE
  virtual void end_phase(unsigned /*cpu index*/) {} // LCOV_EXCL_LINE
  virtual void print_deadlock() {}                  // LCOV_EXCL_LINE
  virtual void end_simulation() {}                  // LCOV_EXCL_LINE

  [[deprecated]] uint64_t current_cycle() const;
};

} // namespace champsim

#endif
