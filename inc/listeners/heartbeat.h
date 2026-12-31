// Modified for Cevik. See CEVIK.md.
#ifndef HEARTBEAT_H
#define HEARTBEAT_H

#include <chrono>
#include <deque>
#include <iostream>
#include <vector>
#include <fmt/chrono.h>

#include "deque_replacements.h"
#include "events.h"
#include "instruction.h"

class Heartbeat
{
public:
  std::ostream* std_out;

  explicit Heartbeat(std::ostream* so) { std_out = so; }

  static constexpr auto cli_key = "Heartbeat";

  uint64_t cycles_between_printouts = 10000000;
  std::vector<uint64_t> num_retired_last_printout;
  std::vector<uint64_t> cycles_last_printout;
  std::vector<uint64_t> num_retired;

  std::vector<uint64_t> num_retired_start_phase;
  std::vector<uint64_t> cycles_start_phase;
  std::vector<bool> switched_phase; // true if there has been a begin_phase event since the last time RETIRE occurred

  template <Event e, typename... Args>
  void handle_event(Args&&... args);

  // At a RETIRE event this listener does not look at the instructions, and it need not be called in cycles without retirement
  static constexpr bool uses_retire_count_only = true;
  void retire(uint32_t cpu, uint64_t count, uint64_t current_cycles);

  void add_cpu(uint32_t cpu)
  {
    while (cpu >= switched_phase.size()) {
      num_retired_last_printout.push_back(0);
      cycles_last_printout.push_back(0);
      num_retired.push_back(0);
      num_retired_start_phase.push_back(0);
      cycles_start_phase.push_back(0);
      switched_phase.push_back(false);
    }
  }
};

std::chrono::seconds elapsed_time();

namespace heartbeat
{

template <Event e, typename... Args>
inline void handle_event(Heartbeat* hb, Args&... args)
{
  // std::cout << "WARNING: generic handle event\n";
}

template <>
inline void handle_event<Event::BEGIN_PHASE>(Heartbeat* hb, [[maybe_unused]] bool& is_warmup)
{
  for (size_t i = 0; i < hb->switched_phase.size(); i++) {
    hb->switched_phase[i] = true;
  }
}

template <>
inline void handle_event<Event::RETIRE>(Heartbeat* hb, uint32_t& cpu, champsim::ring_deque<ooo_model_instr>::const_iterator& begin,
                                        champsim::ring_deque<ooo_model_instr>::const_iterator& end, uint64_t& current_cycles)
{
  hb->retire(cpu, static_cast<uint64_t>(std::distance(begin, end)), current_cycles);
}

} // namespace heartbeat

inline void Heartbeat::retire(uint32_t cpu, uint64_t count, uint64_t current_cycles)
{
  add_cpu(cpu);
  num_retired[cpu] += count;

  if (switched_phase[cpu]) {
    switched_phase[cpu] = false;
    num_retired_start_phase[cpu] = num_retired[cpu];
    cycles_start_phase[cpu] = current_cycles;
  }

  if (num_retired[cpu] >= num_retired_last_printout[cpu] + cycles_between_printouts) {

    auto heartbeat_instr = static_cast<double>(num_retired[cpu] - num_retired_last_printout[cpu]);
    auto heartbeat_cycle = static_cast<double>(current_cycles - cycles_last_printout[cpu]);

    auto phase_instr = static_cast<double>(num_retired[cpu] - num_retired_start_phase[cpu]);
    auto phase_cycle = static_cast<double>(current_cycles - cycles_start_phase[cpu]);

    fmt::print(*std_out,
               "Heartbeat CPU {} instructions: {} cycles: {} heartbeat IPC: {:.4} cumulative IPC: {:.4} (Simulation time: {:%H hr %M min %S sec})\n", cpu,
               num_retired[cpu], current_cycles, heartbeat_instr / heartbeat_cycle, phase_instr / phase_cycle, elapsed_time());

    // Advance the heartbeat baseline by exact multiples of
    // ``cycles_between_printouts`` rather than snapping to the current
    // retired count.  When more than one instruction retires in the same
    // cycle, ``num_retired`` can overshoot the threshold; snapping would
    // accumulate that overshoot every heartbeat and permanently displace
    // when subsequent heartbeats fire.
    auto overshoot = num_retired[cpu] - num_retired_last_printout[cpu];
    auto whole_periods = overshoot / cycles_between_printouts;
    num_retired_last_printout[cpu] += whole_periods * cycles_between_printouts;
    cycles_last_printout[cpu] = current_cycles;
  }
}

template <Event e, typename... Args>
void Heartbeat::handle_event(Args&&... args)
{
  heartbeat::handle_event<e>(this, std::forward<Args>(args)...);
}

#endif