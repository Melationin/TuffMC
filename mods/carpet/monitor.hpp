#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <map>
#include <string_view>
#include <utility>
#include <chrono>
#include <string>

namespace tuff::carpet {
inline std::string commandLog = "true";
inline std::string commandProfile = "true";
inline std::string commandSpawn = "ops";
inline std::string defaultLoggers = "none";

namespace monitor {
// Packet hooks run on IO threads. The HUD snapshot and delivery run on the
// simulation thread, with no network dependency in tuff_core.
inline std::atomic<std::uint64_t> packetsIn{}, packetsOut{};
inline void packetIn() { packetsIn.fetch_add(1, std::memory_order_relaxed); }
inline void packetOut() { packetsOut.fetch_add(1, std::memory_order_relaxed); }

// Optional join hook for exact defaultLoggers timing. First command or HUD
// refresh also initializes subscriptions for hosts without a login callback.
void loggerConnected(std::string_view name);
void loggerDisconnected(std::string_view name);

inline std::map<std::string, std::string> pendingHud;
template <class Send> void flushHud(Send send) {
  if (pendingHud.empty())
    return;
  auto updates = std::exchange(pendingHud, {});
  for (const auto &[player, footer] : updates)
    send(std::string_view(player), std::string_view(footer));
}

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
