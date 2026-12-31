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

#include "ooo_cpu.h"

#include <algorithm>
#include <cmath>
#include <deque>
#include <optional>
#include <fmt/chrono.h>
#include <fmt/core.h>
#include <fmt/ranges.h>

#include "cache.h"
#include "champsim.h"
#include "deadlock.h"
#include "event_listeners.h"
#include "instruction.h"

namespace
{
long get_width(champsim::modules::ModuleBuilder& builder, const char* key)
{
  return champsim::to_underlying(builder.get_parameter<champsim::bandwidth::maximum_type>(key));
}
auto get_latency(champsim::modules::ModuleBuilder& builder, const char* key)
{
  return builder.get_parameter<unsigned>(key) * builder.get_parameter<champsim::chrono::picoseconds>("clock_period");
}
std::size_t get_size(champsim::modules::ModuleBuilder& builder, const char* key) { return builder.get_parameter<uint32_t>(key); }
std::size_t ring_size(std::size_t min_size)
{
  std::size_t n = 64;
  while (n < min_size) n *= 2;
  return n;
}
} // namespace

O3_CPU::O3_CPU(champsim::modules::ModuleBuilder builder)
    : core_module(builder.get_parameter<champsim::chrono::picoseconds>("clock_period")), cpu(builder.get_parameter<uint8_t>("cpu")),
      DIB(get_size(builder, "dib_set"), get_size(builder, "dib_way"), static_cast<unsigned>(champsim::lg2(builder.get_parameter<std::size_t>("dib_window")))),
      IFETCH_BUFFER_SIZE(get_size(builder, "ifetch_buffer_size")), DISPATCH_BUFFER_SIZE(get_size(builder, "dispatch_buffer_size")),
      DECODE_BUFFER_SIZE(get_size(builder, "decode_buffer_size")), REGISTER_FILE_SIZE(get_size(builder, "register_file_size")),
      ROB_SIZE(get_size(builder, "rob_size")), SQ_SIZE(get_size(builder, "sq_size")), DIB_HIT_BUFFER_SIZE(get_size(builder, "dib_hit_buffer_size")),
      FETCH_WIDTH(get_width(builder, "fetch_width")), DECODE_WIDTH(get_width(builder, "decode_width")), DISPATCH_WIDTH(get_width(builder, "dispatch_width")),
      SCHEDULER_SIZE(get_width(builder, "schedule_width")), EXEC_WIDTH(get_width(builder, "execute_width")),
      DIB_INORDER_WIDTH(get_width(builder, "dib_inorder_width")), LQ_WIDTH(get_width(builder, "lq_width")), SQ_WIDTH(get_width(builder, "sq_width")),
      RETIRE_WIDTH(get_width(builder, "retire_width")), BRANCH_MISPREDICT_PENALTY(get_latency(builder, "mispredict_penalty")),
      DISPATCH_LATENCY(get_latency(builder, "dispatch_latency")), DECODE_LATENCY(get_latency(builder, "decode_latency")),
      SCHEDULING_LATENCY(get_latency(builder, "schedule_latency")), EXEC_LATENCY(get_latency(builder, "execute_latency")),
      DIB_HIT_LATENCY(get_latency(builder, "dib_hit_latency")), L1I_BANDWIDTH(get_width(builder, "l1i_bandwidth")),
      L1D_BANDWIDTH(get_width(builder, "l1d_bandwidth")), IN_QUEUE_SIZE(2 * FETCH_WIDTH),
      ring(ring_size(ROB_SIZE + DISPATCH_BUFFER_SIZE + DECODE_BUFFER_SIZE + DIB_HIT_BUFFER_SIZE + IFETCH_BUFFER_SIZE
                     + static_cast<std::size_t>(IN_QUEUE_SIZE) + 1)),
      ring_mask(std::size(ring) - 1), block_shift(LOG2_BLOCK_SIZE), ready_instrs(std::size(ring)), finished_instrs(std::size(ring)),
      LQ(get_size(builder, "lq_size")), lq_free(std::size(LQ)), lq_ready(std::size(LQ)), lq_inflight(std::size(LQ)),
      L1I_bus(cpu, builder.get_parameter<champsim::modules::channel_module*>("fetch_queues")),
      L1D_bus(cpu, builder.get_parameter<champsim::modules::channel_module*>("data_queues")),
      l1i(builder.get_parameter<champsim::modules::cache_module*>("l1i"))
{
#if !CHAMPSIM_BITMAPS
  lq_free.keep_list = false;
#endif
  for (std::size_t i = 0; i < std::size(LQ); ++i)
    lq_free.insert(i);
  if (L1I_bus.lower_level != nullptr)
    L1I_bus.lower_level->senders.push_back(this);
  if (L1D_bus.lower_level != nullptr && L1D_bus.lower_level != L1I_bus.lower_level)
    L1D_bus.lower_level->senders.push_back(this);

  // Construct branch predictor submodules
  for (const auto& sub : builder.get_submodules("branch_predictor")) {
    branch_module_pimpl.push_back(champsim::modules::branch_predictor::create_instance(sub, static_cast<champsim::modules::core_module*>(this)));
  }
  predict_branches_only = std::all_of(branch_module_pimpl.begin(), branch_module_pimpl.end(), [](const auto* bp) { return bp->predicts_branches_only(); });

  // Construct BTB submodules
  for (const auto& sub : builder.get_submodules("btb")) {
    btb_module_pimpl.push_back(champsim::modules::btb::create_instance(sub, static_cast<champsim::modules::core_module*>(this)));
  }
}

long O3_CPU::operate()
{
  long progress{0};
  state_changed = false;
  rejected_fetches = rejected_loads = rejected_stores = 0;

  progress += retire_rob();                    // retire
  progress += complete_inflight_instruction(); // finalize execution
  progress += execute_instruction();           // execute instructions
  progress += schedule_instruction();          // schedule instructions
  progress += handle_memory_return();          // finalize memory transactions
  progress += operate_lsq();                   // execute memory transactions

  progress += dispatch_instruction(); // dispatch
  progress += decode_instruction();   // decode
  progress += promote_to_decode();

  progress += fetch_instruction(); // fetch
  progress += check_dib();
  initialize_instruction();

  wake_time = {};
  if (CHAMPSIM_SLEEP && progress == 0 && !state_changed && may_sleep)
    compute_wake_time();
  return progress;
}

// There was no progress: compute the earliest time at which a condition becomes true by itself. All other conditions depend on a channel or on new
// instructions, and these wake the core.
void O3_CPU::compute_wake_time()
{
  auto earliest = time_point::max();
  auto consider = [&earliest, now = current_time](time_point x) {
    if (x > now && x < earliest)
      earliest = x;
  };
  finished_instrs.for_each_from(rob_begin, [&](uint64_t i) { consider(ring[i].ready_time); return true; });
  lq_ready.for_each_from(0, [&](uint64_t i) { consider(LQ[i].ready_time + duration{1}); return true; });
  if (sq_num_fetch_issued < std::size(SQ))
    consider(SQ[sq_num_fetch_issued].ready_time);
  if (schedule_cursor != dispatch_begin)
    consider(instr_at(schedule_cursor).ready_time);
  if (dispatch_begin != decode_begin)
    consider(instr_at(dispatch_begin).ready_time);
  if (decode_begin != ifetch_begin)
    consider(instr_at(decode_begin).ready_time);
  if (ifetch_begin != input_begin)
    consider(instr_at(ifetch_begin).ready_time);
  consider(fetch_resume_time);
  has_sleep_counters = (rejected_fetches | rejected_loads | rejected_stores) != 0;
  wake_time = earliest;
}

void O3_CPU::add_sleep_counters(long n)
{
  const auto cycles = static_cast<uint64_t>(n);
  auto& fetch_stats = L1I_bus.lower_level->sim_stats;
  fetch_stats.RQ_ACCESS += cycles * rejected_fetches;
  fetch_stats.RQ_FULL += cycles * rejected_fetches;
  auto& data_stats = L1D_bus.lower_level->sim_stats;
  data_stats.RQ_ACCESS += cycles * rejected_loads;
  data_stats.RQ_FULL += cycles * rejected_loads;
  data_stats.WQ_ACCESS += cycles * rejected_stores;
  data_stats.WQ_FULL += cycles * rejected_stores;
}

void O3_CPU::initialize()
{
  // BRANCH PREDICTOR & BTB
  impl_initialize_branch_predictor();
  impl_initialize_btb();
}

void O3_CPU::begin_phase()
{
  may_sleep = listeners_use_retire_count_only && L1I_bus.lower_level != nullptr && L1I_bus.lower_level->has_receiver() && L1D_bus.lower_level != nullptr
               && L1D_bus.lower_level->has_receiver();
  begin_phase_instr = num_retired;
  begin_phase_time = current_time;

  // Record where the next phase begins
  stats_type stats;
  stats.name = "CPU " + std::to_string(cpu);
  stats.begin_instrs = num_retired;
  stats.begin_cycles = begin_phase_time.time_since_epoch() / clock_period;
  sim_stats = stats;
}

void O3_CPU::end_phase(unsigned finished_cpu)
{
  // Record where the phase ended (overwrite if this is later)
  sim_stats.end_instrs = num_retired;
  sim_stats.end_cycles = current_time.time_since_epoch() / clock_period;

  if (finished_cpu == this->cpu) {
    finish_phase_instr = num_retired;
    finish_phase_time = current_time;

    roi_stats = sim_stats;
  }
}

void O3_CPU::initialize_instruction()
{
  if (current_time < fetch_resume_time)
    return;
  auto remaining = std::min(FETCH_WIDTH, static_cast<long>(IFETCH_BUFFER_SIZE - (input_begin - ifetch_begin)));
  while (remaining > 0 && input_begin != input_end && current_time >= fetch_resume_time) {
    --remaining;
    state_changed = true;

    // from the input queue to the IFETCH_BUFFER: only input_begin advances
    auto& slot = instr_at(input_begin);
    if (do_init_instruction(slot))
      remaining = 0;
    ++input_begin;
    slot.ready_time = current_time;
  }
}

namespace
{
void do_stack_pointer_folding(ooo_model_instr& arch_instr)
{
  // The exact, true value of the stack pointer for any given instruction can usually be determined immediately after the instruction is decoded without
  // waiting for the stack pointer's dependency chain to be resolved.
  bool writes_sp = false;
  for (auto r : arch_instr.destination_registers)
    writes_sp |= (r == champsim::REG_STACK_POINTER);
  if (writes_sp) {
    // Avoid creating register dependencies on the stack pointer for calls, returns, pushes, and pops, but not for variable-sized changes in the
    // stack pointer position. reads_other indicates that the stack pointer is being changed by a variable amount, which can't be determined before
    // execution.
    bool reads_other = false;
    for (auto r : arch_instr.source_registers)
      reads_other |= (r != champsim::REG_STACK_POINTER && r != champsim::REG_FLAGS && r != champsim::REG_INSTRUCTION_POINTER);
    if ((arch_instr.is_branch) || !(std::empty(arch_instr.destination_memory) && std::empty(arch_instr.source_memory)) || (!reads_other)) {
      auto nonsp_end = std::remove(std::begin(arch_instr.destination_registers), std::end(arch_instr.destination_registers), champsim::REG_STACK_POINTER);
      arch_instr.destination_registers.erase(nonsp_end, std::end(arch_instr.destination_registers));
    }
  }
}
} // namespace

O3_CPU::branch_guess O3_CPU::query_predictors(const ooo_model_instr& x)
{
  auto [target, always_taken] = impl_btb_prediction(x.ip, x.branch);
  const bool taken = ((!predict_branches_only || x.is_branch) && impl_predict_branch(x.ip, target, always_taken, x.branch)) || always_taken;
  return {taken ? target : champsim::address{}, taken};
}

void O3_CPU::train_predictors(const ooo_model_instr& x)
{
  impl_update_btb(x.ip, x.branch_target, x.branch_taken, x.branch);
  impl_last_branch_result(x.ip, x.branch_target, x.branch_taken, x.branch);
}

bool O3_CPU::do_predict_branch(ooo_model_instr& arch_instr)
{
  bool stop_fetch = false;

  // handle branch prediction for all instructions as at this point we do not know if the instruction is a branch
  sim_stats.total_branch_types.increment(arch_instr.branch);
  const auto [predicted_branch_target, predicted_taken] = query_predictors(arch_instr);
  arch_instr.branch_prediction = predicted_taken;

  if (arch_instr.is_branch) {
    if constexpr (champsim::debug_print) {
      fmt::print("[BRANCH] instr_id: {} ip: {} taken: {}\n", arch_instr.instr_id, arch_instr.ip, arch_instr.branch_taken);
    }

    // call code prefetcher every time the branch predictor is used
    l1i->impl_prefetcher_branch_operate(arch_instr.ip, arch_instr.branch, predicted_branch_target);

    if (predicted_branch_target != arch_instr.branch_target
        || (((arch_instr.branch == BRANCH_CONDITIONAL) || (arch_instr.branch == BRANCH_OTHER))
            && arch_instr.branch_taken != arch_instr.branch_prediction)) { // conditional branches are re-evaluated at decode when the target is computed
      sim_stats.total_rob_occupancy_at_branch_mispredict += rob_size();
      sim_stats.branch_type_misses.increment(arch_instr.branch);
      if (!warmup) {
        fetch_resume_time = time_point::max();
        stop_fetch = true;
        arch_instr.branch_mispredicted = true;
      }
    } else {
      stop_fetch = arch_instr.branch_taken; // if correctly predicted taken, then we can't fetch anymore instructions this cycle
    }

    train_predictors(arch_instr);
  }

  return stop_fetch;
}

void O3_CPU::push_instruction(ooo_model_instr instr)
{
  assert(input_end - rob_begin < std::size(ring));
  instr_at(input_end++) = instr;
  wake_time = {};
}

std::size_t O3_CPU::instructions_requested() { return static_cast<std::size_t>(IN_QUEUE_SIZE - static_cast<long>(input_end - input_begin)); }

bool O3_CPU::do_init_instruction(ooo_model_instr& arch_instr)
{
  // fast warmup eliminates register dependencies between instructions branch predictor, cache contents, and prefetchers are still warmed up
  if (warmup) {
    arch_instr.source_registers.clear();
    arch_instr.destination_registers.clear();
  }

  ::do_stack_pointer_folding(arch_instr);
  return do_predict_branch(arch_instr);
}

long O3_CPU::check_dib()
{
  // Instructions are looked up in the DIB in program order. A cursor marks the first one that is left.
  dib_cursor = std::max(dib_cursor, ifetch_begin);
  const auto end = std::min(dib_cursor + static_cast<uint64_t>(FETCH_WIDTH), input_begin);
  const auto n = static_cast<long>(end - dib_cursor);
  for (; dib_cursor != end; ++dib_cursor)
    do_check_dib(instr_at(dib_cursor));
  return n;
}

void O3_CPU::do_check_dib(ooo_model_instr& instr)
{
  // Check DIB to see if we recently fetched this line
  const bool dib_hit = DIB.check_hit(instr.ip);
  if (dib_hit) {
    // The cache line is in the L0, so we can mark this as complete
    instr.fetch_completed = true;

    // Also mark it as decoded
    instr.decoded = true;

    // It can be acted on immediately
    instr.ready_time = current_time;
  }

  instr.dib_checked = true;

  if constexpr (champsim::debug_print) {
    fmt::print("[DIB] {} instr_id: {} ip: {} hit: {} cycle: {}\n", __func__, instr.instr_id, instr.ip, dib_hit, current_time.time_since_epoch() / clock_period);
  }
}

long O3_CPU::fetch_instruction()
{
  long progress{0};

  // Find the first instruction that was looked up but not fetched. No instruction in [ifetch_begin, fetch_cursor) is left, because the flags are
  // never cleared.
  auto already_requested = [](const ooo_model_instr& x) { return x.fetch_issued || x.fetch_completed; };
  fetch_cursor = std::max(fetch_cursor, ifetch_begin);
  while (fetch_cursor < dib_cursor && already_requested(instr_at(fetch_cursor)))
    ++fetch_cursor;

  auto l1i_req_begin = fetch_cursor;
  for (auto l1i_bw = L1I_BANDWIDTH; l1i_bw > 0 && l1i_req_begin < dib_cursor; --l1i_bw) {
    // Find the chunk of instructions in the block
    const auto b = block_of(instr_at(l1i_req_begin).ip);
    auto l1i_req_end = l1i_req_begin + 1;
    while (l1i_req_end != input_begin && block_of(instr_at(l1i_req_end).ip) == b)
      ++l1i_req_end;

    // Issue to L1I
    if (do_fetch_instruction(l1i_req_begin, l1i_req_end)) {
      for (auto s = l1i_req_begin; s != l1i_req_end; ++s)
        instr_at(s).fetch_issued = true;
      ++progress;
    } else {
      ++rejected_fetches;
    }

    l1i_req_begin = l1i_req_end;
    while (l1i_req_begin < dib_cursor && already_requested(instr_at(l1i_req_begin)))
      ++l1i_req_begin;
  }

  return progress;
}

namespace
{
// The top byte of a sequence number holds the core, so that the numbers of cores that share an L1I stay apart
constexpr unsigned OWNER_SHIFT = 56;
} // namespace

bool O3_CPU::do_fetch_instruction(uint64_t begin, uint64_t end)
{
  const auto& first = instr_at(begin);
  CacheBus::request_type fetch_packet;
  fetch_packet.v_address = first.ip;
  fetch_packet.instr_id = first.instr_id;
  fetch_packet.ip = first.ip;
  const auto owner = uint64_t{cpu} << OWNER_SHIFT;
  fetch_packet.waiting_begin = owner | begin;
  fetch_packet.waiting_end = owner | end;

  if constexpr (champsim::debug_print) {
    fmt::print("[IFETCH] {} instr_id: {} ip: {} dependents: {} event_cycle: {}\n", __func__, first.instr_id, first.ip, end - begin,
               first.ready_time.time_since_epoch() / clock_period);
  }

  return L1I_bus.issue_read(fetch_packet);
}

long O3_CPU::promote_to_decode()
{
  const auto width = std::min({FETCH_WIDTH, static_cast<long>(DIB_HIT_BUFFER_SIZE - dib_hit_count), static_cast<long>(DECODE_BUFFER_SIZE - decode_count)});
  long progress{0};
  for (; progress < width && ifetch_begin != input_begin; ++progress, ++ifetch_begin) {
    auto& x = instr_at(ifetch_begin);
    if (!x.fetch_completed || x.ready_time > current_time)
      break;
    if (x.decoded) { // to DIB_HIT_BUFFER; assume DECODE_LATENCY = DIB_HIT_LATENCY
      x.ready_time = current_time + DIB_HIT_LATENCY;
      ++dib_hit_count;
    } else { // to DECODE_BUFFER
      x.ready_time = current_time + (warmup ? duration{} : DECODE_LATENCY);
      ++decode_count;
    }
  }
  return progress;
}

long O3_CPU::decode_instruction()
{
  // The two buffers drain together in program order. The common width limits both, the decode width only the instructions from the DECODE_BUFFER.
  const auto width = std::min(DIB_INORDER_WIDTH, static_cast<long>(DISPATCH_BUFFER_SIZE - (decode_begin - dispatch_begin)));
  auto decode_bw = DECODE_WIDTH;
  long progress{0};
  for (; progress < width && decode_begin != ifetch_begin; ++progress, ++decode_begin) {
    auto& db_entry = instr_at(decode_begin);
    if (db_entry.ready_time > current_time)
      break;
    if (db_entry.decoded) {
      --dib_hit_count;
    } else {
      if (decode_bw == 0)
        break;
      --decode_bw;
      --decode_count;
      DIB.fill(db_entry.ip);

      // Resume fetch
      if (db_entry.branch_mispredicted) {
        // These branches detect the misprediction at decode
        if ((db_entry.branch == BRANCH_DIRECT_JUMP) || (db_entry.branch == BRANCH_DIRECT_CALL)
            || (((db_entry.branch == BRANCH_CONDITIONAL) || (db_entry.branch == BRANCH_OTHER)) && db_entry.branch_taken == db_entry.branch_prediction)) {
          // clear the branch_mispredicted bit so we don't attempt to resume fetch again at execute
          db_entry.branch_mispredicted = false;
          // pay misprediction penalty
          fetch_resume_time = current_time + BRANCH_MISPREDICT_PENALTY;
        }
      }

      if constexpr (champsim::debug_print) {
        fmt::print("[DECODE] do_decode instr_id: {} time: {}\n", db_entry.instr_id, current_time.time_since_epoch() / clock_period);
      }
    }
    // Add to dispatch
    db_entry.ready_time = current_time + (warmup ? duration{} : DISPATCH_LATENCY);
  }
  return progress;
}

long O3_CPU::dispatch_instruction()
{
  long progress{0};

  // dispatch DISPATCH_WIDTH instructions into the ROB
  while (progress < DISPATCH_WIDTH && dispatch_begin != decode_begin) {
    auto& instr = instr_at(dispatch_begin);
    if (instr.ready_time > current_time || rob_size() == ROB_SIZE || static_cast<std::size_t>(lq_free.count) < std::size(instr.source_memory)
        || std::size(instr.destination_memory) + std::size(SQ) > SQ_SIZE)
      break;
    ++dispatch_begin;
    do_memory_scheduling(instr);
    instr.ready_time = current_time + (warmup ? duration{} : SCHEDULING_LATENCY);
    ++progress;
  }

  return progress;
}

long O3_CPU::schedule_instruction()
{
  // The window counts instructions that are not executed. Their number among the scheduled instructions is known, so no scan is needed.
  long progress{0};
  for (auto search_bw = SCHEDULER_SIZE - num_unexecuted; search_bw > 0 && schedule_cursor != dispatch_begin; --search_bw, ++schedule_cursor, ++progress) {
    auto& instr = instr_at(schedule_cursor);
    if (instr.ready_time > current_time)
      break;
    unsigned long sources_to_allocate = 0;
    for (auto r : instr.source_registers)
      sources_to_allocate += !reg_allocator.isAllocated(r);
    if (reg_allocator.count_free_registers() < sources_to_allocate + std::size(instr.destination_registers))
      break;
    do_scheduling(instr);
  }
  num_unexecuted += progress;
  return progress;
}

void O3_CPU::do_scheduling(ooo_model_instr& instr)
{
  const auto slot = ring_slot(instr);
  // Mark register dependencies
  for (uint32_t j = 0; j < std::size(instr.source_registers); ++j) {
    // rename source register
    auto& src_reg = instr.source_registers[j];
    src_reg = reg_allocator.rename_src_register(src_reg);
    if (!reg_allocator.isValid(src_reg)) {
      instr.next_waiter[j] = reg_allocator.link_waiter(src_reg, slot * 4 + j);
      ++instr.num_reg_dependent;
    }
  }

  for (auto& dreg : instr.destination_registers) {
    // rename destination register
    dreg = reg_allocator.rename_dest_register(dreg, instr.instr_id);
  }

  instr.scheduled = true;
  if (instr.num_reg_dependent == 0)
    ready_instrs.insert(slot);
}

long O3_CPU::execute_instruction()
{
  auto exec_bw = EXEC_WIDTH;
  if (exec_bw > 0)
    ready_instrs.for_each_from(rob_begin, [&, this](uint64_t i) {
      ready_instrs.remove(i);
      do_execution(ring[i]);
      return --exec_bw > 0;
    });
  num_unexecuted -= EXEC_WIDTH - exec_bw;
  return EXEC_WIDTH - exec_bw;
}

void O3_CPU::do_execution(ooo_model_instr& instr)
{
  const auto finish_time = current_time + (warmup ? duration{} : EXEC_LATENCY);
  instr.executed = true;
  instr.ready_time = finish_time;

  // Mark LQ entries as ready to translate
  for (uint32_t j = 0; j < instr.num_lq_slots; ++j) {
    const auto q = instr.lq_slots[j];
    if (auto& lq = LQ[q]; !lq_free.contains(q) && lq.instr_id == instr.instr_id) {
      lq.ready_time = finish_time;
      if (lq.producer_id == std::numeric_limits<uint64_t>::max())
        lq_ready.insert(q);
    }
  }

  // Mark SQ entries as ready to translate
  for (std::size_t j = 0; j < std::size(instr.destination_memory); ++j)
    SQ[instr.sq_sequence - sq_front_sequence + j].ready_time = finish_time;

  if (instr.completed_mem_ops == instr.num_mem_ops())
    finished_instrs.insert(ring_slot(instr));

  if constexpr (champsim::debug_print) {
    fmt::print("[ROB] {} instr_id: {} ready_time: {}\n", __func__, instr.instr_id, instr.ready_time.time_since_epoch() / clock_period);
  }
}

void O3_CPU::do_memory_scheduling(ooo_model_instr& instr)
{
  // load
  for (auto smem : instr.source_memory) {
    // Check for forwarding: the youngest instruction that writes to the same address, and its first store if it has two
    LSQ_ENTRY* store = nullptr;
    if (sq_filter[filter_index(smem)] != 0) {
      for (auto i = std::size(SQ); i-- > 0;) {
        if (store != nullptr && SQ[i].instr_id != store->instr_id)
          break;
        if (SQ[i].virtual_address == smem)
          store = &SQ[i];
      }
    }
    if (store != nullptr && store->fetch_issued) { // Store already executed
      ++instr.completed_mem_ops;
      // ChampSim fills this slot and frees it at once, which print_deadlock() can show
      LQ[lq_free.first()].producer_id = std::numeric_limits<uint64_t>::max();
      continue;
    }

    const auto lq_slot = static_cast<uint16_t>(lq_free.first());
    assert(lq_slot < std::size(LQ));
    lq_free.remove(lq_slot);
    auto& lq_entry = LQ[lq_slot];
    lq_entry = LSQ_ENTRY{}; // add it to the load queue
    lq_entry.instr_id = instr.instr_id;
    lq_entry.virtual_address = smem;
    lq_entry.ip = instr.ip;
    lq_entry.asid = instr.asid;
    lq_entry.instr_slot = ring_slot(instr);
    instr.lq_slots[instr.num_lq_slots++] = lq_slot;

    if (store != nullptr) {
      assert(store->instr_id < instr.instr_id); // The found SQ entry is a prior store
      lq_entry.producer_id = store->instr_id;   // The load waits on the store to finish
      if (store->last_dependent == LSQ_ENTRY::NO_LINK)
        store->first_dependent = lq_slot;
      else
        LQ[store->last_dependent].next_dependent = lq_slot;
      store->last_dependent = lq_slot;

      if constexpr (champsim::debug_print) {
        fmt::print("[DISPATCH] {} instr_id: {} waits on: {}\n", __func__, instr.instr_id, store->instr_id);
      }
    }
  }

  // store
  instr.sq_sequence = sq_front_sequence + std::size(SQ);
  for (auto dmem : instr.destination_memory) {
    LSQ_ENTRY sq_entry{}; // add it to the store queue
    sq_entry.instr_id = instr.instr_id;
    sq_entry.virtual_address = dmem;
    sq_entry.ip = instr.ip;
    sq_entry.asid = instr.asid;
    sq_entry.instr_slot = ring_slot(instr);
    SQ.push_back(sq_entry);
    ++sq_filter[filter_index(dmem)];
  }

  if constexpr (champsim::debug_print) {
    fmt::print("[DISPATCH] {} instr_id: {} loads: {} stores: {} cycle: {}\n", __func__, instr.instr_id, std::size(instr.source_memory),
               std::size(instr.destination_memory), current_time.time_since_epoch() / clock_period);
  }
}

long O3_CPU::operate_lsq()
{
  auto store_bw = SQ_WIDTH;

  while (store_bw > 0 && sq_num_fetch_issued < std::size(SQ) && SQ[sq_num_fetch_issued].ready_time <= current_time) {
    auto& sq_entry = SQ[sq_num_fetch_issued];
    do_finish_store(sq_entry);
    sq_entry.fetch_issued = true;
    sq_entry.ready_time = current_time;
    ++sq_num_fetch_issued;
    --store_bw;
  }

  if (!SQ.empty()) {
    const auto complete_id = (rob_begin == dispatch_begin) ? std::numeric_limits<uint64_t>::max() : instr_at(rob_begin).instr_id;
    std::size_t num_completed = 0;
    while (store_bw > 0 && num_completed < std::size(SQ)) {
      const auto& x = SQ[num_completed];
      if (!(x.instr_id < complete_id && x.ready_time <= current_time))
        break;
      if (!do_complete_store(x)) {
        ++rejected_stores;
        break;
      }
      --sq_filter[filter_index(x.virtual_address)];
      ++num_completed;
      --store_bw;
    }
    if (num_completed > 0) {
      SQ.drop_front(num_completed);
      sq_front_sequence += num_completed;
      while (!sq_released_loads.empty() && sq_released_loads.front().store_sequence < sq_front_sequence) sq_released_loads.pop_front();
      sq_num_fetch_issued -= num_completed;
    }
  }

  auto load_bw = LQ_WIDTH;
  if (load_bw > 0)
    lq_ready.for_each_from(0, [&, this](uint64_t i) {
      auto& lq_entry = LQ[i];
      if (lq_entry.ready_time < current_time) {
        if (execute_load(lq_entry)) {
          --load_bw;
          lq_entry.fetch_issued = true;
          lq_ready.remove(i);
          lq_inflight.insert(i);
        } else {
          ++rejected_loads;
        }
      }
      return load_bw > 0;
    });

  return (SQ_WIDTH - store_bw) + (LQ_WIDTH - load_bw);
}

void O3_CPU::finish_mem_op(uint32_t slot)
{
  auto& x = ring[slot];
  ++x.completed_mem_ops;
  assert(x.completed_mem_ops <= x.num_mem_ops());
  if (x.executed && x.completed_mem_ops == x.num_mem_ops())
    finished_instrs.insert(slot);
}

void O3_CPU::do_finish_store(const LSQ_ENTRY& sq_entry)
{
  if constexpr (champsim::debug_print) {
    fmt::print("[SQ] {} instr_id: {} vaddr: {}\n", __func__, sq_entry.instr_id, sq_entry.virtual_address);
  }

  finish_mem_op(sq_entry.instr_slot);

  // Release dependent loads
  for (auto q = sq_entry.first_dependent; q != LSQ_ENTRY::NO_LINK; q = LQ[q].next_dependent) {
    assert(!lq_free.contains(q)); // LQ entry is still allocated
    assert(LQ[q].producer_id == sq_entry.instr_id);
    finish_mem_op(LQ[q].instr_slot);
    lq_free.insert(q);
    sq_released_loads.push_back({sq_front_sequence + static_cast<uint64_t>(&sq_entry - SQ.begin()), q});
  }
}

bool O3_CPU::do_complete_store(const LSQ_ENTRY& sq_entry)
{
  CacheBus::request_type data_packet;
  data_packet.v_address = sq_entry.virtual_address;
  data_packet.instr_id = sq_entry.instr_id;
  data_packet.ip = sq_entry.ip;

  if constexpr (champsim::debug_print) {
    fmt::print("[SQ] {} instr_id: {} vaddr: {}\n", __func__, data_packet.instr_id, data_packet.v_address);
  }

  return L1D_bus.issue_write(data_packet);
}

bool O3_CPU::execute_load(const LSQ_ENTRY& lq_entry)
{
  CacheBus::request_type data_packet;
  data_packet.v_address = lq_entry.virtual_address;
  data_packet.instr_id = lq_entry.instr_id;
  data_packet.ip = lq_entry.ip;

  if constexpr (champsim::debug_print) {
    fmt::print("[LQ] {} instr_id: {} vaddr: {}\n", __func__, data_packet.instr_id, data_packet.v_address);
  }

  return L1D_bus.issue_read(data_packet);
}

void O3_CPU::do_complete_execution(ooo_model_instr& instr)
{
  for (auto dreg : instr.destination_registers) {
    // mark physical register's data as valid
    reg_allocator.complete_dest_register(dreg);
    for (auto d = reg_allocator.take_waiters(dreg); d != RegisterAllocator::NO_LINK;) {
      auto& waiter = ring[d >> 2];
      if (--waiter.num_reg_dependent == 0)
        ready_instrs.insert(d >> 2);
      d = waiter.next_waiter[d & 3];
    }
  }

  instr.completed = true;

  if (instr.branch_mispredicted) {
    fetch_resume_time = current_time + BRANCH_MISPREDICT_PENALTY;
  }
}

long O3_CPU::complete_inflight_instruction()
{
  // update ROB entries with completed executions
  auto complete_bw = EXEC_WIDTH;
  if (complete_bw > 0)
    finished_instrs.for_each_from(rob_begin, [&, this](uint64_t i) {
      auto& x = ring[i];
      if (x.ready_time <= current_time) {
        finished_instrs.remove(i);
        do_complete_execution(x);
        --complete_bw;
      }
      return complete_bw > 0;
    });

  return EXEC_WIDTH - complete_bw;
}

long O3_CPU::handle_memory_return()
{
  long progress{0};

  auto& l1i_returned = L1I_bus.lower_level->returned;
  const auto owner = uint64_t{cpu};
  for (auto fetch_bw = FETCH_WIDTH, l1i_bw = L1I_BANDWIDTH; fetch_bw > 0 && l1i_bw > 0 && !l1i_returned.empty(); --l1i_bw) {
    auto& l1i_entry = l1i_returned.front();
    const auto b = block_of(l1i_entry.v_address);

    while (fetch_bw > 0 && l1i_entry.waiting != nullptr) {
      auto* a = l1i_entry.waiting;
      state_changed = true;
      if ((a->begin >> OWNER_SHIFT) != owner) { // instructions of another core
        l1i_entry.waiting = champsim::instr_range::release_one(a);
        continue;
      }
      const auto s = a->begin & ((uint64_t{1} << OWNER_SHIFT) - 1);
      if (s >= ifetch_begin && s < input_begin) { // still in the IFETCH_BUFFER
        if (auto& fetched = instr_at(s); block_of(fetched.ip) == b && fetched.fetch_issued) {
          fetched.fetch_completed = true;
          --fetch_bw;
          ++progress;

          if constexpr (champsim::debug_print) {
            fmt::print("[IFETCH] {} instr_id: {} fetch completed\n", __func__, fetched.instr_id);
          }
        }
      }
      if (++a->begin == a->end)
        l1i_entry.waiting = champsim::instr_range::release_one(a);
    }

    // remove this entry if we have serviced all of its instructions
    if (l1i_entry.waiting == nullptr) {
      l1i_returned.pop_front();
      ++progress;
    }
  }

  auto& l1d_returned = L1D_bus.lower_level->returned;
  if (const auto n = std::min(static_cast<std::size_t>(L1D_BANDWIDTH), std::size(l1d_returned)); n > 0) {
    for (std::size_t j = 0; j < n; ++j) {
      const auto b = block_of(l1d_returned[j].v_address);
      lq_inflight.for_each_from(0, [&, this](uint64_t i) {
        if (block_of(LQ[i].virtual_address) == b) {
          finish_mem_op(LQ[i].instr_slot);
          lq_inflight.remove(i);
          lq_free.insert(i);
          ++progress;
        }
        return true;
      });
      champsim::instr_range::release(l1d_returned[j].waiting);
      ++progress;
    }
    l1d_returned.drop_front(n);
  }

  return progress;
}

long O3_CPU::retire_rob()
{
  long retire_count{0};
  auto s = rob_begin;
  for (; retire_count < RETIRE_WIDTH && s != dispatch_begin && instr_at(s).completed; ++s, ++retire_count) {
    if constexpr (champsim::debug_print) {
      fmt::print("[ROB] retire_rob instr_id: {} is retired cycle: {}\n", instr_at(s).instr_id, current_time.time_since_epoch() / clock_period);
    }

    // commit register writes to backend RAT
    // and recycle the old physical registers
    for (auto dreg : instr_at(s).destination_registers)
      reg_allocator.retire_dest_register(dreg);
  }

  uint64_t cycles = static_cast<uint64_t>(current_time.time_since_epoch() / clock_period);
  if constexpr (listeners_use_retire_count_only) {
    handle_retire_count(std::make_index_sequence<std::tuple_size_v<decltype(listeners)>>{}, cpu, static_cast<uint64_t>(retire_count), cycles);
  } else {
    std::deque<ooo_model_instr> d;
    for (auto i = rob_begin; i != s; ++i)
      d.push_back(instr_at(i));
    auto retire_begin = std::cbegin(d), retire_end = std::cend(d);
    handle_event<Event::RETIRE>(cpu, retire_begin, retire_end, cycles);
  }

  num_retired += retire_count;
  rob_begin = s;

  return retire_count;
}

void O3_CPU::impl_initialize_branch_predictor() const
{
  for (auto* bp : branch_module_pimpl)
    bp->initialize_branch_predictor();
}

void O3_CPU::impl_last_branch_result(champsim::address ip, champsim::address target, bool taken, uint8_t branch_type) const
{
  for (auto* bp : branch_module_pimpl)
    bp->last_branch_result(ip, target, taken, branch_type);
}

bool O3_CPU::impl_predict_branch(champsim::address ip, champsim::address predicted_target, bool always_taken, uint8_t branch_type) const
{
  bool predicted = false;
  for (auto* bp : branch_module_pimpl)
    predicted |= bp->predict_branch(ip, predicted_target, always_taken, branch_type);
  return predicted;
}

void O3_CPU::impl_initialize_btb() const
{
  for (auto* btb : btb_module_pimpl)
    btb->initialize_btb();
}

void O3_CPU::impl_update_btb(champsim::address ip, champsim::address predicted_target, bool taken, uint8_t branch_type) const
{
  for (auto* btb : btb_module_pimpl)
    btb->update_btb(ip, predicted_target, taken, branch_type);
}

std::pair<champsim::address, bool> O3_CPU::impl_btb_prediction(champsim::address ip, uint8_t branch_type) const
{
  std::pair<champsim::address, bool> predict_pair{};
  for (auto* btb : btb_module_pimpl)
    predict_pair = btb->btb_prediction(ip, branch_type);
  return predict_pair;
}

// LCOV_EXCL_START Exclude the following function from LCOV
void O3_CPU::print_deadlock()
{
  fmt::print("DEADLOCK! CPU {} cycle {}\n", cpu, current_time.time_since_epoch() / clock_period);

  auto collect = [this](uint64_t a, uint64_t b, bool only_undecoded = false) {
    std::vector<ooo_model_instr> r;
    for (; a != b; ++a)
      if (!only_undecoded || !instr_at(a).decoded)
        r.push_back(instr_at(a));
    return r;
  };
  auto instr_pack = [period = clock_period, this](const auto& entry) {
    return std::tuple{entry.instr_id,
                      entry.fetch_issued,
                      entry.fetch_completed,
                      entry.scheduled,
                      entry.executed,
                      entry.completed,
                      reg_allocator.count_reg_dependencies(entry),
                      entry.num_mem_ops() - entry.completed_mem_ops,
                      entry.ready_time.time_since_epoch() / period};
  };
  std::string_view instr_fmt{
      "instr_id: {} fetch_issued: {} fetch_completed: {} scheduled: {} executed: {} completed: {} num_reg_dependent: {} num_mem_ops: {} event: {}"};
  champsim::range_print_deadlock(collect(ifetch_begin, input_begin), "cpu" + std::to_string(cpu) + "_IFETCH", instr_fmt, instr_pack);
  champsim::range_print_deadlock(collect(decode_begin, ifetch_begin, true), "cpu" + std::to_string(cpu) + "_DECODE", instr_fmt, instr_pack);
  champsim::range_print_deadlock(collect(dispatch_begin, decode_begin), "cpu" + std::to_string(cpu) + "_DISPATCH", instr_fmt, instr_pack);
  champsim::range_print_deadlock(collect(rob_begin, dispatch_begin), "cpu" + std::to_string(cpu) + "_ROB", instr_fmt, instr_pack);

  // print occupied physical registers
  reg_allocator.print_deadlock();

  // print LQ entry
  std::vector<std::optional<LSQ_ENTRY>> lq(std::size(LQ));
  for (std::size_t i = 0; i < std::size(LQ); ++i)
    if (!lq_free.contains(i))
      lq[i] = LQ[i];
  auto lq_pack = [period = clock_period](const auto& entry) {
    std::string depend_id{"-"};
    if (entry->producer_id != std::numeric_limits<uint64_t>::max()) {
      depend_id = std::to_string(entry->producer_id);
    }
    return std::tuple{entry->instr_id, entry->virtual_address, entry->fetch_issued, entry->ready_time.time_since_epoch() / period, depend_id};
  };
  std::string_view lq_fmt{"instr_id: {} address: {} fetch_issued: {} event_cycle: {} waits on {}"};

  // called once for each entry, in the order of the SQ
  auto sq_pack = [period = clock_period, this, store_sequence = sq_front_sequence](const auto& entry) mutable {
    std::vector<uint64_t> depend_ids;
    if (!entry.fetch_issued)
      for (auto q = entry.first_dependent; q != LSQ_ENTRY::NO_LINK; q = LQ[q].next_dependent)
        depend_ids.push_back(LQ[q].producer_id);
    else
      for (const auto& x : sq_released_loads)
        if (x.store_sequence == store_sequence)
          depend_ids.push_back(LQ[x.lq_slot].producer_id);
    ++store_sequence;
    return std::tuple{entry.instr_id, entry.virtual_address, entry.fetch_issued, entry.ready_time.time_since_epoch() / period, depend_ids};
  };
  std::string_view sq_fmt{"instr_id: {} address: {} fetch_issued: {} event_cycle: {} LQ waiting: {}"};
  champsim::range_print_deadlock(lq, "cpu" + std::to_string(cpu) + "_LQ", lq_fmt, lq_pack);
  champsim::range_print_deadlock(SQ, "cpu" + std::to_string(cpu) + "_SQ", sq_fmt, sq_pack);
}
// LCOV_EXCL_STOP

bool CacheBus::issue_read(request_type& data_packet)
{
  data_packet.address = data_packet.v_address;
  data_packet.is_translated = false;
  data_packet.cpu = cpu;
  data_packet.type = access_type::LOAD;

  return lower_level->add_rq(data_packet);
}

bool CacheBus::issue_write(request_type& data_packet)
{
  data_packet.address = data_packet.v_address;
  data_packet.is_translated = false;
  data_packet.cpu = cpu;
  data_packet.type = access_type::WRITE;
  data_packet.response_requested = false;

  return lower_level->add_wq(data_packet);
}

champsim::modules::core_module::register_module<O3_CPU> default_cpu_module("DEFAULT_CORE");