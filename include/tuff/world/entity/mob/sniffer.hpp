#pragma once
#include "tuff/world/entity/mob/ageable_mob.hpp"
/// @file sniffer.hpp
/// @brief 26.1 嗅探兽实体（`minecraft:sniffer`），对应原版 `net.minecraft.world.entity.animal.sniffer.Sniffer` 及 `SnifferAi`。

#include "tuff/world/entity/ai/brain/brain.hpp"
#include "tuff/world/entity/mob_base.hpp"

#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

namespace tuff {

class ServerPlayer;

/// 26.1 嗅探兽实体（`minecraft:sniffer`），对应 `Sniffer.java` 与 `SnifferAi.java`。
/// 支持：14 HP / 0.1 移速 / `kAge | kNoDesp`（幼体起始年龄 `-48000`）；
/// 状态机（`Idling`/`FeelingHappy`/`Scenting`/`Sniffing`/`Searching`/`Digging`/`Rising`，槽位 18 `DATA_STATE` 与 19 `DATA_DROP_SEED_AT_TICK`）；
/// 最多 20 处已探索坐标记忆（`explored_positions`）、`minecraft:sniffer_diggable_block` 挖掘掉落远古种子（`torchflower_seeds` / `pitcher_pod`）；
/// 火把花种子引诱与繁殖掉落 `minecraft:sniffer_egg`。
class Sniffer final : public Animal {
public:
  enum class State : std::uint8_t {
    Idling = 0,
    FeelingHappy = 1,
    Scenting = 2,
    Sniffing = 3,
    Searching = 4,
    Digging = 5,
    Rising = 6,
  };

  static constexpr std::uint8_t kDataStateId = 18;
  static constexpr std::uint8_t kDataDropSeedAtTickId = 19;
  static constexpr int kBabyStartAge = -48000;
  static constexpr int kDiggingDropSeedOffsetTicks = 120;
  static constexpr int kSniffingCooldownTicks = 9600;
  static constexpr std::size_t kMaxExploredPositions = 20;

  explicit Sniffer(std::string_view typeId = "minecraft:sniffer");
  ~Sniffer() override = default;

  Brain &brain() noexcept { return brain_; }
  const Brain &brain() const noexcept { return brain_; }

  State state() const;
  Sniffer &transitionTo(State nextState);
  bool canSniff() const;
  bool canDig(World &world) const;
  bool canDigAt(World &world, Pos pos) const;
  std::optional<Pos> calculateDigPosition(World &world) const;
  void storeExploredPosition(Pos pos);
  const std::vector<Pos> &exploredPositions() const noexcept {
    return exploredPositions_;
  }
  int dropSeedAtTick() const;

  EntityDimensions getDimensions(Pose pose) const override;
  bool isFood(const ItemStack &stack) const override;
  bool canMate(const Animal &partner) const override;
  std::shared_ptr<AgeableMob>
  getBreedOffspring(World &world, const AgeableMob &partner) override;
  void spawnChildFromBreeding(World &world, Animal &partner) override;
  bool interact(World &world, ServerPlayer &player) override;
  void die(World &world, const DamageSource &source) override;
  void tick(World &world) override;
  void customServerAiStep(World &world) override;

  using Animal::finalizeSpawn;
  SpawnGroupData finalizeSpawn(Random &random, float specialMultiplier,
                               SpawnGroupData groupData,
                               EntitySpawnReason reason) override;
  void syncDataFields() override;
  void addAdditionalSaveData(nbt::Tag &compound) const override;
  void readAdditionalSaveData(const nbt::Tag &compound) override;

protected:
  void registerGoals() override {}
  bool isAllowedAdditionalSaveField(std::string_view name) const override;

private:
  void initBrain();
  Pos headBlock() const;
  void dropSeed(World &world);

  Brain brain_;
  std::vector<Pos> exploredPositions_;
  int ticksInCurrentTick_ = 0;
};

} // namespace tuff
