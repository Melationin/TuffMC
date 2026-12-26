#pragma once
#include "tuff/world/entity/mob/pathfinder_mob.hpp"
/// @file allay.hpp
/// @brief 26.1 悦灵实体（`minecraft:allay`），对应原版 `net.minecraft.world.entity.animal.allay.Allay` 及 `AllayAi`。

#include "tuff/world/entity/ai/brain/brain.hpp"
#include "tuff/world/entity/mob_base.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/gameevent/vibration_system.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <string_view>

namespace tuff {

class ServerPlayer;

/// 26.1 悦灵实体（`minecraft:allay`），对应 `Allay.java` 与 `AllayAi.java`。
/// 支持：20 HP / 0.1 移速与飞行速度 / `kNoDesp`；
/// 主手物品 + 1 格物品栏（`Inventory` NBT）、自动拾取并投送至喜爱玩家或绑定音符盒（`NOTE_BLOCK_PLAY` 振动监听与 600 刻记忆）、
/// 每 10 刻 +1 HP 被动回血、唱片机共舞（`DATA_DANCING`）与紫水晶碎片复制（6000 刻 `DuplicationCooldown` / `DATA_CAN_DUPLICATE`）。
class Allay final : public PathfinderMob {
public:
  static constexpr std::uint8_t kDataDancingId = 16;
  static constexpr std::uint8_t kDataCanDuplicateId = 17;
  static constexpr int kDuplicationCooldownTicks = 6000;
  static constexpr int kNoteblockStayDurationTicks = 600;
  static constexpr int kMaxNoteblockDistance = 1024;
  static constexpr int kVibrationListenerRange = 16;

  explicit Allay(std::string_view typeId = "minecraft:allay");
  ~Allay() override;

  Brain &brain() noexcept { return brain_; }
  const Brain &brain() const noexcept { return brain_; }

  VibrationData &vibrationData() noexcept { return vibrationData_; }
  const VibrationData &vibrationData() const noexcept {
    return vibrationData_;
  }

  bool isDancing() const;
  void setDancing(bool dancing);
  bool canDuplicate() const;
  std::int64_t duplicationCooldown() const noexcept {
    return duplicationCooldown_;
  }
  void setDuplicationCooldown(std::int64_t ticks);
  void resetDuplicationCooldown() {
    setDuplicationCooldown(kDuplicationCooldownTicks);
  }

  bool hasItemInHand() const {
    return !getItemBySlot(EquipmentSlot::MainHand).empty();
  }
  const ItemStack &inventorySlot() const noexcept { return inventorySlot_; }
  void setInventorySlot(ItemStack stack) { inventorySlot_ = std::move(stack); }

  bool canPickUpLootNow() const;
  bool wantsToPickUp(World &world, const ItemStack &stack) const;
  bool allayConsidersItemEqual(const ItemStack &a, const ItemStack &b) const;
  void setJukeboxPlaying(Pos jukebox, bool isPlaying);
  void hearNoteblock(World &world, Pos pos);

  void onAddedToWorld(World &world) override;
  void onRemovedFromWorld(World &world) override;
  void onSectionChanged(World &world) override;
  bool removeWhenFarAway(double distSqr) const override {
    (void)distSqr;
    return false;
  }
  bool hurtServer(World &world, const DamageSource &source,
                  float damage) override;
  bool interact(World &world, ServerPlayer &player) override;
  void die(World &world, const DamageSource &source) override;
  void aiStep(World &world) override;
  bool isFlapping() const override { return !onGround; }
  void tick(World &world) override;
  void customServerAiStep(World &world) override;
  void travel(World &world, Vec3 input) override;

  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  void registerGoals() override {}
  std::unique_ptr<PathNavigation> createNavigation() override;
  std::unique_ptr<MoveControl> createMoveControl() override;
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  class GiveItemsBehavior;
  void deliverItem(World &world, const Vec3 &deposit);
  void initBrain();
  bool isLikedPlayer(const Entity *other) const;
  bool shouldStopDancing(const World &world) const;
  void duplicateAllay(World &world);
  void refreshListeners(World &world);
  VibrationUserCallbacks makeVibrationUser();
  std::optional<Vec3> getItemDepositPosition(World &world, Pos &outTargetBlock);
  std::optional<Pos> validLikedNoteblock(World &world);

  Brain brain_;
  ItemStack inventorySlot_;
  bool followingDeposit_ = false;
  std::optional<Pos> jukeboxPos_;
  std::int64_t duplicationCooldown_ = 0;
  VibrationData vibrationData_{};
  GameEventListenerHandle vibrationListenerHandle_{};
  GameEventListenerHandle jukeboxListenerHandle_{};
  std::uintptr_t vibrationListenerToken_ = 0;
  std::uintptr_t jukeboxListenerToken_ = 0;
};

} // namespace tuff
