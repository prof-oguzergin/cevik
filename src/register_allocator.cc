// Modified for Cevik. See CEVIK.md.
#include "register_allocator.h"

#include <cassert>

RegisterAllocator::RegisterAllocator(size_t num_physical_registers)
    : free_ring(num_physical_registers), free_count(num_physical_registers), physical_register_file(num_physical_registers, {0, 0, false, false}),
      waiters(num_physical_registers, NO_LINK)
{
  assert(num_physical_registers <= static_cast<size_t>(std::numeric_limits<PHYSICAL_REGISTER_ID>::max()));
  for (size_t i = 0; i < num_physical_registers; ++i)
    free_ring[i] = static_cast<PHYSICAL_REGISTER_ID>(i);
  frontend_RAT.fill(-1); // default value for no mapping
  backend_RAT.fill(-1);
}

int RegisterAllocator::count_reg_dependencies(const ooo_model_instr& instr) const
{
  return static_cast<int>(std::count_if(std::begin(instr.source_registers), std::end(instr.source_registers), [this](auto reg) { return !isValid(reg); }));
}

void RegisterAllocator::reset_frontend_RAT()
{
  std::copy(std::begin(backend_RAT), std::end(backend_RAT), std::begin(frontend_RAT));
  // once wrong path is implemented:
  // find registers allocated by wrong-path instructions and free them
}

void RegisterAllocator::print_deadlock()
{
  fmt::print("Frontend Register Allocation Table        Backend Register Allocation Table\n");
  for (size_t i = 0; i < frontend_RAT.size(); ++i) {
    fmt::print("Arch reg: {:3}    Phys reg: {:3}            Arch reg: {:3}    Phys reg: {:3}\n", i, frontend_RAT[i], i, backend_RAT[i]);
  }

  if (count_free_registers() == 0) {
    fmt::print("\n**WARNING!! WARNING!!** THE PHYSICAL REGISTER FILE IS COMPLETELY OCCUPIED.\n");
    fmt::print("It is extremely likely your register file size is too small.\n");
  }

  fmt::print("\nPhysical Register File\n");
  for (size_t i = 0; i < physical_register_file.size(); ++i) {
    fmt::print("Phys reg: {:3}\t Arch reg: {:3}\t Producer: {}\t Valid: {}\t Busy: {}\n", static_cast<int>(i),
               static_cast<int>(physical_register_file.at(i).arch_reg_index), physical_register_file.at(i).producing_instruction_id,
               physical_register_file.at(i).valid, physical_register_file.at(i).busy);
  }
  fmt::print("\n");
}
