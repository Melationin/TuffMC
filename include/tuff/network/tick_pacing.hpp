#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>

namespace tuff::net {

/// Aligns with 26.1 `MinecraftServer.runServer` (`MinecraftServer.java:219-222, 760-789`):
/// maintains an absolute `nextTick` deadline so ticks that exceed the target MSPT
/// accumulate catch-up debt and run back-to-back on subsequent fast ticks to keep
/// an average 20 TPS (or configured `/tick rate`). Only skips ahead when falling
/// behind by more than `1s + 20 * tickNanos` AND at least `10s + 100 * tickNanos`
/// has elapsed since the previous overload skip, preserving the sub-tick remainder.
struct TickPacingStep {
  bool overloaded = false;
  std::int64_t behindMs = 0;
  std::int64_t behindTicks = 0;
};

class TickPacingClock {
public:
  using Clock = std::chrono::steady_clock;
  using TimePoint = Clock::time_point;
  using Duration = std::chrono::nanoseconds;

  static constexpr Duration kOverloadedThreshold = std::chrono::seconds(1);
  static constexpr std::int64_t kOverloadedTicksThreshold = 20;
  static constexpr Duration kOverloadedWarningInterval = std::chrono::seconds(10);
  static constexpr std::int64_t kOverloadedTicksWarningInterval = 100;

  explicit TickPacingClock(TimePoint initialNextTick) noexcept
      : nextTick_(initialNextTick) {}

  TimePoint nextTick() const noexcept { return nextTick_; }
  TimePoint lastOverloadWarning() const noexcept { return lastOverloadWarning_; }

  bool isTickDue(TimePoint now) const noexcept { return now >= nextTick_; }

  void onSprintTick(TimePoint now) noexcept {
    nextTick_ = now;
    lastOverloadWarning_ = now;
  }

  TickPacingStep onNormalTickStart(TimePoint now, Duration tickNanos) noexcept {
    TickPacingStep step;
    if (tickNanos.count() > 0) {
      const Duration behind =
          std::chrono::duration_cast<Duration>(now - nextTick_);
      const Duration overloadLimit =
          kOverloadedThreshold + kOverloadedTicksThreshold * tickNanos;
      const Duration warningCooldown =
          kOverloadedWarningInterval + kOverloadedTicksWarningInterval * tickNanos;
      if (behind > overloadLimit &&
          std::chrono::duration_cast<Duration>(nextTick_ - lastOverloadWarning_) >=
              warningCooldown) {
        step.overloaded = true;
        step.behindTicks = behind / tickNanos;
        step.behindMs =
            std::chrono::duration_cast<std::chrono::milliseconds>(behind).count();
        nextTick_ += step.behindTicks * tickNanos;
        lastOverloadWarning_ = nextTick_;
      }
      nextTick_ += tickNanos;
    }
    return step;
  }

  void onTickRateChanged(TimePoint now, Duration targetInterval) noexcept {
    if (nextTick_ - now > targetInterval)
      nextTick_ = now + targetInterval;
  }

  int pollTimeoutMs(TimePoint now, bool sprinting,
                    std::int64_t maxWaitMs = 5) const noexcept {
    if (sprinting || now >= nextTick_)
      return 0;
    const auto remainingMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(nextTick_ - now)
            .count();
    return static_cast<int>(std::clamp<std::int64_t>(remainingMs, 0, maxWaitMs));
  }

private:
  TimePoint nextTick_;
  // MinecraftServer leaves this at zero until the first skip or sprint.
  TimePoint lastOverloadWarning_{};
};

} // namespace tuff::net
