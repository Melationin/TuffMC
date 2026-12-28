#pragma once
#include <array>
#include <chrono>
#include <string>

namespace tuff::carpet {
inline std::string commandLog = "true";
inline std::string commandProfile = "true";
inline std::string commandSpawn = "ops";
inline std::string defaultLoggers = "none";

namespace monitor {
enum Phase { Blocks, Fluids, Chunks, Entities, BlockEntities, PhaseCount };

// Profiling runs on the server thread, summing all dimensions per server tick.
inline thread_local bool measuring = false;
inline thread_local std::array<double, PhaseCount> phaseMs{};
class PhaseTimer {
  using Clock = std::chrono::steady_clock;
  Phase phase;
  bool active = measuring;
  Clock::time_point start;

public:
  explicit PhaseTimer(Phase p) : phase(p) {
    if (active)
      start = Clock::now();
  }
  ~PhaseTimer() {
    if (active)
      phaseMs[phase] += std::chrono::duration<double, std::milli>(
                            Clock::now() - start).count();
  }
};
} // namespace monitor
} // namespace tuff::carpet
