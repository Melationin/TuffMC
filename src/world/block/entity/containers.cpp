#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/entity/entity_section_manager.hpp"
#include "tuff/world/block/bonemeal.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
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
#include "tuff/world/level/world_diagnostics.hpp"
#include "tuff/world/level/world_observers.hpp"

namespace tuff {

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

bool tryPlaceFluidFromBucket(World &world, Pos target, const Fluid &fluid) {
  if (!world.isLoaded(target))
    return false;
  const bool isWater = fluid.isSame(Fluids::water());
  if (isWater && world.waterEvaporates)
    return true;
  const BlockState s = world.getBlock(target);
  if (isWater && s.block().isLiquidContainer() &&
      s.block().isWaterloggedHost() && canPlaceLiquid(s, Fluids::water())) {
    return placeLiquid(world, target, s, FluidState(Fluids::water(), 8, false));
  }
  const bool mayReplace = isReplaceable(s) || !blocksMotion(s);
  if (!(s.isAir() || mayReplace))
    return false;
  if (!s.isAir() && !isLiquidBlock(s))
    world.updateOrDestroy(target, s, airState(), 3, 512);
  const BlockState legacy =
      fluid.createLegacyBlock(FluidState(fluid, 8, false));
  return world.setBlock(target, legacy, 3) || fluidStateOf(s).isSource();
}

const Item *tryPickupFluidWithBucket(World &world, Pos target) {
  if (!world.isLoaded(target))
    return nullptr;
  const BlockState state = world.getBlock(target);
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
    const int maxSlot =
        (dest.first && dest.first->type == BlockEntityType::BrewingStand &&
         !dest.second && slot >= 0 && slot <= 2)
            ? 1
            : effectiveMaxStack(stack);
    const int transfer = std::min(stack.count, maxSlot);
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

int jukeboxSongRegistryId(std::string_view songId) noexcept {
  struct Entry {
    std::string_view id;
    int registryId;
  };
  static constexpr std::array<Entry, 21> kSongs{{
      {"minecraft:13", 1},
      {"minecraft:cat", 4},
      {"minecraft:blocks", 3},
      {"minecraft:chirp", 5},
      {"minecraft:far", 8},
      {"minecraft:mall", 10},
      {"minecraft:mellohi", 11},
      {"minecraft:stal", 16},
      {"minecraft:strad", 17},
      {"minecraft:ward", 20},
      {"minecraft:11", 0},
      {"minecraft:wait", 19},
      {"minecraft:pigstep", 13},
      {"minecraft:otherside", 12},
      {"minecraft:5", 2},
      {"minecraft:relic", 15},
      {"minecraft:precipice", 14},
      {"minecraft:creator", 6},
      {"minecraft:creator_music_box", 7},
      {"minecraft:tears", 18},
      {"minecraft:lava_chicken", 9},
  }};
  for (const auto &entry : kSongs) {
    if (entry.id == songId)
      return entry.registryId;
  }
  return -1;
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

  bool canPlaceItem(int slot, const ItemStack &stack) const {
    if (slot < 0 || slot >= size() || stack.empty())
      return false;
    switch (kind) {
    case Kind::Jukebox:
      return getItem(slot).empty() &&
             !JukeboxBlockEntity::songIdOf(stack).empty();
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
        const std::string songId = JukeboxBlockEntity::songIdOf(jukebox.item);
        if (!songId.empty()) {
          jukebox.playSong();
          const int regId = jukeboxSongRegistryId(songId);
          if (regId >= 0) {
            world.levelEvent(LevelEvents::SOUND_PLAY_JUKEBOX_SONG, pos, regId);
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
    if (!dest.canPlaceItem(i, single))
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

bool hopperEjectItems(World &world, Pos pos, HopperBlockEntity &self) {
  const Pos targetPos = pos.relative(self.facing);
  const BlockState targetState = world.getBlock(targetPos);
  // Composter output insertion (ComposterBlock.InputContainer).
  if (targetState.is(Blocks::COMPOSTER) &&
      opposite(self.facing) == Direction::Up) {
    const int level = composterLevelOf(targetState);
    if (level < 7) {
      for (int slot = 0; slot < self.containerSize(); ++slot) {
        const ItemStack &s = self.getItem(slot);
        if (!s.empty() && isCompostableItem(s.id())) {
          ItemStack taken = self.removeItem(slot, 1);
          const float chance = composterChance(taken.id());
          if ((level == 0 && chance > 0.0f) ||
              world.random.nextDouble() < chance) {
            const int nextLevel = level + 1;
            const BlockState nextState =
                targetState.with("level", std::to_string(nextLevel));
            world.setBlock(targetPos, nextState, 3);
            world.updateNeighbourForOutputSignal(targetPos,
                                                 targetState.block());
            if (nextLevel == 7)
              world.scheduleTick(targetPos, targetState.block(), 20);
          }
          self.setChanged(world);
          return true;
        }
      }
    }
    return false;
  }

  ResolvedContainerView dest = resolveContainerView(world, targetPos, true);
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
    const Aabb destBox{static_cast<double>(targetPos.x),
                       static_cast<double>(targetPos.y),
                       static_cast<double>(targetPos.z), targetPos.x + 1.0,
                       targetPos.y + 1.0, targetPos.z + 1.0};
    for (Entity *entity : world.entitiesIn(destBox)) {
      if (entity->isRemoved())
        continue;
      if (auto *containerEntity = dynamic_cast<ContainerEntity *>(entity)) {
        if (containerEntity->isContainerFull())
          continue;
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
    }
    return false;
  }
  if (isResolvedContainerFull(world, dest))
    return false;

  const Direction fromDir = opposite(self.facing);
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

  // Composter extraction (ComposterBlock.OutputContainer).
  if (aboveState.is(Blocks::COMPOSTER)) {
    if (composterLevelOf(aboveState) == 8) {
      ResolvedContainerView destView;
      destView.first = world.containerEntity(self.pos);
      ItemStack remainder = addItemToResolved(
          world, nullptr, destView, itemStack("minecraft:bone_meal", 1),
          Direction::Down);
      if (remainder.empty()) {
        world.setBlock(abovePos, aboveState.with("level", "0"), 3);
        world.updateNeighbourForOutputSignal(abovePos, aboveState.block());
        self.setChanged(world);
        return true;
      }
    }
    return false;
  }

  ResolvedContainerView src = resolveContainerView(world, abovePos, true);
  if (src.valid()) {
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

  // No container block at abovePos: check ContainerEntity at abovePos, else ItemEntities.
  const Aabb aboveEntityBox{
      static_cast<double>(abovePos.x), static_cast<double>(abovePos.y),
      static_cast<double>(abovePos.z), abovePos.x + 1.0, abovePos.y + 1.0,
      abovePos.z + 1.0};
  for (Entity *entity : world.entitiesIn(aboveEntityBox)) {
    if (entity->isRemoved())
      continue;
    if (auto *containerEntity = dynamic_cast<ContainerEntity *>(entity)) {
      if (containerEntity->isContainerEmpty())
        continue;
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
  self.unpackLootTable(world, nullptr);
  if (self.isOnCooldown())
    return false;
  if (state.getView("enabled", "true") != "true")
    return false;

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
  ResolvedContainerView dest = resolveContainerView(world, destPos, true);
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
  ResolvedContainerView src = resolveContainerView(world, abovePos, true);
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
    if (const auto *stand = dynamic_cast<const ArmorStand *>(entity);
        stand && stand->isMarker()) {
      continue;
    }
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
    const RecipeKind kind =
        type == BlockEntityType::BlastFurnace
            ? RecipeKind::Blasting
            : (type == BlockEntityType::Smoker ? RecipeKind::Smoking
                                               : RecipeKind::Smelting);
    const CookingRecipe *recipe =
        items[0].empty()
            ? nullptr
            : defaultRecipeRegistry().matchCooking(kind, items[0]);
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
  if (!lootTable.has_value() || lootTable->empty())
    return false;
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
int DispenserBlockEntity::getRandomSlot(World &world) const {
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
  const int maxS = effectiveMaxStack(remaining);
  for (int i = 0; i < containerSize() && !remaining.empty(); ++i) {
    ItemStack &slot = items[static_cast<std::size_t>(i)];
    if (!slot.empty() && slot.isSameItemSameComponents(remaining) &&
        slot.count < maxS) {
      const int add = std::min(remaining.count, maxS - slot.count);
      slot.count += add;
      remaining.count -= add;
      markMutated();
    }
  }
  for (int i = 0; i < containerSize() && !remaining.empty(); ++i) {
    ItemStack &slot = items[static_cast<std::size_t>(i)];
    if (slot.empty()) {
      const int add = std::min(remaining.count, maxS);
      slot = remaining;
      slot.count = add;
      remaining.count -= add;
      markMutated();
    }
  }
  if (remaining.count != stack.count)
    setChanged(world);
  return remaining.count > 0 ? remaining : ItemStack{};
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
        const Item *ingItem = ingredient.item();
        --ingredient.count;
        if (ingItem && !ingItem->craftingRemainderItem().empty()) {
          ItemStack remainder =
              itemStack(std::string(ingItem->craftingRemainderItem()), 1);
          if (!remainder.empty()) {
            if (ingredient.count <= 0) {
              ingredient = std::move(remainder);
            } else {
              world.spawnItemAt({pos.x + 0.5, pos.y + 0.5, pos.z + 0.5},
                                std::move(remainder));
            }
          }
        }
        stand->setItem(3, ingredient.count > 0 ? ingredient : ItemStack{});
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
    const RecipeKind kind =
        furnace->type == BlockEntityType::BlastFurnace
            ? RecipeKind::Blasting
            : (furnace->type == BlockEntityType::Smoker ? RecipeKind::Smoking
                                                        : RecipeKind::Smelting);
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
            defaultRecipeRegistry().matchCooking(kind, ingredient);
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
        if (recipe && canBurn(recipe->result)) {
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
  (void)world;
  if (!first || index < 0)
    return;
  if (index < first->containerSize()) {
    first->setItem(index, stack);
  } else if (second) {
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
    if (type != "single") {
      const Pos partnerPos = chestConnectedBlockPos(pos, state);
      const BlockState partnerState = world.getBlock(partnerPos);
      if (canChestsConnect(world, state, partnerState) &&
          partnerState.getView("type", "single") != "single" &&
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
  ResolvedContainerView view = resolveContainerView(world, pos, false);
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

void containerUpdateOpenCount(World &world, ContainerBlockEntity &entity,
                              int delta) {
  if (entity.removed || !world.isLoaded(entity.pos))
    return;
  const BlockState state = world.getBlock(entity.pos);
  if (blockEntityTypeForBlock(state) != entity.type)
    return;
  const int previous = entity.openCount;
  entity.openCount = std::max(0, previous + delta);
  if (entity.openCount != previous) {
    const BlockEntityTypeDesc &desc = blockEntityTypeDesc(entity.type);
    if (desc.onOpenCountChanged)
      desc.onOpenCountChanged(world, entity.pos, state, entity);
    if (previous == 0 && entity.openCount > 0) {
      world.gameEvent(GameEventId::ContainerOpen, entity.pos);
    } else if (previous > 0 && entity.openCount == 0) {
      world.gameEvent(GameEventId::ContainerClose, entity.pos);
    }
  }
}

void containerUpdateOpenCount(World &world, const ResolvedContainerView &view,
                              int delta) {
  if (view.first)
    containerUpdateOpenCount(world, *view.first, delta);
  if (view.second)
    containerUpdateOpenCount(world, *view.second, delta);
}

void containerUpdateOpenCount(World &world, Pos pos, const BlockState &,
                              int delta) {
  auto entity = world.containerEntity(pos);
  if (!entity)
    return;
  containerUpdateOpenCount(world, *entity, delta);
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
  return base.with("facing", directionName(facing)).with("type", type);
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

void barrelOnPlace(World &world, Pos pos, const BlockState &state,
                   const BlockState &, bool) {
  ensureContainerBlockEntity(world, pos, state);
}

void barrelAffectRemoval(World &world, Pos pos, const BlockState &state,
                         bool) {
  world.updateNeighbourForOutputSignal(pos, state.block());
}

void barrelTick(World &world, Pos pos, const BlockState &state, Random &) {
  auto entity = world.containerEntity(pos);
  if (entity && state.is(Blocks::BARREL)) {
    const bool open = entity->openCount > 0;
    if (openOf(state) != open)
      world.setBlock(pos, state.with(PropertyKind::Open, open ? 1 : 0), 3);
  }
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
  return world.noCollision(box);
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
    if (soul || canSurviveFireAt(source.world, target, false)) {
      source.world.setBlock(
          target,
          soul ? Blocks::SOUL_FIRE.defaultState() : Blocks::FIRE.defaultState(),
          3);
      source.world.gameEvent(GameEventId::BlockPlace, target,
                             GameEventContext::of(source.state));
      stack.hurtAndBreak(1, false);
      source.world.log.push_back(
          {"dispense_fire", source.pos,
           soul ? "minecraft:soul_fire" : "minecraft:fire"});
      success = true;
    }
  } else if (canLightFlameTarget(source.world, targetState)) {
    source.world.setBlock(target, targetState.with("lit", "true"), 3);
    source.world.gameEvent(GameEventId::BlockChange, target,
                           GameEventContext::of(source.state));
    stack.hurtAndBreak(1, false);
    source.world.log.push_back(
        {"dispense_ignite_block", source.pos, targetState.name()});
    success = true;
  } else if (targetState.is(Blocks::TNT)) {
    if (source.world.primeTntBlock(target)) {
      stack.hurtAndBreak(1, false);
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
  if (placeBlock && source.world.isLoaded(target)) {
    const BlockState front = source.world.getBlock(target);
    if (isAirState(front) || isReplaceable(front)) {
      source.world.setBlock(target, placeBlock->defaultState(), 3);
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
  const Vec3 spawnPos{source.pos.x + 0.5 + step.x * 0.7,
                      source.pos.y + 0.5 + step.y * 0.7,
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
              static_cast<double>(step.y) + 0.1, static_cast<double>(step.z),
              velocity, inaccuracy);
  source.world.addEntity(std::move(proj));
  emitDispenseEvents(source.world, source.pos, source.facing,
                     LevelEvents::SOUND_DISPENSER_PROJECTILE_LAUNCH);
  return consumeDispensedItem(source, item, std::move(stack),
                              "dispense_projectile");
}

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
  const Vec3 boatPos{source.pos.x + 0.5 + step.x * 1.125,
                     source.pos.y + 0.5 + step.y * 1.125 + yOffset,
                     source.pos.z + 0.5 + step.z * 1.125};
  auto boat = createEntityById(source.world, item.spawnEntityType(), boatPos);
  if (!boat)
    return defaultDispenseItemBehavior(source, item, std::move(stack));
  boat->yaw = directionToYaw(source.facing);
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
  source.world.addEntity(std::move(stand));
  emitDispenseEvents(source.world, source.pos, source.facing,
                     LevelEvents::SOUND_DISPENSER_DISPENSE);
  return consumeDispensedItem(source, item, std::move(stack),
                              "dispense_armor_stand");
}

ItemStack dispenseSpawnEgg(const DispenseSource &source, const Item &item,
                           ItemStack stack) {
  const Pos target = source.pos.relative(source.facing);
  if (!source.world.isLoaded(target)) {
    emitDispenseEvents(source.world, source.pos, source.facing,
                       LevelEvents::SOUND_DISPENSER_DISPENSE);
    return stack;
  }
  const Vec3 spawnPos{target.x + 0.5, static_cast<double>(target.y),
                      target.z + 0.5};
  auto entity = createEntityById(source.world, item.spawnEntityType(), spawnPos);
  if (!entity) {
    emitDispenseEvents(source.world, source.pos, source.facing,
                       LevelEvents::SOUND_DISPENSER_DISPENSE);
    return stack;
  }
  const float yaw = directionToYaw(source.facing);
  entity->yaw = yaw;
  entity->oldYaw = yaw;
  if (auto *mob = dynamic_cast<Mob *>(entity.get())) {
    mob->yBodyRot = yaw;
    mob->yBodyRotO = yaw;
    mob->yHeadRot = yaw;
    mob->yHeadRotO = yaw;
    mob->finalizeSpawn(source.world, SpawnGroupData{},
                       EntitySpawnReason::Dispenser);
  }
  if (stack.components && stack.components->customName)
    entity->setCustomName(stack.components->customName);
  source.world.addEntity(std::move(entity));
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
                      source.pos.y + 0.5 + step.y * 0.7,
                      source.pos.z + 0.5 + step.z * 0.7};
  ItemStack single = stack;
  single.count = 1;
  auto proj = std::make_shared<PotionEntity>(std::move(single));
  proj->setPos(spawnPos);
  proj->oldPosition = spawnPos;
  proj->shoot(source.world, static_cast<double>(step.x),
              static_cast<double>(step.y) + 0.1, static_cast<double>(step.z),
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

ItemStack dispenseMobBucket(const DispenseSource &source, const Item &item,
                            ItemStack stack) {
  const Pos target = source.pos.relative(source.facing);
  if (!tryPlaceFluidFromBucket(source.world, target, Fluids::water()))
    return defaultDispenseItemBehavior(source, item, std::move(stack));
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
      source.world.spawnItem(target, itemStack(Items::HONEYCOMB, 3));
      source.world.playSound("minecraft:block.beehive.shear", SoundSource::Blocks,
                             target, 1.0f, 1.0f);
      const BlockState resetState =
          targetState.with(PropertyKind::HoneyLevel, std::uint8_t{0});
      source.world.setBlock(target, resetState, 3);
      if (auto hive = beehiveEntityAt(source.world, target)) {
        if (!BeehiveBlockEntity::isSedated(source.world, target)) {
          hive->emptyAllLivingFromHive(source.world, target, resetState,
                                       nullptr, BeeReleaseStatus::BeeReleased);
        }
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
    if (auto *mob = dynamic_cast<Mob *>(e); mob && mob->isLeashed()) {
      mob->setLeashed(false);
      source.world.spawnItemAt(mob->position + Vec3{0.0, 0.5, 0.0},
                               itemStack(Items::LEAD, 1));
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

std::optional<EquipmentSlot> armorSlotForEquipKind(EquipSlotKind kind) noexcept {
  switch (kind) {
  case EquipSlotKind::Feet:   return EquipmentSlot::Feet;
  case EquipSlotKind::Legs:   return EquipmentSlot::Legs;
  case EquipSlotKind::Chest:  return EquipmentSlot::Chest;
  case EquipSlotKind::Head:   return EquipmentSlot::Head;
  case EquipSlotKind::Body:   return EquipmentSlot::Body;
  case EquipSlotKind::Saddle: return EquipmentSlot::Saddle;
  default:                    return std::nullopt;
  }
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

bool canDispenserEquipSlot(const LivingEntity &living, EquipmentSlot slot,
                           const Item &item) noexcept {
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
             item.id() == Items::WOLF_ARMOR.id();
    }
    if (const auto *ghast = dynamic_cast<const HappyGhast *>(&living)) {
      return !ghast->isBaby() &&
             itemHasTag(item, "minecraft:harnesses").value_or(false);
    }
    if (const auto *nautilus = dynamic_cast<const AbstractNautilus *>(&living)) {
      return !nautilus->isBaby() && nautilus->isTamed() &&
             isNautilusArmorItemLocal(item);
    }
    if (const auto *horse = dynamic_cast<const AbstractHorse *>(&living)) {
      if (!horse->isTamed())
        return false;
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
    if (mob->canPickUpLoot())
      return true;
    return dynamic_cast<const Zombie *>(mob) != nullptr ||
           dynamic_cast<const AbstractSkeleton *>(mob) != nullptr ||
           dynamic_cast<const Piglin *>(mob) != nullptr ||
           dynamic_cast<const PiglinBrute *>(mob) != nullptr ||
           dynamic_cast<const AbstractVillager *>(mob) != nullptr;
  }
  return false;
}

bool tryDispenseArmor(const DispenseSource &source, const Item &item,
                      ItemStack &stack, EquipmentSlot eqSlot) {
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
    if (!canDispenserEquipSlot(*living, eqSlot, item))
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
  const std::optional<EquipmentSlot> eqSlot =
      item.id() == Items::SADDLE.id()
          ? std::optional<EquipmentSlot>(EquipmentSlot::Saddle)
          : armorSlotForEquipKind(item.equipSlot());
  if (eqSlot && tryDispenseArmor(source, item, stack, *eqSlot)) {
    return stack;
  }
  return defaultDispenseItemBehavior(source, item, std::move(stack));
}

ItemStack dispenseCarvedPumpkin(const DispenseSource &source, const Item &item,
                                ItemStack stack) {
  const Pos target = source.pos.relative(source.facing);
  if (source.world.isLoaded(target) &&
      isAirState(source.world.getBlock(target))) {
    const Pos below1 = target.relative(Direction::Down);
    const Pos below2 = below1.relative(Direction::Down);
    if (source.world.getBlock(below1).is(Blocks::SNOW_BLOCK) &&
        source.world.getBlock(below2).is(Blocks::SNOW_BLOCK)) {
      if (auto golem = createEntityById(
              source.world, "minecraft:snow_golem",
              {target.x + 0.5, static_cast<double>(below2.y) + 0.05,
               target.z + 0.5})) {
        source.world.setBlock(below1, airState(), 3);
        source.world.setBlock(below2, airState(), 3);
        if (auto *mob = dynamic_cast<Mob *>(golem.get())) {
          mob->finalizeSpawn(source.world, SpawnGroupData{},
                             EntitySpawnReason::Triggered);
        }
        source.world.addEntity(std::move(golem));
        emitDispenseEvents(source.world, source.pos, source.facing,
                           LevelEvents::SOUND_DISPENSER_DISPENSE);
        return consumeDispensedItem(source, item, std::move(stack),
                                    "dispense_golem");
      }
    }
    if (source.world.getBlock(below1).is(Blocks::IRON_BLOCK) &&
        source.world.getBlock(below2).is(Blocks::IRON_BLOCK)) {
      for (const auto &[d1, d2] :
           {std::pair{Direction::East, Direction::West},
            std::pair{Direction::North, Direction::South}}) {
        if (source.world.getBlock(below1.relative(d1)).is(Blocks::IRON_BLOCK) &&
            source.world.getBlock(below1.relative(d2)).is(Blocks::IRON_BLOCK) &&
            isAirState(source.world.getBlock(target.relative(d1))) &&
            isAirState(source.world.getBlock(target.relative(d2))) &&
            isAirState(source.world.getBlock(below2.relative(d1))) &&
            isAirState(source.world.getBlock(below2.relative(d2)))) {
          if (auto golem = createEntityById(
                  source.world, "minecraft:iron_golem",
                  {target.x + 0.5, static_cast<double>(below2.y) + 0.05,
                   target.z + 0.5})) {
            source.world.setBlock(below1, airState(), 3);
            source.world.setBlock(below2, airState(), 3);
            source.world.setBlock(below1.relative(d1), airState(), 3);
            source.world.setBlock(below1.relative(d2), airState(), 3);
            if (auto *iron = dynamic_cast<IronGolem *>(golem.get()))
              iron->setPlayerCreated(true);
            if (auto *mob = dynamic_cast<Mob *>(golem.get())) {
              mob->finalizeSpawn(source.world, SpawnGroupData{},
                                 EntitySpawnReason::Triggered);
            }
            source.world.addEntity(std::move(golem));
            emitDispenseEvents(source.world, source.pos, source.facing,
                               LevelEvents::SOUND_DISPENSER_DISPENSE);
            return consumeDispensedItem(source, item, std::move(stack),
                                        "dispense_golem");
          }
        }
      }
    }
    const BlockState copperState = source.world.getBlock(below1);
    if (source.world.hasTag(copperState, BlockTag::Copper)) {
      if (const auto weatherState =
              copperWeatherStateFromCopperBlock(copperState.block())) {
        if (auto golem = createEntityById(
                source.world, "minecraft:copper_golem",
                {target.x + 0.5, static_cast<double>(target.y) + 0.05,
                 target.z + 0.5})) {
          source.world.setBlock(below1, airState(), 3);
          const Block &chestBlock =
              copperChestBlockForWeatherState(*weatherState);
          const Direction chestFacing =
              (source.facing == Direction::Up ||
               source.facing == Direction::Down)
                  ? Direction::North
                  : opposite(source.facing);
          const BlockState chestState = chestBlock.defaultState().with(
              "facing", directionName(chestFacing));
          source.world.setBlock(below1, chestState, 3);
          if (auto *mob = dynamic_cast<Mob *>(golem.get()))
            mob->setSpawnReason(EntitySpawnReason::Triggered);
          if (auto *copper = dynamic_cast<CopperGolem *>(golem.get()))
            copper->spawn(source.world, *weatherState);
          source.world.addEntity(std::move(golem));
          emitDispenseEvents(source.world, source.pos, source.facing,
                             LevelEvents::SOUND_DISPENSER_DISPENSE);
          return consumeDispensedItem(source, item, std::move(stack),
                                      "dispense_golem");
        }
      }
    }
  }
  if (!tryDispenseArmor(source, item, stack, EquipmentSlot::Head)) {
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
        if (!BeehiveBlockEntity::isSedated(source.world, target)) {
          hive->emptyAllLivingFromHive(source.world, target, resetState,
                                       nullptr, BeeReleaseStatus::BeeReleased);
        }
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
    if (!fs.isEmpty() && Fluids::water().isSame(fs.getType()) &&
        fs.isSource()) {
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
  if (!isAirState(existing) && !isReplaceable(existing)) {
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
  source.world.setBlock(target, placed, 3);
  if (auto be = source.world.getBlockEntity(target)) {
    applyItemComponentsToBlockEntity(*be, stack);
    if (auto *shulker = blockEntityCast<ContainerBlockEntity>(be.get())) {
      shulker->setChanged(source.world);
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
  if (!source.world.isLoaded(target)) {
    emitDispenseEvents(source.world, source.pos, source.facing,
                       LevelEvents::SOUND_DISPENSER_FAIL);
    return stack;
  }
  const BlockState targetState = source.world.getBlock(target);
  if (const auto waxed = blockStateForCopperWaxOn(targetState)) {
    source.world.setBlock(target, *waxed, 11);
    source.world.gameEvent(GameEventId::BlockChange, target,
                           GameEventContext::of(source.state));
    source.world.levelEvent(LevelEvents::PARTICLES_AND_SOUND_WAX_ON, target, 0);
    emitDispenseEvents(source.world, source.pos, source.facing,
                       LevelEvents::SOUND_DISPENSER_DISPENSE);
    return consumeDispensedItem(source, item, std::move(stack), "dispense_wax");
  }
  if (auto sign = signEntityAt(source.world, target); sign && !sign->isWaxed) {
    sign->setWaxed(true);
    source.world.gameEvent(GameEventId::BlockChange, target,
                           GameEventContext::of(source.state));
    source.world.levelEvent(LevelEvents::PARTICLES_AND_SOUND_WAX_ON, target, 0);
    emitDispenseEvents(source.world, source.pos, source.facing,
                       LevelEvents::SOUND_DISPENSER_DISPENSE);
    return consumeDispensedItem(source, item, std::move(stack), "dispense_wax");
  }
  emitDispenseEvents(source.world, source.pos, source.facing,
                     LevelEvents::SOUND_DISPENSER_FAIL);
  return stack;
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

ItemStack dispenseWitherSkull(const DispenseSource &source, const Item &item,
                              ItemStack stack) {
  const Pos target = source.pos.relative(source.facing);
  if (source.world.isLoaded(target) &&
      isAirState(source.world.getBlock(target)) &&
      canSpawnWitherBase(source.world, target)) {
    const int rot =
        (source.facing == Direction::North || source.facing == Direction::South)
            ? 0
            : 4;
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
  if (!tryDispenseArmor(source, item, stack, EquipmentSlot::Head)) {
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
  reg.registerBehavior(Items::TNT, &dispenseTnt);
  reg.registerBehavior(Items::FLINT_AND_STEEL, &dispenseFlintAndSteel);
  reg.registerBehavior(Items::BONE_MEAL, &dispenseBoneMeal);
  reg.registerBehavior(Items::FIRE_CHARGE, &dispenseFireCharge);
  reg.registerBehavior(Items::SPLASH_POTION,
                       &dispenseThrownPotion<ThrownPotion>);
  reg.registerBehavior(Items::LINGERING_POTION,
                       &dispenseThrownPotion<ThrownLingeringPotion>);
  reg.registerBehavior(Items::FIREWORK_ROCKET, &dispenseFireworkRocket);
  reg.registerBehavior(Items::SHEARS, &dispenseShears);
  reg.registerBehavior(Items::CARVED_PUMPKIN, &dispenseCarvedPumpkin);
  reg.registerBehavior(Items::GLASS_BOTTLE, &dispenseGlassBottle);
  reg.registerBehavior(Items::HONEYCOMB, &dispenseHoneycomb);
  reg.registerBehavior(Items::BRUSH, &dispenseBrush);
  reg.registerBehavior(Items::GLOWSTONE, &dispenseGlowstone);
  reg.registerBehavior(Items::WITHER_SKELETON_SKULL, &dispenseWitherSkull);
  reg.registerBehavior(Items::POTION, &dispenseWaterPotion);
  reg.registerBehavior(Items::CHEST, &dispenseChest);
  reg.registerBehavior(Items::SADDLE, &dispenseArmor);
  reg.registerBehavior(Items::BUCKET, &dispenseEmptyBucket);
  reg.registerBehavior(Items::WATER_BUCKET, [](const DispenseSource &s,
                                               const Item &it, ItemStack st) {
    return dispenseFluidBucket(s, it, std::move(st), Fluids::water());
  });
  reg.registerBehavior(Items::LAVA_BUCKET, [](const DispenseSource &s,
                                              const Item &it, ItemStack st) {
    return dispenseFluidBucket(s, it, std::move(st), Fluids::lava());
  });
  reg.registerBehavior(Items::EXPERIENCE_BOTTLE,
                       [](const DispenseSource &s, const Item &it,
                          ItemStack st) {
                         return dispenseProjectileWithParams(s, it, std::move(st),
                                                             1.25f, 3.0f, false);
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
    case ItemBehaviorKind::Arrow:
    case ItemBehaviorKind::TippedArrow:
    case ItemBehaviorKind::SpectralArrow:
    case ItemBehaviorKind::Trident:
      regIfEntity([](const DispenseSource &s, const Item &it, ItemStack st) {
        return dispenseProjectileWithParams(s, it, std::move(st), 1.1f, 6.0f,
                                            true);
      });
      break;
    case ItemBehaviorKind::Snowball:
    case ItemBehaviorKind::Egg:
    case ItemBehaviorKind::EnderPearl:
      regIfEntity([](const DispenseSource &s, const Item &it, ItemStack st) {
        return dispenseProjectileWithParams(s, it, std::move(st), 1.1f, 6.0f,
                                            false);
      });
      break;
    case ItemBehaviorKind::ExperienceBottle:
      regIfEntity([](const DispenseSource &s, const Item &it, ItemStack st) {
        return dispenseProjectileWithParams(s, it, std::move(st), 1.25f, 3.0f,
                                            false);
      });
      break;
    case ItemBehaviorKind::WindCharge:
      regIfEntity([](const DispenseSource &s, const Item &it, ItemStack st) {
        return dispenseProjectileWithParams(s, it, std::move(st), 1.0f,
                                            6.6666665f, false);
      });
      break;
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
    case ItemBehaviorKind::SpawnEgg:
      regIfEntity(&dispenseSpawnEgg);
      break;
    default:
      break;
    }
  }
  for (const Item *item : allItems()) {
    if (!item || reg.find(item) != nullptr)
      continue;
    if ((item->equipSwappable() && item->equipSlot() != EquipSlotKind::None) ||
        item->equipSlot() == EquipSlotKind::Body ||
        item->equipSlot() == EquipSlotKind::Saddle) {
      reg.registerBehavior(*item, &dispenseArmor);
    }
  }
  return reg;
}

const DispenserRegistry &dispenserRegistry() {
  static const DispenserRegistry kRegistry = bootstrapDispenserRegistry();
  return kRegistry;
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
  const DispenseItemBehaviorFn behavior = lookupDispenseBehavior(item);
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
  if (DispenseItemBehaviorFn custom = dispenserRegistry().find(item))
    return custom;
  return &defaultDispenseItemBehavior;
}

bool hasCustomDispenseBehavior(const Item *item) noexcept {
  return dispenserRegistry().find(item) != nullptr;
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
  ResolvedContainerView into = resolveContainerView(world, targetPos, true);
  if (into.valid()) {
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
  {
    const Aabb destBox{static_cast<double>(targetPos.x),
                       static_cast<double>(targetPos.y),
                       static_cast<double>(targetPos.z), targetPos.x + 1.0,
                       targetPos.y + 1.0, targetPos.z + 1.0};
    bool hasContainerEntity = false;
    for (Entity *e : world.entitiesIn(destBox)) {
      if (e->isRemoved())
        continue;
      if (auto *containerEntity = dynamic_cast<ContainerEntity *>(e)) {
        hasContainerEntity = true;
        ItemStack single = src;
        single.count = 1;
        ItemStack remainder =
            containerEntity->addItemToContainer(world, single);
        if (remainder.empty()) {
          ItemStack copy = src;
          --copy.count;
          entity->setItem(slot, copy);
          entity->setChanged(world);
          world.log.push_back({"drop_insert", pos, std::string(single.id())});
          return;
        }
      }
    }
    if (hasContainerEntity)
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
  ResolvedContainerView into = resolveContainerView(world, targetPos, true);
  ItemStack remaining = results;
  if (into.valid()) {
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
  } else {
    const Aabb destBox{static_cast<double>(targetPos.x),
                       static_cast<double>(targetPos.y),
                       static_cast<double>(targetPos.z), targetPos.x + 1.0,
                       targetPos.y + 1.0, targetPos.z + 1.0};
    for (Entity *entity : world.entitiesIn(destBox)) {
      if (entity->isRemoved())
        continue;
      if (auto *containerEntity = dynamic_cast<ContainerEntity *>(entity)) {
        remaining =
            containerEntity->addItemToContainer(world, std::move(remaining));
        if (remaining.empty())
          break;
      }
    }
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

void awardFurnaceXpAndClear(World &world, AbstractFurnaceBlockEntity &furnace,
                            Vec3 dropPos) {
  if (furnace.recipesUsed.empty())
    return;
  const RecipeRegistry &recipes = defaultRecipeRegistry();
  for (const auto &[recipeId, amount] : furnace.recipesUsed) {
    if (amount <= 0)
      continue;
    const float xpPerCraft = recipes.cookingRecipeExperience(recipeId);
    const float total = static_cast<float>(amount) * xpPerCraft;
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
