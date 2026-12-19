#include "tuff/world/entity/item/falling_block.hpp"
#include "world/entity/internal.hpp"
#include "world/entity/entity_nbt_helpers.hpp"
#include "tuff/core/shapes.hpp"
#include "tuff/simulation/simple_entity_kernels.hpp"
#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/item/item_nbt_codec.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/world_observers.hpp"

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>
#include <string_view>

namespace tuff {
namespace {

bool isConcretePowderState(const World &world, const BlockState &state) {
  return world.hasTag(state, BlockTag::ConcretePowder);
}

BlockState solidifiedConcreteState(const BlockState &powder) {
  std::string name = powder.name();
  const auto suffix = name.rfind("_powder");
  if (suffix != std::string::npos)
    name.resize(suffix);
  return BlockState(name);
}

bool touchesWaterForConcrete(World &world, Pos pos,
                             const BlockState &replaced) {
  // Matches ConcretePowderBlock.shouldSolidify / touchesLiquid
  // (ConcretePowderBlock.java:50-75).
  if (entity_internal::isWaterFluidState(fluidStateOf(replaced)))
    return true;
  Pos testPos = pos;
  for (Direction d : {Direction::Down, Direction::Up, Direction::North,
                      Direction::South, Direction::West, Direction::East}) {
    BlockState state = world.getBlock(testPos);
    if (d != Direction::Down ||
        entity_internal::isWaterFluidState(fluidStateOf(state))) {
      testPos = pos.relative(d);
      state = world.getBlock(testPos);
      if (entity_internal::isWaterFluidState(fluidStateOf(state)) &&
          !faceSturdy(world, testPos, state, opposite(d))) {
        return true;
      }
    }
  }
  return false;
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
      static_cast<int>(std::floor(fallDistInt * fallDamagePerDistance)),
      fallDamageMax));
  const DamageKind dmgKind =
      isAnvilBlock(blockState)
          ? DamageKind::Anvil
          : (blockState.is(Blocks::POINTED_DRIPSTONE)
                 ? DamageKind::FallingStalactite
                 : DamageKind::FallingBlock);
  if (damage > 0.0f) {
    for (Entity *target : world.entitiesIn(boundingBox())) {
      if (!target || target == this || target->isRemoved() ||
          !target->isLiving())
        continue;
      target->hurt(world, dmgKind, damage);
    }
  }
  if (isAnvilBlock(blockState) && damage > 0.0f &&
      world.random.nextFloat() < 0.05f + fallDistInt * 0.05f) {
    if (auto damaged = damageAnvilState(blockState))
      blockState = *damaged;
    else
      cancelDrop = true;
  }
  return false;
}

void FallingBlockEntity::tick(World &world) {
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
    bool isRemoved() const { return self.isRemoved(); }
    Vec3 position() const { return self.position; }

    bool checkConcreteWaterContact(Pos &pos) {
      isConcrete = isConcretePowderState(world, self.blockState);
      bool stuckInWater =
          isConcrete &&
          entity_internal::isWaterFluidState(fluidStateOf(world.getBlock(pos)));
      if (isConcrete && self.deltaMovement.lengthSqr() > 1.0) {
        // Matches FallingBlockEntity.java:166-173: combined COLLIDER + SOURCE_ONLY clip
        // so an earlier dry solid collider wins over a later water source.
        const auto hit =
            world.clipBlockAndSourceFluid(self.oldPosition, self.position, &self);
        if (hit.hit && entity_internal::isWaterFluidState(
                           fluidStateOf(world.getBlock(hit.pos)))) {
          pos = hit.pos;
          stuckInWater = true;
        }
      }
      return stuckInWater;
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
      const bool mayReplace = isReplaceable(current);
      const bool wouldContinueFalling =
          ::tuff::isFree(world,
                         world.getBlock(pos.relative(Direction::Down))) &&
          (!isConcrete || !stuckInWater);
      const bool wouldSurvive =
          canSurvive(world, pos, self.blockState) && !wouldContinueFalling;
      return mayReplace && wouldSurvive;
    }

    bool placeLandedBlock(Pos pos, const BlockState &current) {
      (void)current;
      placedState = self.blockState;
      if (placedState.getView("waterlogged", "") == "false" &&
          fluidStateOf(world.getBlock(pos)).is(Fluids::water())) {
        placedState = placedState.with("waterlogged", "true");
      }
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
      } else if (isConcrete && touchesWaterForConcrete(world, pos, current)) {
        world.setBlock(pos, solidifiedConcreteState(placedState), 3);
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
  if (auto h = integerField(compound, "HurtEntities"))
    hurtEntities = *h != 0;
  if (auto fha = realField(compound, "FallHurtAmount"))
    fallDamagePerDistance = static_cast<float>(*fha);
  if (auto fhm = integerField(compound, "FallHurtMax"))
    fallDamageMax = static_cast<int>(*fhm);
  if (const nbt::Tag *td = field(compound, "TileEntityData"))
    blockData = *td;
}

bool FallingBlockEntity::readAdditionalSaveDataChecked(World &world,
                                                       const nbt::Tag &compound,
                                                       bool &unsupported,
                                                       std::string &error) {
  (void)world;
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
  return true;
}

} // namespace tuff
