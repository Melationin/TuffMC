#ifdef TUFF_PLUGIN_LOADER
#include "mods/plugin_loader/bridge/action.hpp"
#endif
#include "universal_anger_goal.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/entity/mob/wave2_animals.hpp"
#include "tuff/world/loot/loot_context.hpp"
#include "tuff/world/loot/loot_table.hpp"
#include "tuff/world/loot/loot_table_registry.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/entity/ai/goal/animal_goals.hpp"
#include "tuff/world/entity/ai/goal/combat_goals.hpp"
#include "tuff/world/entity/ai/goal/common_goals.hpp"
#include "tuff/world/entity/ai/goal/water_goals.hpp"
#include "tuff/world/entity/ai/util/random_pos.hpp"
#include "tuff/world/entity/ai/navigation/water_bound_path_navigation.hpp"
#include "tuff/world/entity/ai/control/smooth_swimming_move_control.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/entity/entity_event.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/mob_effects.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_use.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_observers.hpp"
#include "tuff/world/levelgen/structure.hpp"
#include "tuff/world/levelgen/value_providers.hpp"
#include "world/entity/entity_nbt_helpers.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <limits>
#include <memory>

namespace tuff {
namespace {

Pos containingBlock(Vec3 pos) {
  return {static_cast<int>(std::floor(pos.x)),
          static_cast<int>(std::floor(pos.y)),
          static_cast<int>(std::floor(pos.z))};
}

Vec3 blockCenter(Pos pos) { return {pos.x + 0.5, pos.y + 0.5, pos.z + 0.5}; }

std::optional<Pos> findDolphinTreasure(World &world, Pos here) {
  constexpr int radius = 50;
  std::optional<Pos> nearest;
  double bestDistance = std::numeric_limits<double>::infinity();
  for (int dx = -radius; dx <= radius; ++dx) {
    for (int dz = -radius; dz <= radius; ++dz) {
      const auto *chunk = world.chunkMap().findWorldChunk((here.x >> 4) + dx,
                                                          (here.z >> 4) + dz);
      const auto *structures =
          chunk ? worldgen::findChunkStructureData(*chunk) : nullptr;
      if (!structures)
        continue;
      for (const auto &[id, start] : structures->starts) {
        const bool vanilla = id == "minecraft:shipwreck" ||
                             id == "minecraft:shipwreck_beached" ||
                             id == "minecraft:ocean_ruin_cold" ||
                             id == "minecraft:ocean_ruin_warm";
        if (!start.isValid() ||
            !world.hasStructureTag(id, "minecraft:dolphin_located")
                 .value_or(vanilla))
          continue;
        const auto bounds = start.calculateBoundingBox();
        const Pos center{bounds.centerX(), bounds.centerY(), bounds.centerZ()};
        const double x = static_cast<double>(center.x) - here.x;
        const double z = static_cast<double>(center.z) - here.z;
        const double distance = x * x + z * z;
        if (distance < bestDistance) {
          bestDistance = distance;
          nearest = center;
        }
      }
    }
  }
  return nearest;
}

class DolphinSwimToTreasureGoal final : public Goal {
public:
  explicit DolphinSwimToTreasureGoal(Dolphin &dolphin) : dolphin_(dolphin) {
    setFlags(static_cast<GoalFlags>(Flag::Move) |
             static_cast<GoalFlags>(Flag::Look));
  }

  bool canUse(World &) override {
    return dolphin_.gotFish() && dolphin_.airSupply() >= 100;
  }

  bool canContinueToUse(World &) override {
    return dolphin_.gotFish() && dolphin_.airSupply() >= 100 && !arrived();
  }

  bool isInterruptable() const override { return false; }

  void start(World &world) override {
    dolphin_.navigation().stop();
    if (!dolphin_.treasurePos())
      dolphin_.setTreasurePos(
          findDolphinTreasure(world, dolphin_.blockPosition()));
    if (!dolphin_.treasurePos() || arrived()) {
      dolphin_.setGotFish(false);
      return;
    }
    dolphin_.triggerTreasureSearch(world);
  }

  void stop(World &) override {
    if (arrived())
      dolphin_.setGotFish(false);
    if (!dolphin_.gotFish())
      dolphin_.setTreasurePos(std::nullopt);
    dolphin_.navigation().stop();
  }

  void tick(World &world) override {
    const auto treasure = dolphin_.treasurePos();
    if (!dolphin_.gotFish() || !treasure ||
        dolphin_.navigation().isInProgress())
      return;
    const Vec3 target = blockCenter(*treasure);
    const auto tryWaypoint = [&](const Vec3 &waypoint) {
      const Pos pos = containingBlock(waypoint);
      if (!world.isLoaded(pos) || !world.getBlock(pos).is(Blocks::WATER))
        return false;
      auto path =
          dolphin_.navigation().createPath(world, std::vector<Pos>{pos}, 0);
      if (!path || !path->canReach())
        return false;
      dolphin_.lookControl().setLookAt(waypoint);
      return dolphin_.navigation().moveTo(world, std::move(path), 1.3);
    };
    if ((target - dolphin_.position).lengthSqr() <= 16.0 * 16.0 &&
        tryWaypoint(target))
      return;
    for (const int reach : {16, 8}) {
      const auto next = DefaultRandomPos::getPosTowards(
          world, dolphin_, reach, reach == 16 ? 1 : 5, target,
          reach == 16 ? std::numbers::pi / 8 : std::numbers::pi / 2);
      if (next && tryWaypoint(*next))
        return;
    }
    dolphin_.setGotFish(false);
  }

private:
  bool arrived() const {
    const auto treasure = dolphin_.treasurePos();
    if (!treasure)
      return true;
    const Vec3 delta = blockCenter(*treasure) - dolphin_.position;
    return delta.x * delta.x + delta.z * delta.z < 16.0;
  }

  Dolphin &dolphin_;
};

class DolphinPlayWithItemsGoal final : public Goal {
public:
  explicit DolphinPlayWithItemsGoal(Dolphin &dolphin) : dolphin_(dolphin) {
    setFlags(Flag::Move);
  }

  bool canUse(World &world) override {
    return cooldown_ <= dolphin_.tickCount &&
           (firstItem(world) ||
            !dolphin_.getItemBySlot(EquipmentSlot::MainHand).empty());
  }

  void start(World &world) override {
    if (auto *item = firstItem(world)) {
      dolphin_.navigation().moveTo(world, *item, 1.2f);
      if (!dolphin_.isSilent())
        world.playSound("minecraft:entity.dolphin.play", SoundSource::Neutral,
                        dolphin_.position);
    }
    cooldown_ = 0;
  }

  void stop(World &world) override {
    if (dropHeldItem(world))
      cooldown_ = dolphin_.tickCount + dolphin_.getRandom().nextInt(100);
  }

  void tick(World &world) override {
    auto *item = firstItem(world);
    if (!dropHeldItem(world) && item)
      dolphin_.navigation().moveTo(world, *item, 1.2f);
  }

private:
  ItemEntity *firstItem(World &world) const {
    for (auto *entity :
         world.entitiesIn(dolphin_.boundingBox().inflate(8.0, 8.0, 8.0))) {
      if (auto *item = dynamic_cast<ItemEntity *>(entity);
          item && item->pickupDelay <= 0 && item->isAlive() && item->isInWater())
        return item;
    }
    return nullptr;
  }

  bool dropHeldItem(World &world) {
    const auto &stack = dolphin_.getItemBySlot(EquipmentSlot::MainHand);
    if (stack.empty())
      return false;
    Vec3 pos = dolphin_.position;
    pos.y = dolphin_.eyePosition().y - 0.3f;
    auto thrown = std::make_shared<ItemEntity>(world, pos, stack);
    thrown->pickupDelay = 40;
    thrown->setThrower(&dolphin_);
    using worldgen::worldgen_math::minecraftCos;
    using worldgen::worldgen_math::minecraftSin;
    constexpr float radians = static_cast<float>(std::numbers::pi / 180.0);
    const float yaw = dolphin_.yaw * radians;
    const float pitch = dolphin_.pitch * radians;
    auto &random = dolphin_.getRandom();
    const float dir = random.nextFloat() * static_cast<float>(2 * std::numbers::pi);
    const float spread = 0.02f * random.nextFloat();
    thrown->setDeltaMovement({
        0.3f * -minecraftSin(yaw) * minecraftCos(pitch) + minecraftCos(dir) * spread,
        0.3f * minecraftSin(pitch) * 1.5f,
        0.3f * minecraftCos(yaw) * minecraftCos(pitch) + minecraftSin(dir) * spread});
    world.addEntity(std::move(thrown));
    dolphin_.setItemSlot(EquipmentSlot::MainHand, {});
    return true;
  }

  Dolphin &dolphin_;
  int cooldown_ = 0;
};

class DolphinSwimWithPlayerGoal final : public Goal {
public:
  explicit DolphinSwimWithPlayerGoal(Dolphin &dolphin) : dolphin_(dolphin) {
    setFlags(static_cast<GoalFlags>(Flag::Move) |
             static_cast<GoalFlags>(Flag::Look));
  }

  bool canUse(World &world) override {
    ServerPlayer *nearest = nullptr;
    double nearestDistanceSq = 0.0;
    for (Entity *entity : world.players()) {
      auto *player = dynamic_cast<ServerPlayer *>(entity);
      if (!player || !player->canBeSeenByAnyone())
        continue;
      const double range =
          std::max(10.0 * player->getVisibilityPercent(&dolphin_), 2.0);
      const double distanceSq = dolphin_.distanceToSqr(*player);
      if (distanceSq <= range * range &&
          (!nearest || distanceSq < nearestDistanceSq)) {
        nearest = player;
        nearestDistanceSq = distanceSq;
      }
    }
    if (!nearest || !nearest->isSwimming() ||
        dolphin_.getTarget().get() == nearest)
      return false;
    player_ =
        std::static_pointer_cast<ServerPlayer>(nearest->weak_from_this().lock());
    return !player_.expired();
  }

  bool canContinueToUse(World &) override {
    const auto player = player_.lock();
    return player && player->isAlive() && player->isSwimming() &&
           dolphin_.distanceToSqr(*player) < 256.0;
  }

  void start(World &) override {
    if (const auto player = player_.lock())
      player->addEffect({MobEffectId::DolphinsGrace, 100}, &dolphin_);
  }

  void stop(World &) override {
    player_.reset();
    dolphin_.navigation().stop();
  }

  void tick(World &world) override {
    const auto player = player_.lock();
    if (!player)
      return;
    dolphin_.lookControl().setLookAt(
        *player, static_cast<float>(dolphin_.getMaxHeadYRot() + 20),
        static_cast<float>(dolphin_.getMaxHeadXRot()));
    if (dolphin_.distanceToSqr(*player) < 6.25)
      dolphin_.navigation().stop();
    else
      dolphin_.navigation().moveTo(world, *player, 4.0);

    if (player->isSwimming() && world.random.nextInt(6) == 0)
      player->addEffect({MobEffectId::DolphinsGrace, 100}, &dolphin_);
  }

private:
  Dolphin &dolphin_;
  std::weak_ptr<ServerPlayer> player_;
};

// Fox.FoxEatBerriesGoal and its MoveToBlockGoal base (26.1).
class FoxEatBerriesGoal final : public Goal {
public:
  explicit FoxEatBerriesGoal(Fox &fox) : fox_(fox) {
    setFlags(Flag::Move | Flag::Jump);
  }

  bool canUse(World &world) override {
    if (fox_.isSleeping())
      return false;
    if (delay_ > 0) {
      --delay_;
      return false;
    }
    delay_ = reducedTickDelay(200 + fox_.getRandom().nextInt(200));
    const Pos base = fox_.blockPosition();
    // verticalSearchStart=0, verticalSearchRange=1, offset y-1.
    for (int dy : {-1, 0, -2}) {
      for (int r = 0; r < 12; ++r) {
        for (int x = 0; x <= r; x = x > 0 ? -x : 1 - x) {
          for (int z = x < r && x > -r ? r : 0; z <= r;
               z = z > 0 ? -z : 1 - z) {
            const Pos pos{base.x + x, base.y + dy, base.z + z};
            if (fox_.isWithinHome(pos) && valid(world, pos)) {
              target_ = pos;
              return true;
            }
          }
        }
      }
    }
    return false;
  }

  bool canContinueToUse(World &world) override {
    return tries_ >= -maxStay_ && tries_ <= 1200 && valid(world, target_);
  }

  void start(World &world) override {
    waited_ = 0;
    fox_.setSitting(false);
    move(world);
    tries_ = 0;
    auto &random = fox_.getRandom();
    maxStay_ = random.nextInt(random.nextInt(1200) + 1200) + 1200;
  }

  bool requiresUpdateEveryTick() const override { return true; }

  void tick(World &world) override {
    // The subclass reads the previous super.tick() result before updating it.
    if (reached_) {
      if (waited_ < 40)
        ++waited_;
      else if (world.rules.mobGriefing && world.isLoaded(target_))
        harvest(world, world.getBlock(target_));
    } else if (fox_.getRandom().nextFloat() < 0.05f && !fox_.isSilent()) {
      world.playSound("minecraft:entity.fox.sniff", SoundSource::Neutral,
                      fox_.position, 1.0f, 1.0f);
    }
    const Vec3 center = blockCenter(target_.relative(Direction::Up));
    reached_ = (center - fox_.position).lengthSqr() < 4.0;
    if (reached_)
      --tries_;
    else if (++tries_ % 100 == 0)
      move(world);
  }

private:
  static bool valid(World &world, Pos pos) {
    if (!world.isLoaded(pos))
      return false;
    const auto state = world.getBlock(pos);
    return (state.is(Blocks::SWEET_BERRY_BUSH) &&
            propertyValue(state, PropertyKind::Age, 0) >= 2) ||
           state.getView("berries", "false") == "true";
  }

  void move(World &world) {
    fox_.navigation().moveTo(world, target_.x + 0.5, target_.y + 1.0,
                             target_.z + 0.5, 1.2);
  }

  // Block.popResource samples the spawn position before checking blockDrops.
  void pop(World &world, const ItemStack &stack) {
    if (world.rules.blockDrops) {
      world.spawnItem(target_, stack);
    } else {
      for (int i = 0; i < 3; ++i)
        (void)world.random.nextDouble(-0.25, 0.25);
    }
  }

  void harvest(World &world, BlockState state) {
    if (state.is(Blocks::SWEET_BERRY_BUSH)) {
      int count = 1 + world.random.nextInt(2) +
                  (propertyValue(state, PropertyKind::Age, 0) == 3 ? 1 : 0);
      if (fox_.getItemBySlot(EquipmentSlot::MainHand).empty()) {
        fox_.setItemSlot(EquipmentSlot::MainHand,
                         ItemStack(Items::SWEET_BERRIES, 1));
        --count;
      }
      if (count > 0)
        pop(world, ItemStack(Items::SWEET_BERRIES, count));
      if (!fox_.isSilent())
        world.playSound("minecraft:block.sweet_berry_bush.pick_berries",
                        SoundSource::Neutral, fox_.position, 1.0f, 1.0f);
      world.setBlock(target_, state.with(PropertyKind::Age, 1), 2);
      world.gameEvent(GameEventId::BlockChange, target_,
                      GameEventContext::of(&fox_));
    } else if (state.getView("berries", "false") == "true") {
      // CaveVines.use needs INTERACTING_ENTITY and Block.popResource's rule.
      if (const auto *table =
              world.lootTables().find("minecraft:harvest/cave_vine")) {
        LootParams params;
        params.world = &world;
        params.blockState = state;
        params.interactingEntity = &fox_;
        for (const auto &drop : table->getRandomItems(params))
          pop(world, drop);
      }
      world.playSound("minecraft:block.cave_vines.pick_berries",
                      SoundSource::Blocks, target_, 1.0f,
                      0.8f + world.random.nextFloat() * (1.2f - 0.8f));
      const auto harvested = state.with("berries", "false");
      world.setBlock(target_, harvested, 2);
      world.gameEvent(GameEventId::BlockChange, target_,
                      GameEventContext::of(&fox_, harvested));
    }
  }

  Fox &fox_;
  Pos target_{};
  int delay_ = 0, tries_ = 0, maxStay_ = 0, waited_ = 0;
  bool reached_ = false;
};

bool pandaCanPerformAction(const Panda &panda, const World &world) {
  return !panda.isOnBack() && !(panda.isWorried() && world.isThundering()) &&
         panda.eatCounter() <= 0 && !panda.isRolling() && !panda.isSitting();
}

class PandaSneezeGoal final : public Goal {
public:
  explicit PandaSneezeGoal(Panda &panda) : panda_(panda) {}

  bool canUse(World &world) override {
    if (!panda_.isBaby() || !pandaCanPerformAction(panda_, world))
      return false;
    auto &random = panda_.getRandom();
    return (panda_.isWeak() && random.nextInt(reducedTickDelay(500)) == 1) ||
           random.nextInt(reducedTickDelay(6000)) == 1;
  }

  bool canContinueToUse(World &) override { return false; }
  void start(World &) override { panda_.sneeze(true); }

private:
  Panda &panda_;
};

class PandaBreedGoal final : public BreedGoal {
public:
  explicit PandaBreedGoal(Panda &panda)
      : BreedGoal(panda, 1.0), panda_(panda) {}

  bool canUse(World &world) override {
    if (panda_.unhappyCounter() != 0 || !BreedGoal::canUse(world))
      return false;
    const Pos here = panda_.blockPosition();
    for (int x = -7; x <= 7; ++x) {
      for (int y = 0; y < 3; ++y) {
        for (int z = -7; z <= 7; ++z) {
          if (world.getBlock({here.x + x, here.y + y, here.z + z})
                  .is(Blocks::BAMBOO)) {
            return true;
          }
        }
      }
    }
    if (panda_.tickCount >= nextUnhappyTime_) {
      panda_.setUnhappyCounter(32);
      nextUnhappyTime_ = static_cast<std::int64_t>(panda_.tickCount) + 600;
    }
    return false;
  }

private:
  Panda &panda_;
  std::int64_t nextUnhappyTime_ = 0;
};

class PolarBearMeleeGoal final : public MeleeAttackGoal {
public:
  explicit PolarBearMeleeGoal(PolarBear &bear)
      : MeleeAttackGoal(bear, 1.25, true), bear_(bear) {}

  bool canUse(World &world) override {
    return !bear_.isBaby() && MeleeAttackGoal::canUse(world);
  }

  bool canContinueToUse(World &world) override {
    return !bear_.isBaby() && MeleeAttackGoal::canContinueToUse(world);
  }

private:
  PolarBear &bear_;
};

class PolarBearPanicGoal final : public PanicGoal {
public:
  explicit PolarBearPanicGoal(PolarBear &bear) : PanicGoal(bear, 2.0) {}

  bool canUse(World &world) override {
    if (mob_.isBaby())
      return PanicGoal::canUse(world);
    const auto *source = mob_.getLastDamageSource(world);
    return source && source->isPanicEnvironmentalCause() &&
           findRandomPosition(world);
  }
};

void consumeOnePlayerHandItem(ServerPlayer &player, const ItemStack &held) {
  if (player.creative || held.empty())
    return;
  ItemStack updated = held;
  --updated.count;
  player.setItemSlot(EquipmentSlot::MainHand,
                     updated.count > 0 ? std::move(updated) : ItemStack{});
}

void giveFilledBucketResult(World &world, ServerPlayer &player,
                            const ItemStack &held, ItemStack filled) {
  if (player.creative) {
    if (player.onItemPickup)
      (void)player.onItemPickup(filled);
    return;
  }
  ItemStack updated = held;
  --updated.count;
  if (updated.count <= 0) {
    player.setItemSlot(EquipmentSlot::MainHand, std::move(filled));
  } else {
    player.setItemSlot(EquipmentSlot::MainHand, std::move(updated));
    const int accepted =
        player.onItemPickup ? player.onItemPickup(filled) : 0;
    if (accepted <= 0)
      world.spawnItemAt(player.position, std::string(filled.id()),
                        filled.count);
  }
}

bool isGoatHornSnapBlock(const World &world, const BlockState &state) {
  if (state.isAir())
    return false;
  if (world.hasBlockTag(state, "minecraft:snaps_goat_horn").value_or(false))
    return true;
  return state.is(Blocks::STONE) || state.is(Blocks::PACKED_ICE) ||
         state.is(Blocks::IRON_ORE) || state.is(Blocks::COAL_ORE) ||
         state.is(Blocks::COPPER_ORE) || state.is(Blocks::EMERALD_ORE) ||
         state.is(Blocks::ACACIA_LOG) || state.is(Blocks::OAK_LOG) ||
         state.is(Blocks::BIRCH_LOG) || state.is(Blocks::SPRUCE_LOG);
}

class GoatRamGoal final : public Goal {
public:
  explicit GoatRamGoal(Goat &goat) : goat_(goat) {
    setFlags(static_cast<GoalFlags>(Flag::Move) |
             static_cast<GoalFlags>(Flag::Look));
  }

  bool requiresUpdateEveryTick() const override { return true; }

  bool canUse(World &world) override {
    if (goat_.ramCooldown() > 0 || goat_.isBaby() || goat_.isInLove() ||
        goat_.isInWater() || !goat_.onGround)
      return false;
    std::shared_ptr<LivingEntity> nearest;
    double nearestDistance = 16.0 * 16.0;
    for (auto *entity :
         world.entitiesIn(goat_.boundingBox().inflate(16.0, 4.0, 16.0))) {
      auto *living = dynamic_cast<LivingEntity *>(entity);
      if (!living || !eligible(world, *living))
        continue;
      const double dist = goat_.distanceToSqr(*living);
      if (dist < nearestDistance) {
        if (auto ptr = std::dynamic_pointer_cast<LivingEntity>(
                living->weak_from_this().lock())) {
          nearestDistance = dist;
          nearest = std::move(ptr);
        }
      }
    }
    if (!nearest)
      return false;

    target_ = nearest;
    targetBlock_ = nearest->blockPosition();
    const Pos origin = goat_.blockPosition();
    std::vector<Pos> starts;
    if (origin.y == targetBlock_.y &&
        (origin.x == targetBlock_.x || origin.z == targetBlock_.z) &&
        nearestDistance >= 16.0 && nearestDistance <= 49.0) {
      starts.push_back(origin);
    }
    static constexpr Direction directions[]{Direction::North, Direction::South,
                                            Direction::West, Direction::East};
    for (auto dir : directions) {
      Pos pos = targetBlock_;
      for (int distance = 1; distance <= 7; ++distance) {
        pos = pos.relative(dir);
        if (!world.isLoaded(pos) || !world.getBlock(pos).isAir() ||
            world.getBlock(pos.relative(Direction::Down)).isAir()) {
          break;
        }
        if (distance >= 4)
          starts.push_back(pos);
      }
    }
    if (starts.empty())
      return false;
    auto path = goat_.navigation().createPath(world, starts, 0);
    if (!path || !path->canReach())
      return false;
    runup_ = path->getTarget();
    approach_ = std::move(path);
    return true;
  }

  void start(World &world) override {
    ticks_ = 0;
    charging_ = false;
    goat_.navigation().moveTo(world, std::move(approach_), 1.25);
  }

  bool canContinueToUse(World &world) override {
    if (ticks_ >= 160 || goat_.ramCooldown() > 0 || goat_.isBaby() ||
        goat_.isInWater() || goat_.isInLove())
      return false;
    if (charging_)
      return true;
    const auto target = target_.lock();
    return target && eligible(world, *target) &&
           target->blockPosition() == targetBlock_;
  }

  void stop(World &world) override {
    goat_.navigation().stop();
    goat_.moveControl().setWait();
    if (goat_.isLoweringHead())
      goat_.endRam(world);
    if (goat_.ramCooldown() <= 0)
      goat_.setRamCooldown(goat_.isScreamingGoat() ? 100 : 600);
    target_.reset();
  }

  void tick(World &world) override {
    ++ticks_;
    if (!charging_) {
      if (goat_.blockPosition() != runup_)
        return;
      if (!goat_.isLoweringHead()) {
        goat_.navigation().stop();
        goat_.moveControl().setWait();
        goat_.startRam(world);
      }
      if (const auto target = target_.lock())
        goat_.lookControl().setLookAt(*target);
      if (goat_.lowerHeadTick() < 20)
        return;

      const Vec3 from = blockCenter(runup_);
      const Vec3 to = blockCenter(targetBlock_);
      direction_ = Vec3{to.x - from.x, 0.0, to.z - from.z}.normalize();
      destination_ = {to.x + direction_.x, static_cast<double>(targetBlock_.y),
                      to.z + direction_.z};
      charging_ = true;
      world.playEntitySound(goat_.isScreamingGoat()
                                ? "minecraft:entity.goat.screaming.prepare_ram"
                                : "minecraft:entity.goat.prepare_ram",
                            SoundSource::Neutral, goat_, 1.0f, 1.0f);
    }
    if (goat_.ramCooldown() > 0)
      return;
    for (auto *entity : world.entitiesIn(goat_.boundingBox().inflate(0.2))) {
      auto *hit = dynamic_cast<LivingEntity *>(entity);
      if (hit && eligible(world, *hit) && goat_.ramTarget(world, *hit))
        return;
    }
    const Pos front = containingBlock(goat_.position + direction_);
    if (goat_.ramBlock(world, front) ||
        goat_.ramBlock(world, front.relative(Direction::Up)))
      return;

    const Vec3 remaining = destination_ - goat_.position;
    if (remaining.x * direction_.x + remaining.z * direction_.z <= 0.25) {
      goat_.setRamCooldown(goat_.isScreamingGoat() ? 100 : 600);
      goat_.endRam(world);
      return;
    }
    goat_.moveControl().setWantedPosition(destination_.x, destination_.y,
                                          destination_.z, 3.0);
  }

private:
  bool eligible(World &world, const LivingEntity &target) const {
    return target.typeName() != goat_.typeName() && target.isAlive() &&
           goat_.canAttack(world, target);
  }

  Goat &goat_;
  std::weak_ptr<LivingEntity> target_;
  std::unique_ptr<Path> approach_;
  Pos runup_{};
  Pos targetBlock_{};
  Vec3 direction_{};
  Vec3 destination_{};
  bool charging_ = false;
  int ticks_ = 0;
};

bool isTurtleSandBlock(const World &world, const BlockState &state) {
  if (world.hasBlockTag(state, "minecraft:sand").value_or(false))
    return true;
  return state.is(Blocks::SAND) || state.is(Blocks::RED_SAND);
}

} // namespace

// ===========================================================================
// Dolphin
// ===========================================================================

Dolphin::Dolphin(std::string_view typeId) : AgeableWaterCreature(typeId) {
  setAirSupply(maxAirSupply());
  entityData_.define(kDataGotFishId, EntityDataSerializer::Boolean, false);
  entityData_.define(kDataMoistnessLevelId, EntityDataSerializer::Int,
                     kTotalMoistnessLevel);
  setCanPickUpLoot(true);
}

bool Dolphin::gotFish() const { return entityData_.get<bool>(kDataGotFishId); }

void Dolphin::setGotFish(bool gotFish) {
  entityData_.set(kDataGotFishId, gotFish);
}

int Dolphin::moistnessLevel() const {
  return entityData_.get<int>(kDataMoistnessLevelId);
}

void Dolphin::setMoistnessLevel(int level) {
  entityData_.set(kDataMoistnessLevelId, level);
}

void Dolphin::triggerTreasureSearch(World &world) {
  world.broadcastEntityEvent(*this, EntityEvent::DolphinLookingForTreasure);
}

std::unique_ptr<PathNavigation> Dolphin::createNavigation() {
  return std::make_unique<WaterBoundPathNavigation>(*this);
}

std::unique_ptr<MoveControl> Dolphin::createMoveControl() {
  return std::make_unique<SmoothSwimmingMoveControl>(*this, 85, 10, 0.02f, 0.1f,
                                                     true);
}

void Dolphin::registerGoals() {
  goalSelector().addGoal(0, std::make_unique<BreathAirGoal>(*this));
  goalSelector().addGoal(0, std::make_unique<TryFindWaterGoal>(*this));
  goalSelector().addGoal(
      1, std::make_unique<DolphinSwimToTreasureGoal>(*this));
  goalSelector().addGoal(2, std::make_unique<DolphinSwimWithPlayerGoal>(*this));
  goalSelector().addGoal(4, std::make_unique<RandomLookAroundGoal>(*this));
  goalSelector().addGoal(5, std::make_unique<LookAtPlayerGoal>(*this, 6.0f));
  goalSelector().addGoal(8, std::make_unique<DolphinPlayWithItemsGoal>(*this));
}

bool Dolphin::interact(World &world, ServerPlayer &player) {
  const ItemStack &held = player.getItemBySlot(EquipmentSlot::MainHand);
  if ((!isBaby() || canAgeUp()) && !held.empty() &&
      ((held.item() && held.item()->hasTag("minecraft:fishes")) ||
       held.is(Items::COD))) {
    world.playSound("minecraft:entity.dolphin.eat", SoundSource::Neutral,
                    position, 1.0f, 1.0f);
    if (isBaby()) {
      const int remaining = age == std::numeric_limits<int>::min()
                                ? std::numeric_limits<int>::max()
                                : -age;
      ageUp(getSpeedUpSecondsWhenFeeding(remaining), true);
    } else {
      setGotFish(true);
    }
    consumeOnePlayerHandItem(player, held);
    return true;
  }
  return AgeableWaterCreature::interact(world, player);
}

void Dolphin::pickUpItem(World &world, ItemEntity &entity) {
  if (!getItemBySlot(EquipmentSlot::MainHand).empty() || !canHoldItem(entity.item))
    return;
#ifdef TUFF_PLUGIN_LOADER
  plugin::Action pickup(world, this, TP_PICKUP);
  if (pickup) {
    pickup.pos = entity.blockPosition();
    pickup.text = entity.item.id();
    pickup.data = typeName();
    pickup.value = entity.item.count;
    if (!pickup.allow())
      return;
  }
#endif
  entity.notifyPickup(world, *this);
  setItemSlot(EquipmentSlot::MainHand, entity.item);
  setGuaranteedDrop(EquipmentSlot::MainHand);
  if (world.observers().entityTakenObserver)
    world.observers().entityTakenObserver(id, entity.id, entity.item.count);
  entity.discard();
#ifdef TUFF_PLUGIN_LOADER
  pickup.finish(true);
#endif
}

void Dolphin::tick(World &world) {
  AgeableWaterCreature::tick(world);
  if (isNoAi()) {
    setAirSupply(maxAirSupply());
    return;
  }
  if (isInWaterOrRain(world)) {
    setMoistnessLevel(kTotalMoistnessLevel);
    return;
  }

  setMoistnessLevel(moistnessLevel() - 1);
  if (moistnessLevel() <= 0)
    hurtServer(world, DamageSource::fromKind(DamageKind::DryOut), 1.0f);

  // Dolphin.tick applies the impulse after travel. The two horizontal draws
  // are rounded as floats before being added to the current velocity.
  if (onGround) {
    auto &rng = getRandom();
    const float dx = (rng.nextFloat() * 2.0f - 1.0f) * 0.2f;
    const float dz = (rng.nextFloat() * 2.0f - 1.0f) * 0.2f;
    addDeltaMovement(Vec3{dx, 0.5, dz});
    yaw = rng.nextFloat() * 360.0f;
    setOnGroundWithMovement(world, false, Vec3{});
    ++motionRevision;
  }
}

std::shared_ptr<AgeableMob>
Dolphin::getBreedOffspring(World &world, const AgeableMob &partner) {
  (void)partner;
  auto baby = std::dynamic_pointer_cast<AgeableMob>(
      createMob(world, "minecraft:dolphin"));
  if (baby)
    baby->setSpawnReason(EntitySpawnReason::Breeding);
  return baby;
}

bool Dolphin::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "GotFish" || name == "Moistness" ||
         AgeableWaterCreature::isAllowedAdditionalSaveField(name);
}

void Dolphin::addAdditionalSaveData(nbt::Tag &compound) const {
  AgeableWaterCreature::addAdditionalSaveData(compound);
  entity_nbt::addTag(compound, "GotFish",
                     nbt_util::byteTag(gotFish() ? 1 : 0));
  entity_nbt::addTag(compound, "Moistness",
                     nbt_util::int32Tag(moistnessLevel()));
}

void Dolphin::readAdditionalSaveData(const nbt::Tag &compound) {
  AgeableWaterCreature::readAdditionalSaveData(compound);
  if (auto g = entity_nbt::integerField(compound, "GotFish"))
    setGotFish(*g != 0);
  if (auto m = entity_nbt::integerField(compound, "Moistness"))
    setMoistnessLevel(static_cast<int>(*m));
}

// ===========================================================================
// Fox
// ===========================================================================

Fox::Fox(std::string_view typeId) : Animal(typeId) {
  entityData_.define(kDataTypeId, EntityDataSerializer::Int, 0);
  entityData_.define(kDataFlagsId, EntityDataSerializer::Byte, std::int8_t{0});
  entityData_.define(kDataTrustedId0,
                     EntityDataSerializer::OptionalLivingEntityReference,
                     std::optional<EntityUuid>{});
  entityData_.define(kDataTrustedId1,
                     EntityDataSerializer::OptionalLivingEntityReference,
                     std::optional<EntityUuid>{});
  setCanPickUpLoot(true);
}

int Fox::variantId() const { return entityData_.get<int>(kDataTypeId); }

void Fox::setVariantId(int variantId) {
  entityData_.set(kDataTypeId, std::clamp(variantId, 0, 1));
}

bool Fox::getFoxFlag(std::uint8_t flag) const {
  return (static_cast<std::uint8_t>(entityData_.get<std::int8_t>(kDataFlagsId)) &
          flag) != 0;
}

void Fox::setFoxFlag(std::uint8_t flag, bool value) {
  auto flags =
      static_cast<std::uint8_t>(entityData_.get<std::int8_t>(kDataFlagsId));
  flags = value ? static_cast<std::uint8_t>(flags | flag)
                : static_cast<std::uint8_t>(flags & ~flag);
  entityData_.set(kDataFlagsId, static_cast<std::int8_t>(flags));
}

bool Fox::isSitting() const { return getFoxFlag(1); }
void Fox::setSitting(bool sitting) { setFoxFlag(1, sitting); }
bool Fox::isCrouching() const { return getFoxFlag(4); }
void Fox::setIsCrouching(bool crouching) { setFoxFlag(4, crouching); }
bool Fox::isInterested() const { return getFoxFlag(8); }
void Fox::setIsInterested(bool interested) { setFoxFlag(8, interested); }
bool Fox::isPouncing() const { return getFoxFlag(16); }
void Fox::setIsPouncing(bool pouncing) { setFoxFlag(16, pouncing); }
bool Fox::isSleeping() const { return getFoxFlag(32); }
void Fox::setSleeping(bool sleeping) { setFoxFlag(32, sleeping); }
bool Fox::isFaceplanted() const { return getFoxFlag(64); }
void Fox::setFaceplanted(bool faceplanted) { setFoxFlag(64, faceplanted); }
bool Fox::isDefending() const { return getFoxFlag(128); }
void Fox::setDefending(bool defending) { setFoxFlag(128, defending); }

std::vector<EntityUuid> Fox::trustedUuids() const {
  std::vector<EntityUuid> out;
  if (auto u0 =
          entityData_.get<std::optional<EntityUuid>>(kDataTrustedId0)) {
    out.push_back(*u0);
  }
  if (auto u1 =
          entityData_.get<std::optional<EntityUuid>>(kDataTrustedId1)) {
    out.push_back(*u1);
  }
  return out;
}

void Fox::addTrustedUuid(const EntityUuid &uuid) {
  if (!entityData_.get<std::optional<EntityUuid>>(kDataTrustedId0)
           .has_value()) {
    entityData_.set(kDataTrustedId0, std::optional<EntityUuid>(uuid));
  } else {
    entityData_.set(kDataTrustedId1, std::optional<EntityUuid>(uuid));
  }
}

bool Fox::trusts(const EntityUuid &uuid) const {
  const auto u0 = entityData_.get<std::optional<EntityUuid>>(kDataTrustedId0);
  if (u0 && *u0 == uuid)
    return true;
  const auto u1 = entityData_.get<std::optional<EntityUuid>>(kDataTrustedId1);
  return u1 && *u1 == uuid;
}

void Fox::clearTrusted() {
  entityData_.set(kDataTrustedId0, std::optional<EntityUuid>{});
  entityData_.set(kDataTrustedId1, std::optional<EntityUuid>{});
}

void Fox::registerGoals() {
  goalSelector().addGoal(0, std::make_unique<FloatGoal>(*this));
  goalSelector().addGoal(3, std::make_unique<BreedGoal>(*this, 1.0));
  goalSelector().addGoal(10, std::make_unique<FoxEatBerriesGoal>(*this));
  goalSelector().addGoal(
      11, std::make_unique<WaterAvoidingRandomStrollGoal>(*this, 1.0));
  goalSelector().addGoal(12, std::make_unique<LookAtPlayerGoal>(*this, 24.0f));
}

void Fox::aiStep(World &world) {
  if (isAlive() && isEffectiveAi()) {
    ++ticksSinceEaten_;
    ItemStack inMouth = getItemBySlot(EquipmentSlot::MainHand);
    const bool canEat =
        !inMouth.empty() && inMouth.item() && inMouth.item()->isFood();
    if (canEat && !isSleeping()) {
      if (ticksSinceEaten_ > 600) {
        ItemUseParams params;
        params.eyePos = eyePosition();
        params.yaw = yaw;
        params.pitch = pitch;
        (void)finishUsingItem(world, inMouth, params);
        setItemSlot(EquipmentSlot::MainHand,
                    inMouth.empty() ? ItemStack{} : std::move(inMouth));
        ticksSinceEaten_ = 0;
      } else if (ticksSinceEaten_ > 560 && world.random.nextFloat() < 0.1f) {
        world.playSound("minecraft:entity.fox.eat", SoundSource::Neutral,
                        position, 1.0f, 1.0f);
        world.broadcastEntityEvent(*this, EntityEvent::FoxEat);
      }
    } else if (inMouth.empty() && !isSleeping() && canPickUpLoot()) {
      const Aabb searchBox = boundingBox().inflate(8.0, 4.0, 8.0);
      for (Entity *ent : world.entitiesIn(searchBox)) {
        auto *itemEnt = dynamic_cast<ItemEntity *>(ent);
        if (!itemEnt || itemEnt->isRemoved() || itemEnt->pickupDelay > 0)
          continue;
        const ItemStack &dropped = itemEnt->item;
        if (dropped.empty() || !dropped.item() || !dropped.item()->isFood())
          continue;
        if (distanceToSqr(*itemEnt) <= 4.0) {
#ifdef TUFF_PLUGIN_LOADER
          plugin::Action pickup(world, this, TP_PICKUP);
          if (pickup) {
            pickup.pos = itemEnt->blockPosition();
            pickup.text = itemEnt->item.id();
            pickup.data = typeName();
            pickup.value = itemEnt->item.count;
            if (!pickup.allow())
              continue;
          }
#endif
          itemEnt->notifyPickup(world, *this);
          ItemStack taken = dropped;
          taken.count = 1;
          setItemSlot(EquipmentSlot::MainHand, std::move(taken));
          setDropChance(EquipmentSlot::MainHand, 2.0f);
          ticksSinceEaten_ = 0;
          if (dropped.count > 1) {
            --itemEnt->item.count;
            itemEnt->syncDataFields();
          } else {
            itemEnt->discard();
          }
#ifdef TUFF_PLUGIN_LOADER
          if (pickup) {
            pickup.flags = itemEnt->isRemoved() ? 0u : static_cast<uint32_t>(itemEnt->item.count);
            pickup.value -= pickup.flags;
            pickup.finish(pickup.value > 0);
          }
#endif
          break;
        }
        navigation().moveTo(world, itemEnt->position.x, itemEnt->position.y,
                            itemEnt->position.z, 1.2);
        break;
      }
    }
  }
  Animal::aiStep(world);
}

bool Fox::isFood(const ItemStack &stack) const {
  return !stack.empty() && stack.item() &&
         stack.item()->hasTag("minecraft:fox_food");
}

std::shared_ptr<AgeableMob>
Fox::getBreedOffspring(World &world, const AgeableMob &partner) {
  auto baby = std::dynamic_pointer_cast<Fox>(createMob(world, "minecraft:fox"));
  if (baby) {
    baby->setSpawnReason(EntitySpawnReason::Breeding);
    const auto players = world.players();
    const auto trustFeeder = [&](const std::optional<EntityUuid> &feeder) {
      if (!feeder)
        return;
      for (const Entity *entity : players) {
        if (const auto *player = dynamic_cast<const ServerPlayer *>(entity);
            player && player->uuid == *feeder && player->isAlive() &&
            player->lastWorldPtr() == &world) {
          baby->addTrustedUuid(player->uuid);
          return;
        }
      }
    };
    trustFeeder(loveCause_);
    const auto *other = dynamic_cast<const Fox *>(&partner);
    if (other && other->loveCause_ != loveCause_)
      trustFeeder(other->loveCause_);
  }
  return baby;
}

bool Fox::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "Type" || name == "Sitting" || name == "Crouching" ||
         name == "Sleeping" || name == "Trusted" ||
         Animal::isAllowedAdditionalSaveField(name);
}

void Fox::addAdditionalSaveData(nbt::Tag &compound) const {
  Animal::addAdditionalSaveData(compound);
  nbt::Tag trustedList = nbt::Tag::makeList(11);
  for (const EntityUuid &u : trustedUuids()) {
    trustedList.asList().push_back(nbt::Tag::makeIntArray(
        std::vector<std::int32_t>{u[0], u[1], u[2], u[3]}));
  }
  entity_nbt::addTag(compound, "Trusted", std::move(trustedList));
  entity_nbt::addTag(compound, "Sleeping",
                     nbt_util::byteTag(isSleeping() ? 1 : 0));
  entity_nbt::addTag(compound, "Type",
                     nbt_util::strTag(variantId() == 1 ? "snow" : "red"));
  entity_nbt::addTag(compound, "Sitting",
                     nbt_util::byteTag(isSitting() ? 1 : 0));
  entity_nbt::addTag(compound, "Crouching",
                     nbt_util::byteTag(isCrouching() ? 1 : 0));
}

void Fox::readAdditionalSaveData(const nbt::Tag &compound) {
  Animal::readAdditionalSaveData(compound);
  clearTrusted();
  if (const nbt::Tag *tr = nbt_util::getField(compound, "Trusted");
      tr && tr->isList()) {
    for (const nbt::Tag &entry : tr->asList()) {
      if (entry.isIntArray() && entry.asInts().size() == 4) {
        const auto &ints = entry.asInts();
        addTrustedUuid(EntityUuid{ints[0], ints[1], ints[2], ints[3]});
      }
    }
  }
  setSleeping(entity_nbt::integerField(compound, "Sleeping").value_or(0) != 0);
  if (const nbt::Tag *t = nbt_util::getField(compound, "Type");
      t && t->isString()) {
    setVariantId(t->asString() == "snow" ? 1 : 0);
  }
  setSitting(entity_nbt::integerField(compound, "Sitting").value_or(0) != 0);
  setIsCrouching(
      entity_nbt::integerField(compound, "Crouching").value_or(0) != 0);
}

// ===========================================================================
// Parrot
// ===========================================================================

Parrot::Parrot(std::string_view typeId) : TamableAnimal(typeId) {
  entityData_.define(kDataVariantId, EntityDataSerializer::Int, 0);
}

int Parrot::variantId() const { return entityData_.get<int>(kDataVariantId); }

void Parrot::setVariantId(int variantId) {
  entityData_.set(kDataVariantId, std::clamp(variantId, 0, 4));
}

namespace {
// LandOnOwnersShoulderGoal has no control flags: it may run alongside FollowOwner.
class LandOnOwnersShoulderGoal final : public Goal {
public:
  explicit LandOnOwnersShoulderGoal(Parrot &bird) : bird_(bird) {}

  bool canUse(World &world) override {
    const auto owner = std::dynamic_pointer_cast<ServerPlayer>(bird_.getOwner(world));
    return owner && !owner->isSpectator() && !owner->flying &&
           !owner->isInWater() && !owner->isInPowderSnow &&
           !bird_.isOrderedToSit() && bird_.canSitOnShoulder();
  }

  bool isInterruptable() const override { return !landed_; }
  void start(World &) override { landed_ = false; }
  void tick(World &world) override {
    if (landed_ || bird_.isInSittingPose() || bird_.isLeashed())
      return;
    const auto owner = std::dynamic_pointer_cast<ServerPlayer>(bird_.getOwner(world));
    if (owner && bird_.boundingBox().intersects(owner->boundingBox()))
      landed_ = bird_.setEntityOnShoulder(world, *owner);
  }

private:
  Parrot &bird_;
  bool landed_ = false;
};
} // namespace

void Parrot::tick(World &world) {
  // ShoulderRidingEntity.tick: independent of tickCount and not serialized.
  ++rideCooldownCounter_;
  TamableAnimal::tick(world);
}

bool Parrot::setEntityOnShoulder(World &world, ServerPlayer &player) {
  std::string error;
  auto tag = entity_codec::encodeEntityNbt(*this, error);
  if (!error.empty() || !player.setEntityOnShoulder(world, std::move(tag)))
    return false;
  discard();
  return true;
}

void Parrot::aiStep(World &world) {
  TamableAnimal::aiStep(world);
  flapSpeed = std::clamp(
      flapSpeed + (!onGround && !isPassenger() ? 4.0f : -1.0f) * 0.3f, 0.0f,
      1.0f);
  if (!onGround && deltaMovement.y < 0.0) {
    deltaMovement.y *= 0.6;
  }
}

void Parrot::registerGoals() {
  goalSelector().addGoal(0, std::make_unique<FloatGoal>(*this));
  goalSelector().addGoal(1, std::make_unique<LookAtPlayerGoal>(*this, 8.0f));
  goalSelector().addGoal(2, std::make_unique<SitWhenOrderedToGoal>(*this));
  goalSelector().addGoal(
      2, std::make_unique<FollowOwnerGoal>(*this, 1.0, 5.0f, 1.0f));
  goalSelector().addGoal(3, std::make_unique<LandOnOwnersShoulderGoal>(*this));
}

bool Parrot::hurtServer(World &world, const DamageSource &source,
                        float amount) {
  if (isDeadOrDying())
    return false;
  setOrderedToSit(false);
  return TamableAnimal::hurtServer(world, source, amount);
}

bool Parrot::interact(World &world, ServerPlayer &player) {
  const ItemStack &held = player.getItemBySlot(EquipmentSlot::MainHand);
  if (!isTame() && !held.empty() && held.item() &&
      held.item()->hasTag("minecraft:parrot_food")) {
    consumeOnePlayerHandItem(player, held);
    world.playSound("minecraft:entity.parrot.eat", SoundSource::Neutral,
                    position, 1.0f,
                    1.0f +
                        (world.random.nextFloat() - world.random.nextFloat()) *
                            0.2f);
    if (world.random.nextInt(10) == 0) {
      tame(player);
      world.broadcastEntityEvent(*this, EntityEvent::TamingSucceeded);
    } else {
      world.broadcastEntityEvent(*this, EntityEvent::TamingFailed);
    }
    return true;
  }
  if (!held.empty() && held.item() &&
      held.item()->hasTag("minecraft:parrot_poisonous_food")) {
    consumeOnePlayerHandItem(player, held);
    addEffect(MobEffectInstance{MobEffectId::Poison, 900, 0}, &player);
    if (player.creative || !isInvulnerable()) {
      hurtServer(world,
                 DamageSource::fromKind(DamageKind::PlayerAttack, &player,
                                        &player),
                 std::numeric_limits<float>::max());
    }
    return true;
  }
  if (!isFlying() && isTame() && isOwnedBy(player)) {
    setOrderedToSit(!isOrderedToSit());
    return true;
  }
  return TamableAnimal::interact(world, player);
}

bool Parrot::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "Variant" || TamableAnimal::isAllowedAdditionalSaveField(name);
}

void Parrot::addAdditionalSaveData(nbt::Tag &compound) const {
  TamableAnimal::addAdditionalSaveData(compound);
  entity_nbt::addTag(compound, "Variant", nbt_util::int32Tag(variantId()));
}

void Parrot::readAdditionalSaveData(const nbt::Tag &compound) {
  TamableAnimal::readAdditionalSaveData(compound);
  if (auto v = entity_nbt::integerField(compound, "Variant"))
    setVariantId(static_cast<int>(*v));
}

// ===========================================================================
// Goat
// ===========================================================================

Goat::Goat(std::string_view typeId) : Animal(typeId) {
  entityData_.define(kDataIsScreamingGoatId, EntityDataSerializer::Boolean,
                     false);
  entityData_.define(kDataHasLeftHornId, EntityDataSerializer::Boolean, true);
  entityData_.define(kDataHasRightHornId, EntityDataSerializer::Boolean, true);
}

bool Goat::isScreamingGoat() const {
  return entityData_.get<bool>(kDataIsScreamingGoatId);
}

void Goat::setScreamingGoat(bool screaming) {
  entityData_.set(kDataIsScreamingGoatId, screaming);
}

bool Goat::hasLeftHorn() const {
  return entityData_.get<bool>(kDataHasLeftHornId);
}

bool Goat::hasRightHorn() const {
  return entityData_.get<bool>(kDataHasRightHornId);
}

void Goat::startRam(World &world) {
  isLoweringHead_ = true;
  world.broadcastEntityEvent(*this, EntityEvent::StartRam);
}

void Goat::endRam(World &world) {
  isLoweringHead_ = false;
  world.broadcastEntityEvent(*this, EntityEvent::EndRam);
}

bool Goat::dropHorn(World &world) {
  if (isBaby())
    return false;
  const bool left = hasLeftHorn();
  const bool right = hasRightHorn();
  if (!left && !right)
    return false;
  std::uint8_t slotToRemove = kDataHasLeftHornId;
  if (!left)
    slotToRemove = kDataHasRightHornId;
  else if (!right)
    slotToRemove = kDataHasLeftHornId;
  else
    slotToRemove =
        world.random.nextInt(2) == 0 ? kDataHasLeftHornId : kDataHasRightHornId;
  entityData_.set(slotToRemove, false);

  static constexpr std::array regularHorns{
      "minecraft:ponder_goat_horn", "minecraft:sing_goat_horn",
      "minecraft:seek_goat_horn", "minecraft:feel_goat_horn"};
  static constexpr std::array screamingHorns{
      "minecraft:admire_goat_horn", "minecraft:call_goat_horn",
      "minecraft:yearn_goat_horn", "minecraft:dream_goat_horn"};
  const auto &instruments = isScreamingGoat() ? screamingHorns : regularHorns;
  // Java UUID.hashCode() XORs the four 32-bit parts of the UUID.
  Random hornRandom(uuid[0] ^ uuid[1] ^ uuid[2] ^ uuid[3]);
  auto stack = withItemInstrument(
      ItemStack(Items::GOAT_HORN, 1),
      instruments[hornRandom.nextInt(static_cast<int>(instruments.size()))]);
  auto horn = std::make_shared<ItemEntity>(world, position, std::move(stack));
  horn->deltaMovement = Vec3{(world.random.nextDouble() - 0.5) * 0.4,
                             0.3 + world.random.nextDouble() * 0.4,
                             (world.random.nextDouble() - 0.5) * 0.4};
  world.addEntity(std::move(horn));
  return true;
}

bool Goat::ramTarget(World &world, LivingEntity &target) {
  if (isBaby() || !isAlive() || !target.isAlive())
    return false;
  const float dmg = static_cast<float>(attributeValue(AttributeId::AttackDamage));
  const DamageSource src = DamageSource::fromKind(DamageKind::MobAttack, this, this);
  (void)target.hurtServer(world, src, dmg);
  Vec3 dir{target.position.x - position.x, 0.0, target.position.z - position.z};
  const double len = std::sqrt(dir.x * dir.x + dir.z * dir.z);
  if (len > 1.0e-6) {
    dir.x /= len;
    dir.z /= len;
  } else {
    dir = Vec3{1.0, 0.0, 0.0};
  }
  const double force = isScreamingGoat() ? 2.5 : 1.0;
  target.knockback(world, force, -dir.x, -dir.z);
  world.playSound(isScreamingGoat() ? "minecraft:entity.goat.screaming.ram_impact"
                                    : "minecraft:entity.goat.ram_impact",
                  SoundSource::Neutral, position, 1.0f, 1.0f);
  ramCooldown_ = isScreamingGoat() ? 100 + world.random.nextInt(200)
                                   : 600 + world.random.nextInt(600);
  endRam(world);
  return true;
}

bool Goat::ramBlock(World &world, Pos blockPos) {
  if (isBaby())
    return false;
  if (!isGoatHornSnapBlock(world, world.getBlock(blockPos)))
    return false;
  world.playSound(isScreamingGoat() ? "minecraft:entity.goat.screaming.ram_impact"
                                    : "minecraft:entity.goat.ram_impact",
                  SoundSource::Neutral, position, 1.0f, 1.0f);
  if (dropHorn(world)) {
    world.playSound(isScreamingGoat()
                        ? "minecraft:entity.goat.screaming.horn_break"
                        : "minecraft:entity.goat.horn_break",
                    SoundSource::Neutral, position, 1.0f, 1.0f);
  }
  ramCooldown_ = isScreamingGoat() ? 100 + world.random.nextInt(200)
                                   : 600 + world.random.nextInt(600);
  endRam(world);
  return true;
}

bool Goat::interact(World &world, ServerPlayer &player) {
  const ItemStack &held = player.getItemBySlot(EquipmentSlot::MainHand);
  if (!isBaby() && !held.empty() && held.is(Items::BUCKET)) {
    world.playSound(isScreamingGoat() ? "minecraft:entity.goat.screaming.milk"
                                      : "minecraft:entity.goat.milk",
                    SoundSource::Neutral, position, 1.0f, 1.0f);
    giveFilledBucketResult(world, player, held, ItemStack(Items::MILK_BUCKET, 1));
    return true;
  }
  return Animal::interact(world, player);
}

void Goat::registerGoals() {
  goalSelector().addGoal(0, std::make_unique<FloatGoal>(*this));
  goalSelector().addGoal(1, std::make_unique<PanicGoal>(*this, 2.0));
  goalSelector().addGoal(2, std::make_unique<BreedGoal>(*this, 1.0));
  goalSelector().addGoal(3, std::make_unique<GoatRamGoal>(*this));
  goalSelector().addGoal(
      4, std::make_unique<WaterAvoidingRandomStrollGoal>(*this, 1.0));
  goalSelector().addGoal(5, std::make_unique<LookAtPlayerGoal>(*this, 6.0f));
}

void Goat::aiStep(World &world) {
  if (isLoweringHead_) {
    ++lowerHeadTick_;
  } else {
    lowerHeadTick_ -= 2;
  }
  lowerHeadTick_ = std::clamp(lowerHeadTick_, 0, 20);
  if (ramCooldown_ > 0)
    --ramCooldown_;
  if (longJumpCooldown_ > 0)
    --longJumpCooldown_;
  if (isAlive() && isEffectiveAi() && !isBaby()) {
    if (longJumpCooldown_ <= 0 && onGround && !isInWater()) {
      longJumpCooldown_ = 400 + world.random.nextInt(800);
    }
  }
  Animal::aiStep(world);
}

bool Goat::isFood(const ItemStack &stack) const {
  return !stack.empty() && stack.item() &&
         stack.item()->hasTag("minecraft:goat_food");
}

std::shared_ptr<AgeableMob>
Goat::getBreedOffspring(World &world, const AgeableMob &partner) {
  (void)partner;
  auto baby =
      std::dynamic_pointer_cast<AgeableMob>(createMob(world, "minecraft:goat"));
  if (baby)
    baby->setSpawnReason(EntitySpawnReason::Breeding);
  return baby;
}

bool Goat::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "IsScreamingGoat" || name == "HasLeftHorn" ||
         name == "HasRightHorn" || Animal::isAllowedAdditionalSaveField(name);
}

void Goat::addAdditionalSaveData(nbt::Tag &compound) const {
  Animal::addAdditionalSaveData(compound);
  entity_nbt::addTag(compound, "IsScreamingGoat",
                     nbt_util::byteTag(isScreamingGoat() ? 1 : 0));
  entity_nbt::addTag(compound, "HasLeftHorn",
                     nbt_util::byteTag(hasLeftHorn() ? 1 : 0));
  entity_nbt::addTag(compound, "HasRightHorn",
                     nbt_util::byteTag(hasRightHorn() ? 1 : 0));
}

void Goat::readAdditionalSaveData(const nbt::Tag &compound) {
  Animal::readAdditionalSaveData(compound);
  if (auto s = entity_nbt::integerField(compound, "IsScreamingGoat"))
    setScreamingGoat(*s != 0);
  if (auto l = entity_nbt::integerField(compound, "HasLeftHorn"))
    entityData_.set(kDataHasLeftHornId, *l != 0);
  if (auto r = entity_nbt::integerField(compound, "HasRightHorn"))
    entityData_.set(kDataHasRightHornId, *r != 0);
}

// ===========================================================================
// Armadillo
// ===========================================================================

Armadillo::Armadillo(std::string_view typeId) : Animal(typeId) {
  entityData_.define(kDataArmadilloStateId,
                     EntityDataSerializer::ArmadilloState,
                     static_cast<int>(ArmadilloState::Idle));
}

Armadillo::ArmadilloState Armadillo::state() const {
  return static_cast<ArmadilloState>(
      entityData_.get<int>(kDataArmadilloStateId));
}

void Armadillo::switchToState(ArmadilloState state) {
  entityData_.set(kDataArmadilloStateId, static_cast<int>(state));
  inStateTicks_ = 0;
}

bool Armadillo::isScaredBy(const LivingEntity &other) const {
  if (&other == this || !other.isAlive())
    return false;
  if (!boundingBox().inflate(7.0, 2.0, 7.0).intersects(other.boundingBox()))
    return false;
  if (tagBundle().hasTag(other.typeName(), EntityTypeTag::Undead))
    return true;
  if (auto lastHurt = lastHurtByMob(); lastHurt && lastHurt.get() == &other)
    return true;
  if (const auto *player = dynamic_cast<const ServerPlayer *>(&other)) {
    return !player->spectator && (player->isSprinting() || player->isPassenger());
  }
  return false;
}

void Armadillo::rollUp(World &world) {
  if (!isScared()) {
    navigation().stop();
    resetLove();
    world.gameEvent(GameEventId::EntityAction, blockPosition(),
                    GameEventContext::of(this));
    world.playSound("minecraft:entity.armadillo.roll", SoundSource::Neutral,
                    position, 1.0f, 1.0f);
    switchToState(ArmadilloState::Rolling);
  }
}

void Armadillo::rollOut(World &world) {
  if (isScared()) {
    world.gameEvent(GameEventId::EntityAction, blockPosition(),
                    GameEventContext::of(this));
    world.playSound("minecraft:entity.armadillo.unroll_finish",
                    SoundSource::Neutral, position, 1.0f, 1.0f);
    switchToState(ArmadilloState::Idle);
  }
}

bool Armadillo::brushOffScute(World &world, ServerPlayer *interactingPlayer,
                              ItemStack &tool) {
  if (isBaby())
    return false;
  auto scute = std::make_shared<ItemEntity>(
      world, position, ItemStack(Items::ARMADILLO_SCUTE, 1));
  scute->pickupDelay = 10;
  world.addEntity(std::move(scute));
  world.playSound("minecraft:entity.armadillo.brush", SoundSource::Neutral,
                  position, 1.0f, 1.0f);
  world.gameEvent(GameEventId::EntityInteract, blockPosition(),
                  GameEventContext::of(this));
  const bool creative = interactingPlayer ? interactingPlayer->creative : false;
  (void)tool.hurtAndBreak(16, creative, &world.random);
  return true;
}

bool Armadillo::interact(World &world, ServerPlayer &player) {
  ItemStack held = player.getItemBySlot(EquipmentSlot::MainHand);
  if (held.is(Items::BRUSH) && brushOffScute(world, &player, held)) {
    player.setItemSlot(EquipmentSlot::MainHand,
                       held.empty() ? ItemStack{} : std::move(held));
    return true;
  }
  if (isScared())
    return false;
  return Animal::interact(world, player);
}

bool Armadillo::hurtServer(World &world, const DamageSource &source,
                           float amount) {
  if (isScared()) {
    amount = (amount - 1.0f) / 2.0f;
  }
  const bool hurtOk = Animal::hurtServer(world, source, amount);
  if (hurtOk && !isNoAi() && !isDeadOrDying()) {
    if (source.causingEntity != nullptr && source.causingEntity->isLiving()) {
      scaredTicks_ = 80;
      if (!isInWater() && !isLeashed() && !isPassenger()) {
        rollUp(world);
      }
    } else if (source.isPanicEnvironmentalCause()) {
      rollOut(world);
    }
  }
  return hurtOk;
}

void Armadillo::triggerPeek(World &world) {
  world.broadcastEntityEvent(*this, EntityEvent::ArmadilloPeek);
}

void Armadillo::registerGoals() {
  goalSelector().addGoal(0, std::make_unique<FloatGoal>(*this));
  goalSelector().addGoal(
      4, std::make_unique<WaterAvoidingRandomStrollGoal>(*this, 1.0));
  goalSelector().addGoal(5, std::make_unique<LookAtPlayerGoal>(*this, 6.0f));
}

void Armadillo::aiStep(World &world) {
  ++inStateTicks_;
  if (scaredTicks_ > 0)
    --scaredTicks_;

  if (isAlive() && isEffectiveAi()) {
    bool foundDanger = false;
    const Aabb scanBox = boundingBox().inflate(7.0, 2.0, 7.0);
    for (Entity *ent : world.entitiesIn(scanBox)) {
      if (const auto *living = dynamic_cast<const LivingEntity *>(ent)) {
        if (isScaredBy(*living)) {
          foundDanger = true;
          break;
        }
      }
    }
    if (foundDanger) {
      dangerDetected_ = true;
      scaredTicks_ = 80;
    } else if (scaredTicks_ <= 0) {
      dangerDetected_ = false;
    }

    switch (state()) {
    case ArmadilloState::Idle:
      if (dangerDetected_ && !isInWater() && !isLeashed() && !isPassenger()) {
        rollUp(world);
      }
      break;
    case ArmadilloState::Rolling:
      if (inStateTicks_ >= 10) {
        switchToState(ArmadilloState::Scared);
      }
      break;
    case ArmadilloState::Scared:
      if (nextPeekTimer_ > 0)
        --nextPeekTimer_;
      if (nextPeekTimer_ == 0 && onGround && dangerDetected_) {
        triggerPeek(world);
        nextPeekTimer_ = 53 + 100 + world.random.nextInt(301);
      }
      if (!dangerDetected_ && scaredTicks_ <= 0 && inStateTicks_ >= 80) {
        switchToState(ArmadilloState::Unrolling);
      }
      break;
    case ArmadilloState::Unrolling:
      if (inStateTicks_ >= 15) {
        rollOut(world);
      }
      break;
    }

    if (--scuteTime_ <= 0 && !isBaby() && world.rules.mobDrops) {
      auto scute = std::make_shared<ItemEntity>(
          world, position, ItemStack(Items::ARMADILLO_SCUTE, 1));
      scute->pickupDelay = 10;
      world.addEntity(std::move(scute));
      world.playSound("minecraft:entity.armadillo.scute_drop",
                      SoundSource::Neutral, position, 1.0f, 1.0f);
      world.gameEvent(GameEventId::EntityPlace, blockPosition(),
                      GameEventContext::of(this));
      scuteTime_ =
          kMinScuteDropTicks + world.random.nextInt(kMinScuteDropTicks);
    }
  } else if (state() == ArmadilloState::Scared) {
    if (nextPeekTimer_ > 0)
      --nextPeekTimer_;
    if (nextPeekTimer_ == 0 && onGround && dangerDetected_) {
      triggerPeek(world);
      nextPeekTimer_ = 53 + 100 + world.random.nextInt(301);
    }
  }
  Animal::aiStep(world);
}

bool Armadillo::isFood(const ItemStack &stack) const {
  return !stack.empty() && stack.item() &&
         stack.item()->hasTag("minecraft:armadillo_food");
}

std::shared_ptr<AgeableMob>
Armadillo::getBreedOffspring(World &world, const AgeableMob &partner) {
  (void)partner;
  auto baby = std::dynamic_pointer_cast<AgeableMob>(
      createMob(world, "minecraft:armadillo"));
  if (baby)
    baby->setSpawnReason(EntitySpawnReason::Breeding);
  return baby;
}

bool Armadillo::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "state" || name == "scute_time" ||
         Animal::isAllowedAdditionalSaveField(name);
}

void Armadillo::addAdditionalSaveData(nbt::Tag &compound) const {
  Animal::addAdditionalSaveData(compound);
  std::string_view stateStr = "idle";
  switch (state()) {
  case ArmadilloState::Rolling:
    stateStr = "rolling";
    break;
  case ArmadilloState::Scared:
    stateStr = "scared";
    break;
  case ArmadilloState::Unrolling:
    stateStr = "unrolling";
    break;
  case ArmadilloState::Idle:
    break;
  }
  entity_nbt::addTag(compound, "state", nbt_util::strTag(stateStr));
  entity_nbt::addTag(compound, "scute_time", nbt_util::int32Tag(scuteTime_));
}

void Armadillo::readAdditionalSaveData(const nbt::Tag &compound) {
  Animal::readAdditionalSaveData(compound);
  if (const nbt::Tag *s = nbt_util::getField(compound, "state");
      s && s->isString()) {
    const auto &sv = s->asString();
    if (sv == "rolling")
      switchToState(ArmadilloState::Rolling);
    else if (sv == "scared")
      switchToState(ArmadilloState::Scared);
    else if (sv == "unrolling")
      switchToState(ArmadilloState::Unrolling);
    else
      switchToState(ArmadilloState::Idle);
  }
  if (auto st = entity_nbt::integerField(compound, "scute_time"))
    scuteTime_ = static_cast<int>(*st);
}

// ===========================================================================
// Panda
// ===========================================================================

namespace {

std::string_view pandaGeneName(Panda::Gene gene) {
  switch (gene) {
  case Panda::Gene::Normal:
    return "normal";
  case Panda::Gene::Lazy:
    return "lazy";
  case Panda::Gene::Worried:
    return "worried";
  case Panda::Gene::Playful:
    return "playful";
  case Panda::Gene::Brown:
    return "brown";
  case Panda::Gene::Weak:
    return "weak";
  case Panda::Gene::Aggressive:
    return "aggressive";
  }
  return "normal";
}

Panda::Gene pandaGeneFromName(std::string_view name) {
  if (name == "lazy")
    return Panda::Gene::Lazy;
  if (name == "worried")
    return Panda::Gene::Worried;
  if (name == "playful")
    return Panda::Gene::Playful;
  if (name == "brown")
    return Panda::Gene::Brown;
  if (name == "weak")
    return Panda::Gene::Weak;
  if (name == "aggressive")
    return Panda::Gene::Aggressive;
  return Panda::Gene::Normal;
}

Panda::Gene randomPandaGene(Random &random) {
  const int nextInt = random.nextInt(16);
  if (nextInt == 0)
    return Panda::Gene::Lazy;
  if (nextInt == 1)
    return Panda::Gene::Worried;
  if (nextInt == 2)
    return Panda::Gene::Playful;
  if (nextInt == 4)
    return Panda::Gene::Aggressive;
  if (nextInt < 9)
    return Panda::Gene::Weak;
  return nextInt < 11 ? Panda::Gene::Brown : Panda::Gene::Normal;
}

} // namespace

Panda::Panda(std::string_view typeId) : Animal(typeId) {
  entityData_.define(kDataUnhappyCounterId, EntityDataSerializer::Int, 0);
  entityData_.define(kDataSneezeCounterId, EntityDataSerializer::Int, 0);
  entityData_.define(kDataMainGeneId, EntityDataSerializer::Byte,
                     std::int8_t{0});
  entityData_.define(kDataHiddenGeneId, EntityDataSerializer::Byte,
                     std::int8_t{0});
  entityData_.define(kDataFlagsId, EntityDataSerializer::Byte, std::int8_t{0});
  entityData_.define(kDataEatCounterId, EntityDataSerializer::Int, 0);
  setCanPickUpLoot(true);
}

Panda::Gene Panda::mainGene() const {
  const int raw = entityData_.get<std::int8_t>(kDataMainGeneId);
  return static_cast<Gene>(std::clamp(raw, 0, 6));
}

void Panda::setMainGene(Gene gene) {
  entityData_.set(kDataMainGeneId, static_cast<std::int8_t>(gene));
}

Panda::Gene Panda::hiddenGene() const {
  const int raw = entityData_.get<std::int8_t>(kDataHiddenGeneId);
  return static_cast<Gene>(std::clamp(raw, 0, 6));
}

void Panda::setHiddenGene(Gene gene) {
  entityData_.set(kDataHiddenGeneId, static_cast<std::int8_t>(gene));
}

Panda::Gene Panda::variant() const {
  const Gene m = mainGene();
  if (m == Gene::Brown || m == Gene::Weak) {
    return m == hiddenGene() ? m : Gene::Normal;
  }
  return m;
}

int Panda::unhappyCounter() const {
  return entityData_.get<int>(kDataUnhappyCounterId);
}
void Panda::setUnhappyCounter(int value) {
  entityData_.set(kDataUnhappyCounterId, value);
}
int Panda::sneezeCounter() const {
  return entityData_.get<int>(kDataSneezeCounterId);
}
void Panda::setSneezeCounter(int value) {
  entityData_.set(kDataSneezeCounterId, value);
}
int Panda::eatCounter() const { return entityData_.get<int>(kDataEatCounterId); }
void Panda::setEatCounter(int value) {
  entityData_.set(kDataEatCounterId, value);
}

bool Panda::getPandaFlag(std::uint8_t flag) const {
  return (static_cast<std::uint8_t>(entityData_.get<std::int8_t>(kDataFlagsId)) &
          flag) != 0;
}

void Panda::setPandaFlag(std::uint8_t flag, bool value) {
  auto flags =
      static_cast<std::uint8_t>(entityData_.get<std::int8_t>(kDataFlagsId));
  flags = value ? static_cast<std::uint8_t>(flags | flag)
                : static_cast<std::uint8_t>(flags & ~flag);
  entityData_.set(kDataFlagsId, static_cast<std::int8_t>(flags));
}

bool Panda::isSneezing() const { return getPandaFlag(kFlagSneeze); }
void Panda::sneeze(bool value) {
  setPandaFlag(kFlagSneeze, value);
  if (!value)
    setSneezeCounter(0);
}
bool Panda::isRolling() const { return getPandaFlag(kFlagRoll); }
void Panda::roll(bool value) { setPandaFlag(kFlagRoll, value); }
bool Panda::isSitting() const { return getPandaFlag(kFlagSit); }
void Panda::sit(bool value) { setPandaFlag(kFlagSit, value); }
bool Panda::isOnBack() const { return getPandaFlag(kFlagOnBack); }
void Panda::setOnBack(bool value) { setPandaFlag(kFlagOnBack, value); }

void Panda::applyGeneAttributes() {
  if (isWeak()) {
    attributes().setBaseValue(AttributeId::MaxHealth, 10.0);
    setHealth(std::min(health(), 10.0f));
  }
  if (isLazy()) {
    attributes().setBaseValue(AttributeId::MovementSpeed, 0.07);
  }
}

void Panda::registerGoals() {
  goalSelector().addGoal(0, std::make_unique<FloatGoal>(*this));
  goalSelector().addGoal(1, std::make_unique<PandaBreedGoal>(*this));
  goalSelector().addGoal(2, std::make_unique<MeleeAttackGoal>(*this, 1.2, true));
  goalSelector().addGoal(
      4, std::make_unique<WaterAvoidingRandomStrollGoal>(*this, 1.0));
  goalSelector().addGoal(6, std::make_unique<LookAtPlayerGoal>(*this, 6.0f));
  goalSelector().addGoal(8, std::make_unique<PandaSneezeGoal>(*this));
}

void Panda::tick(World &world) {
  Animal::tick(world);
  if (!isSneezing())
    return;
  setSneezeCounter(sneezeCounter() + 1);
  if (sneezeCounter() > 20) {
    sneeze(false);
    if (!isSilent())
      world.playSound("minecraft:entity.panda.sneeze", SoundSource::Neutral,
                      position, 1.0f, 1.0f);
    for (auto *entity : world.entitiesIn(boundingBox().inflate(10.0))) {
      auto *adult = dynamic_cast<Panda *>(entity);
      if (adult && !adult->isBaby() && adult->onGround && !adult->isInWater() &&
          pandaCanPerformAction(*adult, world))
        adult->jumpFromGround(world);
    }
    if (world.rules.mobDrops) {
      if (const auto *table =
              world.lootTables().find("minecraft:gameplay/panda_sneeze")) {
        LootParams params;
        params.world = &world;
        params.origin = position;
        params.thisEntity = this;
        for (const auto &drop : table->getRandomItems(params))
          spawnAtLocation(world, drop);
      }
    }
  } else if (sneezeCounter() == 1 && !isSilent()) {
    world.playSound("minecraft:entity.panda.pre_sneeze", SoundSource::Neutral,
                    position, 1.0f, 1.0f);
  }
}

void Panda::aiStep(World &world) {
  if (unhappyCounter() > 0)
    setUnhappyCounter(unhappyCounter() - 1);
  if (isRolling()) {
    ++rollCounter_;
    if (rollCounter_ > 32) {
      roll(false);
      rollCounter_ = 0;
    }
  }
  Animal::aiStep(world);
}

bool Panda::isFood(const ItemStack &stack) const {
  return (!stack.empty() && stack.item() &&
          stack.item()->hasTag("minecraft:panda_food")) ||
         stack.is(Items::BAMBOO);
}

std::shared_ptr<AgeableMob>
Panda::getBreedOffspring(World &world, const AgeableMob &partner) {
  auto baby = std::make_shared<Panda>();
  baby->setBaby(true);
  if (const auto *other = dynamic_cast<const Panda *>(&partner)) {
    auto pickFrom = [&](const Panda &p) {
      return world.random.nextInt(2) == 0 ? p.mainGene() : p.hiddenGene();
    };
    if (world.random.nextInt(2) == 0) {
      baby->setMainGene(pickFrom(*this));
      baby->setHiddenGene(pickFrom(*other));
    } else {
      baby->setMainGene(pickFrom(*other));
      baby->setHiddenGene(pickFrom(*this));
    }
    if (world.random.nextInt(32) == 0)
      baby->setMainGene(randomPandaGene(world.random));
    if (world.random.nextInt(32) == 0)
      baby->setHiddenGene(randomPandaGene(world.random));
  }
  baby->applyGeneAttributes();
  return baby;
}

SpawnGroupData Panda::finalizeSpawn(World &world, SpawnGroupData groupData,
                                    EntitySpawnReason reason) {
  setMainGene(randomPandaGene(world.random));
  setHiddenGene(randomPandaGene(world.random));
  applyGeneAttributes();
  return Animal::finalizeSpawn(world, groupData, reason);
}

bool Panda::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "MainGene" || name == "HiddenGene" ||
         Animal::isAllowedAdditionalSaveField(name);
}

void Panda::addAdditionalSaveData(nbt::Tag &compound) const {
  Animal::addAdditionalSaveData(compound);
  entity_nbt::addTag(compound, "MainGene",
                     nbt_util::strTag(pandaGeneName(mainGene())));
  entity_nbt::addTag(compound, "HiddenGene",
                     nbt_util::strTag(pandaGeneName(hiddenGene())));
}

void Panda::readAdditionalSaveData(const nbt::Tag &compound) {
  Animal::readAdditionalSaveData(compound);
  if (const nbt::Tag *mg = entity_nbt::field(compound, "MainGene");
      mg && mg->isString())
    setMainGene(pandaGeneFromName(mg->asStringView()));
  if (const nbt::Tag *hg = entity_nbt::field(compound, "HiddenGene");
      hg && hg->isString())
    setHiddenGene(pandaGeneFromName(hg->asStringView()));
  applyGeneAttributes();
}

// ===========================================================================
// PolarBear
// ===========================================================================

PolarBear::PolarBear(std::string_view typeId) : Animal(typeId) {
  entityData_.define(kDataStandingId, EntityDataSerializer::Boolean, false);
}

bool PolarBear::isStanding() const {
  return entityData_.get<bool>(kDataStandingId);
}
void PolarBear::setStanding(bool standing) {
  entityData_.set(kDataStandingId, standing);
}

void PolarBear::startPersistentAngerTimer(World &world) {
  anger_.startPersistentAngerTimer(world, 20 * 20, 39 * 20);
}

std::shared_ptr<AgeableMob> PolarBear::getBreedOffspring(World &,
                                                         const AgeableMob &) {
  auto baby = std::make_shared<PolarBear>();
  baby->setBaby(true);
  return baby;
}

bool PolarBear::hurtServer(World &world, const DamageSource &source,
                           float amount) {
  const bool ok = Animal::hurtServer(world, source, amount);
  auto *attacker = dynamic_cast<LivingEntity *>(source.causingEntity);
  if (!ok || !isAlive() || !attacker || !canAttack(world, *attacker) ||
      (world.rules.universalAnger &&
       attacker->typeName() == "minecraft:player"))
    return ok;

  const auto target = std::dynamic_pointer_cast<LivingEntity>(
      attacker->weak_from_this().lock());
  const auto alert = [&](PolarBear &bear) {
    bear.anger_.persistentAngerTarget = attacker->uuid;
    bear.startPersistentAngerTimer(world);
    bear.setTarget(target);
  };
  if (!isBaby()) {
    alert(*this);
    return ok;
  }
  anger_.stopBeingAngry(*this);
  setLastHurtByMob(target);
  const double range = attributeValue(AttributeId::FollowRange);
  for (auto *entity :
       world.entitiesIn(boundingBox().inflate(range, 10.0, range))) {
    auto *adult = dynamic_cast<PolarBear *>(entity);
    if (adult && adult->isAlive() && !adult->isBaby() && !adult->getTarget() &&
        adult->canAttack(world, *attacker)) {
      alert(*adult);
    }
  }
  return ok;
}

void PolarBear::registerGoals() {
  goalSelector().addGoal(0, std::make_unique<FloatGoal>(*this));
  goalSelector().addGoal(1, std::make_unique<PolarBearMeleeGoal>(*this));
  goalSelector().addGoal(0, std::make_unique<PolarBearPanicGoal>(*this));
  goalSelector().addGoal(5, std::make_unique<RandomStrollGoal>(*this, 1.0));
  goalSelector().addGoal(6, std::make_unique<LookAtPlayerGoal>(*this, 6.0f));
  targetSelector().addGoal(
      5, std::make_unique<ResetUniversalAngerGoal<PolarBear>>(*this, false));
}

void PolarBear::onAddedToWorld(World &world) {
  Animal::onAddedToWorld(world);
  anger_.resolveClock(world);
}

void PolarBear::aiStep(World &world) {
  Animal::aiStep(world);
  if (!isBaby()) {
    anger_.updatePersistentAnger(*this, world, true, 20 * 20, 39 * 20);
  } else if (getTarget() || anger_.persistentAngerTarget) {
    const auto attacker = lastHurtByMob();
    anger_.stopBeingAngry(*this);
    setLastHurtByMob(attacker);
  }
}

bool PolarBear::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "AngerTime" || name == "AngryAt" ||
         name == "anger_end_time" || name == "angry_at" ||
         Animal::isAllowedAdditionalSaveField(name);
}

void PolarBear::addAdditionalSaveData(nbt::Tag &compound) const {
  Animal::addAdditionalSaveData(compound);
  anger_.addPersistentAngerSaveData(compound);
}

void PolarBear::readAdditionalSaveData(const nbt::Tag &compound) {
  Animal::readAdditionalSaveData(compound);
  anger_.readPersistentAngerSaveData(nullptr, compound);
}

// ===========================================================================
// Turtle
// ===========================================================================

Turtle::Turtle(std::string_view typeId) : Animal(typeId) {
  entityData_.define(kDataHasEggId, EntityDataSerializer::Boolean, false);
  entityData_.define(kDataLayingEggId, EntityDataSerializer::Boolean, false);
}

bool Turtle::hasEgg() const { return entityData_.get<bool>(kDataHasEggId); }
void Turtle::setHasEgg(bool hasEgg) { entityData_.set(kDataHasEggId, hasEgg); }
bool Turtle::isLayingEgg() const {
  return entityData_.get<bool>(kDataLayingEggId);
}
void Turtle::setLayingEgg(bool layingEgg) {
  layEggCounter_ = layingEgg ? 1 : 0;
  entityData_.set(kDataLayingEggId, layingEgg);
}

bool Turtle::isFood(const ItemStack &stack) const {
  return !hasEgg() && ((!stack.empty() && stack.item() &&
                        stack.item()->hasTag("minecraft:turtle_food")) ||
                       stack.is(Items::SEAGRASS));
}

std::shared_ptr<AgeableMob> Turtle::getBreedOffspring(World &,
                                                      const AgeableMob &) {
  auto baby = std::make_shared<Turtle>();
  baby->setBaby(true);
  return baby;
}

void Turtle::spawnChildFromBreeding(World &world, Animal &partner) {
  setHasEgg(true);
  finishBreeding(world, partner);
}

SpawnGroupData Turtle::finalizeSpawn(World &world, SpawnGroupData groupData,
                                     EntitySpawnReason reason) {
  setHomePos(blockPosition());
  wasBaby_ = isBaby();
  return Animal::finalizeSpawn(world, groupData, reason);
}

void Turtle::registerGoals() {
  goalSelector().addGoal(0, std::make_unique<PanicGoal>(*this, 1.2));
  goalSelector().addGoal(1, std::make_unique<BreedGoal>(*this, 1.0));
  goalSelector().addGoal(8, std::make_unique<LookAtPlayerGoal>(*this, 8.0f));
}

void Turtle::aiStep(World &world) {
  const bool prevBaby = wasBaby_;
  Animal::aiStep(world);
  if (prevBaby && !isBaby() && world.rules.mobDrops) {
    world.spawnItemAt(position, "minecraft:turtle_scute", 1);
  }
  wasBaby_ = isBaby();

  if (isAlive() && isEffectiveAi() && !isBaby() && hasEgg())
    tickEggLaying(world);
}

void Turtle::tickEggLaying(World &world) {
  const auto onHomeBeach = [&](Pos pos) {
    return (blockCenter(pos) - blockCenter(homePos_)).lengthSqr() < 9.0 * 9.0;
  };
  const auto canLayAt = [&](Pos eggPos) {
    return onHomeBeach(eggPos) && world.isLoaded(eggPos) &&
           world.getBlock(eggPos).isAir() &&
           isTurtleSandBlock(world,
                             world.getBlock(eggPos.relative(Direction::Down)));
  };

  const Pos here = blockPosition();
  if (!isInWater(world) && canLayAt(here)) {
    if (!isLayingEgg())
      setLayingEgg(true);
    if (++layEggCounter_ > 200) {
      const BlockState eggs = Blocks::TURTLE_EGG.defaultState().with(
          PropertyKind::Eggs, 1 + world.random.nextInt(4));
      if (world.setBlock(here, eggs, 3) &&
          world.getBlock(here).is(Blocks::TURTLE_EGG)) {
        world.playEntitySound("minecraft:entity.turtle.lay_egg",
                              SoundSource::Blocks, *this, 0.3f,
                              0.9f + world.random.nextFloat() * 0.2f);
        world.gameEvent(GameEventId::BlockPlace, here,
                        GameEventContext::of(this));
        setHasEgg(false);
        setInLoveTime(600);
      }
      setLayingEgg(false);
    }
    return;
  }

  setLayingEgg(false);
  if (tickCount < nextBeachSearchTick_ || navigation().isInProgress())
    return;
  nextBeachSearchTick_ = tickCount + 40;
  if (!onHomeBeach(here)) {
    if (const auto target = DefaultRandomPos::getPosTowards(
            world, *this, 16, 3, blockCenter(homePos_), std::numbers::pi / 2)) {
      navigation().moveTo(world, target->x, target->y, target->z, 1.0);
    }
    return;
  }

  std::vector<Pos> beaches;
  for (int x = -8; x <= 8; ++x) {
    for (int y = -2; y <= 2; ++y) {
      for (int z = -8; z <= 8; ++z) {
        const Pos candidate{homePos_.x + x, here.y + y, homePos_.z + z};
        if (canLayAt(candidate))
          beaches.push_back(candidate);
      }
    }
  }
  if (!beaches.empty()) {
    auto path = navigation().createPath(world, beaches, 0);
    if (path && path->canReach())
      navigation().moveTo(world, std::move(path), 1.0);
  }
}

bool Turtle::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "home_pos" || name == "has_egg" ||
         Animal::isAllowedAdditionalSaveField(name);
}

void Turtle::addAdditionalSaveData(nbt::Tag &compound) const {
  Animal::addAdditionalSaveData(compound);
  entity_nbt::addTag(
      compound, "home_pos",
      nbt::Tag::makeIntArray(
          std::vector<std::int32_t>{homePos_.x, homePos_.y, homePos_.z}));
  entity_nbt::addTag(compound, "has_egg",
                     nbt_util::byteTag(hasEgg() ? 1 : 0));
}

void Turtle::readAdditionalSaveData(const nbt::Tag &compound) {
  if (const nbt::Tag *hp = entity_nbt::field(compound, "home_pos")) {
    if (hp->isIntArray() && hp->asInts().size() == 3) {
      setHomePos(Pos{hp->asInts()[0], hp->asInts()[1], hp->asInts()[2]});
    } else if (hp->isCompound()) {
      const int x = static_cast<int>(entity_nbt::integerField(*hp, "X").value_or(0));
      const int y = static_cast<int>(entity_nbt::integerField(*hp, "Y").value_or(0));
      const int z = static_cast<int>(entity_nbt::integerField(*hp, "Z").value_or(0));
      setHomePos(Pos{x, y, z});
    }
  } else {
    setHomePos(blockPosition());
  }
  Animal::readAdditionalSaveData(compound);
  setHasEgg(entity_nbt::integerField(compound, "has_egg").value_or(0) != 0);
  wasBaby_ = isBaby();
}

} // namespace tuff
