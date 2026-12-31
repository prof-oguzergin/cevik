// Modified for Cevik. See CEVIK.md.
#include <array>
#include <cassert>
#include <cstdint>
#include <limits>
#include <vector>

#ifndef REG_ALLOC_H
#define REG_ALLOC_H

#include "instruction.h"

struct physical_register {
  uint16_t arch_reg_index;
  uint64_t producing_instruction_id;
  bool valid; // has the producing instruction committed yet?
  bool busy;  // is this register in use anywhere in the pipeline?
};

class RegisterAllocator
{
private:
  std::array<PHYSICAL_REGISTER_ID, std::numeric_limits<uint8_t>::max() + 1> frontend_RAT, backend_RAT;
  std::vector<PHYSICAL_REGISTER_ID> free_ring; // ring of the free registers (first in, first out)
  std::size_t free_head = 0, free_count = 0;
  std::vector<physical_register> physical_register_file;
  std::vector<uint32_t> waiters; // for each register, the head of the list of instructions that wait for it (ring slot * 4 + source index)

  PHYSICAL_REGISTER_ID take_free()
  {
    const auto r = free_ring[free_head];
    if (++free_head == free_ring.size()) free_head = 0;
    --free_count;
    return r;
  }

public:
  static constexpr uint32_t NO_LINK = std::numeric_limits<uint32_t>::max();
  RegisterAllocator(size_t num_physical_registers);
  PHYSICAL_REGISTER_ID rename_dest_register(int16_t reg, champsim::program_ordered<ooo_model_instr>::id_type producer_id)
  {
    assert(free_count > 0);
    const auto phys_reg = take_free();
    frontend_RAT[static_cast<std::size_t>(reg)] = phys_reg;
    physical_register_file[static_cast<std::size_t>(phys_reg)] = {static_cast<uint16_t>(reg), producer_id, false, true}; // arch_reg_index, valid, busy
    return phys_reg;
  }
  PHYSICAL_REGISTER_ID rename_src_register(int16_t reg)
  {
    auto phys = frontend_RAT[static_cast<std::size_t>(reg)];
    if (phys < 0) {
      // allocate the register if it hasn't yet been mapped (common due to the traces being slices in the middle of a program)
      phys = take_free();
      frontend_RAT[static_cast<std::size_t>(reg)] = phys;
      backend_RAT[static_cast<std::size_t>(reg)] = phys; // we assume this register's last write has been committed
      physical_register_file[static_cast<std::size_t>(phys)] = {static_cast<uint16_t>(reg), 0, true, true};
    }
    return phys;
  }
  void complete_dest_register(PHYSICAL_REGISTER_ID physreg) { physical_register_file[static_cast<std::size_t>(physreg)].valid = true; }
  // Adds the node to the list of the register and returns the previous head
  uint32_t link_waiter(PHYSICAL_REGISTER_ID physreg, uint32_t node) { return std::exchange(waiters[static_cast<std::size_t>(physreg)], node); }
  uint32_t take_waiters(PHYSICAL_REGISTER_ID physreg) { return std::exchange(waiters[static_cast<std::size_t>(physreg)], NO_LINK); }
  void retire_dest_register(PHYSICAL_REGISTER_ID physreg)
  {
    // grab the arch reg index, find old phys reg in backend RAT; free the old phys reg
    const auto arch_reg = physical_register_file[static_cast<std::size_t>(physreg)].arch_reg_index;
    if (const auto old_phys_reg = std::exchange(backend_RAT[arch_reg], physreg); old_phys_reg != -1)
      free_register(old_phys_reg);
  }
  void free_register(PHYSICAL_REGISTER_ID physreg)
  {
    physical_register_file[static_cast<std::size_t>(physreg)] = {255, 0, false, false}; // arch_reg_index, producing_inst_id, valid, busy
    auto i = free_head + free_count++;
    if (i >= free_ring.size()) i -= free_ring.size();
    free_ring[i] = physreg;
  }
  bool isValid(PHYSICAL_REGISTER_ID physreg) const
  {
    if (physreg < 0 || static_cast<size_t>(physreg) >= physical_register_file.size())
      return false;
    return physical_register_file[static_cast<std::size_t>(physreg)].valid;
  }
  bool isAllocated(PHYSICAL_REGISTER_ID archreg) const { return frontend_RAT[static_cast<std::size_t>(archreg)] != -1; }
  unsigned long count_free_registers() const { return free_count; }
  int count_reg_dependencies(const ooo_model_instr& instr) const;
  void reset_frontend_RAT();
  void print_deadlock();
};
#endif
