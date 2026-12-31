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

#include "operable.h"

#include <cstdio>

champsim::operable::operable() : operable(champsim::chrono::picoseconds{1}) {}

champsim::operable::operable(champsim::chrono::picoseconds clock_period_) : clock_period(clock_period_) {}

long champsim::operable::_operate()
{
  current_time += clock_period;
  return operate();
}

void champsim::operable::report_shadow_violation(const std::string& name, const char* what, long cycle)
{
  if (shadow_violations++ < 10)
    std::fprintf(stderr, "[shadow] %s cycle %ld: %s\n", name.c_str(), cycle, what);
}

long champsim::operable::operate_in_shadow()
{
  ++shadow_updates;
  const auto expected_wake_time = wake_time;
  const bool had_sleep_counters = has_sleep_counters, was_progress = sleep_is_progress, needed_hook = sleep_needs_hook;
  if (!promises_hold())
    report_shadow_violation(shadow_name(), "the prefetcher withdrew its promise while the unit slept",
                            static_cast<long>(current_time.time_since_epoch() / clock_period));
  const long progress = operate();
  // the hook of a sleeping unit may issue a request, which wakes the unit
  const bool woken_by_hook = needed_hook && hook_issued_request && !state_changed;
  if ((progress != 0) != was_progress || (wake_time != expected_wake_time && !woken_by_hook) || has_sleep_counters != had_sleep_counters
      || (sleep_needs_hook && !needed_hook))
    report_shadow_violation(shadow_name(), "a sleeping unit had work", static_cast<long>(current_time.time_since_epoch() / clock_period));
  return progress;
}

uint64_t champsim::operable::current_cycle() const { return static_cast<uint64_t>(current_time.time_since_epoch() / clock_period); }
