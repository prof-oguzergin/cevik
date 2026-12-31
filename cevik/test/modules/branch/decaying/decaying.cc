// Test module: a branch predictor whose counters are halved every 2000 cycles. It depends on the simulated time.
#include <algorithm>
#include <array>

#include "modules.h"

struct decaying : champsim::modules::branch_predictor {
  champsim::modules::core_module* core;
  std::array<int, 4096> table{};
  uint64_t last_period = 0;

  explicit decaying(champsim::modules::ModuleBuilder b) : core(b.get_parent<champsim::modules::core_module>()) {}

  static std::size_t index(champsim::address ip) { return (ip.to<uint64_t>() >> 2) % 4096; }

  void initialize_branch_predictor() override {}
  bool predict_branch(champsim::address ip, champsim::address, bool, uint8_t) override { return table[index(ip)] >= 0; }
  void last_branch_result(champsim::address ip, champsim::address, bool taken, uint8_t) override
  {
    if (const auto period = core->sim_cycle() / 2000; period != last_period) {
      last_period = period;
      for (auto& x : table)
        x /= 2;
    }
    auto& x = table[index(ip)];
    x = std::clamp(x + (taken ? 1 : -1), -8, 8);
  }
};

static champsim::modules::branch_predictor::register_module<decaying> reg("decaying");
