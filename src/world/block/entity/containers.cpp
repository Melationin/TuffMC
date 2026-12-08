#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/entity/entity_section_manager.hpp"
#include "tuff/world/block/bonemeal.hpp"
#include "tuff/world/block/copper_family.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/entity/item/experience_orb.hpp"
#include "tuff/world/entity/mob/ageable_mob.hpp"
#include "tuff/world/entity/mob/equine.hpp"
#include "tuff/world/entity/mob/golems.hpp"
#include "tuff/world/entity/mob/happy_ghast.hpp"
#include "tuff/world/entity/mob/livestock.hpp"
#include "tuff/world/entity/mob/tadpole_and_nautilus.hpp"
#include "tuff/world/entity/mob/tamable_and_pets.hpp"
#include "tuff/world/entity/mob/wave2_animals.hpp"
#include "tuff/world/entity/mob/wither.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectile/thrown_potion.hpp"
#include "tuff/world/fluid/fluid_flow.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_tags.hpp"
#include "tuff/world/item/item_use.hpp"
#include "tuff/world/item/potion_brewing.hpp"
#include "tuff/world/item/recipe.hpp"
#include "tuff/world/block/redstone.hpp"
#include "tuff/world/loot/loot_table.hpp"
#include "tuff/world/loot/loot_table_registry.hpp"
#include "tuff/core/shapes.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include "tuff/world/level/block_entity_tickers.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "tuff/world/level/map_data.hpp"
#include "tuff/world/level/portal.hpp"
#include "tuff/world/level/world_diagnostics.hpp"
#include "tuff/world/level/world_observers.hpp"

namespace tuff {

namespace detail {
const nbt::Tag &itemPrototypeData();
} // namespace detail

void restoreMobBucketData(World &world, Entity &entity, const ItemStack &stack);

void recordHopperContainerWatcher(
    const HopperBlockEntity *hopper,
    const std::shared_ptr<ContainerBlockEntity> &container);
void unregisterHopperSleepWatchers(World &world, Pos pos,
                                   const HopperBlockEntity *hopper);

namespace {

inline double randomTriangle(Random &rng, double origin, double deviation) {
  return origin + deviation * (rng.nextDouble() - rng.nextDouble());
}

inline int effectiveMaxStack(const ItemStack &stack) {
  return std::min(99, stack.maxStackSize());
}

inline bool stacksCanMerge(const ItemStack &a, const ItemStack &b) {
  return a.isSameItemSameComponents(b) && a.count < effectiveMaxStack(a);
}

inline Direction horizontalClockWise(Direction d) {
  switch (d) {
  case Direction::North: return Direction::East;
  case Direction::East:  return Direction::South;
  case Direction::South: return Direction::West;
  case Direction::West:  return Direction::North;
  default: return d;
  }
}

inline Direction horizontalCounterClockWise(Direction d) {
  return horizontalClockWise(horizontalClockWise(horizontalClockWise(d)));
}

bool isChestBlocked(const World &world, Pos pos) {
  if (isRedstoneConductor(world.getBlock(pos.relative(Direction::Up))))
    return true;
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

// SectionPos key matching World entitySectionStorage layout.
inline std::uint64_t hopperSectionPosKey(int x, int y, int z) {
  return (static_cast<std::uint64_t>(x) & 0x3FFFFFFull) << 38 |
         (static_cast<std::uint64_t>(z) & 0x3FFFFFFull) << 12 |
         (static_cast<std::uint64_t>(y) & 0xFFFull);
}

inline Aabb hopperSuckAabbWorld(Pos pos) {
  // Hopper.SUCK_AABB = Block.column(16.0, 11.0, 32.0) -> [0, 11/16, 0, 1, 2, 1].
  return {static_cast<double>(pos.x),
          static_cast<double>(pos.y) + 11.0 / 16.0,
          static_cast<double>(pos.z),
          static_cast<double>(pos.x) + 1.0,
          static_cast<double>(pos.y) + 2.0,
          static_cast<double>(pos.z) + 1.0};
}

void registerHopperSuckItemWatchers(World &world, Pos pos,
                                    const std::shared_ptr<HopperBlockEntity> &hopper) {
  const Aabb box = hopperSuckAabbWorld(pos);
  const int x0 = static_cast<int>(std::floor(box.minX - 2.0)) >> 4;
  const int y0 = static_cast<int>(std::floor(box.minY - 4.0)) >> 4;
  const int z0 = static_cast<int>(std::floor(box.minZ - 2.0)) >> 4;
  const int x1 = static_cast<int>(std::floor(box.maxX + 2.0)) >> 4;
  const int y1 = static_cast<int>(std::floor(box.maxY)) >> 4;
  const int z1 = static_cast<int>(std::floor(box.maxZ + 2.0)) >> 4;
  for (int sx = x0; sx <= x1; ++sx)
    for (int sy = y0; sy <= y1; ++sy)
      for (int sz = z0; sz <= z1; ++sz)
        world.watchHopperItemSection(hopperSectionPosKey(sx, sy, sz), hopper);
}

bool isFullCollisionShapeBlock(const BlockState &state) {
  if (state.isAir())
    return false;
  const VoxelShape &shape = collisionShape(state);
  if (shape.empty())
    return false;
  // Block.isShapeFullBlock checks full 0..16 cube coverage.
  for (const auto &b : shape) {
    if (b.x0 <= 0.0 && b.y0 <= 0.0 && b.z0 <= 0.0 && b.x1 >= 16.0 &&
        b.y1 >= 16.0 && b.z1 >= 16.0)
      return true;
  }
  return false;
}

bool doesAboveBlockBlockHopperSuck(World &world, Pos /*abovePos*/,
                                   const BlockState &aboveState) {
  if (!isFullCollisionShapeBlock(aboveState))
    return false;
  auto tagged = world.hasBlockTag(aboveState, "minecraft:does_not_block_hoppers");
  return !(tagged && *tagged);
}

// Compostables probability table (ComposterBlock.bootStrap, Java 26.1).
float lookupComposterChance(std::string_view id) {
  const Item *item = itemByName(id);
  if (!item)
    return -1.0f;
  const float c = item->compostChance();
  return c > 0.0f ? c : -1.0f;
}

int composterLevelOf(const BlockState &state) {
  try {
    return std::stoi(state.get("level", "0"));
  } catch (...) {
    return 0;
  }
}

void spawnDefaultDispensedItem(World &world, Pos pos, Direction facing,
                               const ItemStack &stack) {
  if (stack.empty())
    return;
  const Pos step = Pos{}.relative(facing);
  // DispenserBlock.getDispensePosition: center + 0.7 * step.
  double sx = pos.x + 0.5 + 0.7 * step.x;
  double sy = pos.y + 0.5 + 0.7 * step.y;
  double sz = pos.z + 0.5 + 0.7 * step.z;
  if (facing == Direction::Up || facing == Direction::Down)
    sy -= 0.125;
  else
    sy -= 0.15625;
  const double pow = world.random.nextDouble() * 0.1 + 0.2;
  const Vec3 motion{
      randomTriangle(world.random, step.x * pow, 0.0172275 * 6),
      randomTriangle(world.random, 0.2, 0.0172275 * 6),
      randomTriangle(world.random, step.z * pow, 0.0172275 * 6),
  };
  world.addEntity(
      std::make_shared<ItemEntity>(world, Vec3{sx, sy, sz}, stack, motion));
  world.log.push_back({"dispense_item", pos, std::string(stack.id())});
}

void dropItemStackScattered(World &world, Pos pos, ItemStack stack) {
  // Containers.dropItemStack(Level, double, double, double, ItemStack).
  constexpr double kWidth = 0.25;
  constexpr double kRange = 1.0 - kWidth;
  constexpr double kHalf = kWidth / 2.0;
  const double xo = pos.x + world.random.nextDouble() * kRange + kHalf;
  const double yo = pos.y + world.random.nextDouble() * kRange;
  const double zo = pos.z + world.random.nextDouble() * kRange + kHalf;
  while (!stack.empty()) {
    const int splitCount =
        std::min(stack.count, world.random.nextInt(21) + 10);
    ItemStack piece = stack;
    piece.count = splitCount;
    stack.count -= splitCount;
    const Vec3 motion{
        randomTriangle(world.random, 0.0, 0.11485000171139836),
        randomTriangle(world.random, 0.2, 0.11485000171139836),
        randomTriangle(world.random, 0.0, 0.11485000171139836),
    };
    world.addEntity(
        std::make_shared<ItemEntity>(world, Vec3{xo, yo, zo}, piece, motion));
  }
}

bool tryPlaceFluidFromBucket(World &world, Pos target, const Fluid &fluid,
                             std::string_view emptySoundOverride = {},
                             SoundSource emptySoundSource = SoundSource::Blocks) {
  if (!world.isLoaded(target))
    return false;
  const bool isWater = fluid.isSame(Fluids::water());
  const BlockState s = world.getBlock(target);
  const bool canContainer =
      isWater && s.block().isLiquidContainer() &&
      s.block().isWaterloggedHost() && canPlaceLiquid(s, Fluids::water());
  const bool mayReplace = isReplaceable(s) || !blocksMotion(s);
  const bool canPlaceFluidInsideBlock = s.isAir() || mayReplace || canContainer;
  if (!canPlaceFluidInsideBlock)
    return false;
  if (isWater && (world.waterEvaporates || world.dimension().waterEvaporates)) {
    const float pitch =
        2.6f + (world.random.nextFloat() - world.random.nextFloat()) * 0.8f;
    world.playSound("minecraft:block.fire.extinguish", SoundSource::Blocks,
                    target, 0.5f, pitch);
    return true;
  }
  auto playEmpty = [&]() {
    const std::string_view soundId =
        !emptySoundOverride.empty()
            ? emptySoundOverride
            : (fluid.isSame(Fluids::lava())
                   ? std::string_view{"minecraft:item.bucket.empty_lava"}
                   : std::string_view{"minecraft:item.bucket.empty"});
    world.playSound(soundId, emptySoundSource, target, 1.0f, 1.0f);
    world.gameEvent(GameEventId::FluidPlace, target);
  };
  if (canContainer) {
    if (placeLiquid(world, target, s, FluidState(Fluids::water(), 8, false))) {
      playEmpty();
      return true;
    }
    return false;
  }
  if (!s.isAir() && !isLiquidBlock(s))
    world.updateOrDestroy(target, s, airState(), 3, 512);
  const BlockState legacy =
      fluid.createLegacyBlock(FluidState(fluid, 8, false));
  if (world.setBlock(target, legacy, 3) || fluidStateOf(s).isSource()) {
    playEmpty();
    return true;
  }
  return false;
}

const Item *tryPickupFluidWithBucket(World &world, Pos target) {
  if (!world.isLoaded(target))
    return nullptr;
  const BlockState state = world.getBlock(target);
  if (state.is(Blocks::BUBBLE_COLUMN)) {
    world.setBlock(target, airState(), 11);
    return &Items::WATER_BUCKET;
  }
  if (state.block().isLiquidContainer() && state.block().isWaterloggedHost() &&
      waterloggedOf(state)) {
    world.setBlock(target, state.with(PropertyKind::Waterlogged, std::uint8_t{0}),
                   3);
    return itemByName(Fluids::water().bucketItem());
  }
  if (isLiquidBlock(state)) {
    const FluidState fluid = fluidStateOf(state);
    if (fluid.isSource() && !fluid.isEmpty()) {
      const std::string &bucketId = fluid.getType().bucketItem();
      if (const Item *bucket = itemByName(bucketId)) {
        world.setBlock(target, airState(), 3);
        return bucket;
      }
    }
  }
  if (state.is(Blocks::POWDER_SNOW)) {
    world.setBlock(target, airState(), 3);
    return &Items::POWDER_SNOW_BUCKET;
  }
  return nullptr;
}

void emitDispenseEvents(World &world, Pos pos, Direction facing,
                        int soundEvent) {
  world.levelEvent(soundEvent, pos, 0);
  world.levelEvent(LevelEvents::PARTICLES_SHOOT_SMOKE, pos,
                   static_cast<int>(facing));
}

ItemStack consumeDispenseRemainder(World &world, Pos pos, Direction facing,
                                   DispenserBlockEntity &entity,
                                   ItemStack dispensed,
                                   const ItemStack &remainder,
                                   bool emitEvents = true) {
  --dispensed.count;
  if (dispensed.empty()) {
    if (emitEvents)
      emitDispenseEvents(world, pos, facing,
                         LevelEvents::SOUND_DISPENSER_DISPENSE);
    return remainder;
  }
  ItemStack leftover = entity.insertItem(world, remainder);
  if (!leftover.empty())
    spawnDefaultDispensedItem(world, pos, facing, leftover);
  if (emitEvents)
    emitDispenseEvents(world, pos, facing,
                       LevelEvents::SOUND_DISPENSER_DISPENSE);
  return dispensed;
}

// Hopper transfer helpers following HopperBlockEntity.java.
bool canPlaceItemFromFace(const ContainerBlockEntity &dest,
                          const ItemStack &stack, int slot, Direction from) {
  if (dest.type == BlockEntityType::BrewingStand) {
    if (from == Direction::Up) {
      if (slot != 3)
        return false;
    } else if (from == Direction::Down) {
      if (slot < 0 || slot > 3)
        return false;
    } else {
      if (slot != 0 && slot != 1 && slot != 2 && slot != 4)
        return false;
    }
  } else if (AbstractFurnaceBlockEntity::matchesType(dest.type)) {
    if (from == Direction::Up) {
      if (slot != 0)
        return false;
    } else if (from == Direction::Down) {
      if (slot != 1 && slot != 2)
        return false;
    } else {
      if (slot != 1)
        return false;
    }
  }
  return dest.canPlaceItem(slot, stack);
}

bool canPlaceItemInContainer(const ResolvedContainerView &container,
                             const ItemStack &stack, int slot, Direction from) {
  if (slot < container.first->containerSize())
    return canPlaceItemFromFace(*container.first, stack, slot, from);
  return container.second &&
         canPlaceItemFromFace(*container.second, stack,
                              slot - container.first->containerSize(), from);
}

bool canTakeItemFromContainer(const ContainerBlockEntity &dest,
                              const ContainerBlockEntity &src,
                              const ItemStack &stack, int slot, Direction dir) {
  (void)dest;
  if (src.type == BlockEntityType::BrewingStand) {
    if (dir == Direction::Up)
      return slot == 3 && stack.is(Items::GLASS_BOTTLE);
    if (dir == Direction::Down) {
      if (slot < 0 || slot > 3)
        return false;
      return slot == 3 ? stack.is(Items::GLASS_BOTTLE) : true;
    }
    return slot == 0 || slot == 1 || slot == 2 || slot == 4;
  } else if (AbstractFurnaceBlockEntity::matchesType(src.type)) {
    if (dir == Direction::Down) {
      if (slot == 1)
        return stack.is(Items::WATER_BUCKET) || stack.is(Items::BUCKET);
      return slot == 2;
    }
    if (dir == Direction::Up)
      return slot == 0;
    return slot == 1;
  }
  return true;
}

ItemStack tryMoveInItem(World &world, ContainerBlockEntity *source,
                        ResolvedContainerView &dest, ItemStack stack,
                        int slot, Direction fromDirection) {
  const ItemStack &existing = dest.getItem(slot);
  if (!canPlaceItemInContainer(dest, stack, slot, fromDirection))
    return stack;

  bool moved = false;
  bool wasEmptyDest = false;
  if (dest.first && !dest.second && dest.first->isEmpty()) {
    wasEmptyDest = dest.first->isEmpty();
  } else if (dest.first && dest.second && dest.first->isEmpty() &&
             dest.second->isEmpty()) {
    wasEmptyDest = true;
  }

  if (existing.empty()) {
    const int transfer = std::min(stack.count, effectiveMaxStack(stack));
    if (transfer > 0) {
      ItemStack copy = stack;
      copy.count = transfer;
      dest.setItem(world, slot, copy);
      stack.count -= transfer;
      if (stack.count <= 0)
        stack = {};
      moved = true;
    }
  } else if (stacksCanMerge(existing, stack)) {
    const int room = effectiveMaxStack(existing) - existing.count;
    const int transfer = std::min(stack.count, room);
    if (transfer > 0) {
      ItemStack updated = existing;
      updated.count += transfer;
      dest.setItem(world, slot, updated);
      stack.count -= transfer;
      if (stack.count <= 0)
        stack = {};
      moved = true;
    }
  }

  if (moved) {
    if (wasEmptyDest && dest.first &&
        dest.first->type == BlockEntityType::Hopper && !dest.second) {
      auto *destHopper = static_cast<HopperBlockEntity *>(dest.first.get());
      if (!destHopper->isOnCustomCooldown()) {
        int k = 0;
        if (source && source->type == BlockEntityType::Hopper) {
          auto *srcHopper = static_cast<HopperBlockEntity *>(source);
          if (destHopper->tickedGameTime >= srcHopper->tickedGameTime)
            k = 1;
        }
        destHopper->setCooldown(&world, 8 - k);
      }
    }
    dest.setChanged(world);
  }
  return stack;
}

ItemStack addItemToResolved(World &world, ContainerBlockEntity *source,
                            ResolvedContainerView &dest, ItemStack stack,
                            Direction fromDirection) {
  if (!dest.valid() || stack.empty())
    return stack;
  const int size = dest.size();
  for (int i = 0; i < size && !stack.empty(); ++i)
    stack = tryMoveInItem(world, source, dest, std::move(stack), i,
                          fromDirection);
  return stack;
}

bool isResolvedContainerFull(World &world, const ResolvedContainerView &view) {
  if (!view.valid())
    return true;
  if (!view.second) {
    if (view.first->isInventoryFull()) {
      ++world.diagnostics().containerTickStats.cachedFullChecks;
      return true;
    }
    return false;
  }
  if (view.first->isInventoryFull() && view.second->isInventoryFull()) {
    ++world.diagnostics().containerTickStats.cachedFullChecks;
    return true;
  }
  return false;
}

bool addItemFromWorldEntity(World &world, ContainerBlockEntity &dest,
                            ItemEntity &itemEntity) {
  if (itemEntity.isRemoved() || itemEntity.item.empty())
    return false;
  ResolvedContainerView view;
  // Recover shared_ptr handle via World lookup when available.
  view.first = world.containerEntity(dest.pos);
  if (!view.first)
    return false;
  ItemStack copy = itemEntity.item;
  ItemStack remainder =
      addItemToResolved(world, nullptr, view, copy, Direction::Up);
  if (remainder.empty()) {
    itemEntity.item = {};
    itemEntity.syncDataFields();
    itemEntity.discard();
    return true;
  }
  if (remainder.count != itemEntity.item.count) {
    itemEntity.item = std::move(remainder);
    itemEntity.syncDataFields();
  }
  return false;
}

struct StorageContainerAdapter {
  enum class Kind : std::uint8_t {
    None = 0,
    Jukebox,
    DecoratedPot,
    ChiseledBookshelf,
    Shelf,
  };

  Kind kind = Kind::None;
  Pos pos{};
  std::shared_ptr<BlockEntity> entity;

  bool valid() const noexcept { return kind != Kind::None && entity != nullptr; }

  int size() const noexcept {
    switch (kind) {
    case Kind::Jukebox:
    case Kind::DecoratedPot:
      return 1;
    case Kind::ChiseledBookshelf:
      return ChiseledBookShelfBlockEntity::kSlots;
    case Kind::Shelf:
      return ShelfBlockEntity::kSlots;
    default:
      return 0;
    }
  }

  const ItemStack &getItem(int slot) const noexcept {
    static const ItemStack kEmpty{};
    switch (kind) {
    case Kind::Jukebox:
      return slot == 0 ? static_cast<const JukeboxBlockEntity &>(*entity).item
                       : kEmpty;
    case Kind::DecoratedPot:
      return slot == 0
                 ? static_cast<const DecoratedPotBlockEntity &>(*entity).item
                 : kEmpty;
    case Kind::ChiseledBookshelf:
      return (slot >= 0 && slot < ChiseledBookShelfBlockEntity::kSlots)
                 ? static_cast<const ChiseledBookShelfBlockEntity &>(*entity)
                       .items[static_cast<std::size_t>(slot)]
                 : kEmpty;
    case Kind::Shelf:
      return (slot >= 0 && slot < ShelfBlockEntity::kSlots)
                 ? static_cast<const ShelfBlockEntity &>(*entity)
                       .items[static_cast<std::size_t>(slot)]
                 : kEmpty;
    default:
      return kEmpty;
    }
  }

  bool isEmpty() const noexcept {
    for (int i = 0; i < size(); ++i) {
      if (!getItem(i).empty())
        return false;
    }
    return true;
  }

  int maxStackSize(const ItemStack &stack) const noexcept {
    if (kind == Kind::Jukebox || kind == Kind::ChiseledBookshelf)
      return 1;
    return effectiveMaxStack(stack);
  }

  bool canPlaceItem(const World &world, int slot, const ItemStack &stack) const {
    if (slot < 0 || slot >= size() || stack.empty())
      return false;
    switch (kind) {
    case Kind::Jukebox:
      return getItem(slot).empty() &&
             !jukeboxSongIdForStack(world, stack).empty();
    case Kind::DecoratedPot: {
      const ItemStack &cur = getItem(slot);
      return cur.empty() || stacksCanMerge(cur, stack);
    }
    case Kind::ChiseledBookshelf:
      return getItem(slot).empty() && stack.item() &&
             itemHasTag(*stack.item(), "minecraft:bookshelf_books")
                 .value_or(false);
    case Kind::Shelf: {
      const ItemStack &cur = getItem(slot);
      return cur.empty() || stacksCanMerge(cur, stack);
    }
    default:
      return false;
    }
  }

  bool canTakeItem(const ContainerBlockEntity &dest, int slot,
                   const ItemStack &stack) const {
    if (slot < 0 || slot >= size() || stack.empty())
      return false;
    if (kind == Kind::Jukebox) {
      for (int i = 0; i < dest.containerSize(); ++i) {
        if (dest.getItem(i).empty())
          return true;
      }
      return false;
    }
    if (kind == Kind::ChiseledBookshelf) {
      const int maxS = effectiveMaxStack(stack);
      for (int i = 0; i < dest.containerSize(); ++i) {
        const ItemStack &to = dest.getItem(i);
        if (to.empty())
          return true;
        if (to.isSameItemSameComponents(stack) && to.count + 1 <= maxS)
          return true;
      }
      return false;
    }
    return true;
  }

  void unpackIfNeeded(World &world) {
    if (kind != Kind::DecoratedPot)
      return;
    auto &pot = static_cast<DecoratedPotBlockEntity &>(*entity);
    unpackDecoratedPotLoot(world, pos, pot);
  }

  void setSlotAndNotify(World &world, int slot, const ItemStack &nextStack) {
    switch (kind) {
    case Kind::Jukebox: {
      auto &jukebox = static_cast<JukeboxBlockEntity &>(*entity);
      const bool wasPlaying = jukebox.isPlaying();
      jukebox.item = nextStack;
      if (!jukebox.item.empty())
        jukebox.item.count = 1;
      const bool inserted = !jukebox.item.empty();
      const BlockState cur = world.getBlock(pos);
      BlockState updated = cur;
      if (cur.hasProperty("has_record")) {
        updated = cur.with(PropertyKind::HasRecord,
                           static_cast<std::uint8_t>(inserted ? 1 : 0));
        world.setBlock(pos, updated, 2);
      }
      if (inserted) {
        const std::string songId = jukeboxSongIdForStack(world, jukebox.item);
        const auto song =
            songId.empty() ? std::nullopt : findJukeboxSongDefinition(songId);
        if (song) {
          jukebox.playSong();
          if (song->registryId >= 0) {
            world.levelEvent(LevelEvents::SOUND_PLAY_JUKEBOX_SONG, pos,
                             song->registryId);
          }
        } else {
          jukebox.stopSong();
        }
      } else {
        jukebox.stopSong();
        if (wasPlaying) {
          world.gameEvent(GameEventId::JukeboxStopPlay, pos,
                          GameEventContext::of(updated));
          world.levelEvent(LevelEvents::SOUND_STOP_JUKEBOX_SONG, pos, 0);
        }
      }
      if (!updated.isAir()) {
        world.gameEvent(GameEventId::BlockChange, pos,
                        GameEventContext::of(updated));
      }
      if (!cur.isAir())
        world.updateNeighborsAt(pos, BlockRef(cur.block()));
      storageSetChanged(world, pos, BlockEntityType::Jukebox);
      break;
    }
    case Kind::DecoratedPot: {
      auto &pot = static_cast<DecoratedPotBlockEntity &>(*entity);
      pot.item = nextStack;
      storageSetChanged(world, pos, BlockEntityType::DecoratedPot);
      break;
    }
    case Kind::ChiseledBookshelf: {
      static constexpr std::array<PropertyKind, 6> kBookshelfSlotProps{
          PropertyKind::Slot0Occupied, PropertyKind::Slot1Occupied,
          PropertyKind::Slot2Occupied, PropertyKind::Slot3Occupied,
          PropertyKind::Slot4Occupied, PropertyKind::Slot5Occupied};
      auto &shelf = static_cast<ChiseledBookShelfBlockEntity &>(*entity);
      shelf.items[static_cast<std::size_t>(slot)] = nextStack;
      if (!shelf.items[static_cast<std::size_t>(slot)].empty())
        shelf.items[static_cast<std::size_t>(slot)].count = 1;
      shelf.lastInteractedSlot = slot;
      BlockState updated = world.getBlock(pos);
      if (!updated.isAir()) {
        for (int s = 0; s < ChiseledBookShelfBlockEntity::kSlots; ++s) {
          const bool occupied =
              !shelf.items[static_cast<std::size_t>(s)].empty();
          updated = updated.with(kBookshelfSlotProps[static_cast<std::size_t>(s)],
                                 static_cast<std::uint8_t>(occupied ? 1 : 0));
        }
        world.setBlock(pos, updated, 3);
        world.gameEvent(GameEventId::BlockChange, pos,
                        GameEventContext::of(updated));
      }
      storageSetChanged(world, pos, BlockEntityType::ChiseledBookshelf);
      break;
    }
    case Kind::Shelf: {
      auto &shelf = static_cast<ShelfBlockEntity &>(*entity);
      shelf.items[static_cast<std::size_t>(slot)] = nextStack;
      const BlockState cur = world.getBlock(pos);
      if (!cur.isAir()) {
        world.gameEvent(GameEventId::BlockActivate, pos,
                        GameEventContext::of(cur));
      }
      storageSetChanged(world, pos, BlockEntityType::Shelf);
      break;
    }
    default:
      break;
    }
  }
};

StorageContainerAdapter resolveStorageContainer(World &world, Pos pos) {
  if (!world.isLoaded(pos))
    return {};
  auto be = world.getBlockEntity(pos);
  if (!be)
    return {};
  switch (be->type) {
  case BlockEntityType::Jukebox:
    return {StorageContainerAdapter::Kind::Jukebox, pos, std::move(be)};
  case BlockEntityType::DecoratedPot:
    return {StorageContainerAdapter::Kind::DecoratedPot, pos, std::move(be)};
  case BlockEntityType::ChiseledBookshelf:
    return {StorageContainerAdapter::Kind::ChiseledBookshelf, pos,
            std::move(be)};
  case BlockEntityType::Shelf:
    return {StorageContainerAdapter::Kind::Shelf, pos, std::move(be)};
  default:
    return {};
  }
}

bool insertSingleIntoStorage(World &world, StorageContainerAdapter &dest,
                             const ItemStack &single) {
  if (!dest.valid() || single.empty())
    return false;
  dest.unpackIfNeeded(world);
  const int size = dest.size();
  for (int i = 0; i < size; ++i) {
    if (!dest.canPlaceItem(world, i, single))
      continue;
    const ItemStack &existing = dest.getItem(i);
    if (existing.empty()) {
      ItemStack copy = single;
      copy.count = 1;
      dest.setSlotAndNotify(world, i, copy);
      return true;
    }
    if (stacksCanMerge(existing, single) &&
        existing.count < dest.maxStackSize(existing)) {
      ItemStack updated = existing;
      updated.count += 1;
      dest.setSlotAndNotify(world, i, updated);
      return true;
    }
  }
  return false;
}

ItemStack insertStackIntoStorage(World &world, StorageContainerAdapter &dest,
                                 ItemStack stack) {
  while (!stack.empty()) {
    ItemStack single = stack;
    single.count = 1;
    if (!insertSingleIntoStorage(world, dest, single))
      break;
    --stack.count;
    if (stack.count <= 0)
      stack = {};
  }
  return stack;
}

bool tryTakeFromStorage(World &world, HopperBlockEntity &destHopper,
                        StorageContainerAdapter &src) {
  if (!src.valid())
    return false;
  src.unpackIfNeeded(world);
  if (src.isEmpty())
    return false;
  ResolvedContainerView destView;
  destView.first = world.containerEntity(destHopper.pos);
  if (!destView.valid())
    return false;
  const int size = src.size();
  for (int slot = 0; slot < size; ++slot) {
    const ItemStack &itemStack = src.getItem(slot);
    if (itemStack.empty())
      continue;
    if (!src.canTakeItem(destHopper, slot, itemStack))
      continue;
    ItemStack single = itemStack;
    single.count = 1;
    ItemStack remainder =
        addItemToResolved(world, nullptr, destView, single, Direction::Up);
    if (remainder.empty()) {
      ItemStack next = itemStack;
      --next.count;
      if (next.count <= 0)
        next = {};
      src.setSlotAndNotify(world, slot, next);
      destHopper.setChanged(world);
      return true;
    }
  }
  return false;
}

void unpackResolvedView(World &world, const ResolvedContainerView &view,
                        ServerPlayer *opener = nullptr,
                        bool skipCrafter = false) {
  if (view.first &&
      (!skipCrafter || view.first->type != BlockEntityType::Crafter)) {
    view.first->unpackLootTable(world, opener);
  }
  if (view.second &&
      (!skipCrafter || view.second->type != BlockEntityType::Crafter)) {
    view.second->unpackLootTable(world, opener);
  }
}

// 对应 ComposterBlock.InputContainer / addItem + setChanged（含 BLOCK_CHANGE 与 1500 事件）。
bool composterTryInsertFromFace(World &world, Pos targetPos,
                                const BlockState &targetState,
                                Direction insertFace, const ItemStack &stack) {
  if (!targetState.is(Blocks::COMPOSTER) || insertFace != Direction::Up ||
      stack.empty() || !isCompostableItem(stack.id())) {
    return false;
  }
  const int level = composterLevelOf(targetState);
  if (level >= 7)
    return false;
  const float chance = composterChance(stack.id());
  bool increased = false;
  if ((level == 0 && chance > 0.0f) || world.random.nextDouble() < chance) {
    const int nextLevel = level + 1;
    const BlockState nextState =
        targetState.with("level", std::to_string(nextLevel));
    world.setBlock(targetPos, nextState, 3);
    world.gameEvent(GameEventId::BlockChange, targetPos,
                    GameEventContext::of(nextState));
    world.updateNeighbourForOutputSignal(targetPos, targetState.block());
    if (nextLevel == 7)
      world.scheduleTick(targetPos, targetState.block(), 20);
    increased = true;
  }
  world.levelEvent(LevelEvents::COMPOSTER_FILL, targetPos, increased ? 1 : 0);
  return true;
}

// 对应 HopperBlockEntity.getEntityContainer：在目标格收集存活容器实体后随机抽选一个。
ContainerEntity *pickRandomContainerEntityAt(World &world, Pos pos) {
  const Aabb box{static_cast<double>(pos.x), static_cast<double>(pos.y),
                 static_cast<double>(pos.z), pos.x + 1.0, pos.y + 1.0,
                 pos.z + 1.0};
  std::vector<ContainerEntity *> candidates;
  for (Entity *entity : world.entitiesIn(box)) {
    if (!entity || entity->isRemoved() || !entity->isAlive())
      continue;
    if (auto *containerEntity = dynamic_cast<ContainerEntity *>(entity))
      candidates.push_back(containerEntity);
  }
  if (candidates.empty())
    return nullptr;
  return candidates[static_cast<std::size_t>(
      world.random.nextInt(static_cast<int>(candidates.size())))];
}

bool hopperEjectItems(World &world, Pos pos, HopperBlockEntity &self) {
  const Pos targetPos = pos.relative(self.facing);
  const BlockState targetState = world.getBlock(targetPos);
  const Direction fromDir = opposite(self.facing);
  // Composter output insertion (ComposterBlock.getContainer: always non-null WorldlyContainer).
  if (targetState.is(Blocks::COMPOSTER)) {
    if (fromDir == Direction::Up && composterLevelOf(targetState) < 7) {
      for (int slot = 0; slot < self.containerSize(); ++slot) {
        const ItemStack &s = self.getItem(slot);
        if (!s.empty() && isCompostableItem(s.id())) {
          ItemStack taken = self.removeItem(slot, 1);
          composterTryInsertFromFace(world, targetPos, targetState, fromDir,
                                     taken);
          self.setChanged(world);
          return true;
        }
      }
    }
    return false;
  }

  ResolvedContainerView dest =
      resolveContainerView(world, targetPos, true, false);
  if (!dest.valid()) {
    if (StorageContainerAdapter storage =
            resolveStorageContainer(world, targetPos);
        storage.valid()) {
      for (int slot = 0; slot < self.containerSize(); ++slot) {
        const ItemStack &slotStack = self.getItem(slot);
        if (slotStack.empty())
          continue;
        ItemStack single = slotStack;
        single.count = 1;
        if (insertSingleIntoStorage(world, storage, single)) {
          self.removeItem(slot, 1);
          self.setChanged(world);
          return true;
        }
      }
      return false;
    }
    if (ContainerEntity *containerEntity =
            pickRandomContainerEntityAt(world, targetPos)) {
      if (containerEntity->isContainerFull())
        return false;
      for (int slot = 0; slot < self.containerSize(); ++slot) {
        const ItemStack &slotStack = self.getItem(slot);
        if (slotStack.empty())
          continue;
        const ItemStack original = slotStack;
        ItemStack single = self.removeItem(slot, 1);
        ItemStack remainder =
            containerEntity->addItemToContainer(world, single);
        if (remainder.empty()) {
          self.setChanged(world);
          return true;
        }
        self.setItem(slot, original);
      }
    }
    return false;
  }
  unpackResolvedView(world, dest, nullptr, /*skipCrafter=*/true);
  if (isResolvedContainerFull(world, dest))
    return false;

  for (int slot = 0; slot < self.containerSize(); ++slot) {
    const ItemStack &slotStack = self.getItem(slot);
    if (slotStack.empty())
      continue;
    const ItemStack original = slotStack;
    ItemStack single = self.removeItem(slot, 1);
    ItemStack remainder =
        addItemToResolved(world, &self, dest, single, fromDir);
    if (remainder.empty()) {
      self.setChanged(world);
      return true;
    }
    self.setItem(slot, original);
  }
  return false;
}

bool tryTakeInItemFromSlot(World &world, HopperBlockEntity &dest,
                           const ResolvedContainerView &srcView, int slot,
                           Direction direction) {
  const int firstSize = srcView.first->containerSize();
  ContainerBlockEntity &src =
      slot < firstSize ? *srcView.first : *srcView.second;
  const int localSlot = slot < firstSize ? slot : slot - firstSize;
  const ItemStack &itemStack = src.getItem(localSlot);
  if (!itemStack.empty() &&
      canTakeItemFromContainer(dest, src, itemStack, localSlot, direction)) {
    const ItemStack original = itemStack;
    if (src.type == BlockEntityType::Crafter)
      src.unpackLootTable(world, nullptr);
    ItemStack single = src.removeItem(localSlot, 1);
    ResolvedContainerView destView;
    destView.first = world.containerEntity(dest.pos);
    ItemStack remainder =
        addItemToResolved(world, nullptr, destView, single, Direction::Up);
    if (remainder.empty()) {
      src.setChanged(world);
      dest.setChanged(world);
      return true;
    }
    src.setItem(localSlot, original);
  }
  return false;
}

bool hopperSuckInItems(World &world, HopperBlockEntity &self) {
  const Pos abovePos = self.pos.relative(Direction::Up);
  const BlockState aboveState = world.getBlock(abovePos);

  // Composter extraction (ComposterBlock.OutputContainer):
  // HopperBlockEntity.tryTakeInItemFromSlot removes from OutputContainer before
  // attempting to insert into the hopper; SimpleContainer.removeItem invokes
  // OutputContainer.setChanged(), which empties the block to level 0 and emits
  // BLOCK_CHANGE even when insertion into the hopper subsequently fails.
  if (aboveState.is(Blocks::COMPOSTER)) {
    if (composterLevelOf(aboveState) == 8) {
      const BlockState emptyState = aboveState.with("level", "0");
      world.setBlock(abovePos, emptyState, 3);
      world.gameEvent(GameEventId::BlockChange, abovePos,
                      GameEventContext::of(emptyState));
      world.updateNeighbourForOutputSignal(abovePos, aboveState.block());

      ResolvedContainerView destView;
      destView.first = world.containerEntity(self.pos);
      ItemStack remainder = addItemToResolved(
          world, nullptr, destView, itemStack("minecraft:bone_meal", 1),
          Direction::Down);
      if (remainder.empty()) {
        self.setChanged(world);
        return true;
      }
    }
    return false;
  }

  ResolvedContainerView src =
      resolveContainerView(world, abovePos, true, false);
  if (src.valid()) {
    unpackResolvedView(world, src, nullptr, /*skipCrafter=*/true);
    bool allEmpty = src.first->isEmpty() &&
                    (!src.second || src.second->isEmpty());
    if (allEmpty) {
      ++world.diagnostics().containerTickStats.cachedEmptyChecks;
      return false;
    }
    if (src.first && !src.second &&
        AbstractFurnaceBlockEntity::matchesType(src.first->type)) {
      static constexpr std::array<int, 2> kFurnaceSlotsForDown{2, 1};
      for (int slot : kFurnaceSlotsForDown) {
        if (tryTakeInItemFromSlot(world, self, src, slot, Direction::Down))
          return true;
      }
      return false;
    }
    const int size = src.size();
    for (int i = 0; i < size; ++i) {
      if (tryTakeInItemFromSlot(world, self, src, i, Direction::Down))
        return true;
    }
    return false;
  }
  if (StorageContainerAdapter storage =
          resolveStorageContainer(world, abovePos);
      storage.valid()) {
    return tryTakeFromStorage(world, self, storage);
  }

  // No container block at abovePos: check one random ContainerEntity at abovePos, else ItemEntities.
  if (ContainerEntity *containerEntity =
          pickRandomContainerEntityAt(world, abovePos)) {
    if (containerEntity->isContainerEmpty())
      return false;
    ResolvedContainerView destView;
    destView.first = world.containerEntity(self.pos);
    for (int i = 0; i < containerEntity->containerSize(); ++i) {
      const ItemStack &itemStack = containerEntity->getContainerItem(i);
      if (itemStack.empty())
        continue;
      const ItemStack original = itemStack;
      ItemStack single = containerEntity->removeContainerItem(i, 1);
      ItemStack remainder =
          addItemToResolved(world, nullptr, destView, single, Direction::Up);
      if (remainder.empty()) {
        containerEntity->setContainerChanged(world);
        self.setChanged(world);
        return true;
      }
      containerEntity->setContainerItem(i, original);
    }
    return false;
  }

  if (doesAboveBlockBlockHopperSuck(world, abovePos, aboveState))
    return false;

  const Aabb suckBox = hopperSuckAabbWorld(self.pos);
  bool sucked = false;
  world.forEachEntityInFlags(
      suckBox, static_cast<std::uint8_t>(EntitySectionFlag::Item),
      [&](Entity &entity) -> bool {
        if (!entity.isItemEntity() || entity.isRemoved())
          return true;
        auto &itemEntity = static_cast<ItemEntity &>(entity);
        if (itemEntity.item.empty())
          return true;
        if (addItemFromWorldEntity(world, self, itemEntity)) {
          sucked = true;
          return false;
        }
        return true;
      });
  return sucked;
}

template <class F>
bool hopperTryMoveItems(World &world, Pos pos, const BlockState &state,
                        HopperBlockEntity &self, F &&action) {
  if (self.isOnCooldown())
    return false;
  if (state.getView("enabled", "true") != "true")
    return false;
  self.unpackLootTable(world, nullptr);

  bool changed = false;
  if (!self.isEmpty()) {
    changed = hopperEjectItems(world, pos, self);
  } else {
    ++world.diagnostics().containerTickStats.cachedEmptyChecks;
  }

  if (!self.isInventoryFull()) {
    changed |= action();
  } else {
    ++world.diagnostics().containerTickStats.cachedFullChecks;
  }

  if (changed) {
    self.setCooldown(&world, 8);
    self.setChanged(world);
    return true;
  }
  return false;
}

void attachSleepWatchers(World &world, Pos pos,
                         const std::shared_ptr<HopperBlockEntity> &hopper,
                         bool enabled) {
  world.watchHopperBlock(pos, hopper);
  if (!enabled)
    return;

  hopper->addWatcher(hopper);
  recordHopperContainerWatcher(hopper.get(), hopper);

  const Pos destPos = pos.relative(hopper->facing);
  world.watchHopperBlock(destPos, hopper);
  ResolvedContainerView dest =
      resolveContainerView(world, destPos, true, false);
  if (dest.first) {
    dest.first->addWatcher(hopper);
    recordHopperContainerWatcher(hopper.get(), dest.first);
  }
  if (dest.second) {
    dest.second->addWatcher(hopper);
    recordHopperContainerWatcher(hopper.get(), dest.second);
  }

  const Pos abovePos = pos.relative(Direction::Up);
  world.watchHopperBlock(abovePos, hopper);
  ResolvedContainerView src =
      resolveContainerView(world, abovePos, true, false);
  if (src.first) {
    src.first->addWatcher(hopper);
    recordHopperContainerWatcher(hopper.get(), src.first);
  }
  if (src.second) {
    src.second->addWatcher(hopper);
    recordHopperContainerWatcher(hopper.get(), src.second);
  }

  const BlockState aboveState = world.getBlock(abovePos);
  if (!src.valid() && !aboveState.is(Blocks::COMPOSTER) &&
      !doesAboveBlockBlockHopperSuck(world, abovePos, aboveState)) {
    registerHopperSuckItemWatchers(world, pos, hopper);
  }
}

void updateHopperEnabledState(World &world, Pos pos, const BlockState &state) {
  const bool shouldBeEnabled = !world.hasNeighborSignal(pos);
  const bool currentlyEnabled = state.getView("enabled", "true") == "true";
  if (shouldBeEnabled != currentlyEnabled) {
    world.setBlock(pos, state.with("enabled", shouldBeEnabled ? "true" : "false"),
                   2);
  }
  if (auto hopper = hopperEntityAt(world, pos)) {
    if (shouldBeEnabled)
      hopper->wake(world);
  }
}

bool hasBlockContainerAt(World &world, Pos pos) {
  if (!world.isLoaded(pos))
    return false;
  if (world.getBlock(pos).is(Blocks::COMPOSTER))
    return true;
  if (world.containerEntity(pos) != nullptr)
    return true;
  return resolveStorageContainer(world, pos).valid();
}

bool hasContainerEntityAt(World &world, Pos pos) {
  if (world.entities.empty())
    return false;
  const Aabb box{static_cast<double>(pos.x), static_cast<double>(pos.y),
                 static_cast<double>(pos.z), pos.x + 1.0, pos.y + 1.0,
                 pos.z + 1.0};
  bool found = false;
  world.forEachEntityInFlags(
      box,
      static_cast<std::uint8_t>(EntitySectionFlag::Minecart) |
          static_cast<std::uint8_t>(EntitySectionFlag::HardCollider),
      [&](Entity &entity) -> bool {
        if (entity.isRemoved() || !entity.isAlive())
          return true;
        if (dynamic_cast<ContainerEntity *>(&entity) != nullptr) {
          found = true;
          return false;
        }
        return true;
      });
  return found;
}

bool hopperHasNearbyEntityContainer(World &world, Pos pos,
                                    const BlockState &state,
                                    const HopperBlockEntity &hopper) {
  if (world.entities.empty())
    return false;
  const Pos abovePos = pos.relative(Direction::Up);
  if (!hopper.isInventoryFull() && !hasBlockContainerAt(world, abovePos) &&
      hasContainerEntityAt(world, abovePos)) {
    return true;
  }
  const Direction facing =
      directionFromString(state.getView("facing", "down"));
  const Pos destPos = pos.relative(facing);
  if (!hopper.isEmpty() && !hasBlockContainerAt(world, destPos) &&
      hasContainerEntityAt(world, destPos)) {
    return true;
  }
  return false;
}

Aabb shulkerProgressDeltaAabb(float size, Direction direction,
                              float progressFrom, float progressTo,
                              Vec3 position) noexcept {
  const double s = static_cast<double>(size);
  Aabb aabb{-s * 0.5, 0.0, -s * 0.5, s * 0.5, s, s * 0.5};
  const Pos step = Pos{}.relative(direction);
  const double maxMovement =
      static_cast<double>(std::max(progressFrom, progressTo));
  const double minMovement =
      static_cast<double>(std::min(progressFrom, progressTo));
  const double ex = step.x * maxMovement * s;
  const double ey = step.y * maxMovement * s;
  const double ez = step.z * maxMovement * s;
  if (ex < 0.0)
    aabb.minX += ex;
  else if (ex > 0.0)
    aabb.maxX += ex;
  if (ey < 0.0)
    aabb.minY += ey;
  else if (ey > 0.0)
    aabb.maxY += ey;
  if (ez < 0.0)
    aabb.minZ += ez;
  else if (ez > 0.0)
    aabb.maxZ += ez;
  const double cx = -step.x * (1.0 + minMovement) * s;
  const double cy = -step.y * (1.0 + minMovement) * s;
  const double cz = -step.z * (1.0 + minMovement) * s;
  if (cx < 0.0)
    aabb.minX -= cx;
  else if (cx > 0.0)
    aabb.maxX -= cx;
  if (cy < 0.0)
    aabb.minY -= cy;
  else if (cy > 0.0)
    aabb.maxY -= cy;
  if (cz < 0.0)
    aabb.minZ -= cz;
  else if (cz > 0.0)
    aabb.maxZ -= cz;
  aabb.minX += position.x;
  aabb.maxX += position.x;
  aabb.minY += position.y;
  aabb.maxY += position.y;
  aabb.minZ += position.z;
  aabb.maxZ += position.z;
  return aabb;
}

void shulkerBoxDoNeighborUpdates(World &world, Pos pos,
                                 const BlockState &state) {
  world.updateNeighbourShapes(pos, state, 3, 512);
  world.updateNeighborsAt(pos, state.block());
}

bool entityIgnoresPistonPush(const Entity &entity) noexcept {
  if (const auto *stand = dynamic_cast<const ArmorStand *>(&entity))
    return stand->isMarker();
  const std::string_view type = entity.typeName();
  return type == "minecraft:area_effect_cloud" ||
         type == "minecraft:marker" ||
         type == "minecraft:interaction" ||
         type == "minecraft:block_display" ||
         type == "minecraft:item_display" ||
         type == "minecraft:text_display" ||
         type == "minecraft:ominous_item_spawner";
}

void shulkerBoxMoveCollidedEntities(World &world, Pos pos,
                                    const BlockState &state,
                                    const ShulkerBoxBlockEntity &box) {
  if (!state.block().isShulkerBox())
    return;
  const Direction direction =
      directionFromString(state.getView("facing", "up"));
  const Aabb aabb = shulkerProgressDeltaAabb(
      1.0f, direction, box.progressOld, box.progress,
      Vec3{pos.x + 0.5, static_cast<double>(pos.y), pos.z + 0.5});
  const auto entities = world.entitiesIn(aabb);
  if (entities.empty())
    return;
  const Pos step = Pos{}.relative(direction);
  const Vec3 push{
      (aabb.maxX - aabb.minX + 0.01) * static_cast<double>(step.x),
      (aabb.maxY - aabb.minY + 0.01) * static_cast<double>(step.y),
      (aabb.maxZ - aabb.minZ + 0.01) * static_cast<double>(step.z),
  };
  for (Entity *entity : entities) {
    if (!entity || entity->isRemoved())
      continue;
    if (entityIgnoresPistonPush(*entity))
      continue;
    const Vec3 previousPosition = entity->position;
    entity->move(world, MoverType::ShulkerBox, push);
    world.synchronizeEntityAfterMove(*entity, previousPosition);
  }
}

void shulkerBoxUpdateAnimation(World &world, Pos pos, const BlockState &state,
                               ShulkerBoxBlockEntity &box) {
  box.progressOld = box.progress;
  switch (box.animationStatus) {
  case ShulkerAnimationStatus::Closed:
    box.progress = 0.0f;
    break;
  case ShulkerAnimationStatus::Opening:
    box.progress += 0.1f;
    if (box.progressOld == 0.0f) {
      shulkerBoxDoNeighborUpdates(world, pos, state);
    }
    if (box.progress >= 1.0f) {
      box.animationStatus = ShulkerAnimationStatus::Opened;
      box.progress = 1.0f;
      shulkerBoxDoNeighborUpdates(world, pos, state);
    }
    shulkerBoxMoveCollidedEntities(world, pos, state, box);
    break;
  case ShulkerAnimationStatus::Opened:
    box.progress = 1.0f;
    break;
  case ShulkerAnimationStatus::Closing:
    box.progress -= 0.1f;
    if (box.progressOld == 1.0f) {
      shulkerBoxDoNeighborUpdates(world, pos, state);
    }
    if (box.progress <= 0.0f) {
      box.animationStatus = ShulkerAnimationStatus::Closed;
      box.progress = 0.0f;
      shulkerBoxDoNeighborUpdates(world, pos, state);
    }
    break;
  }
}

const RecipeRegistry &furnaceRecipeRegistry(
    const AbstractFurnaceBlockEntity &furnace) noexcept {
  return furnace.recipeRegistryOverride ? *furnace.recipeRegistryOverride
                                        : defaultRecipeRegistry();
}

RecipeKind furnaceRecipeKindForType(BlockEntityType type) noexcept {
  if (type == BlockEntityType::BlastFurnace)
    return RecipeKind::Blasting;
  if (type == BlockEntityType::Smoker)
    return RecipeKind::Smoking;
  return RecipeKind::Smelting;
}

const CookingRecipe *matchFurnaceCookingRecipe(
    AbstractFurnaceBlockEntity &furnace, const ItemStack &input) {
  if (input.empty())
    return nullptr;
  const RecipeRegistry &reg = furnaceRecipeRegistry(furnace);
  const RecipeKind kind = furnaceRecipeKindForType(furnace.type);
  if (!furnace.lastRecipeId.empty()) {
    for (const CookingRecipe &rec : reg.cookingRecipes()) {
      if (rec.id == furnace.lastRecipeId) {
        if (rec.kind == kind && rec.ingredient.matches(input) &&
            !rec.result.empty()) {
          return &rec;
        }
        break;
      }
    }
  }
  const CookingRecipe *matched = reg.matchCooking(kind, input);
  if (matched)
    furnace.lastRecipeId = matched->id;
  return matched;
}

} // namespace

// ---------------------------------------------------------------------------
// ContainerBlockEntity
// ---------------------------------------------------------------------------
ContainerBlockEntity::ContainerBlockEntity(BlockEntityType type, Pos pos,
                                           int slotCount)
    : BlockEntity(type, pos),
      items(static_cast<std::size_t>(slotCount)) {}

int ContainerBlockEntity::maxStackSize(const ItemStack &stack) const {
  return std::min(maxStackSize(), stack.maxStackSize());
}

const ItemStack &ContainerBlockEntity::getItem(int slot) const {
  static const ItemStack kEmpty{};
  if (slot < 0 || slot >= containerSize())
    return kEmpty;
  return items[static_cast<std::size_t>(slot)];
}

void ContainerBlockEntity::setItem(int slot, const ItemStack &stack) {
  if (slot < 0 || slot >= containerSize())
    return;
  const bool furnaceSlot0 =
      AbstractFurnaceBlockEntity::matchesType(type) && slot == 0;
  const bool sameFurnaceInput =
      furnaceSlot0 && !stack.empty() && items[0].isSameItemSameComponents(stack);
  if (stack.empty()) {
    items[static_cast<std::size_t>(slot)] = {};
  } else {
    if (type == BlockEntityType::Crafter && slot >= 0 && slot < 9) {
      auto *crafter = static_cast<CrafterBlockEntity *>(this);
      if (crafter->disabledSlots[static_cast<std::size_t>(slot)])
        crafter->disabledSlots[static_cast<std::size_t>(slot)] = false;
    }
    ItemStack clamped = stack;
    const int maxS = maxStackSize(clamped);
    if (clamped.count > maxS)
      clamped.count = maxS;
    items[static_cast<std::size_t>(slot)] = std::move(clamped);
  }
  if (furnaceSlot0 && !sameFurnaceInput) {
    auto *furnace = static_cast<AbstractFurnaceBlockEntity *>(this);
    const CookingRecipe *recipe =
        items[0].empty() ? nullptr
                         : matchFurnaceCookingRecipe(*furnace, items[0]);
    furnace->cookingTotalTime = recipe ? recipe->cookingTime : 200;
    furnace->cookingTimer = 0;
  }
  markMutated();
}

void ContainerBlockEntity::restoreLoadedItem(int slot, ItemStack stack) {
  if (slot < 0 || slot >= containerSize())
    return;
  items[static_cast<std::size_t>(slot)] =
      stack.empty() ? ItemStack{} : std::move(stack);
  markMutated();
}

ItemStack ContainerBlockEntity::removeItem(int slot, int amount) {
  if (slot < 0 || slot >= containerSize() || amount <= 0)
    return {};
  ItemStack &slotStack = items[static_cast<std::size_t>(slot)];
  if (slotStack.empty())
    return {};
  const int take = std::min(amount, slotStack.count);
  ItemStack result = slotStack;
  result.count = take;
  slotStack.count -= take;
  if (slotStack.count <= 0)
    slotStack = {};
  markMutated();
  return result;
}

ItemStack ContainerBlockEntity::removeItemNoUpdate(int slot) {
  if (slot < 0 || slot >= containerSize())
    return {};
  ItemStack &slotStack = items[static_cast<std::size_t>(slot)];
  if (slotStack.empty())
    return {};
  ItemStack out = std::move(slotStack);
  slotStack = {};
  markMutated();
  return out;
}

void ContainerBlockEntity::markMutated() {
  if (++modCount == 0)
    modCount = 1;
}

void ContainerBlockEntity::refreshSummary() const {
  if (cachedSummaryMod_ == modCount)
    return;
  int occupied = 0;
  int full = 0;
  float fillSum = 0.0f;
  for (const auto &s : items) {
    if (s.empty())
      continue;
    ++occupied;
    const int maxS = std::max(1, maxStackSize(s));
    if (s.count >= maxS)
      ++full;
    fillSum += static_cast<float>(s.count) / static_cast<float>(maxS);
  }
  cachedOccupied_ = occupied;
  cachedFullCount_ = full;
  cachedEmpty_ = (occupied == 0);
  cachedFull_ = (full == static_cast<int>(items.size()));
  if (occupied == 0 || items.empty()) {
    cachedSignal_ = 0;
  } else {
    const float avg = fillSum / static_cast<float>(items.size());
    cachedSignal_ = static_cast<int>(std::floor(avg * 14.0f)) + 1;
  }
  cachedSummaryMod_ = modCount;
}

bool ContainerBlockEntity::isEmpty() const {
  refreshSummary();
  return cachedEmpty_;
}

bool ContainerBlockEntity::isInventoryFull() const {
  refreshSummary();
  return cachedFull_;
}

int ContainerBlockEntity::occupiedSlotCount() const {
  refreshSummary();
  return cachedOccupied_;
}

int ContainerBlockEntity::fullSlotCount() const {
  refreshSummary();
  return cachedFullCount_;
}

int ContainerBlockEntity::singleContainerComparatorSignal() const {
  refreshSummary();
  return cachedSignal_;
}

void ContainerBlockEntity::setLootTable(std::optional<std::string> id,
                                        std::int64_t seed) {
  lootTable = std::move(id);
  lootTableSeed = seed;
}

bool ContainerBlockEntity::tryLoadLootTable(const nbt::Tag &in) {
  if (!isRandomizableContainerBlockEntityType(type)) {
    lootTable.reset();
    lootTableSeed = 0;
    return false;
  }
  const nbt::Tag *lt = in.get("LootTable");
  if (lt && lt->isString() && !lt->asStringView().empty()) {
    lootTable = lt->asString();
    const nbt::Tag *seedTag = in.get("LootTableSeed");
    lootTableSeed =
        (seedTag && seedTag->isInteger()) ? seedTag->asNumber() : 0LL;
    return true;
  }
  lootTable.reset();
  lootTableSeed = 0;
  return false;
}

bool ContainerBlockEntity::trySaveLootTable(nbt::Tag &out) const {
  if (!isRandomizableContainerBlockEntityType(type) || !lootTable.has_value() ||
      lootTable->empty()) {
    return false;
  }
  out.put("LootTable", nbt::Tag::makeString(*lootTable));
  if (lootTableSeed != 0) {
    out.put("LootTableSeed", nbt::Tag::makeLong(lootTableSeed));
  }
  return true;
}

bool ContainerBlockEntity::unpackLootTable(World &world,
                                           ServerPlayer *player) {
  if (!lootTable.has_value() || lootTable->empty())
    return false;
  const std::string key = *lootTable;
  const std::int64_t seed = lootTableSeed;
  // Clear before filling so reload/reopen or recursive queries never
  // duplicate items (matches RandomizableContainer.unpackLootTable).
  lootTable.reset();
  lootTableSeed = 0;

  const LootTable *table = world.lootTables().find(key);
  if (!table)
    return true;

  LootParams params;
  params.world = &world;
  params.origin = Vec3{static_cast<double>(pos.x) + 0.5,
                       static_cast<double>(pos.y) + 0.5,
                       static_cast<double>(pos.z) + 0.5};
  if (player) {
    params.thisEntity = player;
    params.luck =
        static_cast<float>(player->attributes().getValue(AttributeId::Luck));
  }
  table->fill(*this, params, seed);
  setChanged(world);
  return true;
}

bool ContainerBlockEntity::canPlaceItem(int slot,
                                        const ItemStack &stack) const {
  if (type == BlockEntityType::BrewingStand) {
    if (slot == 3)
      return PotionBrewing::isIngredient(stack);
    if (slot == 4)
      return PotionBrewing::isBrewingFuel(stack);
    if (slot >= 0 && slot <= 2) {
      return (PotionBrewing::isContainer(stack) ||
              stack.is(Items::GLASS_BOTTLE)) &&
             getItem(slot).empty();
    }
    return false;
  }
  if (AbstractFurnaceBlockEntity::matchesType(type)) {
    if (slot == 2)
      return false;
    if (slot != 1)
      return true;
    const ItemStack &fuelSlot = getItem(1);
    return isFuelItem(stack) ||
           (stack.is(Items::BUCKET) && !fuelSlot.is(Items::BUCKET));
  }
  if (type == BlockEntityType::Crafter) {
    if (slot < 0 || slot >= 9)
      return false;
    const auto &crafter = static_cast<const CrafterBlockEntity &>(*this);
    if (crafter.isSlotDisabled(slot))
      return false;
    const ItemStack &slotStack = getItem(slot);
    if (slotStack.empty())
      return true;
    const int curSize = slotStack.count;
    if (curSize >= effectiveMaxStack(slotStack))
      return false;
    for (int i = slot + 1; i < 9; ++i) {
      if (crafter.isSlotDisabled(i))
        continue;
      const ItemStack &other = getItem(i);
      if (other.empty() ||
          (other.count < curSize && other.isSameItemSameComponents(slotStack))) {
        return false;
      }
    }
    return true;
  }
  if (type == BlockEntityType::ShulkerBox) {
    const Item *it = stack.item();
    const Block *blk = it ? it->primaryBlock() : nullptr;
    if (blk && blk->isShulkerBox())
      return false;
    const std::string_view id = stack.id();
    if (id == "minecraft:shulker_box" || id.ends_with("_shulker_box"))
      return false;
    return true;
  }
  (void)slot;
  (void)stack;
  return true;
}

void ContainerBlockEntity::addWatcher(
    const std::shared_ptr<HopperBlockEntity> &hopper) {
  if (!hopper || hopper->removed)
    return;
  std::erase_if(watchers, [](const std::weak_ptr<HopperBlockEntity> &w) {
    auto locked = w.lock();
    return !locked || locked->removed;
  });
  for (const auto &w : watchers) {
    if (w.lock().get() == hopper.get())
      return;
  }
  watchers.push_back(hopper);
}

void ContainerBlockEntity::wakeWatchers(World &world) {
  if (watchers.empty())
    return;
  auto current = std::move(watchers);
  watchers.clear();
  for (const auto &weak : current) {
    if (auto h = weak.lock()) {
      if (!h->removed)
        h->wake(world);
    }
  }
}

void ContainerBlockEntity::setChanged(World &world) {
  markMutated();
  wakeWatchers(world);
  if (world.isLoaded(pos)) {
    const BlockState state = world.getBlock(pos);
    world.updateNeighbourForOutputSignal(pos, state.block());
  }
  if (world.observers().blockEntityMutationObserver)
    world.observers().blockEntityMutationObserver(pos);
}

// ---------------------------------------------------------------------------
// DispenserBlockEntity
// ---------------------------------------------------------------------------
int DispenserBlockEntity::getRandomSlot(World &world) {
  unpackLootTable(world, nullptr);
  int chosen = -1;
  int replaceOdds = 1;
  for (int i = 0; i < containerSize(); ++i) {
    if (!items[static_cast<std::size_t>(i)].empty() &&
        world.random.nextInt(replaceOdds++) == 0) {
      chosen = i;
    }
  }
  return chosen;
}

ItemStack DispenserBlockEntity::insertItem(World &world,
                                           const ItemStack &stack) {
  if (stack.empty())
    return {};
  ItemStack remaining = stack;
  const int maxS = maxStackSize(remaining);
  bool changed = false;
  // Matches DispenserBlockEntity.insertItem (DispenserBlockEntity.java:48-70):
  // single ascending pass over slots 0..8, filling the first empty slot or
  // merging into a matching stack encountered in slot order.
  for (int i = 0; i < containerSize() && !remaining.empty(); ++i) {
    ItemStack &slot = items[static_cast<std::size_t>(i)];
    if (slot.empty() || slot.isSameItemSameComponents(remaining)) {
      const int currentCount = slot.empty() ? 0 : slot.count;
      const int transferCount = std::min(remaining.count, maxS - currentCount);
      if (transferCount > 0) {
        if (slot.empty()) {
          slot = remaining;
          slot.count = transferCount;
        } else {
          slot.count += transferCount;
        }
        remaining.count -= transferCount;
        if (remaining.count <= 0)
          remaining = {};
        markMutated();
        changed = true;
      }
    }
  }
  if (changed)
    setChanged(world);
  return remaining;
}

// ---------------------------------------------------------------------------
// CrafterBlockEntity
// ---------------------------------------------------------------------------
void CrafterBlockEntity::setSlotDisabled(int slotId, bool disabled) {
  if (!slotCanBeDisabled(slotId))
    return;
  if (disabledSlots[static_cast<std::size_t>(slotId)] != disabled) {
    disabledSlots[static_cast<std::size_t>(slotId)] = disabled;
    markMutated();
  }
}

void CrafterBlockEntity::setSlotState(World &world, int slotId, bool enabled) {
  if (!slotCanBeDisabled(slotId))
    return;
  disabledSlots[static_cast<std::size_t>(slotId)] = !enabled;
  setChanged(world);
}

int CrafterBlockEntity::getRedstoneSignal() const {
  int count = 0;
  for (int i = 0; i < 9; ++i) {
    if (!getItem(i).empty() || isSlotDisabled(i))
      ++count;
  }
  return count;
}

// ---------------------------------------------------------------------------
// HopperBlockEntity & Lithium Sleeping State Transitions
// ---------------------------------------------------------------------------
HopperBlockEntity::HopperBlockEntity(Pos pos)
    : ContainerBlockEntity(BlockEntityType::Hopper, pos, 5) {}

namespace {
ContainerTickerSlot *findActiveTickerSlot(World &world, Pos pos) {
  auto &slots = world.blockEntityTickers().containerTickerSlots;
  auto it = slots.find(pos);
  if (it == slots.end() || !it->second || it->second->removed)
    return nullptr;
  return it->second;
}
} // namespace

void HopperBlockEntity::setCooldown(World *world, int time) {
  if (world && time > 0) {
    if (auto *slot = findActiveTickerSlot(*world, pos)) {
      if (time == 7 &&
          tickedGameTime == std::numeric_limits<std::int64_t>::max()) {
        // Lithium HopperBlockEntityMixin: skip current tick so cooldown=7
        // aligns with both ticking orders.
        cooldownTime = time;
        sleepOnlyCurrentTick(*world);
        return;
      }
      if (slot->sleepMode == ContainerSleepMode::SleepIndefinite)
        wake(*world);
    }
  }
  cooldownTime = time;
}

void HopperBlockEntity::wake(World &world) {
  ContainerTickerSlot *slot = findActiveTickerSlot(world, pos);
  if (slot && slot->sleepMode != ContainerSleepMode::Active) {
    const bool wasIndefinite =
        slot->sleepMode == ContainerSleepMode::SleepIndefinite;
    slot->sleepMode = ContainerSleepMode::Active;
    ++world.diagnostics().containerTickStats.wakeups;
    if (wasIndefinite)
      unregisterHopperSleepWatchers(world, pos, this);
  }
}

void HopperBlockEntity::sleepIndefinite(World &world) {
  ContainerTickerSlot *slot = findActiveTickerSlot(world, pos);
  if (slot && slot->sleepMode != ContainerSleepMode::SleepIndefinite) {
    slot->sleepMode = ContainerSleepMode::SleepIndefinite;
    tickedGameTime = std::numeric_limits<std::int64_t>::max();
    ++world.diagnostics().containerTickStats.sleepTransitions;
  }
}

void HopperBlockEntity::sleepOnlyCurrentTick(World &world) {
  ContainerTickerSlot *slot = findActiveTickerSlot(world, pos);
  if (!slot)
    return;
  const bool wasIndefinite =
      slot->sleepMode == ContainerSleepMode::SleepIndefinite;
  if (wasIndefinite)
    ++world.diagnostics().containerTickStats.wakeups;
  slot->sleepMode = ContainerSleepMode::SleepUntil;
  slot->wakeGameTime = world.gameTime() + 1;
  if (wasIndefinite)
    unregisterHopperSleepWatchers(world, pos, this);
}

// ---------------------------------------------------------------------------
// Classification & Construction
// ---------------------------------------------------------------------------
bool isAnyChestBlock(const BlockState &state) {
  return state.block().isChest();
}

bool canChestsConnect(const World &world, const BlockState &a,
                      const BlockState &b) {
  if (a.sameBlock(b))
    return true;
  return world.hasTag(a, BlockTag::CopperChests) &&
         world.hasTag(b, BlockTag::CopperChests);
}

bool canChestsConnect(const BlockState &a, const BlockState &b) {
  if (a.sameBlock(b))
    return true;
  const auto tags = vanillaTagBundle();
  return tags->hasTag(a, BlockTag::CopperChests) &&
         tags->hasTag(b, BlockTag::CopperChests);
}

// ---------------------------------------------------------------------------
// World Lifecycle & Ticking
// ---------------------------------------------------------------------------
void ensureContainerBlockEntity(World &world, Pos pos,
                                const BlockState &state) {
  if (isContainerBlockEntityType(blockEntityTypeForBlock(state)))
    world.ensureBlockEntity(pos, state);
}

void dropContainerContents(World &world, Pos pos,
                           ContainerBlockEntity &entity) {
  for (int i = 0; i < entity.containerSize(); ++i) {
    ItemStack stack = entity.removeItemNoUpdate(i);
    if (!stack.empty())
      dropItemStackScattered(world, pos, std::move(stack));
  }
}

Aabb ShulkerBoxBlockEntity::getBoundingBox(
    const BlockState &state) const noexcept {
  const Direction facing = directionFromString(state.getView("facing", "up"));
  return shulkerProgressDeltaAabb(1.0f, facing, -1.0f,
                                  0.5f * getProgress(1.0f),
                                  Vec3{0.5, 0.0, 0.5});
}

void tickSingleContainerSlot(World &world, ContainerTickerSlot &slot,
                             std::int64_t now) {
  auto &stats = world.diagnostics().containerTickStats;
  if (slot.removed || !slot.entity || slot.entity->removed)
    return;
  if (slot.sleepMode == ContainerSleepMode::SleepIndefinite) {
    bool wakeForEntityContainer = false;
    if (slot.entity->type == BlockEntityType::Hopper &&
        world.isLoaded(slot.pos)) {
      const BlockState state = world.getBlock(slot.pos);
      if (state.is(Blocks::HOPPER) &&
          state.getView("enabled", "true") == "true") {
        const auto *hopper =
            static_cast<const HopperBlockEntity *>(slot.entity.get());
        wakeForEntityContainer =
            hopperHasNearbyEntityContainer(world, slot.pos, state, *hopper);
      }
    }
    if (!wakeForEntityContainer) {
      ++stats.sleepingSkippedTicks;
      return;
    }
    static_cast<HopperBlockEntity *>(slot.entity.get())->wake(world);
  }
  if (slot.sleepMode == ContainerSleepMode::SleepUntil) {
    if (now < slot.wakeGameTime) {
      ++stats.sleepingSkippedTicks;
      return;
    }
    slot.sleepMode = ContainerSleepMode::Active;
  }

  const Pos pos = slot.pos;
  if (!world.isLoaded(pos))
    return;
  if (world.observers().blockTickPositionReady &&
      !world.observers().blockTickPositionReady(pos))
    return;
  const BlockState state = world.getBlock(pos);
  if (state.is(Blocks::BREWING_STAND)) {
    auto stand = blockEntityCast<BrewingStandBlockEntity>(slot.entity);
    if (!stand)
      return;
    ItemStack fuelStack = stand->getItem(4);
    if (stand->fuel <= 0 && PotionBrewing::isBrewingFuel(fuelStack)) {
      stand->fuel = PotionBrewing::kFuelUses;
      --fuelStack.count;
      stand->setItem(4, fuelStack.count > 0 ? fuelStack : ItemStack{});
      stand->setChanged(world);
    }

    ItemStack ingredient = stand->getItem(3);
    const bool brewable = [&] {
      if (ingredient.empty() || !PotionBrewing::isIngredient(ingredient))
        return false;
      for (int dest = 0; dest < 3; ++dest) {
        const ItemStack &bottle = stand->getItem(dest);
        if (!bottle.empty() && PotionBrewing::hasMix(bottle, ingredient))
          return true;
      }
      return false;
    }();

    const bool isBrewing = stand->brewTime > 0;
    if (isBrewing) {
      --stand->brewTime;
      if (stand->brewTime == 0 && brewable) {
        for (int dest = 0; dest < 3; ++dest) {
          const ItemStack &bottle = stand->getItem(dest);
          if (!bottle.empty())
            stand->setItem(dest, PotionBrewing::mix(ingredient, bottle));
        }
        --ingredient.count;
        if (ingredient.count <= 0)
          ingredient = {};
        const Item *ingItem = ingredient.empty() ? nullptr : ingredient.item();
        if (ingItem && !ingItem->craftingRemainderItem().empty()) {
          ItemStack remainder =
              itemStack(std::string(ingItem->craftingRemainderItem()), 1);
          if (!remainder.empty()) {
            if (ingredient.empty()) {
              ingredient = std::move(remainder);
            } else {
              world.spawnItemAt({pos.x + 0.5, pos.y + 0.5, pos.z + 0.5},
                                std::move(remainder));
            }
          }
        }
        stand->setItem(3, ingredient);
        world.levelEvent(LevelEvents::SOUND_BREWING_STAND_BREW, pos, 0);
      } else if (!brewable || ingredient.id() != stand->brewingIngredient) {
        stand->brewTime = 0;
      }
      stand->setChanged(world);
    } else if (brewable && stand->fuel > 0) {
      --stand->fuel;
      stand->brewTime = PotionBrewing::kBrewingTimeTicks;
      stand->brewingIngredient = std::string(ingredient.id());
      stand->setChanged(world);
    }

    const std::array<bool, 3> bottleBits{
        !stand->getItem(0).empty(),
        !stand->getItem(1).empty(),
        !stand->getItem(2).empty(),
    };
    if (!stand->potionCountInitialized ||
        bottleBits != stand->lastPotionCount) {
      stand->potionCountInitialized = true;
      stand->lastPotionCount = bottleBits;
      BlockState updated = state;
      for (int b = 0; b < 3; ++b) {
        updated = updated.with("has_bottle_" + std::to_string(b),
                               bottleBits[b] ? "true" : "false");
      }
      if (updated != state)
        world.setBlock(pos, updated, 2);
    }
    return;
  }
  if (state.is(Blocks::FURNACE) || state.is(Blocks::BLAST_FURNACE) ||
      state.is(Blocks::SMOKER)) {
    if (blockEntityTypeForBlock(state) != slot.entity->type)
      return;
    auto furnace = blockEntityCast<AbstractFurnaceBlockEntity>(slot.entity);
    if (!furnace)
      return;
    bool changed = false;
    bool wasLit = false;
    bool isLit = false;
    if (furnace->litTimeRemaining > 0) {
      wasLit = true;
      --furnace->litTimeRemaining;
      isLit = furnace->litTimeRemaining > 0;
    }
    ItemStack fuel = furnace->getItem(1);
    ItemStack ingredient = furnace->getItem(0);
    const bool hasIngredient = !ingredient.empty();
    const bool hasFuel = !fuel.empty();
    if (isLit || (hasFuel && hasIngredient)) {
      if (hasIngredient) {
        const CookingRecipe *recipe =
            matchFurnaceCookingRecipe(*furnace, ingredient);
        auto canBurn = [&](const ItemStack &burnResult) {
          if (burnResult.empty())
            return false;
          const ItemStack &resultSlot = furnace->getItem(2);
          if (resultSlot.empty())
            return true;
          if (!resultSlot.isSameItemSameComponents(burnResult))
            return false;
          const int maxResultCount = furnace->maxStackSize(burnResult);
          return resultSlot.count + burnResult.count <= maxResultCount;
        };
        if (recipe) {
          if (canBurn(recipe->result)) {
            if (!isLit) {
              int newLitTime = itemFuelBurnTime(fuel);
              if (furnace->type == BlockEntityType::BlastFurnace ||
                  furnace->type == BlockEntityType::Smoker) {
                newLitTime /= 2;
              }
              furnace->litTimeRemaining = newLitTime;
              furnace->litTotalTime = newLitTime;
              if (newLitTime > 0) {
                const Item *fuelItem = fuel.item();
                --fuel.count;
                if (fuel.count <= 0) {
                  const std::string_view remId =
                      fuelItem ? fuelItem->craftingRemainderItem()
                               : std::string_view{};
                  furnace->setItem(
                      1, remId.empty() ? ItemStack{}
                                       : itemStack(std::string(remId), 1));
                } else {
                  furnace->setItem(1, fuel);
                }
                isLit = true;
                changed = true;
              }
            }
            if (isLit) {
              if (furnace->cookingTotalTime <= 0)
                furnace->cookingTotalTime = recipe->cookingTime;
              ++furnace->cookingTimer;
              if (furnace->cookingTimer == furnace->cookingTotalTime) {
                furnace->cookingTimer = 0;
                furnace->cookingTotalTime = recipe->cookingTime;
                ItemStack resultSlot = furnace->getItem(2);
                if (resultSlot.empty()) {
                  furnace->setItem(2, recipe->result);
                } else {
                  resultSlot.count += recipe->result.count;
                  furnace->setItem(2, resultSlot);
                }
                if (ingredient.is(Items::WET_SPONGE) &&
                    furnace->getItem(1).is(Items::BUCKET)) {
                  furnace->setItem(1, itemStack(Items::WATER_BUCKET, 1));
                }
                --ingredient.count;
                // Avoid resetting cookingTimer/total via setItem(0) when remaining > 0;
                // cookingTimer is already 0 and cookingTotalTime already set above.
                furnace->setItem(0, ingredient.count > 0 ? ingredient : ItemStack{});
                int &used = furnace->recipesUsed[recipe->id];
                used = static_cast<int>(static_cast<std::uint32_t>(used) + 1u);
                changed = true;
              }
            } else {
              furnace->cookingTimer = 0;
            }
          } else {
            furnace->cookingTimer = 0;
          }
        }
      } else {
        furnace->cookingTimer = 0;
      }
    } else if (furnace->cookingTimer > 0) {
      furnace->cookingTimer =
          std::clamp(furnace->cookingTimer - 2, 0, furnace->cookingTotalTime);
    }

    if (wasLit != isLit) {
      changed = true;
      world.setBlock(pos, state.with("lit", isLit ? "true" : "false"), 3);
    }
    if (changed)
      furnace->setChanged(world);
    return;
  }
  if (state.block().isShulkerBox()) {
    auto shulker = blockEntityCast<ShulkerBoxBlockEntity>(slot.entity);
    if (!shulker)
      return;
    shulkerBoxUpdateAnimation(world, pos, state, *shulker);
    return;
  }
  if (!state.is(Blocks::HOPPER))
    return;

  auto hopper = blockEntityCast<HopperBlockEntity>(slot.entity);
  if (!hopper)
    return;
  ++stats.activeTicks;
  hopper->facing = directionFromString(state.getView("facing", "down"));
  const int prevCooldown = hopper->cooldownTime;
  hopper->setCooldown(nullptr, hopper->cooldownTime - 1);
  hopper->tickedGameTime = now;
  if (!hopper->isOnCooldown()) {
    hopper->setCooldown(nullptr, 0);
    const bool moved = hopperTryMoveItems(world, pos, state, *hopper, [&] {
      return hopperSuckInItems(world, *hopper);
    });
    if (!moved) {
      ++stats.cachedNoOpTransfers;
      const bool enabled = state.getView("enabled", "true") == "true";
      if (slot.sleepMode == ContainerSleepMode::Active &&
          !hopper->isOnCooldown() &&
          (!enabled ||
           !hopperHasNearbyEntityContainer(world, pos, state, *hopper))) {
        attachSleepWatchers(world, pos, hopper, enabled);
        hopper->sleepIndefinite(world);
      }
    }
  }
  if (prevCooldown > 0 && hopper->cooldownTime != prevCooldown &&
      world.observers().blockEntityMutationObserver) {
    world.observers().blockEntityMutationObserver(pos);
  }
}

void tickContainerBlockEntities(World &world) {
  world.mergePendingContainerTickers();
  auto &tickers = world.blockEntityTickers();
  tickers.tickingContainerBlockEntities = true;
  const std::int64_t now = world.gameTime();
  for (std::size_t i = 0; i < tickers.containerTickers.size(); ++i) {
    tickers.currentContainerTickerIndex_ = i;
    tickSingleContainerSlot(world, *tickers.containerTickers[i], now);
  }
  tickers.tickingContainerBlockEntities = false;
  world.sweepContainerTickers();
}

// ---------------------------------------------------------------------------
// Unified Container Views & Comparator / Trapped Signals
// ---------------------------------------------------------------------------
const ItemStack &ResolvedContainerView::getItem(int index) const {
  static const ItemStack kEmpty{};
  if (!first || index < 0)
    return kEmpty;
  if (index < first->containerSize())
    return first->getItem(index);
  if (second)
    return second->getItem(index - first->containerSize());
  return kEmpty;
}

void ResolvedContainerView::setItem(World &world, int index,
                                    const ItemStack &stack) {
  if (!first || index < 0)
    return;
  if (index < first->containerSize()) {
    if (first->type == BlockEntityType::Crafter)
      first->unpackLootTable(world, nullptr);
    first->setItem(index, stack);
  } else if (second) {
    if (second->type == BlockEntityType::Crafter)
      second->unpackLootTable(world, nullptr);
    second->setItem(index - first->containerSize(), stack);
  }
}

void ResolvedContainerView::setChanged(World &world) {
  if (first)
    first->setChanged(world);
  if (second)
    second->setChanged(world);
}

std::vector<Pos> ResolvedContainerView::positions() const {
  std::vector<Pos> out;
  if (first)
    out.push_back(first->pos);
  if (second)
    out.push_back(second->pos);
  return out;
}

ResolvedContainerView resolveContainerView(World &world, Pos pos,
                                           bool ignoreBeingBlocked,
                                           bool unpackLoot,
                                           ServerPlayer *opener) {
  if (!world.isLoaded(pos))
    return {};
  const BlockState state = world.getBlock(pos);
  auto entity = world.containerEntity(pos);
  if (!entity)
    return {};

  if (isAnyChestBlock(state)) {
    if (!ignoreBeingBlocked && isChestBlocked(world, pos))
      return {};
    const std::string_view type = state.getView("type", "single");
    if (type == "left" || type == "right") {
      const Pos partnerPos = chestConnectedBlockPos(pos, state);
      const BlockState partnerState = world.getBlock(partnerPos);
      // Matches DoubleBlockCombiner.combineWithNeigbour (DoubleBlockCombiner.java:30-56):
      // partner half must be the complementary half (left <-> right), not merely != single.
      const std::string_view partnerType =
          partnerState.getView("type", "single");
      const std::string_view expectedPartnerType =
          (type == "left") ? std::string_view{"right"}
                           : std::string_view{"left"};
      if (canChestsConnect(world, state, partnerState) &&
          partnerType == expectedPartnerType &&
          partnerState.getView("facing") == state.getView("facing")) {
        if (!ignoreBeingBlocked && isChestBlocked(world, partnerPos))
          return {};
        auto partner = world.containerEntity(partnerPos);
        if (partner) {
          if (unpackLoot) {
            entity->unpackLootTable(world, opener);
            partner->unpackLootTable(world, opener);
          }
          // ChestBlock.getBlockType: RIGHT is FIRST (0..26), LEFT is SECOND.
          if (type == "right")
            return {std::move(entity), std::move(partner)};
          return {std::move(partner), std::move(entity)};
        }
      }
    }
  }
  if (unpackLoot)
    entity->unpackLootTable(world, opener);
  return {std::move(entity), nullptr};
}

int containerComparatorSignal(World &world, Pos pos, const BlockState &state) {
  ResolvedContainerView view = resolveContainerView(world, pos, false, true);
  if (!view.valid())
    return 0;
  (void)state;
  if (!view.second)
    return view.first->singleContainerComparatorSignal();

  float fillSum = 0.0f;
  int occupied = 0;
  const int totalSize = view.size();
  for (int i = 0; i < totalSize; ++i) {
    const ItemStack &s = view.getItem(i);
    if (!s.empty()) {
      ++occupied;
      fillSum += static_cast<float>(s.count) /
                 static_cast<float>(effectiveMaxStack(s));
    }
  }
  if (occupied == 0 || totalSize == 0)
    return 0;
  const float avg = fillSum / static_cast<float>(totalSize);
  return static_cast<int>(std::floor(avg * 14.0f)) + 1;
}

int trappedChestSignal(const World &world, Pos pos) {
  auto entity = world.containerEntity(pos);
  if (!entity || entity->type != BlockEntityType::TrappedChest)
    return 0;
  return std::clamp(entity->openCount, 0, 15);
}

namespace {
constexpr bool containerSupportsOpeners(BlockEntityType type) noexcept {
  return type == BlockEntityType::Chest ||
         type == BlockEntityType::TrappedChest ||
         type == BlockEntityType::Barrel ||
         type == BlockEntityType::ShulkerBox;
}

constexpr bool containerUsesOpenerRecheck(BlockEntityType type) noexcept {
  return type == BlockEntityType::Chest ||
         type == BlockEntityType::TrappedChest ||
         type == BlockEntityType::Barrel;
}

bool isSpectatorActor(const Entity *actor) noexcept {
  return actor != nullptr && actor->isSpectator();
}
} // namespace

void containerUpdateOpenCount(World &world, ContainerBlockEntity &entity,
                              int delta, Entity *actor,
                              double interactionRange) {
  if (entity.removed || !world.isLoaded(entity.pos))
    return;
  if (!containerSupportsOpeners(entity.type))
    return;
  if (isSpectatorActor(actor))
    return;
  const BlockState state = world.getBlock(entity.pos);
  if (blockEntityTypeForBlock(state) != entity.type)
    return;
  const BlockEntityTypeDesc &desc = blockEntityTypeDesc(entity.type);
  if (actor != nullptr) {
    if (delta > 0) {
      bool found = false;
      for (auto &entry : entity.activeOpeners) {
        if (entry.entityId == actor->id) {
          entry.interactionRange =
              std::max(entry.interactionRange, interactionRange);
          found = true;
          break;
        }
      }
      if (!found) {
        entity.activeOpeners.push_back(
            ContainerBlockEntity::ActiveOpener{actor->id, interactionRange});
      }
      entity.maxInteractionRange =
          std::max(entity.maxInteractionRange, interactionRange);
    } else if (delta < 0) {
      std::erase_if(entity.activeOpeners,
                    [id = actor->id](
                        const ContainerBlockEntity::ActiveOpener &entry) {
                      return entry.entityId == id;
                    });
    }
  }
  const int previous = entity.openCount;
  entity.openCount = std::max(0, previous + delta);
  if (entity.openCount != previous) {
    if (previous == 0 && entity.openCount > 0) {
      world.gameEvent(GameEventId::ContainerOpen, entity.pos,
                      GameEventContext::of(actor));
      if (containerUsesOpenerRecheck(entity.type))
        world.scheduleTick(entity.pos, state.block(), 5);
    } else if (previous > 0 && entity.openCount == 0) {
      world.gameEvent(GameEventId::ContainerClose, entity.pos,
                      GameEventContext::of(actor));
      entity.maxInteractionRange = 0.0;
    }
    if (desc.onOpenCountChanged)
      desc.onOpenCountChanged(world, entity.pos, state, entity, previous);
  }
}

void containerUpdateOpenCount(World &world, const ResolvedContainerView &view,
                              int delta, Entity *actor,
                              double interactionRange) {
  if (view.first)
    containerUpdateOpenCount(world, *view.first, delta, actor, interactionRange);
  if (view.second)
    containerUpdateOpenCount(world, *view.second, delta, actor,
                             interactionRange);
}

void containerUpdateOpenCount(World &world, Pos pos, const BlockState &,
                              int delta, Entity *actor,
                              double interactionRange) {
  auto entity = world.containerEntity(pos);
  if (!entity)
    return;
  containerUpdateOpenCount(world, *entity, delta, actor, interactionRange);
}

void containerRecheckOpen(World &world, Pos pos, const BlockState &state) {
  auto entity = world.containerEntity(pos);
  if (!entity || entity->removed || !containerUsesOpenerRecheck(entity->type))
    return;
  if (blockEntityTypeForBlock(state) != entity->type)
    return;
  const double range = entity->maxInteractionRange + 4.0;
  const Aabb searchBox =
      Aabb{static_cast<double>(pos.x), static_cast<double>(pos.y),
           static_cast<double>(pos.z), pos.x + 1.0, pos.y + 1.0, pos.z + 1.0}
          .inflate(range);
  int activeCount = 0;
  double newMaxRange = 0.0;
  for (Entity *e : world.entitiesIn(searchBox)) {
    if (!e || e->isRemoved() || !e->isAlive() || e->isSpectator())
      continue;
    double userRange = 0.0;
    bool hasOpen = false;
    for (const auto &entry : entity->activeOpeners) {
      if (entry.entityId == e->id) {
        hasOpen = true;
        userRange = entry.interactionRange;
        break;
      }
    }
    if (!hasOpen) {
      if (const auto *golem = dynamic_cast<const CopperGolem *>(e);
          golem && golem->openedChestPos().has_value() &&
          *golem->openedChestPos() == pos) {
        hasOpen = true;
        userRange = 3.0;
      }
    }
    if (hasOpen) {
      ++activeCount;
      newMaxRange = std::max(newMaxRange, userRange);
    }
  }
  entity->maxInteractionRange = newMaxRange;
  const int prevCount = entity->openCount;
  if (prevCount != activeCount) {
    entity->openCount = activeCount;
    if (activeCount > 0 && prevCount == 0) {
      world.gameEvent(GameEventId::ContainerOpen, pos);
    } else if (activeCount == 0) {
      world.gameEvent(GameEventId::ContainerClose, pos);
    }
  }
  const BlockEntityTypeDesc &desc = blockEntityTypeDesc(entity->type);
  if (desc.onOpenCountChanged)
    desc.onOpenCountChanged(world, pos, state, *entity, prevCount);
  if (activeCount > 0)
    world.scheduleTick(pos, state.block(), 5);
}

// ---------------------------------------------------------------------------
// Double-Chest & Placement Helpers
// ---------------------------------------------------------------------------
Direction chestConnectedDirection(const BlockState &state) {
  const Direction facing =
      directionFromString(state.getView("facing", "north"));
  return state.getView("type", "single") == "left"
             ? horizontalClockWise(facing)
             : horizontalCounterClockWise(facing);
}

Pos chestConnectedBlockPos(Pos pos, const BlockState &state) {
  return pos.relative(chestConnectedDirection(state));
}

namespace {
std::optional<Direction> candidateChestPartnerFacing(const World &world,
                                                     Pos pos, Direction dir,
                                                     const BlockState &base) {
  const BlockState neighbour = world.getBlock(pos.relative(dir));
  if (canChestsConnect(world, base, neighbour) &&
      neighbour.getView("type", "single") == "single") {
    return directionFromString(neighbour.getView("facing", "north"));
  }
  return std::nullopt;
}
} // namespace

BlockState chestPlacementState(World &world, Pos pos, const BlockState &base,
                               Direction playerHorizontal, Direction clickedFace,
                               bool sneaking) {
  std::string_view type = "single";
  Direction facing = opposite(playerHorizontal);
  const bool horizontalFace = clickedFace == Direction::North ||
                              clickedFace == Direction::South ||
                              clickedFace == Direction::West ||
                              clickedFace == Direction::East;
  if (horizontalFace && sneaking) {
    auto nf = candidateChestPartnerFacing(world, pos, opposite(clickedFace),
                                          base);
    if (nf &&
        (*nf == Direction::North || *nf == Direction::South) !=
            (clickedFace == Direction::North ||
             clickedFace == Direction::South)) {
      facing = *nf;
      type = (horizontalCounterClockWise(facing) == opposite(clickedFace))
                 ? "right"
                 : "left";
    }
  }
  if (type == "single" && !sneaking) {
    if (candidateChestPartnerFacing(world, pos, horizontalClockWise(facing),
                                    base) == facing) {
      type = "left";
    } else if (candidateChestPartnerFacing(
                   world, pos, horizontalCounterClockWise(facing), base) ==
               facing) {
      type = "right";
    }
  }
  BlockState placed =
      base.with("facing", directionName(facing)).with("type", type);
  // 对应 CopperChestBlock.getLeastOxidizedChestOfConnectedBlocks：
  // 放置铜箱子成双箱前先解析最低氧化阶段并消除单侧打蜡冲突。
  if (type != "single" && world.hasTag(placed, BlockTag::CopperChests)) {
    const BlockState connectedState =
        world.getBlock(chestConnectedBlockPos(pos, placed));
    if (world.hasTag(connectedState, BlockTag::CopperChests)) {
      const Block *placedBlock = &placed.block();
      const Block *connectedBlock = &connectedState.block();
      const auto stageA = copperWeatherStage(*placedBlock);
      const auto stageB = copperWeatherStage(*connectedBlock);
      if (stageA && stageB) {
        if (isWaxedCopper(*placedBlock) != isWaxedCopper(*connectedBlock)) {
          if (const Block *unwaxed = copperUnwaxed(*placedBlock))
            placedBlock = unwaxed;
          if (const Block *unwaxed = copperUnwaxed(*connectedBlock))
            connectedBlock = unwaxed;
        }
        const Block *leastOxidized =
            static_cast<int>(*stageA) <= static_cast<int>(*stageB)
                ? placedBlock
                : connectedBlock;
        BlockState resolved = leastOxidized->defaultState();
        for (const auto &prop :
             placed.block().stateDefinition().properties()) {
          if (resolved.hasProperty(prop.name()))
            resolved = resolved.with(prop.name(), placed.getView(prop.name()));
        }
        return resolved;
      }
    }
  }
  return placed;
}

BlockState barrelPlacementState(const BlockState &base,
                                Direction primaryLookDir) {
  return base.with("facing", directionName(opposite(primaryLookDir)));
}

BlockState dispenserPlacementState(const BlockState &base,
                                   Direction primaryLookDir) {
  return base.with("facing", directionName(opposite(primaryLookDir)));
}

BlockState hopperPlacementState(World &, Pos, const BlockState &base,
                                Direction clickedFace) {
  Direction placeFacing = opposite(clickedFace);
  if (placeFacing == Direction::Up)
    placeFacing = Direction::Down;
  return base.with("facing", directionName(placeFacing))
      .with("enabled", "true");
}

// ---------------------------------------------------------------------------
// BlockBehaviour Callbacks
// ---------------------------------------------------------------------------
void chestOnPlace(World &world, Pos pos, const BlockState &state,
                  const BlockState &, bool) {
  ensureContainerBlockEntity(world, pos, state);
}

void chestAffectRemoval(World &world, Pos pos, const BlockState &state,
                        bool) {
  world.updateNeighbourForOutputSignal(pos, state.block());
}

BlockState chestUpdateShape(World &world, Pos pos, const BlockState &state,
                            Direction direction, Pos,
                            const BlockState &neighbor) {
  if (waterloggedOf(state))
    world.scheduleFluidTick(pos, Fluids::water(), 5);
  BlockState updated = state;
  const bool isHorizontal =
      direction == Direction::North || direction == Direction::South ||
      direction == Direction::West || direction == Direction::East;
  if (canChestsConnect(world, state, neighbor) && isHorizontal) {
    const std::string_view neighbourType = neighbor.getView("type", "single");
    if (state.getView("type", "single") == "single" &&
        neighbourType != "single" &&
        state.getView("facing") == neighbor.getView("facing") &&
        chestConnectedDirection(neighbor) == opposite(direction)) {
      updated = state.with("type", neighbourType == "left" ? "right" : "left");
    }
  } else if (state.getView("type", "single") != "single" &&
             chestConnectedDirection(state) == direction) {
    updated = state.with("type", "single");
  }
  if (world.hasTag(state, BlockTag::CopperChests) &&
      world.hasTag(neighbor, BlockTag::CopperChests)) {
    if (updated.getView("type", "single") != "single" &&
        chestConnectedDirection(updated) == direction) {
      BlockState synced = neighbor.block().defaultState();
      for (const auto &prop :
           updated.block().stateDefinition().properties()) {
        if (synced.hasProperty(prop.name()))
          synced = synced.with(prop.name(), updated.getView(prop.name()));
      }
      return synced;
    }
  }
  return updated;
}

void chestTick(World &world, Pos pos, const BlockState &state, Random &) {
  containerRecheckOpen(world, pos, state);
}

void barrelOnPlace(World &world, Pos pos, const BlockState &state,
                   const BlockState &, bool) {
  ensureContainerBlockEntity(world, pos, state);
}

void barrelAffectRemoval(World &world, Pos pos, const BlockState &state,
                         bool) {
  world.updateNeighbourForOutputSignal(pos, state.block());
}

void barrelTick(World &world, Pos pos, const BlockState &state, Random &) {
  if (state.is(Blocks::BARREL))
    containerRecheckOpen(world, pos, state);
}

bool shulkerBoxCanOpen(World &world, Pos pos, const BlockState &state) {
  if (auto box = shulkerBoxEntityAt(world, pos)) {
    if (box->animationStatus != ShulkerAnimationStatus::Closed)
      return true;
  }
  const Direction facing = directionFromString(state.getView("facing", "up"));
  Aabb box = shulkerProgressDeltaAabb(
      1.0f, facing, 0.0f, 0.5f,
      Vec3{pos.x + 0.5, static_cast<double>(pos.y), pos.z + 0.5});
  constexpr double eps = 1.0e-6;
  box.minX += eps;
  box.minY += eps;
  box.minZ += eps;
  box.maxX -= eps;
  box.maxY -= eps;
  box.maxZ -= eps;
  return world.noCollision(nullptr, box);
}

VoxelShape shulkerBoxCollisionShape(World &world, Pos pos,
                                    const BlockState &state) {
  if (auto box = shulkerBoxEntityAt(world, pos)) {
    const Aabb bb = box->getBoundingBox(state);
    return {ShapeBox{bb.minX * 16.0, bb.minY * 16.0, bb.minZ * 16.0,
                     bb.maxX * 16.0, bb.maxY * 16.0, bb.maxZ * 16.0}};
  }
  return {ShapeBox{0.0, 0.0, 0.0, 16.0, 16.0, 16.0}};
}

void shulkerBoxOnPlace(World &world, Pos pos, const BlockState &state,
                       const BlockState &, bool) {
  ensureContainerBlockEntity(world, pos, state);
}

void shulkerBoxAffectRemoval(World &world, Pos pos, const BlockState &state,
                             bool) {
  world.updateNeighbourForOutputSignal(pos, state.block());
}

void dispenserOnPlace(World &world, Pos pos, const BlockState &state,
                      const BlockState &, bool) {
  ensureContainerBlockEntity(world, pos, state);
}

void dispenserAffectRemoval(World &world, Pos pos, const BlockState &state,
                            bool) {
  world.updateNeighbourForOutputSignal(pos, state.block());
}

void dispenserNeighborChanged(World &world, Pos pos, const BlockState &state,
                              const BlockRef &, bool) {
  const bool powered = world.hasNeighborSignal(pos) ||
                       world.hasNeighborSignal(pos.relative(Direction::Up));
  const bool triggered = state.getView("triggered", "false") == "true";
  if (powered && !triggered) {
    world.scheduleTick(pos, state.block(), 4);
    world.setBlock(pos, state.with("triggered", "true"), 2);
  } else if (!powered && triggered) {
    world.setBlock(pos, state.with("triggered", "false"), 2);
  }
}

namespace {

float directionToYaw(Direction facing) noexcept {
  switch (facing) {
  case Direction::West:  return 90.0f;
  case Direction::North: return 180.0f;
  case Direction::East:  return 270.0f;
  default:               return 0.0f;
  }
}

ItemStack consumeDispensedItem(const DispenseSource &source, const Item &item,
                               ItemStack stack, std::string_view logEvent) {
  --stack.count;
  source.world.log.push_back({std::string(logEvent), source.pos, item.name()});
  return stack.count > 0 ? stack : ItemStack{};
}

bool canLightFlameTarget(const World &world, const BlockState &state) {
  if (!(world.hasTag(state, BlockTag::Campfires) ||
        world.hasTag(state, BlockTag::Candles) ||
        world.hasTag(state, BlockTag::CandleCakes)))
    return false;
  if (state.block().isWaterloggedHost() && waterloggedOf(state))
    return false;
  return !litOf(state);
}

bool canSurviveFireAt(World &world, Pos p, bool soul) {
  if (soul) {
    return world.hasTag(world.getBlock(p.relative(Direction::Down)),
                        BlockTag::SoulFireBaseBlocks);
  }
  const Pos below = p.relative(Direction::Down);
  const BlockState belowState = world.getBlock(below);
  if (faceSturdy(world, below, belowState, Direction::Up))
    return true;
  for (Direction d : {Direction::Down, Direction::Up, Direction::North,
                      Direction::South, Direction::West, Direction::East}) {
    if (world.getBlock(p.relative(d)).block().metadata().ignitedByLava)
      return true;
  }
  return false;
}

bool isPortalPlacementAt(World &world, Pos pos, Direction forwardDirection) {
  if (!isInPortalDimension(world))
    return false;
  bool hasObsidian = false;
  for (Direction face : {Direction::Down, Direction::Up, Direction::North,
                         Direction::South, Direction::West, Direction::East}) {
    if (world.getBlock(pos.relative(face)).is(Blocks::OBSIDIAN)) {
      hasObsidian = true;
      break;
    }
  }
  if (!hasObsidian)
    return false;
  PortalAxis preferredAxis = PortalAxis::X;
  if (isHorizontalDirection(forwardDirection)) {
    preferredAxis =
        axisOfDirection(horizontalCounterClockWise(forwardDirection)) ==
                BlockAxis::X
            ? PortalAxis::X
            : PortalAxis::Z;
  } else {
    preferredAxis =
        world.random.nextInt(2) == 0 ? PortalAxis::X : PortalAxis::Z;
  }
  return PortalShape::findEmptyPortalShape(world, pos, preferredAxis)
      .has_value();
}

ItemStack dispenseTnt(const DispenseSource &source, const Item &item,
                      ItemStack stack) {
  if (!source.world.rules.tntExplodes) {
    emitDispenseEvents(source.world, source.pos, source.facing,
                       LevelEvents::SOUND_DISPENSER_FAIL);
    return stack;
  }
  const Pos target = source.pos.relative(source.facing);
  source.world.spawnPrimedTnt(
      {target.x + 0.5, static_cast<double>(target.y), target.z + 0.5});
  source.world.playSound("minecraft:entity.tnt.primed", SoundSource::Blocks,
                         target, 1.0f, 1.0f);
  source.world.gameEvent(GameEventId::EntityPlace, target);
  emitDispenseEvents(source.world, source.pos, source.facing,
                     LevelEvents::SOUND_DISPENSER_DISPENSE);
  return consumeDispensedItem(source, item, std::move(stack), "dispense_tnt");
}

ItemStack dispenseFlintAndSteel(const DispenseSource &source, const Item &,
                                ItemStack stack) {
  const Pos target = source.pos.relative(source.facing);
  if (!source.world.isLoaded(target)) {
    emitDispenseEvents(source.world, source.pos, source.facing,
                       LevelEvents::SOUND_DISPENSER_FAIL);
    return stack;
  }
  const BlockState targetState = source.world.getBlock(target);
  bool success = false;
  if (isAirState(targetState)) {
    const bool soul = canSurviveFireAt(source.world, target, true);
    if (soul || canSurviveFireAt(source.world, target, false) ||
        isPortalPlacementAt(source.world, target, source.facing)) {
      source.world.setBlock(
          target,
          soul ? Blocks::SOUL_FIRE.defaultState() : Blocks::FIRE.defaultState(),
          3);
      source.world.gameEvent(GameEventId::BlockPlace, target,
                             GameEventContext::of(source.state));
      stack.hurtAndBreak(1, false, &source.world.random);
      source.world.log.push_back(
          {"dispense_fire", source.pos,
           soul ? "minecraft:soul_fire" : "minecraft:fire"});
      success = true;
    }
  } else if (canLightFlameTarget(source.world, targetState)) {
    source.world.setBlock(target, targetState.with("lit", "true"), 3);
    source.world.gameEvent(GameEventId::BlockChange, target,
                           GameEventContext::of(source.state));
    stack.hurtAndBreak(1, false, &source.world.random);
    source.world.log.push_back(
        {"dispense_ignite_block", source.pos, targetState.name()});
    success = true;
  } else if (targetState.is(Blocks::TNT)) {
    if (source.world.primeTntBlock(target)) {
      stack.hurtAndBreak(1, false, &source.world.random);
      source.world.log.push_back(
          {"dispense_ignite_tnt", source.pos, "minecraft:tnt"});
      success = true;
    }
  }
  emitDispenseEvents(source.world, source.pos, source.facing,
                     success ? LevelEvents::SOUND_DISPENSER_DISPENSE
                             : LevelEvents::SOUND_DISPENSER_FAIL);
  return stack;
}

ItemStack dispenseBoneMeal(const DispenseSource &source, const Item &item,
                           ItemStack stack) {
  const Pos target = source.pos.relative(source.facing);
  if (!source.world.isLoaded(target)) {
    emitDispenseEvents(source.world, source.pos, source.facing,
                       LevelEvents::SOUND_DISPENSER_FAIL);
    return stack;
  }
  const BlockState targetState = source.world.getBlock(target);
  const bool grew =
      targetState.block().performBonemeal(source.world, target, targetState) ||
      growWaterPlant(source.world, target, std::nullopt);
  if (grew) {
    source.world.levelEvent(LevelEvents::PARTICLES_AND_SOUND_PLANT_GROWTH,
                            target, 15);
    emitDispenseEvents(source.world, source.pos, source.facing,
                       LevelEvents::SOUND_DISPENSER_DISPENSE);
    return consumeDispensedItem(source, item, std::move(stack),
                                "dispense_bone_meal");
  }
  emitDispenseEvents(source.world, source.pos, source.facing,
                     LevelEvents::SOUND_DISPENSER_FAIL);
  return stack;
}

ItemStack dispenseFluidBucket(const DispenseSource &source, const Item &item,
                              ItemStack stack, const Fluid &fluid) {
  const Pos target = source.pos.relative(source.facing);
  if (tryPlaceFluidFromBucket(source.world, target, fluid)) {
    source.world.log.push_back({"dispense_bucket", source.pos, item.name()});
    return consumeDispenseRemainder(source.world, source.pos, source.facing,
                                    source.entity, std::move(stack),
                                    itemStack(Items::BUCKET, 1));
  }
  return defaultDispenseItemBehavior(source, item, std::move(stack));
}

ItemStack dispenseEmptyBucket(const DispenseSource &source, const Item &item,
                              ItemStack stack) {
  const Pos target = source.pos.relative(source.facing);
  if (const Item *picked = tryPickupFluidWithBucket(source.world, target)) {
    source.world.gameEvent(GameEventId::FluidPickup, target);
    source.world.log.push_back({"dispense_pickup", source.pos, picked->name()});
    return consumeDispenseRemainder(source.world, source.pos, source.facing,
                                    source.entity, std::move(stack),
                                    itemStack(*picked, 1));
  }
  return defaultDispenseItemBehavior(source, item, std::move(stack));
}

ItemStack dispenseSolidBucket(const DispenseSource &source, const Item &item,
                              ItemStack stack) {
  const Block *placeBlock = item.primaryBlock();
  const Pos target = source.pos.relative(source.facing);
  if (placeBlock && target.y >= source.world.minY() &&
      target.y < source.world.maxY() && source.world.isLoaded(target)) {
    const BlockState front = source.world.getBlock(target);
    if (front.isAir()) {
      source.world.setBlock(target, placeBlock->defaultState(), 3);
      source.world.gameEvent(GameEventId::FluidPlace, target);
      source.world.playSound("minecraft:item.bucket.empty_powder_snow",
                             SoundSource::Blocks, target, 1.0f, 1.0f);
      source.world.log.push_back(
          {"dispense_powder_snow", source.pos, item.name()});
      return consumeDispenseRemainder(source.world, source.pos, source.facing,
                                      source.entity, std::move(stack),
                                      itemStack(Items::BUCKET, 1));
    }
  }
  return defaultDispenseItemBehavior(source, item, std::move(stack));
}

ItemStack dispenseProjectileWithParams(const DispenseSource &source,
                                       const Item &item, ItemStack stack,
                                       float velocity, float inaccuracy,
                                       bool allowArrowPickup) {
  const Pos step = Pos{}.relative(source.facing);
  // ProjectileItem.DispenseConfig.DEFAULT: DispenserBlock.getDispensePosition(source, 0.7, (0, 0.1, 0))
  const Vec3 spawnPos{source.pos.x + 0.5 + step.x * 0.7,
                      source.pos.y + 0.5 + 0.1 + step.y * 0.7,
                      source.pos.z + 0.5 + step.z * 0.7};
  auto entity = createEntityById(source.world, item.spawnEntityType(), spawnPos);
  auto proj = std::dynamic_pointer_cast<Projectile>(std::move(entity));
  if (!proj)
    return defaultDispenseItemBehavior(source, item, std::move(stack));
  ItemStack single = stack;
  single.count = 1;
  if (auto *arrow = dynamic_cast<AbstractArrow *>(proj.get())) {
    arrow->setPickupItemStack(std::move(single));
    if (allowArrowPickup)
      arrow->pickup = AbstractArrow::Pickup::Allowed;
  } else if (auto *throwable =
                 dynamic_cast<ThrowableItemProjectile *>(proj.get())) {
    throwable->item = std::move(single);
    throwable->syncDataFields();
  }
  proj->shoot(source.world, static_cast<double>(step.x),
              static_cast<double>(step.y), static_cast<double>(step.z),
              velocity, inaccuracy);
  source.world.addEntity(std::move(proj));
  emitDispenseEvents(source.world, source.pos, source.facing,
                     LevelEvents::SOUND_DISPENSER_PROJECTILE_LAUNCH);
  return consumeDispensedItem(source, item, std::move(stack),
                              "dispense_projectile");
}

ItemStack dispenseWindCharge(const DispenseSource &source, const Item &item,
                             ItemStack stack) {
  const Pos step = Pos{}.relative(source.facing);
  // WindChargeItem.createDispenseConfig: getDispensePosition(source, 1.0, Vec3.ZERO), overrideDispenseEvent(1051)
  const Vec3 spawnPos{source.pos.x + 0.5 + step.x,
                      source.pos.y + 0.5 + step.y,
                      source.pos.z + 0.5 + step.z};
  const Vec3 dir{
      randomTriangle(source.world.random, static_cast<double>(step.x),
                     0.11485000000000001),
      randomTriangle(source.world.random, static_cast<double>(step.y),
                     0.11485000000000001),
      randomTriangle(source.world.random, static_cast<double>(step.z),
                     0.11485000000000001)};
  auto charge = std::make_shared<WindCharge>();
  charge->setPos(spawnPos);
  charge->oldPosition = spawnPos;
  charge->setDeltaMovement(dir);
  source.world.addEntity(std::move(charge));
  emitDispenseEvents(source.world, source.pos, source.facing,
                     LevelEvents::SOUND_WIND_CHARGE_SHOOT);
  return consumeDispensedItem(source, item, std::move(stack),
                              "dispense_projectile");
}

std::shared_ptr<Entity> configureDispenserSpawnedEntity(
    World &world, std::shared_ptr<Entity> entity, const ItemStack &stack);

ItemStack dispenseMinecart(const DispenseSource &source, const Item &item,
                           ItemStack stack) {
  const Pos target = source.pos.relative(source.facing);
  const BlockState front = source.world.getBlock(target);
  double yOffset = 0.0;
  bool placeCart = false;
  if (isRailBlock(front)) {
    yOffset = railShapeIsSlope(railShapeOf(front)) ? 0.6 : 0.1;
    placeCart = true;
  } else if (isAirState(front)) {
    const BlockState below =
        source.world.getBlock(target.relative(Direction::Down));
    if (isRailBlock(below)) {
      yOffset = (source.facing != Direction::Down &&
                 railShapeIsSlope(railShapeOf(below)))
                    ? -0.4
                    : -0.9;
      placeCart = true;
    }
  }
  if (!placeCart)
    return defaultDispenseItemBehavior(source, item, std::move(stack));
  const Pos step = Pos{}.relative(source.facing);
  const Vec3 cartPos{source.pos.x + 0.5 + step.x * 1.125,
                     std::floor(source.pos.y + 0.5) + step.y + yOffset,
                     source.pos.z + 0.5 + step.z * 1.125};
  auto cart = createEntityById(source.world, item.spawnEntityType(), cartPos);
  if (!cart)
    return defaultDispenseItemBehavior(source, item, std::move(stack));
  cart = configureDispenserSpawnedEntity(source.world, std::move(cart), stack);
  source.world.addEntity(std::move(cart));
  emitDispenseEvents(source.world, source.pos, source.facing,
                     LevelEvents::SOUND_DISPENSER_DISPENSE);
  return consumeDispensedItem(source, item, std::move(stack),
                              "dispense_minecart");
}

ItemStack dispenseBoat(const DispenseSource &source, const Item &item,
                       ItemStack stack) {
  const Pos target = source.pos.relative(source.facing);
  const BlockState front = source.world.getBlock(target);
  double yOffset = 0.0;
  bool canPlaceBoat = false;
  if (Fluids::water().isSame(fluidStateOf(front).getType())) {
    yOffset = 1.0;
    canPlaceBoat = true;
  } else if (isAirState(front) &&
             Fluids::water().isSame(
                 fluidStateOf(
                     source.world.getBlock(target.relative(Direction::Down)))
                     .getType())) {
    yOffset = 0.0;
    canPlaceBoat = true;
  }
  if (!canPlaceBoat)
    return defaultDispenseItemBehavior(source, item, std::move(stack));
  const Pos step = Pos{}.relative(source.facing);
  // Matches BoatDispenseItemBehavior.execute (BoatDispenseItemBehavior.java:24-45):
  // horizontal offset uses 0.5625 + EntityType.getWidth() / 2.0 (1.375 -> 1.25),
  // while vertical offset remains independent at step.y * 1.125 + yOffset.
  const EntityType *type = entityType(std::string(item.spawnEntityType()));
  const double boatWidth = type ? static_cast<double>(type->width) : 1.375;
  const double justOutsideDispenser = 0.5625 + boatWidth / 2.0;
  const Vec3 boatPos{source.pos.x + 0.5 + step.x * justOutsideDispenser,
                     source.pos.y + 0.5 + step.y * 1.125 + yOffset,
                     source.pos.z + 0.5 + step.z * justOutsideDispenser};
  auto boat = createEntityById(source.world, item.spawnEntityType(), boatPos);
  if (!boat)
    return defaultDispenseItemBehavior(source, item, std::move(stack));
  boat = configureDispenserSpawnedEntity(source.world, std::move(boat), stack);
  boat->yaw = directionToYaw(source.facing);
  boat->oldYaw = boat->yaw;
  source.world.addEntity(std::move(boat));
  emitDispenseEvents(source.world, source.pos, source.facing,
                     LevelEvents::SOUND_DISPENSER_DISPENSE);
  return consumeDispensedItem(source, item, std::move(stack), "dispense_boat");
}

ItemStack dispenseArmorStand(const DispenseSource &source, const Item &item,
                             ItemStack stack) {
  const Pos target = source.pos.relative(source.facing);
  if (!source.world.isLoaded(target)) {
    emitDispenseEvents(source.world, source.pos, source.facing,
                       LevelEvents::SOUND_DISPENSER_DISPENSE);
    return stack;
  }
  const Vec3 spawnPos{target.x + 0.5, static_cast<double>(target.y),
                      target.z + 0.5};
  auto stand = createEntityById(source.world, item.spawnEntityType(), spawnPos);
  if (!stand) {
    emitDispenseEvents(source.world, source.pos, source.facing,
                       LevelEvents::SOUND_DISPENSER_DISPENSE);
    return stack;
  }
  stand->yaw = directionToYaw(source.facing);
  stand->oldYaw = stand->yaw;
  stand =
      configureDispenserSpawnedEntity(source.world, std::move(stand), stack);
  source.world.addEntity(std::move(stand));
  emitDispenseEvents(source.world, source.pos, source.facing,
                     LevelEvents::SOUND_DISPENSER_DISPENSE);
  return consumeDispensedItem(source, item, std::move(stack),
                              "dispense_armor_stand");
}

float wrapDispenserYaw(float deg) noexcept {
  float v = std::fmod(deg, 360.0f);
  if (v >= 180.0f)
    v -= 360.0f;
  if (v < -180.0f)
    v += 360.0f;
  return v;
}

const nbt::Tag *effectiveItemComponentTag(const ItemStack &stack,
                                          std::string_view key) {
  if (stack.empty() || itemIsComponentRemoved(stack, key))
    return nullptr;
  if (stack.components) {
    if (auto it = stack.components->extraComponents.find(std::string(key));
        it != stack.components->extraComponents.end()) {
      return &it->second;
    }
  }
  const nbt::Tag &prototype = detail::itemPrototypeData();
  if (const nbt::Tag *items = prototype.get("items")) {
    if (const nbt::Tag *itemPatch = items->get(stack.id())) {
      if (const nbt::Tag *val = itemPatch->get(key))
        return val;
    }
  }
  if (const nbt::Tag *common = prototype.get("common"))
    return common->get(key);
  return nullptr;
}

std::string resolveSpawnEggEntityType(const ItemStack &stack) {
  if (stack.empty() || itemIsComponentRemoved(stack, "minecraft:entity_data"))
    return {};
  if (const nbt::Tag *data =
          effectiveItemComponentTag(stack, "minecraft:entity_data");
      data && data->isCompound()) {
    if (const nbt::Tag *idTag = data->get("id");
        idTag && idTag->isString() && !idTag->asStringView().empty()) {
      const std::string_view raw = idTag->asStringView();
      return raw.find(':') == std::string_view::npos
                 ? "minecraft:" + std::string(raw)
                 : std::string(raw);
    }
    return {};
  }
  return stack.item() ? std::string(stack.item()->spawnEntityType())
                      : std::string{};
}

double computeDispenserSpawnYOffset(World &world, Pos spawnPos,
                                    bool tryMoveDown, bool movedUp,
                                    const EntityDimensions &dims) {
  if (!tryMoveDown)
    return 0.0;
  const Aabb queryBox{
      static_cast<double>(spawnPos.x),
      static_cast<double>(spawnPos.y) - (movedUp ? 1.0 : 0.0),
      static_cast<double>(spawnPos.z),
      static_cast<double>(spawnPos.x) + 1.0,
      static_cast<double>(spawnPos.y) + 1.0,
      static_cast<double>(spawnPos.z) + 1.0};
  std::vector<ShapeBox> boxes;
  world.collectCollisionBoxes(queryBox, boxes);
  const Aabb entityBox = dims.makeBoundingBox(
      {spawnPos.x + 0.5, static_cast<double>(spawnPos.y) + 1.0,
       spawnPos.z + 0.5});
  double dy = movedUp ? -2.0 : -1.0;
  for (const ShapeBox &b : boxes) {
    if (entityBox.maxX - 1.0e-7 > b.x0 && entityBox.minX + 1.0e-7 < b.x1 &&
        entityBox.maxZ - 1.0e-7 > b.z0 && entityBox.minZ + 1.0e-7 < b.z1 &&
        entityBox.minY >= b.y1 - 1.0e-7) {
      dy = std::max(dy, b.y1 - entityBox.minY);
    }
  }
  return 1.0 + dy;
}

std::shared_ptr<Entity> configureDispenserSpawnedEntity(
    World &world, std::shared_ptr<Entity> entity, const ItemStack &stack) {
  if (!entity)
    return entity;
  if (stack.components && stack.components->customName)
    entity->setCustomName(stack.components->customName);
  const nbt::Tag *data =
      effectiveItemComponentTag(stack, "minecraft:entity_data");
  if (!data || !data->isCompound())
    return entity;
  const nbt::Tag *idTag = data->get("id");
  const std::string_view type{entity->typeName()};
  if (!idTag || !idTag->isString())
    return entity;
  const std::string_view rawId = idTag->asStringView();
  if (rawId != type && (rawId.find(':') != std::string_view::npos ||
                        type != "minecraft:" + std::string(rawId))) {
    return entity;
  }
  if (type == "minecraft:falling_block" ||
      type == "minecraft:command_block_minecart" ||
      type == "minecraft:spawner_minecart") {
    return entity;
  }
  std::string error;
  nbt::Tag merged = entity_codec::encodeEntityNbt(*entity, error);
  if (!merged.isCompound())
    return entity;
  bool anyExtra = false;
  for (const auto &[key, value] : data->asCompound()) {
    if (key != "id" && key != "UUID" && key != "Passengers") {
      merged.put(key, value);
      anyExtra = true;
    }
  }
  if (!anyExtra)
    return entity;
  auto decoded = entity_codec::decodeEntityNbt(world, merged);
  if (decoded.entity)
    return std::move(decoded.entity);
  return entity;
}

ItemStack dispenseSpawnEgg(const DispenseSource &source, const Item &item,
                           ItemStack stack) {
  const std::string typeId = resolveSpawnEggEntityType(stack);
  if (typeId.empty() || !canCreateEntityById(typeId)) {
    emitDispenseEvents(source.world, source.pos, source.facing,
                       LevelEvents::SOUND_DISPENSER_DISPENSE);
    return stack;
  }
  const Pos target = source.pos.relative(source.facing);
  if (!source.world.isLoaded(target)) {
    emitDispenseEvents(source.world, source.pos, source.facing,
                       LevelEvents::SOUND_DISPENSER_DISPENSE);
    return stack;
  }
  const EntityType *et = entityType(typeId);
  if (et && !et->allowedInPeaceful &&
      source.world.difficulty == Difficulty::Peaceful) {
    emitDispenseEvents(source.world, source.pos, source.facing,
                       LevelEvents::SOUND_DISPENSER_DISPENSE);
    return stack;
  }
  const EntityDimensions dims =
      et ? et->dimensions() : EntityDimensions{0.6f, 1.8f, 1.53f, false};
  const double yOffset = computeDispenserSpawnYOffset(
      source.world, target, /*tryMoveDown=*/source.facing != Direction::Up,
      /*movedUp=*/false, dims);
  const Vec3 spawnPos{target.x + 0.5, static_cast<double>(target.y) + yOffset,
                      target.z + 0.5};
  auto entity = createEntityById(source.world, typeId, spawnPos);
  if (!entity) {
    emitDispenseEvents(source.world, source.pos, source.facing,
                       LevelEvents::SOUND_DISPENSER_DISPENSE);
    return stack;
  }
  const float yaw = wrapDispenserYaw(source.world.random.nextFloat() * 360.0f);
  entity->yaw = yaw;
  entity->oldYaw = yaw;
  entity->pitch = 0.0f;
  if (auto *living = dynamic_cast<LivingEntity *>(entity.get())) {
    living->yBodyRot = yaw;
    living->yBodyRotO = yaw;
    living->yHeadRot = yaw;
    living->yHeadRotO = yaw;
  }
  if (auto *mob = dynamic_cast<Mob *>(entity.get())) {
    mob->finalizeSpawn(source.world, SpawnGroupData{},
                       EntitySpawnReason::Dispenser);
  }
  entity = configureDispenserSpawnedEntity(source.world, std::move(entity),
                                           stack);
  source.world.addEntity(std::move(entity));
  source.world.gameEvent(GameEventId::EntityPlace, source.pos);
  emitDispenseEvents(source.world, source.pos, source.facing,
                     LevelEvents::SOUND_DISPENSER_DISPENSE);
  return consumeDispensedItem(source, item, std::move(stack),
                              "dispense_spawn_egg");
}

ItemStack dispenseFireCharge(const DispenseSource &source, const Item &item,
                             ItemStack stack) {
  const Pos step = Pos{}.relative(source.facing);
  const Vec3 spawnPos{source.pos.x + 0.5 + step.x,
                      source.pos.y + 0.5 + step.y,
                      source.pos.z + 0.5 + step.z};
  const Vec3 dir{
      randomTriangle(source.world.random, static_cast<double>(step.x),
                     0.11485000000000001),
      randomTriangle(source.world.random, static_cast<double>(step.y),
                     0.11485000000000001),
      randomTriangle(source.world.random, static_cast<double>(step.z),
                     0.11485000000000001)};
  auto fireball = std::make_shared<SmallFireball>();
  fireball->setPos(spawnPos);
  fireball->oldPosition = spawnPos;
  ItemStack single = stack;
  single.count = 1;
  fireball->setItem(std::move(single));
  fireball->assignDirectionalMovement(
      dir, AbstractHurtingProjectile::kInitialAccelerationPower);
  source.world.addEntity(std::move(fireball));
  emitDispenseEvents(source.world, source.pos, source.facing,
                     LevelEvents::SOUND_BLAZE_FIREBALL);
  return consumeDispensedItem(source, item, std::move(stack),
                              "dispense_fire_charge");
}

template <typename PotionEntity>
ItemStack dispenseThrownPotion(const DispenseSource &source, const Item &item,
                               ItemStack stack) {
  const Pos step = Pos{}.relative(source.facing);
  const Vec3 spawnPos{source.pos.x + 0.5 + step.x * 0.7,
                      source.pos.y + 0.5 + 0.1 + step.y * 0.7,
                      source.pos.z + 0.5 + step.z * 0.7};
  ItemStack single = stack;
  single.count = 1;
  auto proj = std::make_shared<PotionEntity>(std::move(single));
  proj->setPos(spawnPos);
  proj->oldPosition = spawnPos;
  proj->shoot(source.world, static_cast<double>(step.x),
              static_cast<double>(step.y), static_cast<double>(step.z),
              1.375f, 3.0f);
  source.world.addEntity(std::move(proj));
  emitDispenseEvents(source.world, source.pos, source.facing,
                     LevelEvents::SOUND_DISPENSER_PROJECTILE_LAUNCH);
  return consumeDispensedItem(source, item, std::move(stack),
                              "dispense_projectile");
}

ItemStack dispenseFireworkRocket(const DispenseSource &source, const Item &item,
                                 ItemStack stack) {
  const Pos step = Pos{}.relative(source.facing);
  constexpr double kOffset = 0.5000099999997474;
  const Vec3 spawnPos{source.pos.x + 0.5 + step.x * kOffset,
                      source.pos.y + 0.5 + step.y * kOffset,
                      source.pos.z + 0.5 + step.z * kOffset};
  ItemStack single = stack;
  single.count = 1;
  auto rocket = std::make_shared<FireworkRocketEntity>(
      source.world, spawnPos, std::move(single), nullptr, true);
  rocket->shoot(source.world, static_cast<double>(step.x),
                static_cast<double>(step.y), static_cast<double>(step.z), 0.5f,
                1.0f);
  source.world.addEntity(std::move(rocket));
  emitDispenseEvents(source.world, source.pos, source.facing,
                     LevelEvents::SOUND_FIREWORK_SHOOT);
  return consumeDispensedItem(source, item, std::move(stack),
                              "dispense_firework");
}

std::string_view dispenserMobBucketEmptySound(std::string_view itemId) noexcept {
  if (itemId == "minecraft:axolotl_bucket")
    return "minecraft:item.bucket.empty_axolotl";
  if (itemId == "minecraft:tadpole_bucket")
    return "minecraft:item.bucket.empty_tadpole";
  return "minecraft:item.bucket.empty_fish";
}

ItemStack dispenseMobBucket(const DispenseSource &source, const Item &item,
                            ItemStack stack) {
  const Pos target = source.pos.relative(source.facing);
  if (!tryPlaceFluidFromBucket(source.world, target, Fluids::water(),
                               dispenserMobBucketEmptySound(item.name()),
                               SoundSource::Neutral)) {
    return defaultDispenseItemBehavior(source, item, std::move(stack));
  }
  if (canCreateEntityById(item.spawnEntityType())) {
    const Vec3 spawnPos{target.x + 0.5, static_cast<double>(target.y),
                        target.z + 0.5};
    if (auto entity =
            createEntityById(source.world, item.spawnEntityType(), spawnPos)) {
      const float yaw = directionToYaw(source.facing);
      entity->yaw = yaw;
      entity->oldYaw = yaw;
      if (auto *mob = dynamic_cast<Mob *>(entity.get())) {
        mob->yBodyRot = yaw;
        mob->yBodyRotO = yaw;
        mob->yHeadRot = yaw;
        mob->yHeadRotO = yaw;
        mob->setPersistenceRequired();
        mob->finalizeSpawn(source.world, SpawnGroupData{},
                           EntitySpawnReason::Bucket);
      }
      restoreMobBucketData(source.world, *entity, stack);
      source.world.addEntity(std::move(entity));
    }
  }
  source.world.log.push_back({"dispense_bucket", source.pos, item.name()});
  return consumeDispenseRemainder(source.world, source.pos, source.facing,
                                  source.entity, std::move(stack),
                                  itemStack(Items::BUCKET, 1));
}

bool shearOffAllLeashConnections(World &world, Entity &target) {
  const Aabb scanArea = Aabb::ofSize(target.boundingBox().getCenter(),
                                     32.0, 32.0, 32.0);
  std::vector<Entity *> leashedToTarget;
  for (Entity *other : world.entitiesIn(scanArea)) {
    if (!other || other == &target || other->isRemoved())
      continue;
    if (auto holder = other->getLeashHolder();
        holder && holder.get() == &target) {
      leashedToTarget.push_back(other);
    } else if (const auto *otherMob = dynamic_cast<const Mob *>(other);
               otherMob && otherMob->isLeashed() &&
               otherMob->leashHolderUuid().has_value() &&
               *otherMob->leashHolderUuid() == target.uuid) {
      leashedToTarget.push_back(other);
    }
  }

  auto detachOne = [&](Entity &ent) -> bool {
    if (ent.hasLeash()) {
      ent.dropLeash(world, true, true);
      return true;
    }
    if (auto *mob = dynamic_cast<Mob *>(&ent); mob && mob->isLeashed()) {
      if (mob->leashHolderUuid().has_value()) {
        Entity::LeashData data;
        data.delayedLeashUuid = mob->leashHolderUuid();
        mob->setLeashData(std::move(data));
        mob->dropLeash(world, true, true);
      } else {
        mob->setLeashed(false);
        mob->spawnAtLocation(world, itemStack(Items::LEAD, 1));
      }
      return true;
    }
    return false;
  };

  bool dropped = !leashedToTarget.empty();
  if (detachOne(target))
    dropped = true;
  for (Entity *leashee : leashedToTarget)
    detachOne(*leashee);

  if (dropped) {
    world.gameEvent(GameEventId::Shear, target.blockPosition());
    world.playSound("minecraft:item.shears.snip", SoundSource::Neutral,
                    target.blockPosition(), 1.0f, 1.0f);
    return true;
  }
  return false;
}

ItemStack dispenseShears(const DispenseSource &source, const Item &,
                         ItemStack stack) {
  const Pos target = source.pos.relative(source.facing);
  if (!source.world.isLoaded(target)) {
    emitDispenseEvents(source.world, source.pos, source.facing,
                       LevelEvents::SOUND_DISPENSER_FAIL);
    return stack;
  }
  const BlockState targetState = source.world.getBlock(target);
  if (source.world.hasTag(targetState, BlockTag::Beehives) &&
      targetState.hasProperty("honey_level")) {
    const int honeyLevel = propertyValue(targetState, PropertyKind::HoneyLevel, 0);
    if (honeyLevel >= 5) {
      source.world.playSound("minecraft:block.beehive.shear", SoundSource::Blocks,
                             target, 1.0f, 1.0f);
      if (const LootTable *table =
              source.world.lootTables().find("minecraft:harvest/beehive")) {
        auto hiveBe = source.world.getBlockEntity(target);
        LootParams params;
        params.world = &source.world;
        params.origin = Vec3{static_cast<double>(target.x) + 0.5,
                             static_cast<double>(target.y) + 0.5,
                             static_cast<double>(target.z) + 0.5};
        params.blockState = targetState;
        params.blockEntity = hiveBe.get();
        params.interactingEntity = nullptr;
        params.thisEntity = nullptr;
        params.tool = &stack;
        for (const ItemStack &drop : table->getRandomItems(params)) {
          if (!drop.empty())
            source.world.spawnItem(target, drop);
        }
      } else if (source.world.lootTables().empty()) {
        source.world.spawnItem(target, itemStack(Items::HONEYCOMB, 3));
      }
      const BlockState resetState =
          targetState.with(PropertyKind::HoneyLevel, std::uint8_t{0});
      source.world.setBlock(target, resetState, 3);
      if (auto hive = beehiveEntityAt(source.world, target)) {
        hive->emptyAllLivingFromHive(source.world, target, resetState, nullptr,
                                     BeeReleaseStatus::BeeReleased);
      }
      source.world.gameEvent(GameEventId::Shear, target,
                             GameEventContext::of(source.state));
      stack.hurtAndBreak(1, false, &source.world.random);
      source.world.log.push_back(
          {"dispense_shears", source.pos, "minecraft:honeycomb"});
      emitDispenseEvents(source.world, source.pos, source.facing,
                         LevelEvents::SOUND_DISPENSER_DISPENSE);
      return stack;
    }
  }
  const Aabb box{static_cast<double>(target.x), static_cast<double>(target.y),
                 static_cast<double>(target.z), target.x + 1.0, target.y + 1.0,
                 target.z + 1.0};
  for (Entity *e : source.world.entitiesIn(box)) {
    if (!e || e->isRemoved() || !e->isAlive() || e->isSpectator())
      continue;
    if (shearOffAllLeashConnections(source.world, *e)) {
      stack.hurtAndBreak(1, false, &source.world.random);
      source.world.log.push_back(
          {"dispense_shears", source.pos, "minecraft:lead"});
      emitDispenseEvents(source.world, source.pos, source.facing,
                         LevelEvents::SOUND_DISPENSER_DISPENSE);
      return stack;
    }
    if (auto *sheep = dynamic_cast<Sheep *>(e)) {
      if (!sheep->isSheared() && !sheep->isBaby()) {
        std::string woolId(Sheep::woolItemNameForColor(sheep->color()));
        const Vec3 dropPos = sheep->position + Vec3{0.0, 0.5, 0.0};
        sheep->dropFromShearingLootTable(
            source.world, "minecraft:shearing/sheep", stack,
            [&](ItemStack drop) {
              if (!drop.empty())
                woolId = std::string(drop.id());
              for (int i = 0; i < drop.count; ++i) {
                ItemStack single = drop;
                single.count = 1;
                const Vec3 vel{
                    (source.world.random.nextFloat() -
                     source.world.random.nextFloat()) *
                        0.1,
                    0.2 + source.world.random.nextFloat() * 0.05,
                    (source.world.random.nextFloat() -
                     source.world.random.nextFloat()) *
                        0.1};
                auto itemEnt = std::make_shared<ItemEntity>(
                    source.world, dropPos, std::move(single), vel);
                itemEnt->pickupDelay = 10;
                source.world.addEntity(std::move(itemEnt));
              }
            });
        sheep->setSheared(true);
        stack.hurtAndBreak(1, false, &source.world.random);
        source.world.log.push_back({"dispense_shears", source.pos, woolId});
        emitDispenseEvents(source.world, source.pos, source.facing,
                           LevelEvents::SOUND_DISPENSER_DISPENSE);
        return stack;
      }
    } else if (auto *golem = dynamic_cast<SnowGolem *>(e)) {
      if (golem->hasPumpkin()) {
        golem->dropFromShearingLootTable(
            source.world, "minecraft:shearing/snow_golem", stack,
            [&](ItemStack drop) {
              source.world.spawnItemAt(
                  golem->position + Vec3{0.0, golem->eyeHeight(), 0.0}, drop);
            });
        golem->setPumpkin(false);
        stack.hurtAndBreak(1, false, &source.world.random);
        source.world.log.push_back(
            {"dispense_shears", source.pos, "minecraft:carved_pumpkin"});
        emitDispenseEvents(source.world, source.pos, source.facing,
                           LevelEvents::SOUND_DISPENSER_DISPENSE);
        return stack;
      }
    } else if (auto *mooshroom = dynamic_cast<Mooshroom *>(e)) {
      if (mooshroom->readyForShearing()) {
        const std::string dropName =
            mooshroom->variant() == Mooshroom::Variant::Brown
                ? "minecraft:brown_mushroom"
                : "minecraft:red_mushroom";
        mooshroom->shear(source.world, SoundSource::Blocks, stack);
        source.world.gameEvent(GameEventId::Shear, target,
                               GameEventContext::of(source.state));
        stack.hurtAndBreak(1, false, &source.world.random);
        source.world.log.push_back({"dispense_shears", source.pos, dropName});
        emitDispenseEvents(source.world, source.pos, source.facing,
                           LevelEvents::SOUND_DISPENSER_DISPENSE);
        return stack;
      }
    } else if (auto *bogged = dynamic_cast<Bogged *>(e)) {
      if (bogged->readyForShearing()) {
        bogged->shear(source.world, SoundSource::Blocks, stack);
        source.world.gameEvent(GameEventId::Shear, target,
                               GameEventContext::of(source.state));
        stack.hurtAndBreak(1, false, &source.world.random);
        source.world.log.push_back(
            {"dispense_shears", source.pos, "minecraft:bogged"});
        emitDispenseEvents(source.world, source.pos, source.facing,
                           LevelEvents::SOUND_DISPENSER_DISPENSE);
        return stack;
      }
    }
  }
  emitDispenseEvents(source.world, source.pos, source.facing,
                     LevelEvents::SOUND_DISPENSER_FAIL);
  return stack;
}

int armorStandSlotFilterBit(EquipmentSlot slot) noexcept {
  switch (slot) {
  case EquipmentSlot::Feet:  return 1;
  case EquipmentSlot::Legs:  return 2;
  case EquipmentSlot::Chest: return 3;
  case EquipmentSlot::Head:  return 4;
  default:                   return 0;
  }
}

bool isNautilusArmorItemLocal(const Item &item) noexcept {
  return item.id() == Items::COPPER_NAUTILUS_ARMOR.id() ||
         item.id() == Items::IRON_NAUTILUS_ARMOR.id() ||
         item.id() == Items::GOLDEN_NAUTILUS_ARMOR.id() ||
         item.id() == Items::DIAMOND_NAUTILUS_ARMOR.id() ||
         item.id() == Items::NETHERITE_NAUTILUS_ARMOR.id() ||
         item.name().ends_with("_nautilus_armor");
}

struct EffectiveEquippable {
  EquipmentSlot slot = EquipmentSlot::Head;
  bool dispensable = true;
  const nbt::Tag *allowedEntities = nullptr;
};

std::optional<EquipmentSlot> parseEquippableSlotName(
    std::string_view name) noexcept {
  if (name == "feet")
    return EquipmentSlot::Feet;
  if (name == "legs")
    return EquipmentSlot::Legs;
  if (name == "chest")
    return EquipmentSlot::Chest;
  if (name == "head")
    return EquipmentSlot::Head;
  if (name == "body")
    return EquipmentSlot::Body;
  if (name == "saddle")
    return EquipmentSlot::Saddle;
  if (name == "mainhand")
    return EquipmentSlot::MainHand;
  if (name == "offhand")
    return EquipmentSlot::OffHand;
  return std::nullopt;
}

std::optional<EffectiveEquippable> resolveEffectiveEquippable(
    const ItemStack &stack) {
  const nbt::Tag *tag = effectiveItemComponentTag(stack, "minecraft:equippable");
  if (!tag || !tag->isCompound())
    return std::nullopt;
  const nbt::Tag *slotTag = tag->get("slot");
  if (!slotTag || !slotTag->isString())
    return std::nullopt;
  const auto slot = parseEquippableSlotName(slotTag->asStringView());
  if (!slot)
    return std::nullopt;
  EffectiveEquippable info;
  info.slot = *slot;
  if (const nbt::Tag *disp = tag->get("dispensable"); disp && disp->isInteger())
    info.dispensable = (disp->asNumber() != 0);
  info.allowedEntities = tag->get("allowed_entities");
  return info;
}

bool equippableAllowsEntity(const World &world, const LivingEntity &living,
                            const nbt::Tag *allowedEntities) {
  if (!allowedEntities)
    return true;
  const std::string_view entityType = living.typeName();
  auto matchOne = [&](std::string_view entry) -> bool {
    if (entry.empty())
      return false;
    if (entry.front() == '#') {
      return world.hasEntityTypeTag(entityType, entry.substr(1)).value_or(false);
    }
    if (entry == entityType)
      return true;
    return entry.find(':') == std::string_view::npos &&
           entityType == "minecraft:" + std::string(entry);
  };
  if (allowedEntities->isString())
    return matchOne(allowedEntities->asStringView());
  if (allowedEntities->isList()) {
    for (const auto &elem : allowedEntities->asList()) {
      if (elem.isString() && matchOne(elem.asStringView()))
        return true;
    }
    return false;
  }
  return true;
}

bool canDispenserEquipSlot(const World &world, const LivingEntity &living,
                           EquipmentSlot slot, const Item &item,
                           const nbt::Tag *allowedEntities) {
  if (!equippableAllowsEntity(world, living, allowedEntities))
    return false;
  if (slot == EquipmentSlot::Saddle) {
    if (const auto *pig = dynamic_cast<const Pig *>(&living))
      return !pig->isBaby();
    if (const auto *strider = dynamic_cast<const Strider *>(&living))
      return !strider->isBaby();
    if (const auto *horse = dynamic_cast<const AbstractHorse *>(&living))
      return !horse->isBaby() && horse->isTamed();
    if (const auto *nautilus = dynamic_cast<const AbstractNautilus *>(&living))
      return !nautilus->isBaby() && nautilus->isTamed();
    return false;
  }
  if (slot == EquipmentSlot::Body) {
    if (const auto *wolf = dynamic_cast<const Wolf *>(&living)) {
      return wolf->isTame() && !wolf->isBaby() &&
             (allowedEntities != nullptr ||
              item.id() == Items::WOLF_ARMOR.id());
    }
    if (const auto *ghast = dynamic_cast<const HappyGhast *>(&living)) {
      return !ghast->isBaby() &&
             (allowedEntities != nullptr ||
              itemHasTag(item, "minecraft:harnesses").value_or(false));
    }
    if (const auto *nautilus = dynamic_cast<const AbstractNautilus *>(&living)) {
      return !nautilus->isBaby() && nautilus->isTamed() &&
             (allowedEntities != nullptr || isNautilusArmorItemLocal(item));
    }
    if (const auto *horse = dynamic_cast<const AbstractHorse *>(&living)) {
      if (!horse->isTamed())
        return false;
      if (allowedEntities != nullptr)
        return true;
      const std::string_view tid = horse->typeName();
      if (tid == "minecraft:llama" || tid == "minecraft:trader_llama")
        return itemHasTag(item, "minecraft:wool_carpets").value_or(false);
      return item.name().ends_with("_horse_armor");
    }
    return false;
  }
  if (dynamic_cast<const ServerPlayer *>(&living) != nullptr)
    return true;
  if (const auto *stand = dynamic_cast<const ArmorStand *>(&living)) {
    return !stand->isMarker() &&
           (stand->disabledSlots & (1 << armorStandSlotFilterBit(slot))) == 0;
  }
  if (const auto *mob = dynamic_cast<const Mob *>(&living)) {
    const std::string_view tid = mob->typeName();
    if (tid == "minecraft:allay" ||
        dynamic_cast<const HappyGhast *>(mob) != nullptr) {
      return false;
    }
    if (tid == "minecraft:dolphin" || tid == "minecraft:fox" ||
        tid == "minecraft:panda") {
      return slot == EquipmentSlot::MainHand && mob->canPickUpLoot();
    }
    return mob->canPickUpLoot();
  }
  return false;
}

bool tryDispenseArmor(const DispenseSource &source, const Item &item,
                      ItemStack &stack,
                      std::optional<EquipmentSlot> fallbackSlot = std::nullopt) {
  const auto eq = resolveEffectiveEquippable(stack);
  EquipmentSlot eqSlot = EquipmentSlot::Head;
  const nbt::Tag *allowedEntities = nullptr;
  if (eq) {
    if (!eq->dispensable)
      return false;
    eqSlot = eq->slot;
    allowedEntities = eq->allowedEntities;
  } else if (fallbackSlot) {
    eqSlot = *fallbackSlot;
  } else {
    return false;
  }
  const Pos target = source.pos.relative(source.facing);
  const Aabb box{static_cast<double>(target.x), static_cast<double>(target.y),
                 static_cast<double>(target.z), target.x + 1.0, target.y + 1.0,
                 target.z + 1.0};
  for (Entity *e : source.world.entitiesIn(box)) {
    auto *living = dynamic_cast<LivingEntity *>(e);
    if (!living || !living->isAlive() || living->isSpectator())
      continue;
    if (!living->getItemBySlot(eqSlot).empty())
      continue;
    if (!canDispenserEquipSlot(source.world, *living, eqSlot, item,
                               allowedEntities))
      continue;
    ItemStack equip = stack;
    equip.count = 1;
    living->setItemSlot(eqSlot, std::move(equip));
    if (auto *mob = dynamic_cast<Mob *>(living)) {
      mob->setDropChance(eqSlot, 2.0f);
      mob->setPersistenceRequired();
    }
    --stack.count;
    if (stack.count <= 0)
      stack = {};
    source.world.log.push_back({"dispense_armor", source.pos, item.name()});
    emitDispenseEvents(source.world, source.pos, source.facing,
                       LevelEvents::SOUND_DISPENSER_DISPENSE);
    return true;
  }
  return false;
}

ItemStack dispenseArmor(const DispenseSource &source, const Item &item,
                        ItemStack stack) {
  if (tryDispenseArmor(source, item, stack)) {
    return stack;
  }
  return defaultDispenseItemBehavior(source, item, std::move(stack));
}

bool canSpawnGolemAt(World &world, Pos topPos) {
  const Pos below1 = topPos.relative(Direction::Down);
  if (!world.isLoaded(below1))
    return false;
  const Pos below2 = below1.relative(Direction::Down);
  if (world.isLoaded(below2)) {
    if (world.getBlock(below1).is(Blocks::SNOW_BLOCK) &&
        world.getBlock(below2).is(Blocks::SNOW_BLOCK)) {
      return true;
    }
    if (world.getBlock(below1).is(Blocks::IRON_BLOCK) &&
        world.getBlock(below2).is(Blocks::IRON_BLOCK)) {
      for (const auto &[d1, d2] :
           {std::pair{Direction::East, Direction::West},
            std::pair{Direction::North, Direction::South}}) {
        const Pos arm1 = below1.relative(d1);
        const Pos arm2 = below1.relative(d2);
        const Pos top1 = topPos.relative(d1);
        const Pos top2 = topPos.relative(d2);
        const Pos bot1 = below2.relative(d1);
        const Pos bot2 = below2.relative(d2);
        if (world.isLoaded(arm1) && world.isLoaded(arm2) &&
            world.isLoaded(top1) && world.isLoaded(top2) &&
            world.isLoaded(bot1) && world.isLoaded(bot2) &&
            world.getBlock(arm1).is(Blocks::IRON_BLOCK) &&
            world.getBlock(arm2).is(Blocks::IRON_BLOCK) &&
            isAirState(world.getBlock(top1)) &&
            isAirState(world.getBlock(top2)) &&
            isAirState(world.getBlock(bot1)) &&
            isAirState(world.getBlock(bot2))) {
          return true;
        }
      }
    }
  }
  const BlockState copperState = world.getBlock(below1);
  return world.hasTag(copperState, BlockTag::Copper) &&
         copperWeatherStateFromCopperBlock(copperState.block()).has_value();
}

ItemStack dispenseCarvedPumpkin(const DispenseSource &source, const Item &item,
                                ItemStack stack) {
  const Pos target = source.pos.relative(source.facing);
  if (source.world.isLoaded(target) &&
      isAirState(source.world.getBlock(target)) &&
      canSpawnGolemAt(source.world, target)) {
    source.world.setBlock(target, Blocks::CARVED_PUMPKIN.defaultState(), 3);
    source.world.gameEvent(GameEventId::BlockPlace, target,
                           GameEventContext::of(source.state));
    emitDispenseEvents(source.world, source.pos, source.facing,
                       LevelEvents::SOUND_DISPENSER_DISPENSE);
    return consumeDispensedItem(source, item, std::move(stack),
                                "dispense_golem");
  }
  if (!tryDispenseArmor(source, item, stack)) {
    emitDispenseEvents(source.world, source.pos, source.facing,
                       LevelEvents::SOUND_DISPENSER_FAIL);
  }
  return stack;
}

ItemStack dispenseGlassBottle(const DispenseSource &source, const Item &item,
                              ItemStack stack) {
  const Pos target = source.pos.relative(source.facing);
  if (source.world.isLoaded(target)) {
    const BlockState targetState = source.world.getBlock(target);
    if (source.world.hasTag(targetState, BlockTag::Beehives) &&
        targetState.hasProperty("honey_level") &&
        propertyValue(targetState, PropertyKind::HoneyLevel, 0) >= 5) {
      const BlockState resetState =
          targetState.with(PropertyKind::HoneyLevel, std::uint8_t{0});
      source.world.setBlock(target, resetState, 3);
      if (auto hive = beehiveEntityAt(source.world, target)) {
        hive->emptyAllLivingFromHive(source.world, target, resetState, nullptr,
                                     BeeReleaseStatus::BeeReleased);
      }
      source.world.gameEvent(GameEventId::FluidPickup, source.pos,
                             GameEventContext::of(source.state));
      source.world.log.push_back(
          {"dispense_pickup", source.pos, "minecraft:honey_bottle"});
      return consumeDispenseRemainder(source.world, source.pos, source.facing,
                                      source.entity, std::move(stack),
                                      itemStack(Items::HONEY_BOTTLE, 1));
    }
    const FluidState fs = fluidStateOf(targetState);
    if (!fs.isEmpty() && Fluids::water().isSame(fs.getType())) {
      ItemComponentData comp;
      comp.potionId = "minecraft:water";
      ItemStack waterBottle =
          withItemComponents(itemStack(Items::POTION, 1), std::move(comp));
      source.world.gameEvent(GameEventId::FluidPickup, source.pos,
                             GameEventContext::of(source.state));
      source.world.log.push_back(
          {"dispense_pickup", source.pos, "minecraft:potion"});
      return consumeDispenseRemainder(source.world, source.pos, source.facing,
                                      source.entity, std::move(stack),
                                      std::move(waterBottle));
    }
  }
  return defaultDispenseItemBehavior(source, item, std::move(stack));
}

bool isBlockPlacementObstructedByEntity(World &world, Pos target) {
  const Aabb box{static_cast<double>(target.x), static_cast<double>(target.y),
                 static_cast<double>(target.z), target.x + 1.0, target.y + 1.0,
                 target.z + 1.0};
  for (const Entity *e : world.entitiesIn(box)) {
    if (!e || e->isRemoved() || !e->blocksBuilding)
      continue;
    if (box.intersects(e->boundingBox()))
      return true;
  }
  return false;
}

ItemStack dispenseShulkerBox(const DispenseSource &source, const Item &item,
                           ItemStack stack) {
  const Block *blk = item.primaryBlock();
  const Pos target = source.pos.relative(source.facing);
  if (!blk || !source.world.isLoaded(target)) {
    emitDispenseEvents(source.world, source.pos, source.facing,
                       LevelEvents::SOUND_DISPENSER_FAIL);
    return stack;
  }
  const BlockState existing = source.world.getBlock(target);
  if ((!isAirState(existing) && !isReplaceable(existing)) ||
      isBlockPlacementObstructedByEntity(source.world, target)) {
    emitDispenseEvents(source.world, source.pos, source.facing,
                       LevelEvents::SOUND_DISPENSER_FAIL);
    return stack;
  }
  const Direction clickedFace =
      isAirState(source.world.getBlock(target.relative(Direction::Down)))
          ? source.facing
          : Direction::Up;
  const BlockState placed =
      blk->defaultState().with("facing", directionName(clickedFace));
  if (!source.world.setBlock(target, placed, 11)) {
    emitDispenseEvents(source.world, source.pos, source.facing,
                       LevelEvents::SOUND_DISPENSER_FAIL);
    return stack;
  }
  BlockState current = source.world.getBlock(target);
  if (current.sameBlock(placed)) {
    const BlockState modified = applyBlockStateComponent(current, stack);
    if (modified != current) {
      source.world.setBlock(target, modified, 2);
      current = modified;
    }
    applyTypedBlockEntityData(source.world, target, current, stack,
                              /*allowOpOnly=*/false);
    if (auto be = source.world.getBlockEntity(target)) {
      applyItemComponentsToBlockEntity(*be, stack);
      if (auto *shulker = blockEntityCast<ContainerBlockEntity>(be.get())) {
        shulker->setChanged(source.world);
      }
    }
  }
  source.world.gameEvent(GameEventId::BlockPlace, target,
                         GameEventContext::of(source.state));
  emitDispenseEvents(source.world, source.pos, source.facing,
                     LevelEvents::SOUND_DISPENSER_DISPENSE);
  return consumeDispensedItem(source, item, std::move(stack),
                              "dispense_shulker_box");
}

ItemStack dispenseHoneycomb(const DispenseSource &source, const Item &item,
                            ItemStack stack) {
  const Pos target = source.pos.relative(source.facing);
  if (source.world.isLoaded(target)) {
    const BlockState targetState = source.world.getBlock(target);
    if (const auto waxed = blockStateForCopperWaxOn(targetState)) {
      source.world.setBlock(target, *waxed, 11);
      source.world.levelEvent(LevelEvents::PARTICLES_AND_SOUND_WAX_ON, target,
                              0);
      emitDispenseEvents(source.world, source.pos, source.facing,
                         LevelEvents::SOUND_DISPENSER_DISPENSE);
      return consumeDispensedItem(source, item, std::move(stack),
                                  "dispense_wax");
    }
  }
  return defaultDispenseItemBehavior(source, item, std::move(stack));
}

ItemStack dispenseBrush(const DispenseSource &source, const Item &,
                        ItemStack stack) {
  const Pos target = source.pos.relative(source.facing);
  if (!source.world.isLoaded(target)) {
    emitDispenseEvents(source.world, source.pos, source.facing,
                       LevelEvents::SOUND_DISPENSER_FAIL);
    return stack;
  }
  const Aabb box{static_cast<double>(target.x), static_cast<double>(target.y),
                 static_cast<double>(target.z), target.x + 1.0, target.y + 1.0,
                 target.z + 1.0};
  for (Entity *e : source.world.entitiesIn(box)) {
    auto *armadillo = dynamic_cast<Armadillo *>(e);
    if (!armadillo || armadillo->isRemoved() || !armadillo->isAlive() ||
        armadillo->isSpectator() || armadillo->isBaby()) {
      continue;
    }
    bool droppedAny = false;
    if (const LootTable *table =
            source.world.lootTables().find("minecraft:brush/armadillo")) {
      LootParams params;
      params.world = &source.world;
      params.origin = armadillo->position;
      params.thisEntity = armadillo;
      params.tool = &stack;
      for (ItemStack &drop : table->getRandomItems(params)) {
        if (!drop.empty()) {
          source.world.spawnItemAt(armadillo->position + Vec3{0.0, 0.25, 0.0},
                                   std::move(drop));
          droppedAny = true;
        }
      }
    }
    if (!droppedAny) {
      source.world.spawnItemAt(armadillo->position + Vec3{0.0, 0.25, 0.0},
                               itemStack(Items::ARMADILLO_SCUTE, 1));
    }
    source.world.gameEvent(GameEventId::EntityInteract, target,
                           GameEventContext::of(source.state));
    stack.hurtAndBreak(16, false, &source.world.random);
    source.world.log.push_back(
        {"dispense_brush", source.pos, "minecraft:armadillo_scute"});
    emitDispenseEvents(source.world, source.pos, source.facing,
                       LevelEvents::SOUND_DISPENSER_DISPENSE);
    return stack;
  }
  emitDispenseEvents(source.world, source.pos, source.facing,
                     LevelEvents::SOUND_DISPENSER_FAIL);
  return stack;
}

ItemStack dispenseGlowstone(const DispenseSource &source, const Item &item,
                            ItemStack stack) {
  const Pos target = source.pos.relative(source.facing);
  if (!source.world.isLoaded(target))
    return defaultDispenseItemBehavior(source, item, std::move(stack));
  const BlockState targetState = source.world.getBlock(target);
  if (!targetState.is(Blocks::RESPAWN_ANCHOR))
    return defaultDispenseItemBehavior(source, item, std::move(stack));
  const int charges = propertyValue(targetState, PropertyKind::Charges, 0);
  if (charges < 4) {
    const BlockState next =
        targetState.with(PropertyKind::Charges, static_cast<std::uint8_t>(charges + 1));
    source.world.setBlock(target, next, 3);
    source.world.gameEvent(GameEventId::BlockChange, target,
                           GameEventContext::of(source.state));
    source.world.playSound("minecraft:block.respawn_anchor.charge",
                           SoundSource::Blocks, target, 1.0f, 1.0f);
    emitDispenseEvents(source.world, source.pos, source.facing,
                       LevelEvents::SOUND_DISPENSER_DISPENSE);
    return consumeDispensedItem(source, item, std::move(stack),
                                "dispense_charge_anchor");
  }
  emitDispenseEvents(source.world, source.pos, source.facing,
                     LevelEvents::SOUND_DISPENSER_FAIL);
  return stack;
}

bool canSpawnWitherBase(World &world, Pos topPos) {
  if (topPos.y < world.minY() + 2 || world.difficulty == Difficulty::Peaceful)
    return false;
  auto isBase = [&](Pos p) {
    return world.isLoaded(p) &&
           world.hasTag(world.getBlock(p), BlockTag::WitherSummonBaseBlocks);
  };
  constexpr std::array<Direction, 2> kAxes{Direction::East, Direction::South};
  for (Direction axis : kAxes) {
    const int dx = axis == Direction::East ? 1 : 0;
    const int dz = axis == Direction::South ? 1 : 0;
    for (int centerOffset : {-1, 0, 1}) {
      const Pos topCenter{topPos.x + dx * centerOffset, topPos.y,
                          topPos.z + dz * centerOffset};
      const Pos midCenter = topCenter.relative(Direction::Down);
      const Pos midLeft{midCenter.x - dx, midCenter.y, midCenter.z - dz};
      const Pos midRight{midCenter.x + dx, midCenter.y, midCenter.z + dz};
      const Pos botCenter = midCenter.relative(Direction::Down);
      const Pos botLeft{botCenter.x - dx, botCenter.y, botCenter.z - dz};
      const Pos botRight{botCenter.x + dx, botCenter.y, botCenter.z + dz};
      if (isBase(midLeft) && isBase(midCenter) && isBase(midRight) &&
          isBase(botCenter) && world.isLoaded(botLeft) &&
          world.isLoaded(botRight) && isAirState(world.getBlock(botLeft)) &&
          isAirState(world.getBlock(botRight))) {
        return true;
      }
    }
  }
  return false;
}

// Matches RotationSegment.convertToSegment(Direction) /
// SegmentedAnglePrecision(4).fromDirection(Direction):
// vertical -> 0; horizontal -> Direction.get2DDataValue() << 2
// (South=0 -> 0, West=1 -> 4, North=2 -> 8, East=3 -> 12).
constexpr int rotationSegmentFromDirection(Direction direction) noexcept {
  switch (direction) {
  case Direction::South:
    return 0;
  case Direction::West:
    return 4;
  case Direction::North:
    return 8;
  case Direction::East:
    return 12;
  case Direction::Down:
  case Direction::Up:
    return 0;
  }
  return 0;
}

ItemStack dispenseWitherSkull(const DispenseSource &source, const Item &item,
                              ItemStack stack) {
  const Pos target = source.pos.relative(source.facing);
  if (source.world.isLoaded(target) &&
      isAirState(source.world.getBlock(target)) &&
      canSpawnWitherBase(source.world, target)) {
    const int rot = rotationSegmentFromDirection(source.facing);
    source.world.setBlock(target,
                          Blocks::WITHER_SKELETON_SKULL.defaultState().with(
                              "rotation", std::to_string(rot)),
                          3);
    source.world.gameEvent(GameEventId::BlockPlace, target,
                           GameEventContext::of(source.state));
    emitDispenseEvents(source.world, source.pos, source.facing,
                       LevelEvents::SOUND_DISPENSER_DISPENSE);
    return consumeDispensedItem(source, item, std::move(stack),
                                "dispense_wither_skull");
  }
  if (!tryDispenseArmor(source, item, stack)) {
    emitDispenseEvents(source.world, source.pos, source.facing,
                       LevelEvents::SOUND_DISPENSER_FAIL);
  }
  return stack;
}

ItemStack dispenseWaterPotion(const DispenseSource &source, const Item &item,
                              ItemStack stack) {
  if (!stack.components || stack.components->potionId != "minecraft:water")
    return defaultDispenseItemBehavior(source, item, std::move(stack));
  const Pos target = source.pos.relative(source.facing);
  if (!source.world.isLoaded(target) ||
      !source.world.hasTag(source.world.getBlock(target),
                           BlockTag::ConvertableToMud)) {
    return defaultDispenseItemBehavior(source, item, std::move(stack));
  }
  source.world.playSound("minecraft:item.bottle.empty", SoundSource::Blocks,
                         source.pos, 1.0f, 1.0f);
  source.world.gameEvent(GameEventId::FluidPlace, source.pos,
                         GameEventContext::of(source.state));
  source.world.setBlock(target, Blocks::MUD.defaultState(), 3);
  source.world.log.push_back({"dispense_mud", source.pos, "minecraft:mud"});
  return consumeDispenseRemainder(source.world, source.pos, source.facing,
                                  source.entity, std::move(stack),
                                  itemStack(Items::GLASS_BOTTLE, 1));
}

ItemStack dispenseChest(const DispenseSource &source, const Item &item,
                        ItemStack stack) {
  const Pos target = source.pos.relative(source.facing);
  if (source.world.isLoaded(target)) {
    const Aabb box{static_cast<double>(target.x), static_cast<double>(target.y),
                   static_cast<double>(target.z), target.x + 1.0,
                   target.y + 1.0, target.z + 1.0};
    for (Entity *e : source.world.entitiesIn(box)) {
      auto *horse = dynamic_cast<AbstractChestedHorse *>(e);
      if (!horse || horse->isRemoved() || !horse->isAlive() ||
          horse->hasChest() || !horse->isTamed()) {
        continue;
      }
      horse->setChest(true);
      source.world.playEntitySound("minecraft:entity.donkey.chest",
                                   SoundSource::Neutral, *horse, 1.0f, 1.0f);
      emitDispenseEvents(source.world, source.pos, source.facing,
                         LevelEvents::SOUND_DISPENSER_DISPENSE);
      return consumeDispensedItem(source, item, std::move(stack),
                                  "dispense_chest");
    }
  }
  return defaultDispenseItemBehavior(source, item, std::move(stack));
}

struct DispenserRegistry {
  std::vector<DispenseItemBehaviorFn> byItemId;

  void registerBehavior(const Item &item, DispenseItemBehaviorFn fn) {
    const std::size_t idx = static_cast<std::size_t>(item.id());
    if (idx >= byItemId.size())
      byItemId.resize(idx + 1, nullptr);
    byItemId[idx] = fn;
  }

  DispenseItemBehaviorFn find(const Item *item) const noexcept {
    if (!item)
      return nullptr;
    const std::size_t idx = static_cast<std::size_t>(item->id());
    return idx < byItemId.size() ? byItemId[idx] : nullptr;
  }
};

DispenserRegistry bootstrapDispenserRegistry() {
  DispenserRegistry reg;
  // 严格对照 DispenseItemBehavior.bootStrap（显式弹射物列表，不含三叉戟与末影珍珠）。
  auto dispenseArrow = [](const DispenseSource &s, const Item &it,
                          ItemStack st) {
    return dispenseProjectileWithParams(s, it, std::move(st), 1.1f, 6.0f, true);
  };
  auto dispenseThrown = [](const DispenseSource &s, const Item &it,
                           ItemStack st) {
    return dispenseProjectileWithParams(s, it, std::move(st), 1.1f, 6.0f,
                                        false);
  };
  reg.registerBehavior(Items::ARROW, dispenseArrow);
  reg.registerBehavior(Items::TIPPED_ARROW, dispenseArrow);
  reg.registerBehavior(Items::SPECTRAL_ARROW, dispenseArrow);
  reg.registerBehavior(Items::EGG, dispenseThrown);
  reg.registerBehavior(Items::BLUE_EGG, dispenseThrown);
  reg.registerBehavior(Items::BROWN_EGG, dispenseThrown);
  reg.registerBehavior(Items::SNOWBALL, dispenseThrown);
  reg.registerBehavior(Items::EXPERIENCE_BOTTLE,
                       [](const DispenseSource &s, const Item &it,
                          ItemStack st) {
                         return dispenseProjectileWithParams(s, it, std::move(st),
                                                             1.375f, 3.0f,
                                                             false);
                       });
  reg.registerBehavior(Items::SPLASH_POTION,
                       &dispenseThrownPotion<ThrownPotion>);
  reg.registerBehavior(Items::LINGERING_POTION,
                       &dispenseThrownPotion<ThrownLingeringPotion>);
  reg.registerBehavior(Items::FIREWORK_ROCKET, &dispenseFireworkRocket);
  reg.registerBehavior(Items::FIRE_CHARGE, &dispenseFireCharge);
  reg.registerBehavior(Items::WIND_CHARGE, &dispenseWindCharge);

  reg.registerBehavior(Items::TNT, &dispenseTnt);
  reg.registerBehavior(Items::FLINT_AND_STEEL, &dispenseFlintAndSteel);
  reg.registerBehavior(Items::BONE_MEAL, &dispenseBoneMeal);
  reg.registerBehavior(Items::SHEARS, &dispenseShears);
  reg.registerBehavior(Items::CARVED_PUMPKIN, &dispenseCarvedPumpkin);
  reg.registerBehavior(Items::GLASS_BOTTLE, &dispenseGlassBottle);
  reg.registerBehavior(Items::HONEYCOMB, &dispenseHoneycomb);
  reg.registerBehavior(Items::BRUSH, &dispenseBrush);
  reg.registerBehavior(Items::GLOWSTONE, &dispenseGlowstone);
  reg.registerBehavior(Items::WITHER_SKELETON_SKULL, &dispenseWitherSkull);
  reg.registerBehavior(Items::POTION, &dispenseWaterPotion);
  reg.registerBehavior(Items::CHEST, &dispenseChest);
  reg.registerBehavior(Items::BUCKET, &dispenseEmptyBucket);
  reg.registerBehavior(Items::WATER_BUCKET, [](const DispenseSource &s,
                                               const Item &it, ItemStack st) {
    return dispenseFluidBucket(s, it, std::move(st), Fluids::water());
  });
  reg.registerBehavior(Items::LAVA_BUCKET, [](const DispenseSource &s,
                                              const Item &it, ItemStack st) {
    return dispenseFluidBucket(s, it, std::move(st), Fluids::lava());
  });

  for (const Item *item : allItems()) {
    if (!item)
      continue;
    if (const Block *pb = item->primaryBlock(); pb && pb->isShulkerBox()) {
      reg.registerBehavior(*item, &dispenseShulkerBox);
      continue;
    }
    auto regIfEntity = [&](DispenseItemBehaviorFn fn) {
      if (canCreateEntityById(item->spawnEntityType()))
        reg.registerBehavior(*item, fn);
    };
    switch (item->behavior()) {
    case ItemBehaviorKind::SolidBucket:
      if (item->primaryBlock() != nullptr)
        reg.registerBehavior(*item, &dispenseSolidBucket);
      break;
    case ItemBehaviorKind::MobBucket:
      reg.registerBehavior(*item, &dispenseMobBucket);
      break;
    case ItemBehaviorKind::Minecart:
      regIfEntity(&dispenseMinecart);
      break;
    case ItemBehaviorKind::Boat:
      regIfEntity(&dispenseBoat);
      break;
    case ItemBehaviorKind::ArmorStand:
      regIfEntity(&dispenseArmorStand);
      break;
    default:
      break;
    }
  }
  return reg;
}

const DispenserRegistry &dispenserRegistry() {
  static const DispenserRegistry kRegistry = bootstrapDispenserRegistry();
  return kRegistry;
}

DispenseItemBehaviorFn resolveStackDispenseBehavior(const Item &item,
                                                    const ItemStack &stack) {
  if (DispenseItemBehaviorFn explicitFn = dispenserRegistry().find(&item))
    return explicitFn;
  // 对应 DispenserBlock.getDefaultDispenseMethod(ItemStack)：
  // 优先检查有效 EQUIPPABLE 组件，其次检查刷怪蛋的有效 ENTITY_DATA 组件。
  if (itemHasComponent(stack, "minecraft:equippable"))
    return &dispenseArmor;
  if (item.behavior() == ItemBehaviorKind::SpawnEgg &&
      !itemIsComponentRemoved(stack, "minecraft:entity_data") &&
      !resolveSpawnEggEntityType(stack).empty()) {
    return &dispenseSpawnEgg;
  }
  return &defaultDispenseItemBehavior;
}

void executeDispenseItem(World &world, Pos pos, const BlockState &state,
                         DispenserBlockEntity &entity, int slot) {
  const Direction facing = directionFromString(state.getView("facing", "north"));
  ItemStack stack = entity.getItem(slot);
  if (stack.empty())
    return;
  const DispenseSource source{world, pos, state, facing, entity, slot};
  const Item *item = stack.item();
  if (!item) {
    ItemStack split = stack;
    split.count = 1;
    --stack.count;
    entity.setItem(slot, stack);
    entity.setChanged(world);
    spawnDefaultDispensedItem(world, pos, facing, split);
    emitDispenseEvents(world, pos, facing, LevelEvents::SOUND_DISPENSER_DISPENSE);
    return;
  }
  const DispenseItemBehaviorFn behavior =
      resolveStackDispenseBehavior(*item, stack);
  const ItemStack updated = behavior(source, *item, stack);
  if (!(updated == stack)) {
    entity.setItem(slot, updated);
    entity.setChanged(world);
  }
}

} // namespace

ItemStack defaultDispenseItemBehavior(const DispenseSource &source,
                                      const Item &, ItemStack stack) {
  if (stack.empty())
    return stack;
  ItemStack split = stack;
  split.count = 1;
  --stack.count;
  spawnDefaultDispensedItem(source.world, source.pos, source.facing, split);
  emitDispenseEvents(source.world, source.pos, source.facing,
                     LevelEvents::SOUND_DISPENSER_DISPENSE);
  return stack.count > 0 ? stack : ItemStack{};
}

DispenseItemBehaviorFn lookupDispenseBehavior(const Item *item) noexcept {
  if (!item)
    return &defaultDispenseItemBehavior;
  if (DispenseItemBehaviorFn custom = dispenserRegistry().find(item))
    return custom;
  if (itemPrototypeHasComponent(*item, "minecraft:equippable"))
    return &dispenseArmor;
  if (item->behavior() == ItemBehaviorKind::SpawnEgg &&
      canCreateEntityById(item->spawnEntityType()))
    return &dispenseSpawnEgg;
  return &defaultDispenseItemBehavior;
}

bool hasCustomDispenseBehavior(const Item *item) noexcept {
  return lookupDispenseBehavior(item) != &defaultDispenseItemBehavior;
}

void dispenserTick(World &world, Pos pos, const BlockState &state, Random &) {
  auto entity = dispenserEntityAt(world, pos);
  if (!entity)
    return;
  const int slot = entity->getRandomSlot(world);
  if (slot < 0) {
    world.levelEvent(LevelEvents::SOUND_DISPENSER_FAIL, pos, 0);
    world.gameEvent(GameEventId::BlockActivate, pos, GameEventContext::of(state));
    world.log.push_back({"dispense_fail", pos, ""});
    return;
  }
  executeDispenseItem(world, pos, state, *entity, slot);
}

void dropperTick(World &world, Pos pos, const BlockState &state, Random &) {
  auto entity = dispenserEntityAt(world, pos);
  if (!entity)
    return;
  const int slot = entity->getRandomSlot(world);
  if (slot < 0) {
    world.levelEvent(LevelEvents::SOUND_DISPENSER_FAIL, pos, 0);
    world.log.push_back({"drop_fail", pos, ""});
    return;
  }
  const ItemStack &src = entity->getItem(slot);
  if (src.empty())
    return;
  const Direction facing = directionFromString(state.getView("facing", "north"));
  const Pos targetPos = pos.relative(facing);
  const BlockState targetState = world.getBlock(targetPos);
  if (targetState.is(Blocks::COMPOSTER)) {
    if (composterTryInsertFromFace(world, targetPos, targetState,
                                   opposite(facing), src)) {
      ItemStack copy = src;
      --copy.count;
      entity->setItem(slot, copy);
      entity->setChanged(world);
      world.log.push_back({"drop_insert", pos, std::string(src.id())});
    }
    return;
  }
  ResolvedContainerView into =
      resolveContainerView(world, targetPos, true, false);
  if (into.valid()) {
    unpackResolvedView(world, into, nullptr, /*skipCrafter=*/true);
    ItemStack single = src;
    single.count = 1;
    ItemStack remainder =
        addItemToResolved(world, entity.get(), into, single, opposite(facing));
    if (remainder.empty()) {
      ItemStack copy = src;
      --copy.count;
      entity->setItem(slot, copy);
      entity->setChanged(world);
      world.log.push_back({"drop_insert", pos, std::string(single.id())});
    }
    return;
  }
  if (StorageContainerAdapter storage =
          resolveStorageContainer(world, targetPos);
      storage.valid()) {
    ItemStack single = src;
    single.count = 1;
    if (insertSingleIntoStorage(world, storage, single)) {
      ItemStack copy = src;
      --copy.count;
      entity->setItem(slot, copy);
      entity->setChanged(world);
      world.log.push_back({"drop_insert", pos, std::string(single.id())});
    }
    return;
  }
  if (ContainerEntity *containerEntity =
          pickRandomContainerEntityAt(world, targetPos)) {
    ItemStack single = src;
    single.count = 1;
    ItemStack remainder = containerEntity->addItemToContainer(world, single);
    if (remainder.empty()) {
      ItemStack copy = src;
      --copy.count;
      entity->setItem(slot, copy);
      entity->setChanged(world);
      world.log.push_back({"drop_insert", pos, std::string(single.id())});
    }
    return;
  }
  // No container ahead: default drop into world.
  ItemStack copy = src;
  ItemStack single = copy;
  single.count = 1;
  --copy.count;
  entity->setItem(slot, copy);
  entity->setChanged(world);
  spawnDefaultDispensedItem(world, pos, facing, single);
  emitDispenseEvents(world, pos, facing, LevelEvents::SOUND_DISPENSER_DISPENSE);
}

namespace {
Direction crafterFrontDirection(const BlockState &state) noexcept {
  const std::string_view ori = state.getView("orientation", "north_up");
  const auto sep = ori.find('_');
  return sep == std::string_view::npos ? Direction::North
                                       : directionFromString(ori.substr(0, sep));
}

void crafterDispenseItem(World &world, Pos pos, CrafterBlockEntity &crafter,
                         const ItemStack &results, const BlockState &state) {
  const Direction direction = crafterFrontDirection(state);
  const Pos targetPos = pos.relative(direction);
  const BlockState targetState = world.getBlock(targetPos);
  ItemStack remaining = results;
  if (targetState.is(Blocks::COMPOSTER)) {
    if (!remaining.empty() &&
        composterTryInsertFromFace(world, targetPos, targetState,
                                   opposite(direction), remaining)) {
      --remaining.count;
      if (remaining.count <= 0)
        remaining = {};
    }
  } else if (ResolvedContainerView into =
                 resolveContainerView(world, targetPos, true, false);
             into.valid()) {
    unpackResolvedView(world, into, nullptr, /*skipCrafter=*/true);
    if (into.first->type == BlockEntityType::Crafter ||
        remaining.count > effectiveMaxStack(remaining)) {
      while (!remaining.empty()) {
        ItemStack copy = remaining;
        copy.count = 1;
        ItemStack left = addItemToResolved(world, &crafter, into,
                                           std::move(copy), opposite(direction));
        if (!left.empty())
          break;
        --remaining.count;
      }
      if (remaining.count <= 0)
        remaining = {};
    } else {
      remaining = addItemToResolved(world, &crafter, into, std::move(remaining),
                                    opposite(direction));
    }
  } else if (StorageContainerAdapter storage =
                 resolveStorageContainer(world, targetPos);
             storage.valid()) {
    remaining =
        insertStackIntoStorage(world, storage, std::move(remaining));
  } else if (ContainerEntity *containerEntity =
                 pickRandomContainerEntityAt(world, targetPos)) {
    remaining =
        containerEntity->addItemToContainer(world, std::move(remaining));
  }

  if (!remaining.empty()) {
    spawnDefaultDispensedItem(world, pos, direction, remaining);
    world.levelEvent(LevelEvents::SOUND_CRAFTER_CRAFT, pos, 0);
    world.levelEvent(LevelEvents::PARTICLES_SHOOT_WHITE_SMOKE, pos,
                     static_cast<int>(direction));
  }
}
} // namespace

BlockState crafterPlacementState(World &world, Pos pos, const BlockState &base,
                                 Direction primaryLookDir,
                                 Direction playerHorizontal) {
  const Direction front = opposite(primaryLookDir);
  Direction top = Direction::Up;
  if (front == Direction::Down)
    top = opposite(playerHorizontal);
  else if (front == Direction::Up)
    top = playerHorizontal;
  const std::string ori =
      (front == Direction::Down || front == Direction::Up)
          ? (std::string(directionName(front)) + "_" +
             std::string(directionName(top)))
          : (std::string(directionName(front)) + "_up");
  return base.with("orientation", ori)
      .with("triggered", world.hasNeighborSignal(pos) ? "true" : "false");
}

void crafterOnPlace(World &world, Pos pos, const BlockState &state,
                    const BlockState &, bool) {
  ensureContainerBlockEntity(world, pos, state);
  if (auto crafter = crafterEntityAt(world, pos))
    crafter->triggered = (state.getView("triggered", "false") == "true");
}

void crafterSetPlacedBy(World &world, Pos pos, const BlockState &state) {
  if (state.getView("triggered", "false") == "true")
    world.scheduleTick(pos, state.block(), 4);
}

void crafterAffectRemoval(World &world, Pos pos, const BlockState &state, bool) {
  world.updateNeighbourForOutputSignal(pos, state.block());
}

void crafterNeighborChanged(World &world, Pos pos, const BlockState &state,
                            const BlockRef &, bool) {
  const bool shouldTrigger = world.hasNeighborSignal(pos);
  const bool isTriggered = state.getView("triggered", "false") == "true";
  auto crafter = crafterEntityAt(world, pos);
  if (shouldTrigger && !isTriggered) {
    world.scheduleTick(pos, state.block(), 4);
    world.setBlock(pos, state.with("triggered", "true"), 2);
    if (crafter)
      crafter->triggered = true;
  } else if (!shouldTrigger && isTriggered) {
    world.setBlock(
        pos, state.with("triggered", "false").with("crafting", "false"), 2);
    if (crafter)
      crafter->triggered = false;
  }
}

void crafterTick(World &world, Pos pos, const BlockState &state, Random &) {
  auto crafter = crafterEntityAt(world, pos);
  if (!crafter)
    return;
  auto match = defaultRecipeRegistry().matchCrafting(3, 3, crafter->items, &world);
  if (!match || match->result.empty()) {
    world.levelEvent(LevelEvents::SOUND_CRAFTER_FAIL, pos, 0);
    return;
  }
  crafter->craftingTicksRemaining = 6;
  world.setBlock(pos, state.with("crafting", "true"), 2);
  ItemStack result = match->result;
  applyMapPostProcessing(world, result);
  crafterDispenseItem(world, pos, *crafter, result, state);
  std::vector<ItemStack> rems =
      RecipeRegistry::remainingItemsForCrafting(crafter->items, *match);
  for (const ItemStack &rem : rems) {
    if (!rem.empty())
      crafterDispenseItem(world, pos, *crafter, rem, state);
  }
  for (ItemStack &slotStack : crafter->items) {
    if (!slotStack.empty()) {
      --slotStack.count;
      if (slotStack.count <= 0)
        slotStack = {};
    }
  }
  crafter->setChanged(world);
}

void crafterServerTick(World &world, Pos pos, const BlockState &state,
                       BlockEntity &be) {
  auto &crafter = static_cast<CrafterBlockEntity &>(be);
  const int remaining = crafter.craftingTicksRemaining - 1;
  if (remaining >= 0) {
    crafter.craftingTicksRemaining = remaining;
    if (remaining == 0 && state.is(Blocks::CRAFTER) &&
        state.getView("crafting", "false") != "false") {
      world.setBlock(pos, state.with("crafting", "false"), 3);
    }
  }
}

void hopperOnPlace(World &world, Pos pos, const BlockState &state,
                   const BlockState &oldState, bool) {
  ensureContainerBlockEntity(world, pos, state);
  if (!oldState.sameBlock(state))
    updateHopperEnabledState(world, pos, state);
}

void hopperAffectRemoval(World &world, Pos pos, const BlockState &state, bool) {
  world.updateNeighbourForOutputSignal(pos, state.block());
}

void hopperNeighborChanged(World &world, Pos pos, const BlockState &state,
                           const BlockRef &, bool) {
  updateHopperEnabledState(world, pos, state);
  if (auto hopper = hopperEntityAt(world, pos))
    hopper->wake(world);
}

void hopperEntityInside(World &world, Pos pos, const BlockState &state,
                        Entity &entity) {
  auto *itemEntity = dynamic_cast<ItemEntity *>(&entity);
  if (!itemEntity || itemEntity->item.empty())
    return;
  auto hopper = hopperEntityAt(world, pos);
  if (!hopper)
    return;
  if (itemEntity->boundingBox().intersects(hopperSuckAabbWorld(pos))) {
    hopper->wake(world);
    hopperTryMoveItems(world, pos, state, *hopper, [&] {
      return addItemFromWorldEntity(world, *hopper, *itemEntity);
    });
  }
}

void composterOnPlace(World &world, Pos pos, const BlockState &state,
                      const BlockState &, bool) {
  if (composterLevelOf(state) == 7)
    world.scheduleTick(pos, state.block(), 20);
}

void composterTick(World &world, Pos pos, const BlockState &state, Random &) {
  if (composterLevelOf(state) == 7) {
    world.setBlock(pos, state.with("level", "8"), 3);
    world.updateNeighbourForOutputSignal(pos, state.block());
  }
}

bool isCompostableItem(std::string_view itemId) {
  return lookupComposterChance(itemId) > 0.0f;
}

float composterChance(std::string_view itemId) {
  return lookupComposterChance(itemId);
}

void brewingStandOnPlace(World &world, Pos pos, const BlockState &state,
                         const BlockState &, bool) {
  ensureContainerBlockEntity(world, pos, state);
}

void brewingStandAffectRemoval(World &world, Pos pos, const BlockState &state,
                               bool) {
  world.updateNeighbourForOutputSignal(pos, state.block());
}

void furnaceOnPlace(World &world, Pos pos, const BlockState &state,
                    const BlockState &, bool) {
  ensureContainerBlockEntity(world, pos, state);
}

void furnaceAffectRemoval(World &world, Pos pos, const BlockState &state,
                          bool) {
  world.updateNeighbourForOutputSignal(pos, state.block());
}

std::vector<std::string> getFurnaceRecipesToAwardAndPopExperience(
    World &world, AbstractFurnaceBlockEntity &furnace, Vec3 dropPos) {
  std::vector<std::string> awarded;
  if (furnace.recipesUsed.empty())
    return awarded;
  const RecipeRegistry &recipes = furnaceRecipeRegistry(furnace);
  for (const auto &[recipeId, amount] : furnace.recipesUsed) {
    if (amount <= 0)
      continue;
    const CookingRecipe *found = nullptr;
    for (const CookingRecipe &rec : recipes.cookingRecipes()) {
      if (rec.id == recipeId) {
        found = &rec;
        break;
      }
    }
    if (!found)
      continue;
    awarded.push_back(found->id);
    const float total = static_cast<float>(amount) * found->experience;
    if (!(total > 0.0f))
      continue;
    constexpr int maxReward = std::numeric_limits<int>::max();
    int xpReward = maxReward;
    // Comparing as doubles keeps INT_MAX exact at the conversion boundary.
    if (static_cast<double>(total) < maxReward) {
      const float floored = std::floor(total);
      xpReward = static_cast<int>(floored);
      const float fraction = total - floored;
      if (fraction != 0.0f && world.random.nextFloat() < fraction)
        ++xpReward;
    }
    const int cx = static_cast<int>(std::floor(dropPos.x)) >> 4;
    const int cz = static_cast<int>(std::floor(dropPos.z)) >> 4;
    if (xpReward > 0 && world.isChunkLoaded(cx, cz))
      ExperienceOrb::award(world, dropPos, xpReward);
  }
  return awarded;
}

void awardFurnaceXpAndClear(World &world, AbstractFurnaceBlockEntity &furnace,
                            Vec3 dropPos) {
  (void)getFurnaceRecipesToAwardAndPopExperience(world, furnace, dropPos);
  furnace.recipesUsed.clear();
}

// ---------------------------------------------------------------------------
// Typed Accessors
// ---------------------------------------------------------------------------
std::shared_ptr<HopperBlockEntity> hopperEntityAt(const World &world, Pos pos) {
  return blockEntityCast<HopperBlockEntity>(world.containerEntity(pos));
}

std::shared_ptr<DispenserBlockEntity> dispenserEntityAt(const World &world,
                                                        Pos pos) {
  return blockEntityCast<DispenserBlockEntity>(world.containerEntity(pos));
}

std::shared_ptr<ChestBlockEntity> chestEntityAt(const World &world, Pos pos) {
  return blockEntityCast<ChestBlockEntity>(world.containerEntity(pos));
}

std::shared_ptr<BarrelBlockEntity> barrelEntityAt(const World &world, Pos pos) {
  return blockEntityCast<BarrelBlockEntity>(world.containerEntity(pos));
}

std::shared_ptr<ShulkerBoxBlockEntity> shulkerBoxEntityAt(const World &world,
                                                          Pos pos) {
  return blockEntityCast<ShulkerBoxBlockEntity>(world.containerEntity(pos));
}

std::shared_ptr<BrewingStandBlockEntity> brewingStandEntityAt(const World &world,
                                                              Pos pos) {
  return blockEntityCast<BrewingStandBlockEntity>(world.containerEntity(pos));
}

std::shared_ptr<AbstractFurnaceBlockEntity> furnaceEntityAt(const World &world,
                                                            Pos pos) {
  return blockEntityCast<AbstractFurnaceBlockEntity>(world.containerEntity(pos));
}

std::shared_ptr<CrafterBlockEntity> crafterEntityAt(const World &world,
                                                    Pos pos) {
  return blockEntityCast<CrafterBlockEntity>(world.containerEntity(pos));
}

} // namespace tuff
