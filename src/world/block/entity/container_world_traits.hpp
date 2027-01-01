#pragma once
#ifdef TUFF_PLUGIN_LOADER
#include "mods/plugin_loader/bridge/production.hpp"
#endif
// Thin World adapter traits specializing `tuff::sim::ContainerWorldTraits<World>`
// so `World` and `FixedGridWorld` execute the exact same storage block kernels.
#include "tuff/simulation/containers/crafter_core.hpp"
#include "tuff/simulation/containers/dispenser_core.hpp"
#include "tuff/simulation/containers/furnace_core.hpp"
#include "tuff/simulation/containers/hopper_core.hpp"
#include "tuff/simulation/containers/storage_blocks_core.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/block/redstone.hpp"
#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/entity/entity_section_manager.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/mob/tamable_and_pets.hpp"
#include "tuff/world/fluid/fluid.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_diagnostics.hpp"

#include <memory>
#include <optional>
#include <span>
#include <utility>

namespace tuff::detail {

bool tryEjectIntoExtraTargetsWorld(World &world, Pos pos,
                                   HopperBlockEntity &self, Pos targetPos,
                                   Direction fromDir);
std::optional<bool> trySuckFromExtraTargetsWorld(World &world,
                                                 HopperBlockEntity &self,
                                                 Pos abovePos);

bool isPortalPlacementAtWorld(World &world, Pos pos,
                              Direction forwardDirection);
void onShulkerBoxDispensedWorld(World &world, Pos pos, const BlockState &state,
                                Pos target, const BlockState &placed,
                                const ItemStack &stack);
bool spawnDispensedMinecartWorld(World &world, Vec3 cartPos, const Item &item,
                                 const ItemStack &stack);
std::optional<bool> tryDropperInsertExtraWorld(World &world, Pos targetPos,
                                                 Direction facing,
                                                 const ItemStack &single);
std::optional<ItemStack> tryHostCustomDispenseWorld(
    World &world, Pos pos, const BlockState &state, Direction facing,
    DispenserBlockEntity &entity, int slot, const Item &item,
    const ItemStack &stack);

std::optional<sim::SimCraftingMatch>
#ifdef TUFF_PLUGIN_LOADER
matchCrafterRecipeWorld(World &, Pos, CrafterBlockEntity &, plugin::Production * = nullptr);
#else
matchCrafterRecipeWorld(World &world, Pos pos, CrafterBlockEntity &crafter);
#endif
std::optional<ItemStack>
tryCrafterInsertExtraWorld(World &world, Pos targetPos,
                           const ItemStack &remaining);
std::optional<sim::SimSmeltingMatch>
matchFurnaceRecipeWorld(AbstractFurnaceBlockEntity &furnace,
                        const ItemStack &ingredient);

} // namespace tuff::detail

namespace tuff::sim {

template <> struct ContainerWorldTraits<World> {
#ifdef TUFF_PLUGIN_LOADER
  struct Production : plugin::Production {
    bool fuel(World &world, Pos pos, const ItemStack &fuel, const ItemStack &input,
              int &duration) {
      return allow(world, nullptr, TP_FUEL, pos, fuel.id(), input.id(), 0,
                   duration, 32767);
    }
    bool smelt(World &world, Pos pos, ItemStack &result, std::string_view recipe,
               int capacity) {
      return allow(world, nullptr, TP_SMELT, pos, result.id(), recipe, 0,
                   result.count, capacity);
    }
  };
#endif
  static bool hasCatSittingOnChest(const World &world, Pos pos) {
    const Aabb box{static_cast<double>(pos.x), static_cast<double>(pos.y + 1),
                   static_cast<double>(pos.z), pos.x + 1.0, pos.y + 2.0,
                   pos.z + 1.0};
    for (const Entity *entity : world.entitiesIn(box)) {
      if (!entity || entity->isRemoved())
        continue;
      if (const auto *cat = dynamic_cast<const Cat *>(entity);
          cat && cat->isInSittingPose()) {
        return true;
      }
    }
    return false;
  }

  static bool isCopperChest(const World &world,
                            const BlockState &state) noexcept {
    return world.hasTag(state, BlockTag::CopperChests);
  }

  static bool canChestsConnect(const World &world, const BlockState &a,
                               const BlockState &b) noexcept {
    if (!isChestBlockState(a) || !isChestBlockState(b))
      return false;
    if (a.sameBlock(b))
      return true;
    return world.hasTag(a, BlockTag::CopperChests) &&
           world.hasTag(b, BlockTag::CopperChests);
  }

  static bool hasContainer(const World &world, Pos pos) {
    return static_cast<bool>(world.containerEntity(pos));
  }

  static bool isContainerStillAt(const World &world, Pos pos,
                                 const ContainerBlockEntity &h) {
    return !h.removed && world.containerEntity(pos).get() == &h;
  }

  static std::span<const ItemStack> containerItems(const World &world,
                                                   Pos pos) {
    if (auto entity = world.containerEntity(pos))
      return entity->items;
    return {};
  }

  static int singleComparatorSignal(const World &world, Pos pos) {
    auto entity = world.containerEntity(pos);
    return entity ? entity->singleContainerComparatorSignal() : 0;
  }

  static void unpackContainerLoot(World &world, Pos pos) {
    if (auto entity = world.containerEntity(pos))
      entity->unpackLootTable(world, nullptr);
  }

  static bool isTrappedChestContainer(const World &world, Pos pos) {
    auto entity = world.containerEntity(pos);
    return entity && entity->type == BlockEntityType::TrappedChest;
  }

  static int containerOpenCount(const World &world, Pos pos) {
    auto entity = world.containerEntity(pos);
    return entity ? entity->openCount : 0;
  }

  static void ensureContainer(World &world, Pos pos, const BlockState &state) {
    ensureContainerBlockEntity(world, pos, state);
  }

  static void recheckContainerOpen(World &world, Pos pos,
                                   const BlockState &state) {
    containerRecheckOpen(world, pos, state);
  }

  static void updateNeighbourForOutputSignal(World &world, Pos pos,
                                             const Block &block) {
    world.updateNeighbourForOutputSignal(pos, block);
  }

  static void scheduleWaterTick(World &world, Pos pos) {
    world.scheduleFluidTick(pos, FluidRef(Fluids::water()),
                            Fluids::water().tickDelay());
  }

  static bool isShulkerBoxNotClosed(const World &world, Pos pos) {
    auto box = shulkerBoxEntityAt(world, pos);
    return box && box->animationStatus != ShulkerAnimationStatus::Closed;
  }

  static bool noCollision(World &world, const Aabb &box) {
    return world.noCollision(nullptr, box);
  }

  static void spawnItemEntity(World &world, Vec3 pos, ItemStack stack,
                              Vec3 motion) {
    world.addEntity(
        std::make_shared<ItemEntity>(world, pos, std::move(stack), motion));
  }

  static void dropItemStackScattered(World &world, Pos pos, ItemStack stack) {
    dropItemStackScatteredT<World, ContainerWorldTraits<World>>(
        world, pos, std::move(stack));
  }

  static void gameEventBlockChange(World &world, Pos pos,
                                   const BlockState &state) {
    world.gameEvent(GameEventId::BlockChange, pos, GameEventContext::of(state));
  }

  static void levelEventComposterFill(World &world, Pos pos, int data) {
    world.levelEvent(LevelEvents::COMPOSTER_FILL, pos, data);
  }

  // -------------------------------------------------------------------------
  // HopperCore Traits
  // -------------------------------------------------------------------------
  using HopperHandle = HopperBlockEntity;
  static bool ejectItems(World &world, Pos pos, HopperHandle &self);
  using ResolvedView = ResolvedContainerView;

  static ContainerKind containerKindOf(BlockEntityType type) noexcept {
    switch (type) {
    case BlockEntityType::Chest:
      return ContainerKind::Chest;
    case BlockEntityType::TrappedChest:
      return ContainerKind::TrappedChest;
    case BlockEntityType::Barrel:
      return ContainerKind::Barrel;
    case BlockEntityType::ShulkerBox:
      return ContainerKind::ShulkerBox;
    case BlockEntityType::Hopper:
      return ContainerKind::Hopper;
    case BlockEntityType::Dispenser:
      return ContainerKind::Dispenser;
    case BlockEntityType::Dropper:
      return ContainerKind::Dropper;
    case BlockEntityType::Crafter:
      return ContainerKind::Crafter;
    case BlockEntityType::Furnace:
      return ContainerKind::Furnace;
    case BlockEntityType::BlastFurnace:
      return ContainerKind::BlastFurnace;
    case BlockEntityType::Smoker:
      return ContainerKind::Smoker;
    case BlockEntityType::BrewingStand:
      return ContainerKind::BrewingStand;
    default:
      return ContainerKind::Unknown;
    }
  }

  static bool doesNotBlockHoppers(const World &world,
                                  const BlockState &aboveState) {
    auto tagged =
        world.hasBlockTag(aboveState, "minecraft:does_not_block_hoppers");
    return tagged && *tagged;
  }

  static std::shared_ptr<HopperHandle> hopperAt(World &world, Pos pos) {
    return hopperEntityAt(world, pos);
  }

  static void unpackHopperLoot(World &world, HopperHandle &self) {
    self.unpackLootTable(world, nullptr);
  }

  static Pos hopperPos(const HopperHandle &h) noexcept { return h.pos; }
  static Direction hopperFacing(const HopperHandle &h) noexcept {
    return h.facing;
  }
  static void setHopperFacing(HopperHandle &h, Direction dir) noexcept {
    h.facing = dir;
  }
  static int hopperSize(const HopperHandle &h) { return h.containerSize(); }
  static const ItemStack &hopperGetItem(const HopperHandle &h, int slot) {
    return h.getItem(slot);
  }
  static void hopperSetItem(HopperHandle &h, int slot, const ItemStack &stack) {
    h.setItem(slot, stack);
  }
  static ItemStack hopperRemoveItem(HopperHandle &h, int slot, int amount) {
    return h.removeItem(slot, amount);
  }
  static bool hopperIsEmpty(const HopperHandle &h) { return h.isEmpty(); }
  static bool hopperIsFull(const HopperHandle &h) {
    return h.isInventoryFull();
  }
  static int hopperCooldown(const HopperHandle &h) noexcept {
    return h.cooldownTime;
  }
  static void setHopperCooldownNoWake(HopperHandle &h, int time) noexcept {
    h.setCooldown(nullptr, time);
  }
  static void setHopperCooldown(World &world, HopperHandle &h, int time) {
    h.setCooldown(&world, time);
  }
  static bool hopperIsOnCooldown(const HopperHandle &h) noexcept {
    return h.isOnCooldown();
  }
  static bool hopperIsOnCustomCooldown(const HopperHandle &h) noexcept {
    return h.isOnCustomCooldown();
  }
  static std::int64_t hopperTickedGameTime(const HopperHandle &h) noexcept {
    return h.tickedGameTime;
  }
  static void setHopperTickedGameTime(HopperHandle &h,
                                      std::int64_t now) noexcept {
    h.tickedGameTime = now;
  }
  static void setHopperChanged(World &world, HopperHandle &h) {
    h.setChanged(world);
  }
  static void wakeHopper(World &world, Pos pos) {
    if (auto h = hopperAt(world, pos))
      h->wake(world);
  }
  static void wakeHopperHandle(World &world, HopperHandle &h) {
    h.wake(world);
  }
  static void onHopperPoweredChanged(World &world, Pos pos,
                                     bool shouldBeEnabled) {
    if (shouldBeEnabled)
      wakeHopper(world, pos);
  }
  static void onCachedEmptyCheck(World &world) noexcept {
    ++world.diagnostics().containerTickStats.cachedEmptyChecks;
  }
  static void onCachedFullCheck(World &world) noexcept {
    ++world.diagnostics().containerTickStats.cachedFullChecks;
  }

  static ResolvedView resolveView(World &world, Pos pos) {
    return resolveContainerView(world, pos, true, false);
  }
  static ResolvedView viewForHopper(World &world, HopperHandle &h) {
    ResolvedView v;
    v.first = world.containerEntity(h.pos);
    if (v.first.get() != &h || h.removed)
      return {};
    return v;
  }
  static bool viewValid(const ResolvedView &v) noexcept { return v.valid(); }
  static int viewSize(const ResolvedView &v) { return v.size(); }
  static int viewFirstSize(const ResolvedView &v) {
    return v.first ? v.first->containerSize() : 0;
  }
  static bool viewHasSecond(const ResolvedView &v) noexcept {
    return v.second != nullptr;
  }
  static bool viewIsEmpty(const ResolvedView &v) {
    if (!v.first)
      return true;
    return v.first->isEmpty() && (!v.second || v.second->isEmpty());
  }
  static bool viewIsFull(const ResolvedView &v) {
    if (!v.valid())
      return true;
    if (!v.second)
      return v.first->isInventoryFull();
    return v.first->isInventoryFull() && v.second->isInventoryFull();
  }
  static bool viewIsSingleHopper(const ResolvedView &v) noexcept {
    return v.first && !v.second && v.first->type == BlockEntityType::Hopper;
  }
  static HopperHandle *viewAsSingleHopper(ResolvedView &v) noexcept {
    if (!viewIsSingleHopper(v))
      return nullptr;
    return static_cast<HopperBlockEntity *>(v.first.get());
  }
  static bool viewIsSingleFurnace(const ResolvedView &v) noexcept {
    return v.first && !v.second &&
           AbstractFurnaceBlockEntity::matchesType(v.first->type);
  }
  static ContainerKind viewKindAtSlot(const ResolvedView &v, int slot) noexcept {
    if (!v.first)
      return ContainerKind::Unknown;
    const int firstSize = v.first->containerSize();
    if (slot < firstSize)
      return containerKindOf(v.first->type);
    return v.second ? containerKindOf(v.second->type) : ContainerKind::Unknown;
  }
  static const ItemStack &viewGetItem(const ResolvedView &v, int slot) {
    return v.getItem(slot);
  }
  static bool viewCanPlaceItem(const ResolvedView &v, int slot,
                               const ItemStack &stack) {
    if (!v.first || slot < 0)
      return false;
    const int firstSize = v.first->containerSize();
    if (slot < firstSize)
      return v.first->canPlaceItem(slot, stack);
    return v.second && v.second->canPlaceItem(slot - firstSize, stack);
  }
  static void viewSetItem(World &world, ResolvedView &v, int slot,
                          const ItemStack &stack) {
    v.setItem(world, slot, stack);
  }
  static ItemStack viewRemoveItem(World &world, ResolvedView &v, int slot,
                                  int amount) {
    if (!v.first || slot < 0)
      return {};
    const int firstSize = v.first->containerSize();
    ContainerBlockEntity &src = slot < firstSize ? *v.first : *v.second;
    const int localSlot = slot < firstSize ? slot : slot - firstSize;
    if (src.type == BlockEntityType::Crafter)
      src.unpackLootTable(world, nullptr);
    return src.removeItem(localSlot, amount);
  }
  static void viewRestoreItem(ResolvedView &v, int slot,
                              const ItemStack &original) {
    if (!v.first || slot < 0)
      return;
    const int firstSize = v.first->containerSize();
    ContainerBlockEntity &src = slot < firstSize ? *v.first : *v.second;
    const int localSlot = slot < firstSize ? slot : slot - firstSize;
    src.setItem(localSlot, original);
  }
  static void viewSetChanged(World &world, ResolvedView &v) {
    v.setChanged(world);
  }
  static void onFailedChestPull(World &world, HopperHandle &hopper,
                                const ResolvedView &src) {
    const auto observed = [&](const auto &half) {
      return half && !half->isEmpty() &&
             hopper_detail::hasNearbyComparator(world, half->pos);
    };
    if (observed(src.first) || observed(src.second))
      hopper.retryTransfer = true;
  }
  static void viewSetHalfChanged(World &world, ResolvedView &v, int slot) {
    if (!v.first || slot < 0)
      return;
    const int firstSize = v.first->containerSize();
    ContainerBlockEntity &src = slot < firstSize ? *v.first : *v.second;
    src.setChanged(world);
  }
  static void viewUnpackLoot(World &world, const ResolvedView &v,
                             bool skipCrafter) {
    if (v.first &&
        (!skipCrafter || v.first->type != BlockEntityType::Crafter)) {
      v.first->unpackLootTable(world, nullptr);
    }
    if (v.second &&
        (!skipCrafter || v.second->type != BlockEntityType::Crafter)) {
      v.second->unpackLootTable(world, nullptr);
    }
  }

  static bool tryEjectIntoExtraTargets(World &world, Pos pos,
                                       HopperHandle &self, Pos targetPos,
                                       Direction fromDir) {
    return tuff::detail::tryEjectIntoExtraTargetsWorld(world, pos, self,
                                                       targetPos, fromDir);
  }
  static std::optional<bool> trySuckFromExtraTargets(World &world,
                                                     HopperHandle &self,
                                                     Pos abovePos) {
    return tuff::detail::trySuckFromExtraTargetsWorld(world, self, abovePos);
  }
  template <typename Fn>
  static void forEachItemEntityInAabb(World &world, const Aabb &box, Fn &&fn) {
    world.forEachEntityInFlags(
        box, static_cast<std::uint8_t>(EntitySectionFlag::Item),
        [&](Entity &entity) -> bool {
          if (!entity.isItemEntity() || entity.isRemoved())
            return true;
          auto &itemEntity = static_cast<ItemEntity &>(entity);
          if (itemEntity.item.empty())
            return true;
          return fn(itemEntity);
        });
  }
  static ItemEntity *asItemEntity(Entity &e) noexcept {
    return e.isItemEntity() ? static_cast<ItemEntity *>(&e) : nullptr;
  }
  static bool isItemEntityRemoved(const ItemEntity &e) noexcept {
    return e.isRemoved();
  }
  static const ItemStack &itemEntityStack(const ItemEntity &e) noexcept {
    return e.item;
  }
  static void updateItemEntityStack(World &, ItemEntity &e,
                                    ItemStack nextStack, bool discardIfEmpty) {
    e.item = std::move(nextStack);
    e.syncDataFields();
    if (discardIfEmpty && e.item.empty())
      e.discard();
  }

  // -------------------------------------------------------------------------
  // DispenserCore Traits
  // -------------------------------------------------------------------------
  using DispenserHandle = DispenserBlockEntity;

  static std::shared_ptr<DispenserHandle> dispenserAt(World &world, Pos pos) {
    return dispenserEntityAt(world, pos);
  }
  static int dispenserSize(const DispenserHandle &d) {
    return d.containerSize();
  }
  static const ItemStack &dispenserGetItem(const DispenserHandle &d, int slot) {
    return d.getItem(slot);
  }
  static void dispenserSetItem(DispenserHandle &d, int slot,
                               const ItemStack &stack) {
    d.setItem(slot, stack);
  }
  static int dispenserMaxStackSize(const DispenserHandle &d,
                                   const ItemStack &stack) {
    return d.maxStackSize(stack);
  }
  static void setDispenserChanged(World &world, DispenserHandle &d) {
    d.setChanged(world);
  }
  static void unpackDispenserLoot(World &world, DispenserHandle &d) {
    d.unpackLootTable(world, nullptr);
  }

  static int randomNextInt(World &world, int bound) {
    return world.random.nextInt(bound);
  }
  static double randomNextDouble(World &world) {
    return world.random.nextDouble();
  }
  static double randomNextGaussian(World &world) {
    return world.random.nextGaussian();
  }

  static bool tntExplodes(const World &world) noexcept {
    return world.rules.tntExplodes;
  }
  static bool waterEvaporates(const World &world) noexcept {
    return world.waterEvaporates || world.dimension().waterEvaporates;
  }
  static bool isBlockReplaceable(const World &, const BlockState &state) {
    return tuff::isReplaceable(state);
  }
  static bool faceSturdy(World &world, Pos pos, const BlockState &state,
                         Direction dir) {
    return tuff::faceSturdy(world, pos, state, dir);
  }
  static bool hasTag(const World &world, const BlockState &state,
                     BlockTag tag) {
    return world.hasTag(state, tag);
  }

  static bool isBlockPlacementObstructedByEntity(World &world, Pos target) {
    const Aabb box{static_cast<double>(target.x),
                   static_cast<double>(target.y),
                   static_cast<double>(target.z),
                   target.x + 1.0,
                   target.y + 1.0,
                   target.z + 1.0};
    for (const Entity *e : world.entitiesIn(box)) {
      if (!e || e->isRemoved() || !e->blocksBuilding)
        continue;
      if (box.intersects(e->boundingBox()))
        return true;
    }
    return false;
  }

  static void emitDispenseEvents(World &world, Pos pos, Direction facing,
                                 int soundEvent) {
    world.levelEvent(soundEvent, pos, 0);
    world.levelEvent(LevelEvents::PARTICLES_SHOOT_SMOKE, pos,
                     static_cast<int>(facing));
  }
  static void logDispense(World &world, Pos pos, std::string_view kind,
                          std::string_view detail) {
    world.log.push_back({std::string(kind), pos, std::string(detail)});
  }

  static void spawnDispensedItem(World &world, Pos, Vec3 spawnPos,
                                 ItemStack stack, Vec3 motion) {
    world.addEntity(
        std::make_shared<ItemEntity>(world, spawnPos, std::move(stack), motion));
  }
  static void spawnDispensedTnt(World &world, Pos target) {
    world.spawnPrimedTnt(
        {target.x + 0.5, static_cast<double>(target.y), target.z + 0.5});
    world.playSound("minecraft:entity.tnt.primed", SoundSource::Blocks, target,
                    1.0f, 1.0f);
    world.gameEvent(GameEventId::EntityPlace, target);
  }
  static bool spawnDispensedMinecart(World &world, Vec3 cartPos,
                                     const Item &item, const ItemStack &stack) {
    return tuff::detail::spawnDispensedMinecartWorld(world, cartPos, item,
                                                     stack);
  }

  static void onBucketFluidPlaced(World &world, Pos target,
                                  const Fluid &fluid) {
    const std::string_view soundId =
        fluid.isSame(Fluids::lava())
            ? std::string_view{"minecraft:item.bucket.empty_lava"}
            : std::string_view{"minecraft:item.bucket.empty"};
    world.playSound(soundId, SoundSource::Blocks, target, 1.0f, 1.0f);
    world.gameEvent(GameEventId::FluidPlace, target);
  }
  static void onBucketFluidEvaporated(World &world, Pos target) {
    const float pitch =
        2.6f + (world.random.nextFloat() - world.random.nextFloat()) * 0.8f;
    world.playSound("minecraft:block.fire.extinguish", SoundSource::Blocks,
                    target, 0.5f, pitch);
  }
  static void onFluidPickedUp(World &world, Pos pos, Pos target,
                              const Item &picked) {
    world.gameEvent(GameEventId::FluidPickup, target);
    world.log.push_back({"dispense_pickup", pos, picked.name()});
  }
  static void hurtFlintAndSteel(World &world, ItemStack &stack) {
    stack.hurtAndBreak(1, false, &world.random);
  }
  static bool isPortalPlacementAt(World &world, Pos target, Direction facing) {
    return tuff::detail::isPortalPlacementAtWorld(world, target, facing);
  }
  static void onFlintAndSteelPlacedFire(World &world, Pos pos,
                                        const BlockState &state, Pos target,
                                        bool soul) {
    world.gameEvent(GameEventId::BlockPlace, target,
                    GameEventContext::of(state));
    world.log.push_back(
        {"dispense_fire", pos, soul ? "minecraft:soul_fire" : "minecraft:fire"});
  }
  static void onFlintAndSteelLitBlock(World &world, Pos pos,
                                      const BlockState &state, Pos target,
                                      const BlockState &targetState) {
    world.gameEvent(GameEventId::BlockChange, target,
                    GameEventContext::of(state));
    world.log.push_back({"dispense_ignite_block", pos, targetState.name()});
  }
  static void onFlintAndSteelIgnitedTnt(World &world, Pos pos) {
    world.log.push_back({"dispense_ignite_tnt", pos, "minecraft:tnt"});
  }
  static void onShulkerBoxDispensed(World &world, Pos pos,
                                    const BlockState &state, Pos target,
                                    const BlockState &placed,
                                    const ItemStack &stack) {
    tuff::detail::onShulkerBoxDispensedWorld(world, pos, state, target, placed,
                                             stack);
  }
  static void onDispenserFail(World &world, Pos pos, const BlockState &state) {
    world.levelEvent(LevelEvents::SOUND_DISPENSER_FAIL, pos, 0);
    world.gameEvent(GameEventId::BlockActivate, pos,
                    GameEventContext::of(state));
    world.log.push_back({"dispense_fail", pos, ""});
  }
  static void onDropperFail(World &world, Pos pos) {
    world.levelEvent(LevelEvents::SOUND_DISPENSER_FAIL, pos, 0);
    world.log.push_back({"drop_fail", pos, ""});
  }
  static std::optional<bool> tryDropperInsertExtra(World &world, Pos targetPos,
                                                   Direction facing,
                                                   const ItemStack &single) {
    return tuff::detail::tryDropperInsertExtraWorld(world, targetPos, facing,
                                                    single);
  }
  static std::optional<ItemStack> tryHostCustomDispense(
      World &world, Pos pos, const BlockState &state, Direction facing,
      DispenserHandle &entity, int slot, const Item &item,
      const ItemStack &stack) {
    return tuff::detail::tryHostCustomDispenseWorld(world, pos, state, facing,
                                                    entity, slot, item, stack);
  }

  // -------------------------------------------------------------------------
  // CrafterCore Traits
  // -------------------------------------------------------------------------
  using CrafterHandle = CrafterBlockEntity;

  static std::shared_ptr<CrafterHandle> crafterAt(World &world, Pos pos) {
    return crafterEntityAt(world, pos);
  }
  static const ItemStack &crafterGetItem(const CrafterHandle &c, int slot) {
    return c.getItem(slot);
  }
  static void crafterSetItem(CrafterHandle &c, int slot,
                             const ItemStack &stack) {
    c.setItem(slot, stack);
  }
  static void setCrafterChanged(World &world, CrafterHandle &c) {
    c.setChanged(world);
  }
  static void setCrafterTriggered(World &world, Pos pos, bool triggered) {
    if (auto c = crafterAt(world, pos))
      c->triggered = triggered;
  }
  static int crafterCraftingTicksRemaining(const CrafterHandle &c) noexcept {
    return c.craftingTicksRemaining;
  }
  static void setCrafterCraftingTicksRemaining(CrafterHandle &c,
                                               int ticks) noexcept {
    c.craftingTicksRemaining = ticks;
  }
  static int crafterAnalogSignal(const World &world, Pos pos) {
    auto crafter = crafterEntityAt(world, pos);
    return crafter ? crafter->getRedstoneSignal() : 0;
  }
#ifdef TUFF_PLUGIN_LOADER
  static std::optional<SimCraftingMatch>
  matchCraftingRecipe(World &world, Pos pos, CrafterHandle &crafter,
                      plugin::Production &craft) {
    return tuff::detail::matchCrafterRecipeWorld(world, pos, crafter, &craft);
  }
#endif
  static std::optional<SimCraftingMatch>
  matchCraftingRecipe(World &world, Pos pos, CrafterHandle &crafter) {
    return tuff::detail::matchCrafterRecipeWorld(world, pos, crafter);
  }
  static std::optional<ItemStack>
  tryCrafterInsertExtra(World &world, Pos targetPos,
                        const ItemStack &remaining) {
    return tuff::detail::tryCrafterInsertExtraWorld(world, targetPos,
                                                      remaining);
  }
  static void emitCrafterCraftEvents(World &world, Pos pos, Direction dir) {
    world.levelEvent(LevelEvents::SOUND_CRAFTER_CRAFT, pos, 0);
    world.levelEvent(LevelEvents::PARTICLES_SHOOT_WHITE_SMOKE, pos,
                     static_cast<int>(dir));
  }
  static void emitCrafterFailEvent(World &world, Pos pos) {
    world.levelEvent(LevelEvents::SOUND_CRAFTER_FAIL, pos, 0);
  }

  // -------------------------------------------------------------------------
  // FurnaceCore Traits
  // -------------------------------------------------------------------------
  using FurnaceHandle = AbstractFurnaceBlockEntity;

  static ContainerKind furnaceKind(const FurnaceHandle &f) noexcept {
    return containerKindOf(f.type);
  }
  static int furnaceLitTimeRemaining(const FurnaceHandle &f) noexcept {
    return f.litTimeRemaining;
  }
  static void setFurnaceLitTimeRemaining(FurnaceHandle &f, int v) noexcept {
    f.litTimeRemaining = v;
  }
  static int furnaceLitTotalTime(const FurnaceHandle &f) noexcept {
    return f.litTotalTime;
  }
  static void setFurnaceLitTotalTime(FurnaceHandle &f, int v) noexcept {
    f.litTotalTime = v;
  }
  static int furnaceCookingTimer(const FurnaceHandle &f) noexcept {
    return f.cookingTimer;
  }
  static void setFurnaceCookingTimer(FurnaceHandle &f, int v) noexcept {
    f.cookingTimer = v;
  }
  static int furnaceCookingTotalTime(const FurnaceHandle &f) noexcept {
    return f.cookingTotalTime;
  }
  static void setFurnaceCookingTotalTime(FurnaceHandle &f, int v) noexcept {
    f.cookingTotalTime = v;
  }
  static const ItemStack &furnaceGetItem(const FurnaceHandle &f, int slot) {
    return f.getItem(slot);
  }
  static void setFurnaceSlotItem(World &, FurnaceHandle &f, int slot,
                                 const ItemStack &stack) {
    f.setItem(slot, stack);
  }
  static void shrinkFurnaceInput(World &, FurnaceHandle &f) {
    (void)f.removeItem(0, 1);
  }
  static int furnaceMaxStackSize(const FurnaceHandle &f,
                                 const ItemStack &stack) {
    return f.maxStackSize(stack);
  }
  static void setFurnaceChanged(World &world, FurnaceHandle &f) {
    f.setChanged(world);
  }
  static std::optional<SimSmeltingMatch>
  matchSmeltingRecipe(World &, FurnaceHandle &f, const ItemStack &ingredient) {
    return tuff::detail::matchFurnaceRecipeWorld(f, ingredient);
  }
  static void onFurnaceRecipeCooked(World &, FurnaceHandle &f,
                                    const std::string &recipeId) {
    int &used = f.recipesUsed[recipeId];
    used = static_cast<int>(static_cast<std::uint32_t>(used) + 1u);
  }
};

} // namespace tuff::sim
