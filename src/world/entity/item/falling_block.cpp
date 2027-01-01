#ifdef TUFF_CARPET
#include "mods/carpet/events.hpp"
#endif
#include "tuff/world/entity/item/falling_block.hpp"
#include "world/entity/internal.hpp"
#include "world/entity/entity_nbt_helpers.hpp"
#include "tuff/core/shapes.hpp"
#include "tuff/simulation/falling_block_core.hpp"
#include "tuff/simulation/simple_entity_kernels.hpp"
#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/item_nbt_codec.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/world_observers.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <string>
#include <string_view>

namespace tuff {
namespace {

// Mth.floor clamps to the Java int range after rounding down.
int javaFloorInt(double value) {
  if (std::isnan(value))
    return 0;
  return static_cast<int>(std::clamp<double>(
      std::floor(value), std::numeric_limits<int>::min(),
      std::numeric_limits<int>::max()));
}

void restoreFallingBlockData(World &world, Pos pos, const BlockState &state,
                             const nbt::Tag &blockData) {
  if (!state.block().hasBlockEntity() || !blockData.isCompound())
    return;
  // Matches FallingBlockEntity.java:204-219: merge TileEntityData into the
  // newly placed block entity's compound and reload with full components.
  if (auto existing = world.getBlockEntity(pos)) {
    nbt::Tag merged = saveBlockEntityWithId(*existing);
    if (!merged.isCompound())
      merged = nbt::Tag::makeCompound();
    const auto &existingDesc = blockEntityTypeDesc(existing->type);
    const auto &stateDesc = blockEntityTypeDesc(state.block().blockEntityType());
    const std::string_view forcedId =
        !existingDesc.id.empty() ? existingDesc.id : stateDesc.id;
    for (const auto &[k, v] : blockData.asCompound()) {
      merged.put(k, v);
    }
    // Always preserve the placed block entity's identity and coordinates so
    // TileEntityData.id cannot replace the placed block entity type.
    merged.put("x", nbt::Tag::makeInt(pos.x));
    merged.put("y", nbt::Tag::makeInt(pos.y));
    merged.put("z", nbt::Tag::makeInt(pos.z));
    if (!forcedId.empty())
      merged.put("id", nbt::Tag::makeString(forcedId));
    if (auto reloaded = loadBlockEntityFromNbt(merged, state);
        reloaded && reloaded->type == existing->type) {
      world.setBlockEntity(std::move(reloaded));
      world.notifyBlockEntityUpdate(pos);
      return;
    }
  }
  if (auto container = world.containerEntity(pos)) {
    if (const auto *items = blockData.get("Items"); items && items->isList()) {
      for (const auto &entry : items->asList()) {
        const auto *slotTag = entry.get("Slot");
        if (!slotTag)
          continue;
        const int slot = static_cast<int>(slotTag->asNumber());
        if (slot < 0 || slot >= container->containerSize())
          continue;
        if (auto decoded = decodeItemStackNbt(entry);
            decoded && !decoded->empty()) {
          container->setItem(slot, std::move(*decoded));
        }
      }
      container->setChanged(world);
    }
  }
}

} // namespace

FallingBlockEntity::FallingBlockEntity(World &world, Vec3 pos,
                                       BlockState state)
    : Entity("minecraft:falling_block"), blockState(std::move(state)) {
  blocksBuilding = true;
  setPos(pos);
  oldPosition = position;
  startPos = {static_cast<int>(std::floor(pos.x)),
              static_cast<int>(std::floor(pos.y)),
              static_cast<int>(std::floor(pos.z))};
  entityData_.define(kDataStartPosId, EntityDataSerializer::BlockPos, Pos{});
  entityData_.set(kDataStartPosId, startPos);
  (void)world;
}

void FallingBlockEntity::syncDataFields() {
  entityData_.set(kDataStartPosId, startPos);
}

FallingBlockEntity *FallingBlockEntity::fall(World &world, Pos pos,
                                             const BlockState &state) {
  BlockState fallen = state;
  if (fallen.getView("waterlogged", "") == "true")
    fallen = fallen.with("waterlogged", "false");
  auto entity = std::make_shared<FallingBlockEntity>(
      world, Vec3{pos.x + 0.5, double(pos.y), pos.z + 0.5}, fallen);
  if (isAnvilBlock(fallen)) {
    entity->setHurtsEntities(2.0f, 40);
  } else if (fallen.is(Blocks::SUSPICIOUS_SAND) ||
             fallen.is(Blocks::SUSPICIOUS_GRAVEL)) {
    // Matches BrushableBlock.tick (BrushableBlock.java:88-91).
    entity->cancelDrop = true;
  }
  world.setBlock(pos,
                 entity_internal::isWaterFluidState(fluidStateOf(state))
                     ? defaultState("water")
                     : airState(),
                 3);
  world.addEntity(entity);
  world.log.push_back({"entity_spawn", pos,
                       "minecraft:falling_block:" + fallen.name()});
  return entity.get();
}

bool FallingBlockEntity::causeFallDamage(World &world, double fallDist,
                                         float damageMultiplier,
                                         DamageKind kind) {
  (void)damageMultiplier;
  (void)kind;
  if (!hurtEntities)
    return false;
  const int fallDistInt = static_cast<int>(std::ceil(fallDist - 1.0));
  if (fallDistInt < 0)
    return false;
  const float damage = static_cast<float>(std::min(
      javaFloorInt(fallDistInt * fallDamagePerDistance),
      fallDamageMax));
  const DamageKind dmgKind =
      isAnvilBlock(blockState)
          ? DamageKind::Anvil
          : (blockState.is(Blocks::POINTED_DRIPSTONE)
                 ? DamageKind::FallingStalactite
                 : DamageKind::FallingBlock);
  // Even zero damage is dispatched when HurtEntities is set.
  for (Entity *target : world.entitiesIn(boundingBox())) {
    if (!target || target == this || !target->isLiving() || !target->isAlive())
      continue;
    if (auto *player = dynamic_cast<ServerPlayer *>(target);
        player && (player->isSpectator() || player->creative))
      continue;
    target->hurtServer(world, DamageSource::fromKind(dmgKind, this), damage);
  }
  if (world.hasTag(blockState, BlockTag::Anvil) && damage > 0.0f &&
      getRandom().nextFloat() < 0.05f + fallDistInt * 0.05f) {
    if (auto damaged = damageAnvilState(blockState))
      blockState = *damaged;
    else
      cancelDrop = true;
  }
  return false;
}

void FallingBlockEntity::tick(World &world) {
#ifdef TUFF_CARPET
  if (carpet::monitor::audience.fallingBlocks)
    carpet::monitor::sampleTrajectory(*this, true);
#endif
  struct WorldFallingBlockHooks {
    World &world;
    FallingBlockEntity &self;
    bool isConcrete = false;
    BlockState placedState;

    bool isBlockStateAir() const { return isAirState(self.blockState); }
    void discard() { self.discard(); }
    void handlePortal() { self.handlePortal(world); }
    int incrementTime() { return ++self.time; }
    bool isNoGravity() const { return self.isNoGravity(); }
    Vec3 &deltaMovement() { return self.deltaMovement; }
    void move(const Vec3 &movement) { self.move(world, movement); }
    void applyEffectsFromBlocks() { self.applyEffectsFromBlocks(world); }
    bool skipLanding() const {
      return !self.isAlive() && !self.forceTickAfterTeleportToDuplicate;
    }
    Vec3 position() const { return self.position; }

    bool checkConcreteWaterContact(Pos &pos) {
      isConcrete = world.hasTag(self.blockState, BlockTag::ConcretePowder);
      return falling::waterContact(world, pos, isConcrete,
                                   self.deltaMovement.lengthSqr(), [&]() -> std::optional<Pos> {
        const auto hit =
            world.clipBlockAndSourceFluid(self.oldPosition, self.position, &self);
        if (hit.hit)
          return hit.pos;
        return std::nullopt;
      });
    }

    bool isOnGround() const { return self.onGround; }
    int minY() const { return world.minY(); }
    int maxY() const { return world.maxY(); }

    void dropIfAllowed() {
      if (self.dropItem && world.rules.entityDrops)
        self.spawnAtLocation(world, itemStack(blockItem(self.blockState), 1));
    }

    BlockState getBlock(Pos pos) const { return world.getBlock(pos); }
    bool isCancelDrop() const { return self.cancelDrop; }

    bool canPlaceAt(Pos pos, const BlockState &current,
                    bool stuckInWater) const {
      return falling::canPlace(
          world, pos, current, stuckInWater, isReplaceable,
          [&](BlockState s) {
            return world.hasBlockTag(s, "minecraft:fire").value_or(false);
          },
          [&] { return canSurvive(world, pos, self.blockState); });
    }

    bool placeLandedBlock(Pos pos, const BlockState &) {
      placedState = falling::landedState(self.blockState, world.getBlock(pos));
      // Matches FallingBlockEntity.tick (FallingBlockEntity.java:197-220):
      // install the falling state first with normal updates, then invoke
      // Fallable.onLand (ConcretePowderBlock.onLand) with the captured
      // replaced state.
      if (!world.setBlock(pos, placedState, 3))
        return false;
      if (world.observers().fallingBlockLandObserver)
        world.observers().fallingBlockLandObserver(self.id, pos,
                                                   world.getBlock(pos));
      return true;
    }

    void onLanded(Pos pos, const BlockState &current) {
      if (isAnvilBlock(placedState)) {
        world.log.push_back({"anvil_land", pos, placedState.name()});
        if (!self.isSilent())
          world.levelEvent(1031, pos, 0);
      } else if (isConcrete && falling::touchesWaterForConcrete(
                     world, pos, current, [](World &w, Pos p, const BlockState &s, Direction d) {
                       return faceSturdy(w, p, s, d);
                     })) {
        world.setBlock(pos, falling::solidifiedConcreteState(placedState), 3);
      }
      if (self.blockData.has_value())
        restoreFallingBlockData(world, pos, placedState, *self.blockData);
    }

    bool shouldDropItem() const {
      return self.dropItem && world.rules.entityDrops;
    }

    void onBrokenAfterFall(Pos pos) {
      // Matches FallingBlockEntity.callOnBrokenAfterFall (FallingBlockEntity.java:245-249),
      // AnvilBlock.onBrokenAfterFall (AnvilBlock.java:92-97),
      // PointedDripstoneBlock.onBrokenAfterFall (PointedDripstoneBlock.java:284-289),
      // and BrushableBlock.onBrokenAfterFall (BrushableBlock.java:94-99).
      if (isAnvilBlock(self.blockState)) {
        if (!self.isSilent())
          world.levelEvent(1029, pos, 0);
      } else if (self.blockState.is(Blocks::POINTED_DRIPSTONE)) {
        if (!self.isSilent())
          world.levelEvent(1045, pos, 0);
      } else if (self.blockState.is(Blocks::SUSPICIOUS_SAND) ||
                 self.blockState.is(Blocks::SUSPICIOUS_GRAVEL)) {
        const Aabb box = self.boundingBox();
        const Vec3 center{(box.minX + box.maxX) * 0.5,
                          (box.minY + box.maxY) * 0.5,
                          (box.minZ + box.maxZ) * 0.5};
        const Pos centerPos{static_cast<int>(std::floor(center.x)),
                            static_cast<int>(std::floor(center.y)),
                            static_cast<int>(std::floor(center.z))};
        world.levelEventBlockState(2001, centerPos, self.blockState);
        world.gameEvent(GameEventId::BlockDestroy, center,
                        GameEventContext::of(&self, self.blockState));
      }
    }

    void dropItemNow() {
      self.spawnAtLocation(world, itemStack(blockItem(self.blockState), 1));
    }

    void onCancelDropBeforeDiscard(Pos pos) {
      if (isAnvilBlock(self.blockState))
        world.log.push_back({"anvil_broken", pos, self.blockState.name()});
    }
  };
  static_assert(FallingBlockStepHooks<WorldFallingBlockHooks>);
  stepFallingBlock(WorldFallingBlockHooks{world, *this, false, BlockState{}});
}

int FallingBlockEntity::addEntityPacketData(BlockStateIdFn stateIdOf,
                                            const void *ctx) const {
  return stateIdOf ? stateIdOf(ctx, blockState) : 0;
}

void FallingBlockEntity::addAdditionalSaveData(nbt::Tag &compound) const {
  using namespace entity_nbt;
  addTag(compound, "BlockState", encodeBlockStateTag(blockState));
  addTag(compound, "Time", intTag(3, time));
  addTag(compound, "DropItem", intTag(1, dropItem ? 1 : 0));
  addTag(compound, "HurtEntities", intTag(1, hurtEntities ? 1 : 0));
  addTag(compound, "FallHurtAmount", realTag(5, fallDamagePerDistance));
  addTag(compound, "FallHurtMax", intTag(3, fallDamageMax));
  addTag(compound, "CancelDrop", intTag(1, cancelDrop ? 1 : 0));
  if (blockData.has_value())
    addTag(compound, "TileEntityData", *blockData);
}

void FallingBlockEntity::readAdditionalSaveData(const nbt::Tag &compound) {
  using namespace entity_nbt;
  if (const nbt::Tag *bs = field(compound, "BlockState")) {
    BlockState parsed;
    if (decodeBlockStateTag(*bs, parsed))
      blockState = parsed;
  }
  if (auto t = integerField(compound, "Time"))
    time = static_cast<int>(*t);
  if (auto d = integerField(compound, "DropItem"))
    dropItem = *d != 0;
  if (auto c = integerField(compound, "CancelDrop"))
    cancelDrop = *c != 0;
  // TagValueInput.getBooleanOr uses NumericTag.byteValue(), including
  // floor followed by narrowing for float/double tags.
  if (auto h = integerField(compound, "HurtEntities")) {
    hurtEntities = static_cast<std::uint8_t>(*h) != 0;
  } else if (auto value = realField(compound, "HurtEntities")) {
    hurtEntities = static_cast<std::uint8_t>(javaFloorInt(*value)) != 0;
  } else {
    hurtEntities = tagBundle().hasTag(blockState, BlockTag::Anvil);
  }
  fallDamagePerDistance =
      static_cast<float>(realField(compound, "FallHurtAmount").value_or(0.0));
  if (auto max = integerField(compound, "FallHurtMax"))
    fallDamageMax = static_cast<int>(*max);
  else
    fallDamageMax = javaFloorInt(realField(compound, "FallHurtMax").value_or(40));
  if (const nbt::Tag *td = field(compound, "TileEntityData"))
    blockData = *td;
}

bool FallingBlockEntity::readAdditionalSaveDataChecked(World &world,
                                                       const nbt::Tag &compound,
                                                       bool &unsupported,
                                                       std::string &error) {
  using namespace entity_nbt;
  if (const nbt::Tag *bs = field(compound, "BlockState")) {
    BlockState parsed;
    if (!decodeBlockStateTag(*bs, parsed)) {
      unsupported = true;
      error = "unsupported falling_block BlockState";
      return false;
    }
  }
  readAdditionalSaveData(compound);
  // During decode the entity may not have been added to its world yet.
  const auto *hurt = field(compound, "HurtEntities");
  if (!hurt || !hurt->isNumeric())
    hurtEntities = world.hasTag(blockState, BlockTag::Anvil);
  return true;
}

} // namespace tuff
