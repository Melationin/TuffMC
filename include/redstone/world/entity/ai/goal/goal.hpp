#pragma once
/// @file goal.hpp
/// @brief 26.1 AI 目标基类 `Goal` 与优先级包装器 `WrappedGoal`。
///
/// 源码对照：`net.minecraft.world.entity.ai.goal.Goal` 与
/// `net.minecraft.world.entity.ai.goal.WrappedGoal`。
/// 由于本仓库中 `Entity` 不持有 `World *` 成员，需要访问世界状态的目标方法
/// 显式接收 `World &`（与 `Entity::tick(World &)` 约定一致）。

#include <cstdint>
#include <memory>

namespace redstone {

class World;

/// AI 目标抽象基类，对应原版 26.1 `net.minecraft.world.entity.ai.goal.Goal`。
class Goal {
public:
  /// 目标互斥控制标志位（对应 `Goal.Flag`）。
  enum class Flag : std::uint8_t {
    Move = 1 << 0,
    Look = 1 << 1,
    Jump = 1 << 2,
    Target = 1 << 3,
  };

  /// 控制标志位掩码类型。
  using GoalFlags = std::uint8_t;

  virtual ~Goal() = default;

  virtual bool canUse(World &world) = 0;

  virtual bool canContinueToUse(World &world) { return canUse(world); }

  virtual bool isInterruptable() const { return true; }

  virtual void start(World &world) { (void)world; }

  virtual void stop(World &world) { (void)world; }

  virtual bool requiresUpdateEveryTick() const { return false; }

  virtual void tick(World &world) { (void)world; }

  GoalFlags getFlags() const noexcept { return flags_; }

  void setFlags(GoalFlags flags) noexcept { flags_ = flags; }

  void setFlags(Flag flag) noexcept { flags_ = static_cast<GoalFlags>(flag); }

  bool hasFlag(Flag flag) const noexcept {
    return (flags_ & static_cast<GoalFlags>(flag)) != 0;
  }

  /// 对应原版 `Goal.adjustedTickDelay`：`positiveCeilDiv(ticks, 2)`。
  /// 注：原版非静态版本在 `requiresUpdateEveryTick()` 为真时返回原值 `ticks`；
  /// 这里按 C++ 接口契约提供静态版本，并另附 `effectiveTickDelay(int)`。
  static constexpr int adjustedTickDelay(int ticks) noexcept {
    return reducedTickDelay(ticks);
  }

  /// 对应原版 `Goal.reducedTickDelay`：`Mth.positiveCeilDiv(ticks, 2)`。
  static constexpr int reducedTickDelay(int ticks) noexcept {
    return ticks >= 0 ? (ticks + 1) / 2 : ticks / 2;
  }

  int effectiveTickDelay(int ticks) const {
    return requiresUpdateEveryTick() ? ticks : reducedTickDelay(ticks);
  }

private:
  GoalFlags flags_ = 0;
};

using GoalFlags = Goal::GoalFlags;

constexpr GoalFlags toGoalFlags(Goal::Flag flag) noexcept {
  return static_cast<GoalFlags>(flag);
}

constexpr GoalFlags operator|(Goal::Flag lhs, Goal::Flag rhs) noexcept {
  return static_cast<GoalFlags>(static_cast<GoalFlags>(lhs) |
                                static_cast<GoalFlags>(rhs));
}

constexpr GoalFlags operator|(GoalFlags lhs, Goal::Flag rhs) noexcept {
  return static_cast<GoalFlags>(lhs | static_cast<GoalFlags>(rhs));
}

constexpr GoalFlags operator|(Goal::Flag lhs, GoalFlags rhs) noexcept {
  return static_cast<GoalFlags>(static_cast<GoalFlags>(lhs) | rhs);
}

constexpr GoalFlags operator&(GoalFlags lhs, Goal::Flag rhs) noexcept {
  return static_cast<GoalFlags>(lhs & static_cast<GoalFlags>(rhs));
}

constexpr GoalFlags operator&(Goal::Flag lhs, GoalFlags rhs) noexcept {
  return static_cast<GoalFlags>(static_cast<GoalFlags>(lhs) & rhs);
}

constexpr GoalFlags operator~(Goal::Flag flag) noexcept {
  return static_cast<GoalFlags>(~static_cast<GoalFlags>(flag));
}

constexpr GoalFlags &operator|=(GoalFlags &lhs, Goal::Flag rhs) noexcept {
  lhs = lhs | rhs;
  return lhs;
}

constexpr GoalFlags &operator&=(GoalFlags &lhs, Goal::Flag rhs) noexcept {
  lhs = lhs & rhs;
  return lhs;
}

constexpr bool hasGoalFlag(GoalFlags mask, Goal::Flag flag) noexcept {
  return (mask & static_cast<GoalFlags>(flag)) != 0;
}

/// 带优先级与运行状态包装的目标条目，对应原版 `WrappedGoal`。
class WrappedGoal final : public Goal {
public:
  WrappedGoal(int priority, std::unique_ptr<Goal> goal);

  bool canBeReplacedBy(const WrappedGoal &other) const;

  bool canUse(World &world) override;
  bool canContinueToUse(World &world) override;
  bool isInterruptable() const override;
  void start(World &world) override;
  void stop(World &world) override;
  bool requiresUpdateEveryTick() const override;
  void tick(World &world) override;

  void setFlags(GoalFlags flags) noexcept {
    if (goal_)
      goal_->setFlags(flags);
  }

  GoalFlags getFlags() const noexcept {
    return goal_ ? goal_->getFlags() : 0;
  }

  bool isRunning() const noexcept { return isRunning_; }
  int getPriority() const noexcept { return priority_; }
  Goal *getGoal() noexcept { return goal_.get(); }
  const Goal *getGoal() const noexcept { return goal_.get(); }

private:
  std::unique_ptr<Goal> goal_;
  int priority_ = 0;
  bool isRunning_ = false;
};

} // namespace redstone
