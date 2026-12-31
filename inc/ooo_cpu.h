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

#ifndef OOO_CPU_H
#define OOO_CPU_H

#ifdef CHAMPSIM_MODULE
#define SET_ASIDE_CHAMPSIM_MODULE
#undef CHAMPSIM_MODULE
#endif

#include <array>
#include <limits>
#include <string>
#include <vector>

#include "bandwidth.h"
#include "champsim.h"
#include "channel.h"
#include "core_stats.h"
#include "flat_queue.h"
#include "instruction.h"
#include "modules.h"
#include "operable.h"
#include "register_allocator.h"
#include "tracereader.h"
#include "util/to_underlying.h"

class CACHE;
class CacheBus
{
  using channel_type = champsim::channel;
  using request_type = typename channel_type::request_type;
  using response_type = typename channel_type::response_type;

  channel_type* lower_level;
  uint32_t cpu;

  friend class O3_CPU;

public:
  CacheBus(uint32_t cpu_idx, champsim::modules::channel_module* ll) : lower_level(champsim::channel::from_module(ll)), cpu(cpu_idx) {}
  bool issue_read(request_type& packet);
  bool issue_write(request_type& packet);
};

struct LSQ_ENTRY {
  static constexpr uint16_t NO_LINK = std::numeric_limits<uint16_t>::max();

  uint64_t instr_id = 0;
  champsim::address virtual_address{};
  champsim::address ip{};
  champsim::chrono::clock::time_point ready_time{champsim::chrono::clock::time_point::max()};
  uint64_t producer_id = std::numeric_limits<uint64_t>::max();

  uint32_t instr_slot = 0; // its position in the ring
  // store: list of the loads that wait for it (LQ slots); load: next entry of that list
  uint16_t first_dependent = NO_LINK, last_dependent = NO_LINK, next_dependent = NO_LINK;
  std::array<uint8_t, 2> asid = {std::numeric_limits<uint8_t>::max(), std::numeric_limits<uint8_t>::max()};
  bool fetch_issued = false;
};

// cpu
class O3_CPU final : public champsim::modules::core_module
{
public:
  using time_point = champsim::chrono::clock::time_point;
  using duration = champsim::chrono::clock::duration;
  uint32_t cpu = 0;

  // cycle
  time_point begin_phase_time{};
  long long begin_phase_instr = 0;
  time_point finish_phase_time{};
  long long finish_phase_instr = 0;
  time_point last_heartbeat_time{};
  long long last_heartbeat_instr = 0;

  // instruction
  long long num_retired = 0;

  bool show_heartbeat = true;

  using stats_type = cpu_stats;

  stats_type roi_stats{}, sim_stats{};

  // Decoded instruction buffer with the behavior of lru_table. The tags are contiguous, and the entry that was used last is tried first.
  struct dib_type {
    std::size_t num_sets, num_ways;
    unsigned index_shift;
    uint64_t access_count = 0;
    std::vector<uint64_t> last_used, tags;
    std::size_t last_slot = 0;
    dib_type(std::size_t s, std::size_t w, unsigned shift) : num_sets(s), num_ways(w), index_shift(shift), last_used(s * w), tags(s * w) {}
    bool find(uint64_t tag)
    {
      if (tags.empty()) return false;
      if (last_used[last_slot] > 0 && tags[last_slot] == tag) return true;
      const auto base = (tag % num_sets) * num_ways;
      for (std::size_t i = base; i < base + num_ways; ++i)
        if (tags[i] == tag && last_used[i] > 0) {
          last_slot = i;
          return true;
        }
      return false;
    }
    bool check_hit(champsim::address ip)
    {
      if (!find(ip.to<uint64_t>() >> index_shift)) return false;
      last_used[last_slot] = ++access_count;
      return true;
    }
    void fill(champsim::address ip)
    {
      if (tags.empty()) return;
      const auto tag = ip.to<uint64_t>() >> index_shift;
      if (!find(tag)) {
        const auto base = (tag % num_sets) * num_ways;
        last_slot = base;
        for (std::size_t i = base + 1; i < base + num_ways; ++i)
          if (last_used[i] < last_used[last_slot]) last_slot = i;
        tags[last_slot] = tag;
      }
      last_used[last_slot] = ++access_count;
    }
  };
  dib_type DIB;

  // Constants
  const std::size_t IFETCH_BUFFER_SIZE, DISPATCH_BUFFER_SIZE, DECODE_BUFFER_SIZE, REGISTER_FILE_SIZE, ROB_SIZE, SQ_SIZE, DIB_HIT_BUFFER_SIZE;
  long FETCH_WIDTH, DECODE_WIDTH, DISPATCH_WIDTH, SCHEDULER_SIZE, EXEC_WIDTH, DIB_INORDER_WIDTH;
  long LQ_WIDTH, SQ_WIDTH;
  long RETIRE_WIDTH;
  duration BRANCH_MISPREDICT_PENALTY;
  duration DISPATCH_LATENCY;
  duration DECODE_LATENCY;
  duration SCHEDULING_LATENCY;
  duration EXEC_LATENCY;
  duration DIB_HIT_LATENCY;

  long L1I_BANDWIDTH, L1D_BANDWIDTH;
  const long IN_QUEUE_SIZE;

  // All instructions are in one ring. The stages fill and drain in program order, so each stage is an interval between two cursors. An instruction
  // enters the next stage when a cursor moves past it, and its record is never copied:
  //   [rob_begin, dispatch_begin)    ROB
  //   [dispatch_begin, decode_begin) DISPATCH
  //   [decode_begin, ifetch_begin)   DIB_HIT and DECODE, told apart by the decoded bit
  //   [ifetch_begin, input_begin)    IFETCH
  //   [input_begin, input_end)       input queue
  std::vector<ooo_model_instr> ring;
  uint64_t ring_mask;
  uint64_t rob_begin = 0, dispatch_begin = 0, decode_begin = 0, ifetch_begin = 0, input_begin = 0, input_end = 0;
  uint64_t schedule_cursor = 0; // first instruction that is not scheduled
  uint64_t dib_cursor = 0;      // first instruction that was not looked up in the DIB
  uint64_t fetch_cursor = 0;    // for all instructions before this one, the fetch has been issued or completed
  std::size_t dib_hit_count = 0, decode_count = 0;

  ooo_model_instr& instr_at(uint64_t s) { return ring[s & ring_mask]; }
  uint32_t ring_slot(const ooo_model_instr& x) const { return static_cast<uint32_t>(&x - ring.data()); }
  std::size_t rob_size() const { return dispatch_begin - rob_begin; }
  unsigned block_shift;
  uint64_t block_of(champsim::address a) const { return a.to<uint64_t>() >> block_shift; }

  long num_unexecuted = 0;                             // number of instructions that are scheduled but not executed
  champsim::ring_bitmap ready_instrs, finished_instrs; // can execute; executed and all memory operations finished

  std::vector<LSQ_ENTRY> LQ;
  champsim::ring_bitmap lq_free, lq_ready, lq_inflight; // free; waits to be sent; waits for data
  champsim::flat_queue<LSQ_ENTRY> SQ;
  struct released_load { uint64_t store_sequence; uint16_t lq_slot; };
  // LQ slots released by stores that have finished but are still in the SQ; read only by print_deadlock()
  champsim::flat_queue<released_load> sq_released_loads;
  uint64_t sq_front_sequence = 0;           // sequence number of SQ.front()
  std::size_t sq_num_fetch_issued = 0;      // number of entries at the front with fetch_issued set
  std::array<uint16_t, 256> sq_filter = {}; // number of SQ entries for each hash of the address
  static std::size_t filter_index(champsim::address x) { const auto a = x.to<uint64_t>(); return ((a >> 3) ^ (a >> 11)) & 255; }

  RegisterAllocator reg_allocator{REGISTER_FILE_SIZE};

  // branch
  time_point fetch_resume_time{};

  CacheBus L1I_bus, L1D_bus;
  champsim::modules::cache_module* l1i;

  // sleep
  bool may_sleep = false;
  uint64_t rejected_fetches = 0, rejected_loads = 0, rejected_stores = 0;
  void add_sleep_counters(long n) final;
  void compute_wake_time();
  std::string shadow_name() const final { return "CPU " + std::to_string(cpu); }

  // branch prediction
  bool predict_branches_only = false; // the predictors are called only for branches
  struct branch_guess {
    champsim::address target{};
    bool taken = false;
  };
  branch_guess query_predictors(const ooo_model_instr& x);
  void train_predictors(const ooo_model_instr& x);

  void initialize() final;
  long operate() final;
  void begin_phase() final;
  void end_phase(unsigned cpu) final;

  void push_instruction(ooo_model_instr instr) final;
  std::size_t instructions_requested() final;
  bool fill_from_trace(champsim::tracereader& trace) final
  {
    if (static_cast<long>(input_end - input_begin) < IN_QUEUE_SIZE) {
      const auto old_end = input_end;
      input_end = trace.fill(ring.data(), ring_mask, input_end, input_begin + static_cast<uint64_t>(IN_QUEUE_SIZE));
      if (input_end != old_end) wake_time = {};
    }
    return trace.eof();
  }
  void initialize_instruction();
  long check_dib();
  long fetch_instruction();
  long promote_to_decode();
  long decode_instruction();
  long dispatch_instruction();
  long schedule_instruction();
  long execute_instruction();
  long operate_lsq();
  long complete_inflight_instruction();
  long handle_memory_return();
  long retire_rob();

  bool do_init_instruction(ooo_model_instr& instr);
  bool do_predict_branch(ooo_model_instr& instr);
  void do_check_dib(ooo_model_instr& instr);
  bool do_fetch_instruction(uint64_t begin, uint64_t end);
  void do_scheduling(ooo_model_instr& instr);
  void do_execution(ooo_model_instr& instr);
  void do_memory_scheduling(ooo_model_instr& instr);
  void do_complete_execution(ooo_model_instr& instr);

  void finish_mem_op(uint32_t slot);
  void do_finish_store(const LSQ_ENTRY& sq_entry);
  bool do_complete_store(const LSQ_ENTRY& sq_entry);
  bool execute_load(const LSQ_ENTRY& lq_entry);

  [[nodiscard]] auto roi_instr() const { return roi_stats.instrs(); }
  [[nodiscard]] auto roi_cycle() const { return roi_stats.cycles(); }
  [[nodiscard]] uint64_t sim_instr() const final { return num_retired - begin_phase_instr; }
  [[nodiscard]] uint64_t sim_cycle() const final { return (current_time.time_since_epoch() / clock_period) - sim_stats.begin_cycles; }
  uint8_t get_cpu_num() const final { return static_cast<uint8_t>(cpu); }
  stats_type get_sim_stats() const final { return sim_stats; }
  stats_type get_roi_stats() const final { return roi_stats; }

  void quiet(bool enable) final { show_heartbeat = !enable; }

  void print_deadlock() final;

  std::vector<champsim::modules::branch_predictor*> branch_module_pimpl;
  std::vector<champsim::modules::btb*> btb_module_pimpl;

  // NOLINTBEGIN(readability-make-member-function-const): legacy modules use non-const hooks
  void impl_initialize_branch_predictor() const;
  void impl_last_branch_result(champsim::address ip, champsim::address target, bool taken, uint8_t branch_type) const;
  [[nodiscard]] bool impl_predict_branch(champsim::address ip, champsim::address predicted_target, bool always_taken, uint8_t branch_type) const;

  void impl_initialize_btb() const;
  void impl_update_btb(champsim::address ip, champsim::address predicted_target, bool taken, uint8_t branch_type) const;
  [[nodiscard]] std::pair<champsim::address, bool> impl_btb_prediction(champsim::address ip, uint8_t branch_type) const;
  // NOLINTEND(readability-make-member-function-const)

  virtual ~O3_CPU() noexcept = default;

  explicit O3_CPU(champsim::modules::ModuleBuilder builder);
};

#ifdef SET_ASIDE_CHAMPSIM_MODULE
#undef SET_ASIDE_CHAMPSIM_MODULE
#define CHAMPSIM_MODULE
#endif

#endif
