#pragma once
/// @file shulker_bullet.hpp
/// @brief 26.1 潜影贝导弹弹射物 `ShulkerBullet`（`minecraft:shulker_bullet`）。
///
/// 源码对照：`net.minecraft.world.entity.projectile.ShulkerBullet`。

#include "redstone/world/entity/entity.hpp"
#include "redstone/world/entity/projectile/projectile.hpp"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>

namespace redstone {

/// 潜影贝导弹实体（`minecraft:shulker_bullet`），沿六向正交轴分段追踪目标，
/// 命中后造成 4 点弹射物伤害并施加 10 秒漂浮效果。
class ShulkerBullet final : public Projectile {
public:
  /// 对应原版 `Direction.Axis`（由于 `Direction` 在 `engine_types.hpp` 中为强类型枚举，此处内嵌轴向枚举）。
  enum class Axis : std::uint8_t {
    X = 0,
    Y = 1,
    Z = 2,
  };

  static constexpr double kSpeed = 0.15;
  static constexpr double kDefaultGravity = 0.04;
  static constexpr float kHitDamage = 4.0f;
  static constexpr int kLevitationDurationTicks = 200;

  static constexpr Axis axisOf(Direction dir) noexcept {
    switch (dir) {
    case Direction::West:
    case Direction::East:
      return Axis::X;
    case Direction::Down:
    case Direction::Up:
      return Axis::Y;
    case Direction::North:
    case Direction::South:
      return Axis::Z;
    }
    return Axis::Y;
  }

  ShulkerBullet();
  ShulkerBullet(World &world, LivingEntity &owner, Entity &target,
                Axis startAxis);

  void checkDespawn(World &world) override;
  void tick(World &world) override;
  bool isPickable() const override { return true; }
  bool isOnFire() const { return false; }
  bool hurt(World &world, DamageKind kind, float damage) override;
  bool hurtServer(World &world, const DamageSource &source,
                  float damage) override;

  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

  /// 选择下一段避开 `avoidAxis` 且缩短到目标曼哈顿距离的空方块方向并刷新步数与期望速度。
  void selectNextMoveDirection(World &world, std::optional<Axis> avoidAxis);

  std::shared_ptr<Entity> finalTarget() const { return finalTarget_.lock(); }
  const std::optional<std::array<std::int32_t, 4>> &
  targetUuid() const noexcept {
    return targetUuid_;
  }
  std::optional<Direction> currentMoveDirection() const noexcept {
    return currentMoveDirection_;
  }
  int flightSteps() const noexcept { return flightSteps_; }
  double targetDeltaX() const noexcept { return targetDeltaX_; }
  double targetDeltaY() const noexcept { return targetDeltaY_; }
  double targetDeltaZ() const noexcept { return targetDeltaZ_; }

protected:
  bool canHitEntity(const Entity &target) const;
  void onHitBlock(World &world, const BlockHitResult &hit) override;
  void onHitEntity(World &world, const EntityHitResult &hit) override;

private:
  Entity *resolveFinalTarget(World &world);
  void destroyBullet();

  std::weak_ptr<Entity> finalTarget_;
  std::optional<std::array<std::int32_t, 4>> targetUuid_;
  std::optional<Direction> currentMoveDirection_;
  int flightSteps_ = 0;
  double targetDeltaX_ = 0.0;
  double targetDeltaY_ = 0.0;
  double targetDeltaZ_ = 0.0;
};

} // namespace redstone
