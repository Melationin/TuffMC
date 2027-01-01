#ifdef TUFF_PLUGIN_LOADER
#include "mods/plugin_loader/bridge/production.hpp"
#endif
#ifdef TUFF_CARPET
#include "mods/carpet/player_rules.hpp"
#endif
#include "tuff/world/entity/decoration/armor_stand.hpp"
#include "tuff/world/entity/mob/overworld_monsters.hpp"
#include "tuff/world/entity/vehicle/minecart.hpp"
#include "tuff/world/entity/vehicle/vehicle.hpp"
#include "tuff/world/block/entity/containers.hpp"
#ifdef TUFF_CARPET
#include "mods/carpet/rotation.hpp"
#include "tuff/simulation/blocks/aquatic_core.hpp"
#include "tuff/simulation/piston_core.hpp"
#include "tuff/world/block/entity/piston.hpp"
#endif
#include "world/block/blocks/mechanism_world_traits.hpp"
#include "world/block/entity/container_world_traits.hpp"
#include "tuff/simulation/blocks/mechanism_misc_core.hpp"
#include "tuff/simulation/containers/container_inventory.hpp"
#include "tuff/simulation/containers/brewing_core.hpp"
#include "tuff/simulation/containers/crafter_core.hpp"
#include "tuff/simulation/containers/dispenser_core.hpp"
#include "tuff/simulation/containers/furnace_core.hpp"
#include "tuff/simulation/containers/storage_blocks_core.hpp"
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

namespace {

inline double randomTriangle(Random &rng, double origin, double deviation) {
  return origin + deviation * (rng.nextDouble() - rng.nextDouble());
}

inline int effectiveMaxStack(const ItemStack &stack) {
  return sim::containerEffectiveMaxStack(stack);
}

inline bool stacksCanMerge(const ItemStack &a, const ItemStack &b) {
  return sim::canMergeContainerItems(a, b);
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
  return sim::isChestBlockedT<World, sim::ContainerWorldTraits<World>>(world,
                                                                       pos);
}

// SectionPos key matching World entitySectionStorage layout.
inline std::uint64_t hopperSectionPosKey(int x, int y, int z) {
  return (static_cast<std::uint64_t>(x) & 0x3FFFFFFull) << 38 |
         (static_cast<std::uint64_t>(z) & 0x3FFFFFFull) << 12 |
         (static_cast<std::uint64_t>(y) & 0xFFFull);
}

inline Aabb hopperSuckAabbWorld(Pos pos) {
  return sim::hopperSuckAabbWorldSim(pos);
}

template <class Visit>
void forEachHopperItemSection(Pos pos, Visit visit) {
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
        visit(hopperSectionPosKey(sx, sy, sz));
}

bool doesAboveBlockBlockHopperSuck(World &world, Pos /*abovePos*/,
                                   const BlockState &aboveState) {
  return sim::doesAboveBlockBlockHopperSuckT<World,
                                             sim::ContainerWorldTraits<World>>(
      world, aboveState);
}

bool tryPlaceFluidFromBucket(World &world, Pos target, const Fluid &fluid,
                             std::string_view emptySoundOverride = {},
                             SoundSource emptySoundSource = SoundSource::Blocks) {
  return sim::tryPlaceFluidFromBucketWithHookT<World,
                                               sim::ContainerWorldTraits<World>>(
      world, target, fluid, [&]() {
        const std::string_view soundId =
            !emptySoundOverride.empty()
                ? emptySoundOverride
                : (fluid.isSame(Fluids::lava())
                       ? std::string_view{"minecraft:item.bucket.empty_lava"}
                       : std::string_view{"minecraft:item.bucket.empty"});
        world.playSound(soundId, emptySoundSource, target, 1.0f, 1.0f);
        world.gameEvent(GameEventId::FluidPlace, target);
      });
}

void emitDispenseEvents(World &world, Pos pos, Direction facing,
                        int soundEvent) {
  sim::ContainerWorldTraits<World>::emitDispenseEvents(world, pos, facing,
                                                         soundEvent);
}

ItemStack consumeDispenseRemainder(World &world, Pos pos, Direction facing,
                                   DispenserBlockEntity &entity,
                                   ItemStack dispensed,
                                   const ItemStack &remainder,
                                   bool emitEvents = true) {
  return sim::consumeDispenseRemainderHandleT<World,
                                              sim::ContainerWorldTraits<World>>(
      world, pos, facing, entity, std::move(dispensed), remainder, emitEvents);
}

// Hopper transfer helpers forwarding to tuff::sim::hopper_core.
[[maybe_unused]] bool canPlaceItemFromFace(const ContainerBlockEntity &dest,
                                           const ItemStack &stack, int slot,
                                           Direction from) {
  return sim::canPlaceItemFromFaceForKind(
             sim::ContainerWorldTraits<World>::containerKindOf(dest.type), slot,
             from) &&
         dest.canPlaceItem(slot, stack);
}

[[maybe_unused]] bool canTakeItemFromContainer(const ContainerBlockEntity &dest,
                                               const ContainerBlockEntity &src,
                                               const ItemStack &stack, int slot,
                                               Direction dir) {
  (void)dest;
  return sim::canTakeItemFromFaceForKind(
      sim::ContainerWorldTraits<World>::containerKindOf(src.type), slot, stack,
      dir);
}

[[maybe_unused]] ItemStack tryMoveInItem(World &world,
                                         ContainerBlockEntity *source,
                        ResolvedContainerView &dest, ItemStack stack,
                        int slot, Direction fromDirection) {
  auto *hopperSource = (source && source->type == BlockEntityType::Hopper)
                           ? static_cast<HopperBlockEntity *>(source)
                           : nullptr;
  return sim::tryMoveInItemT<World, sim::ContainerWorldTraits<World>>(
      world, hopperSource, dest, std::move(stack), slot, fromDirection);
}

[[maybe_unused]] bool isResolvedContainerFull(
    World &world, const ResolvedContainerView &view) {
  return sim::isResolvedContainerFullT<World, sim::ContainerWorldTraits<World>>(
      world, view);
}

[[maybe_unused]] bool addItemFromWorldEntity(World &world,
                                             ContainerBlockEntity &dest,
                                             ItemEntity &itemEntity) {
  if (dest.type != BlockEntityType::Hopper)
    return false;
  return sim::addItemFromItemStackT<World, sim::ContainerWorldTraits<World>>(
      world, static_cast<HopperBlockEntity &>(dest), itemEntity);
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

  template <class Traits>
  bool canTakeItem(const typename Traits::HopperHandle &dest, int slot,
                   const ItemStack &stack) const {
    if (slot < 0 || slot >= size() || stack.empty())
      return false;
    if (kind == Kind::Jukebox) {
      for (int i = 0; i < dest.containerSize(); ++i) {
        if (Traits::hopperGetItem(dest, i).empty())
          return true;
      }
      return false;
    }
    if (kind == Kind::ChiseledBookshelf) {
      const int maxS = effectiveMaxStack(stack);
      for (int i = 0; i < dest.containerSize(); ++i) {
        const ItemStack &to = Traits::hopperGetItem(dest, i);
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

template <class Traits>
bool tryTakeFromStorage(World &world, typename Traits::HopperHandle &destHopper,
                        StorageContainerAdapter &src) {
  if (!src.valid())
    return false;
  src.unpackIfNeeded(world);
  if (src.isEmpty())
    return false;
  const int size = src.size();
  for (int slot = 0; slot < size; ++slot) {
    const ItemStack &itemStack = src.getItem(slot);
    if (itemStack.empty())
      continue;
    if (!src.canTakeItem<Traits>(destHopper, slot, itemStack))
      continue;
    ItemStack single = itemStack;
    single.count = 1;
    ItemStack remainder = sim::hopper_detail::receive<World, Traits>(
        world, destHopper, std::move(single), Direction::Up);
    if (remainder.empty()) {
      ItemStack next = itemStack;
      --next.count;
      if (next.count <= 0)
        next = {};
      src.setSlotAndNotify(world, slot, next);
      Traits::setHopperChanged(world, destHopper);
      return true;
    }
  }
  return false;
}

// 对应 HopperBlockEntity.getEntityContainer：在目标格收集存活容器实体后随机抽选一个。
ContainerEntity *pickRandomContainerIn(World &world, const Aabb &box,
                                       HopperBlockEntity *hopper) {
  // Preserve section order and the single nextInt call even for one match.
  ContainerEntity *first = nullptr;
  std::vector<ContainerEntity *> candidates;
  world.forEachEntityInFlags(
      box, static_cast<std::uint8_t>(EntitySectionFlag::Active), [&](Entity &e) {
        auto *container = dynamic_cast<ContainerEntity *>(&e);
        if (!container || !e.isAlive())
          return;
        if (!first) {
          first = container;
          return;
        }
        if (candidates.empty())
          candidates.push_back(first);
        candidates.push_back(container);
      });
  if (!first)
    return nullptr;
  if (candidates.empty()) {
    (void)world.random.nextInt(1);
    return first;
  }
  if (hopper)
    hopper->retryTransfer = true;
  return candidates[static_cast<std::size_t>(
      world.random.nextInt(static_cast<int>(candidates.size())))];
}

Aabb containerCell(Pos pos) {
  return {static_cast<double>(pos.x), static_cast<double>(pos.y),
          static_cast<double>(pos.z), pos.x + 1.0, pos.y + 1.0, pos.z + 1.0};
}

ContainerEntity *pickRandomContainerEntityAt(World &world, Pos pos,
                                             HopperBlockEntity *hopper = nullptr) {
  return pickRandomContainerIn(world, containerCell(pos), hopper);
}

[[maybe_unused]] bool tryTakeInItemFromSlot(
    World &world, HopperBlockEntity &dest, ResolvedContainerView &srcView,
    int slot, Direction direction) {
  return sim::tryTakeInItemFromSlotT<World, sim::ContainerWorldTraits<World>>(
      world, dest, srcView, slot, direction);
}

[[maybe_unused]] bool hopperSuckInItems(World &world, HopperBlockEntity &self) {
  return sim::hopperSuckInItemsT<World, sim::ContainerWorldTraits<World>>(
      world, self);
}

template <class F>
bool hopperTryMoveItems(World &world, Pos pos, const BlockState &state,
                        HopperBlockEntity &self, F &&action) {
  return sim::hopperTryMoveItemsT<World, sim::ContainerWorldTraits<World>>(
      world, pos, state, self, std::forward<F>(action));
}

void attachSleepWatchers(World &world, Pos pos,
                         const std::shared_ptr<HopperBlockEntity> &hopper,
                         bool enabled) {
  using Links = HopperBlockEntity::SleepLinks;
  if (hopper->sleepLinks == Links::None) {
    world.watchHopperBlock(pos, hopper);
    hopper->sleepLinks = Links::SelfOnly;
  }
  // A locked hopper may already have a complete layout. Keep it, but don't
  // arm item sections until unlocked. First sleep while locked needs only self.
  if (!enabled)
    return;
  if (hopper->sleepLinks == Links::Full) {
    // A previous item event disarmed its section, but retained the links.
    if (hopper->watchesItems) {
      auto &sections = world.blockEntityTickers().hopperItemWatchersBySection_;
      forEachHopperItemSection(pos, [&](std::uint64_t key) {
        sections.at(key).armed = true;
      });
    }
    return;
  }
  hopper->sleepLinks = Links::Full;

  auto watch = [&](const std::shared_ptr<ContainerBlockEntity> &container) {
    if (container) {
      container->addWatcher(hopper);
      hopper->watchedContainers.push_back(container);
    }
  };
  watch(hopper);
  const Pos destPos = pos.relative(hopper->facing);
  world.watchHopperBlock(destPos, hopper);
  ResolvedContainerView dest =
      resolveContainerView(world, destPos, true, false);
  watch(dest.first);
  watch(dest.second);

  const Pos abovePos = pos.relative(Direction::Up);
  world.watchHopperBlock(abovePos, hopper);
  ResolvedContainerView src =
      resolveContainerView(world, abovePos, true, false);
  watch(src.first);
  watch(src.second);

  const BlockState aboveState = world.getBlock(abovePos);
  if (!src.valid() && !aboveState.is(Blocks::COMPOSTER) &&
      !doesAboveBlockBlockHopperSuck(world, abovePos, aboveState)) {
    hopper->watchesItems = true;
    forEachHopperItemSection(pos, [&](std::uint64_t key) {
      world.watchHopperItemSection(key, hopper);
    });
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

Aabb shulkerProgressDeltaAabb(float size, Direction direction,
                              float progressFrom, float progressTo,
                              Vec3 position) noexcept {
  return sim::shulkerProgressDeltaAabb(size, direction, progressFrom,
                                       progressTo, position);
}

void shulkerBoxDoNeighborUpdates(World &world, Pos pos,
                                 const BlockState &state) {
  world.updateNeighbourShapes(pos, state, 3, 512);
  world.updateNeighborsAt(pos, state.block());
}

bool entityIgnoresPistonPush(const Entity &entity) noexcept {
#ifdef TUFF_CARPET
  if (carpet::phases(entity))
    return true;
#endif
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

namespace detail {

bool tryEjectIntoExtraTargetsWorld(World &world, Pos /*pos*/,
                                   HopperBlockEntity &self, Pos targetPos,
                                   Direction /*fromDir*/) {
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
          pickRandomContainerEntityAt(world, targetPos, &self)) {
    if (containerEntity->isContainerFull())
      return false;
    for (int slot = 0; slot < self.containerSize(); ++slot) {
      const ItemStack &slotStack = self.getItem(slot);
      if (slotStack.empty())
        continue;
      const ItemStack original = slotStack;
      ItemStack single = self.removeItem(slot, 1);
      ItemStack remainder = containerEntity->addItemToContainer(world, single);
      if (remainder.empty()) {
        self.setChanged(world);
        return true;
      }
      self.setItem(slot, original);
    }
  }
  return false;
}

} // namespace detail

namespace {

template <class Traits>
std::optional<bool> pullExtra(World &world, typename Traits::HopperHandle &self,
                              Pos abovePos, const Aabb &box,
                              HopperBlockEntity *retryHopper) {
  if (auto storage = resolveStorageContainer(world, abovePos); storage.valid())
    return tryTakeFromStorage<Traits>(world, self, storage);

  auto *src = pickRandomContainerIn(world, box, retryHopper);
  if (!src)
    return std::nullopt;
  // An empty or incompatible source still blocks the upper item search.
  for (int slot = 0; slot < src->containerSize(); ++slot) {
    const ItemStack &stack = src->getContainerItem(slot);
    if (stack.empty())
      continue;
    const ItemStack original = stack;
    ItemStack single = src->removeContainerItem(slot, 1);
    if (single.empty())
      continue;
    if (sim::hopper_detail::receive<World, Traits>(
            world, self, std::move(single), Direction::Up).empty()) {
      src->setContainerChanged(world);
      Traits::setHopperChanged(world, self);
      return true;
    }
    src->setContainerItem(slot, original);
  }
  return false;
}

struct CartIntake : sim::ContainerWorldTraits<World> {
  using HopperHandle = MinecartHopper;

  static Pos hopperPos(const MinecartHopper &cart) {
    const auto &p = cart.position;
    return {static_cast<int>(std::floor(p.x)),
            static_cast<int>(std::floor(p.y + 0.5)),
            static_cast<int>(std::floor(p.z))};
  }
  static Aabb movingSuckBox(const MinecartHopper &cart) {
    const auto &p = cart.position;
    return sim::hopperSuckAabbWorldSim({0, 0, 0}).move(p.x - 0.5, p.y, p.z - 0.5);
  }
  static std::optional<bool> trySuckFromExtraTargets(World &world,
                                                     MinecartHopper &cart,
                                                     Pos abovePos) {
    const auto &p = cart.position;
    const double y = p.y + 0.5 + 1.0;
    return pullExtra<CartIntake>(world, cart, abovePos,
                                 {p.x - 0.5, y - 0.5, p.z - 0.5,
                                  p.x + 0.5, y + 0.5, p.z + 0.5}, nullptr);
  }
  static bool isContainerStillAt(const World &, Pos, const MinecartHopper &cart) {
    return cart.isAlive();
  }
  static const ItemStack &hopperGetItem(const MinecartHopper &cart, int slot) {
    return cart.getContainerItem(slot);
  }
  static ItemStack receiveItem(World &world, MinecartHopper &cart,
                               ItemStack stack) {
    if (!cart.isAlive())
      return stack;
    return cart.addItemToContainer(world, std::move(stack));
  }
  // addItemToContainer already notifies the destination on every insertion.
  static void setHopperChanged(World &, MinecartHopper &) {}
};

} // namespace

bool MinecartHopper::suckInItems(World &world) {
  // Even a full cart attempts a pull. Rejected transfers can notify comparators.
  if (sim::hopperSuckInItemsT<World, CartIntake>(world, *this))
    return true;
  bool consumed = false;
  CartIntake::forEachItemEntityInAabb(
      world, boundingBox().inflate(0.25, 0.0, 0.25), [&](ItemEntity &item) {
        consumed = sim::addItemFromItemStackT<World, CartIntake>(world, *this, item);
        return !consumed;
      });
  return consumed;
}

namespace detail {

std::optional<bool> trySuckFromExtraTargetsWorld(World &world,
                                                 HopperBlockEntity &self,
                                                 Pos abovePos) {
  return pullExtra<sim::ContainerWorldTraits<World>>(
      world, self, abovePos, containerCell(abovePos), &self);
}

} // namespace detail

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
  if (!stack.empty()) {
    if (type == BlockEntityType::Crafter && slot >= 0 && slot < 9) {
      auto *crafter = static_cast<CrafterBlockEntity *>(this);
      if (crafter->disabledSlots[static_cast<std::size_t>(slot)])
        crafter->disabledSlots[static_cast<std::size_t>(slot)] = false;
    }
  }
  sim::assignContainerSlot(items[static_cast<std::size_t>(slot)], stack,
                           maxStackSize(stack));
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
  auto result = sim::takeFromContainerSlot(items[static_cast<std::size_t>(slot)], amount);
  if (!result.empty())
    markMutated();
  return result;
}

ItemStack ContainerBlockEntity::removeItemNoUpdate(int slot) {
  if (slot < 0 || slot >= containerSize())
    return {};
  auto result = sim::takeContainerSlot(items[static_cast<std::size_t>(slot)]);
  if (!result.empty())
    markMutated();
  return result;
}

void ContainerBlockEntity::markMutated() {
  if (++modCount == 0)
    modCount = 1;
}

void ContainerBlockEntity::refreshSummary() const {
  if (cachedSummaryMod_ == modCount)
    return;
  const sim::ContainerSummary summary =
      sim::computeContainerSummary(items, maxStackSize());
  cachedOccupied_ = summary.occupied;
  cachedFullCount_ = summary.fullCount;
  cachedEmpty_ = summary.empty;
  cachedFull_ = summary.full;
  cachedSignal_ = summary.comparatorSignal;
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
    if (!sim::containerCanPlaceItemBasic(sim::ContainerKind::Furnace, slot,
                                         stack)) {
      return false;
    }
    if (slot == 1 && stack.is(Items::BUCKET))
      return !getItem(1).is(Items::BUCKET);
    return true;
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
    return sim::containerCanPlaceItemBasic(sim::ContainerKind::ShulkerBox, slot,
                                           stack);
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
  for (const auto &weak : watchers) {
    if (auto h = weak.lock(); h && !h->removed)
      h->wakeFromWatcher(world);
  }
}

void ContainerBlockEntity::invalidateWatchers(World &world) {
  // Detaching a hopper also unlinks it from this inventory.
  auto previous = std::move(watchers);
  watchers.clear();
  for (const auto &weak : previous) {
    if (auto h = weak.lock(); h && !h->removed) {
      h->wakeFromWatcher(world);
      h->detachSleepWatchers(world);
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
  return sim::dispenserGetRandomSlotHandleT<World,
                                            sim::ContainerWorldTraits<World>>(
      world, *this);
}

ItemStack DispenserBlockEntity::insertItem(World &world,
                                           const ItemStack &stack) {
  return sim::dispenserInsertItemHandleT<World,
                                           sim::ContainerWorldTraits<World>>(
      world, *this, stack);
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
    slot->sleepMode = ContainerSleepMode::Active;
    ++world.diagnostics().containerTickStats.wakeups;
  }
}

void HopperBlockEntity::wakeFromWatcher(World &world) {
  // Retained subscriptions must not cancel a one-tick cooldown skip.
  auto *slot = findActiveTickerSlot(world, pos);
  if (slot && slot->entity.get() == this &&
      slot->sleepMode == ContainerSleepMode::SleepIndefinite) {
    slot->sleepMode = ContainerSleepMode::Active;
    ++world.diagnostics().containerTickStats.wakeups;
  }
}

void HopperBlockEntity::detachSleepWatchers(World &world) {
  if (sleepLinks == SleepLinks::None)
    return;
  sleepLinks = SleepLinks::None;
  auto prune = [this](auto &list) {
    std::erase_if(list, [this](const std::weak_ptr<HopperBlockEntity> &weak) {
      auto h = weak.lock();
      return !h || h->removed || h.get() == this;
    });
  };
  for (const auto &weak : watchedContainers) {
    if (auto container = weak.lock())
      prune(container->watchers);
  }
  watchedContainers.clear();

  auto &tickers = world.blockEntityTickers();
  auto &byPos = tickers.hopperBlockWatchersByPos_;
  // The hopper may already have turned, so its old output can be on any side.
  for (Pos p : {pos, pos.relative(Direction::Up), pos.relative(Direction::Down),
                pos.relative(Direction::North), pos.relative(Direction::South),
                pos.relative(Direction::East), pos.relative(Direction::West)}) {
    if (auto it = byPos.find(p); it != byPos.end()) {
      prune(it->second);
      if (it->second.empty())
        byPos.erase(it);
    }
  }
  if (watchesItems) {
    auto &sections = tickers.hopperItemWatchersBySection_;
    forEachHopperItemSection(pos, [&](std::uint64_t key) {
      if (auto it = sections.find(key); it != sections.end()) {
        prune(it->second.hoppers);
        if (it->second.hoppers.empty())
          sections.erase(it);
      }
    });
    watchesItems = false;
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
  if (slot->sleepMode == ContainerSleepMode::SleepIndefinite)
    ++world.diagnostics().containerTickStats.wakeups;
  slot->sleepMode = ContainerSleepMode::SleepUntil;
  slot->wakeGameTime = world.gameTime() + 1;
}

// ---------------------------------------------------------------------------
// Classification & Construction
// ---------------------------------------------------------------------------
bool isAnyChestBlock(const BlockState &state) {
  return sim::isChestBlockState(state);
}

bool canChestsConnect(const World &world, const BlockState &a,
                      const BlockState &b) {
  return sim::ContainerWorldTraits<World>::canChestsConnect(world, a, b);
}

bool canChestsConnect(const BlockState &a, const BlockState &b) {
  return sim::canChestsConnectStates(a, b);
}

// ---------------------------------------------------------------------------
// World Lifecycle & Ticking
// ---------------------------------------------------------------------------
void ensureContainerBlockEntity(World &world, Pos pos,
                                const BlockState &state) {
  if (isContainerBlockEntityType(blockEntityTypeForBlock(state)))
    world.ensureBlockEntity(pos, state);
}

void dropContainerStack(World &world, Pos pos, ItemStack stack) {
  sim::ContainerWorldTraits<World>::dropItemStackScattered(world, pos,
                                                          std::move(stack));
}

void dropContainerContents(World &world, Pos pos,
                           ContainerBlockEntity &entity) {
  sim::dropContainerContentsT<World, sim::ContainerWorldTraits<World>>(
      world, pos, entity);
}

Aabb ShulkerBoxBlockEntity::getBoundingBox(
    const BlockState &state) const noexcept {
  const Direction facing = directionFromString(state.getView("facing", "up"));
  return shulkerProgressDeltaAabb(1.0f, facing, -1.0f,
                                  0.5f * getProgress(1.0f),
                                  Vec3{0.5, 0.0, 0.5});
}

void wakeHoppersForContainer(World &world, const Aabb &bounds,
                             const Aabb *previous) {
  // Reuse the exact input/output positions registered by attachSleepWatchers.
  // An entity can overlap a cell before its centre crosses the block boundary.
  const auto &byPos = world.blockEntityTickers().hopperBlockWatchersByPos_;
  if (byPos.empty())
    return;
  auto visit = [&](const Aabb &box, const Aabb *other) {
    for (int x = static_cast<int>(std::floor(box.minX)); x < box.maxX; ++x)
      for (int y = static_cast<int>(std::floor(box.minY)); y < box.maxY; ++y)
        for (int z = static_cast<int>(std::floor(box.minZ)); z < box.maxZ; ++z) {
          const Pos pos{x, y, z};
          if (other && other->intersects(pos))
            continue;
          auto it = byPos.find(pos);
          if (it == byPos.end() || hasBlockContainerAt(world, pos))
            continue;
          for (const auto &weak : it->second) {
            auto hopper = weak.lock();
            if (!hopper || hopper->removed)
              continue;
            if ((pos == hopper->pos.relative(Direction::Up) &&
                 !hopper->isInventoryFull()) ||
                (pos == hopper->pos.relative(hopper->facing) &&
                 !hopper->isEmpty()))
              hopper->wakeFromWatcher(world);
          }
        }
  };
  visit(bounds, previous);
  if (previous)
    visit(*previous, &bounds);
}

void tickSingleContainerSlot(World &world, ContainerTickerSlot &slot,
                             std::int64_t now) {
  auto &stats = world.diagnostics().containerTickStats;
  if (slot.removed || !slot.entity || slot.entity->removed)
    return;
  if (slot.sleepMode == ContainerSleepMode::SleepIndefinite) {
    ++stats.sleepingSkippedTicks;
    return;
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
    sim::tickBrewingStand(
        *stand, state, PotionBrewing::isBrewingFuel,
        [&] { stand->setChanged(world); },
        [&](ItemStack remainder) {
          world.spawnItemAt({pos.x + 0.5, pos.y + 0.5, pos.z + 0.5}, remainder);
        },
        [&] { world.levelEvent(LevelEvents::SOUND_BREWING_STAND_BREW, pos, 0); },
        [&](BlockState updated) { world.setBlock(pos, updated, 2); });
    return;
  }
  if (state.is(Blocks::FURNACE) || state.is(Blocks::BLAST_FURNACE) ||
      state.is(Blocks::SMOKER)) {
    if (blockEntityTypeForBlock(state) != slot.entity->type)
      return;
    auto furnace = blockEntityCast<AbstractFurnaceBlockEntity>(slot.entity);
    if (!furnace)
      return;
    sim::furnaceServerTickT<World, sim::ContainerWorldTraits<World>>(
        world, pos, state, *furnace);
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
  hopper->retryTransfer = false;
  const int prevCooldown = hopper->cooldownTime;
  const sim::HopperTickStatus tickStatus =
      sim::hopperPushItemsTickT<World, sim::ContainerWorldTraits<World>>(
          world, pos, state, *hopper, now);
  if (tickStatus == sim::HopperTickStatus::NoOp && !hopper->removed) {
    ++stats.cachedNoOpTransfers;
    const bool enabled = state.getView("enabled", "true") == "true";
    if (slot.sleepMode == ContainerSleepMode::Active &&
        !hopper->isOnCooldown() && !hopper->retryTransfer) {
      attachSleepWatchers(world, pos, hopper, enabled);
      hopper->sleepIndefinite(world);
    }
  }
  if (!hopper->removed && prevCooldown > 0 &&
      hopper->cooldownTime != prevCooldown &&
      world.observers().blockEntityMutationObserver) {
    world.observers().blockEntityMutationObserver(pos);
  }
}

bool sim::ContainerWorldTraits<World>::ejectItems(World &world, Pos pos,
                                                  HopperBlockEntity &self) {
  return sim::hopperEjectItemsT<World, sim::ContainerWorldTraits<World>>(
      world, pos, self);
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
  return sim::containerComparatorSignalT<World,
                                           sim::ContainerWorldTraits<World>>(
      world, pos, state);
}

int trappedChestSignal(const World &world, Pos pos) {
  return sim::trappedChestSignalT<World, sim::ContainerWorldTraits<World>>(
      world, pos);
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
  return sim::chestConnectedDir(state);
}

Pos chestConnectedBlockPos(Pos pos, const BlockState &state) {
  return sim::chestConnectedPos(pos, state);
}

BlockState chestPlacementState(World &world, Pos pos, const BlockState &base,
                               Direction playerHorizontal, Direction clickedFace,
                               bool sneaking) {
  return sim::chestPlacementStateT<World, sim::ContainerWorldTraits<World>>(
      world, pos, base, playerHorizontal, clickedFace, sneaking);
}

BlockState barrelPlacementState(const BlockState &base,
                                Direction primaryLookDir) {
  return sim::barrelPlacementStateT(base, primaryLookDir);
}

BlockState dispenserPlacementState(const BlockState &base,
                                   Direction primaryLookDir) {
  return sim::dispenserPlacementStateT(base, primaryLookDir);
}

BlockState hopperPlacementState(World &, Pos, const BlockState &base,
                                Direction clickedFace) {
  return sim::hopperPlacementStateT(base, clickedFace);
}

// ---------------------------------------------------------------------------
// BlockBehaviour Callbacks
// ---------------------------------------------------------------------------
void chestOnPlace(World &world, Pos pos, const BlockState &state,
                  const BlockState &oldState, bool movedByPiston) {
  sim::chestOnPlaceT<World, sim::ContainerWorldTraits<World>>(
      world, pos, state, oldState, movedByPiston);
}

void chestAffectRemoval(World &world, Pos pos, const BlockState &state,
                        bool movedByPiston) {
  sim::chestAffectRemovalT<World, sim::ContainerWorldTraits<World>>(
      world, pos, state, movedByPiston);
}

BlockState chestUpdateShape(World &world, Pos pos, const BlockState &state,
                            Direction direction, Pos neighborPos,
                            const BlockState &neighbor) {
  return sim::chestUpdateShapeT<World, sim::ContainerWorldTraits<World>>(
      world, pos, state, direction, neighborPos, neighbor);
}

void chestTick(World &world, Pos pos, const BlockState &state, Random &) {
  sim::chestTickT<World, sim::ContainerWorldTraits<World>>(world, pos, state);
}

void barrelOnPlace(World &world, Pos pos, const BlockState &state,
                   const BlockState &oldState, bool movedByPiston) {
  sim::barrelOnPlaceT<World, sim::ContainerWorldTraits<World>>(
      world, pos, state, oldState, movedByPiston);
}

void barrelAffectRemoval(World &world, Pos pos, const BlockState &state,
                         bool movedByPiston) {
  sim::barrelAffectRemovalT<World, sim::ContainerWorldTraits<World>>(
      world, pos, state, movedByPiston);
}

void barrelTick(World &world, Pos pos, const BlockState &state, Random &) {
  sim::barrelTickT<World, sim::ContainerWorldTraits<World>>(world, pos, state);
}

bool shulkerBoxCanOpen(World &world, Pos pos, const BlockState &state) {
  return sim::shulkerBoxCanOpenT<World, sim::ContainerWorldTraits<World>>(
      world, pos, state);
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
                       const BlockState &oldState, bool movedByPiston) {
  sim::shulkerBoxOnPlaceT<World, sim::ContainerWorldTraits<World>>(
      world, pos, state, oldState, movedByPiston);
}

void shulkerBoxAffectRemoval(World &world, Pos pos, const BlockState &state,
                             bool movedByPiston) {
  sim::shulkerBoxAffectRemovalT<World, sim::ContainerWorldTraits<World>>(
      world, pos, state, movedByPiston);
}

void dispenserOnPlace(World &world, Pos pos, const BlockState &state,
                      const BlockState &oldState, bool movedByPiston) {
  sim::dispenserOnPlaceT<World, sim::ContainerWorldTraits<World>>(
      world, pos, state, oldState, movedByPiston);
}

void dispenserAffectRemoval(World &world, Pos pos, const BlockState &state,
                            bool movedByPiston) {
  sim::dispenserAffectRemovalT<World, sim::ContainerWorldTraits<World>>(
      world, pos, state, movedByPiston);
}

void dispenserNeighborChanged(World &world, Pos pos, const BlockState &state,
                              const BlockRef &source, bool movedByPiston) {
  sim::dispenserNeighborChangedT<World, sim::ContainerWorldTraits<World>>(
      world, pos, state, source, movedByPiston);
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
  return sim::dispenseTntT<World, sim::ContainerWorldTraits<World>>(
      source.world, source.pos, source.facing, item, std::move(stack));
}

ItemStack dispenseFlintAndSteel(const DispenseSource &source, const Item &,
                                ItemStack stack) {
  return sim::dispenseFlintAndSteelT<World, sim::ContainerWorldTraits<World>>(
      source.world, source.pos, source.state, source.facing, std::move(stack));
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
  const bool grew = [&] {
#ifdef TUFF_CARPET
    // DispenseItemBehavior uses BoneMealItem.growCrop: a valid coral target
    // consumes one meal even on a failed success roll or failed placement.
    const Block &block = targetState.block();
    if (aquatic_sim::isCoralPlantBlock(block) ||
        aquatic_sim::isLiveCoralFan(block)) {
      if (!block.isValidBonemealTarget(source.world, target, targetState))
        return false;
      if (block.isBonemealSuccess(source.world, source.world.random, target,
                                  targetState))
        (void)block.performBonemeal(source.world, target, targetState);
      return true;
    }
#endif
    return targetState.block().performBonemeal(source.world, target, targetState) ||
           growWaterPlant(source.world, target, std::nullopt);
  }();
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
  return sim::dispenseFluidBucketT<World, sim::ContainerWorldTraits<World>>(
      source.world, source.pos, source.facing, source.entity, item,
      std::move(stack), fluid);
}

ItemStack dispenseEmptyBucket(const DispenseSource &source, const Item &item,
                              ItemStack stack) {
  return sim::dispenseEmptyBucketT<World, sim::ContainerWorldTraits<World>>(
      source.world, source.pos, source.facing, source.entity, item,
      std::move(stack));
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
  return sim::dispenseMinecartT<World, sim::ContainerWorldTraits<World>>(
      source.world, source.pos, source.facing, item, std::move(stack));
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
    if (const nbt::Tag *extra = stack.components->getExtra(key))
      return extra;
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
  if (stack.components) {
    if (const auto cn = stack.components->customNamePlain())
      entity->setCustomName(cn);
  }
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
  // ProjectileDispenseBehavior calls spawnProjectileUsingShoot after
  // FireChargeItem.asProjectile. Keep the constructor's level RNG draws,
  // then replace its initial velocity using the projectile's own spread.
  fireball->shoot(source.world, step.x, step.y, step.z, 1.0f, 6.6666665f);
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
      PotionContentsData pc;
      pc.potionId = "minecraft:water";
      comp.set<ComponentId::PotionContents>(std::move(pc));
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
  return sim::dispenseShulkerBoxT<World, sim::ContainerWorldTraits<World>>(
      source.world, source.pos, source.state, source.facing, item,
      std::move(stack));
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
  const auto *pc = stack.components
                       ? stack.components->get<ComponentId::PotionContents>()
                       : nullptr;
  if (!pc || pc->potionId != "minecraft:water")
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

#ifdef TUFF_CARPET
// Match the Java class hierarchy, not all states with a facing property.
void rotateCactusTarget(World &world, Pos pos, Direction source) {
  const BlockState state = world.getBlock(pos);
  const Block &block = state.block();
  if (block.isBed())
    return;

  const Direction face = static_cast<Direction>(facingOf(state));
  const bool piston = state.is(Blocks::PISTON) || state.is(Blocks::STICKY_PISTON);
  auto rotate = [&](Direction next) {
    world.setBlock(pos, state.with("facing", directionName(next)), 3);
  };
  if (piston || state.is(Blocks::PISTON_HEAD) || state.is(Blocks::OBSERVER) ||
      state.is(Blocks::END_ROD) || state.nameView().ends_with("lightning_rod") ||
      state.is(Blocks::DISPENSER) || state.is(Blocks::DROPPER)) {
    if (piston && (extendedOf(state) ||
                   (piston_core::detail::poweredT(world, pos, face) &&
                    PistonStructureResolver(world, pos, face, true).resolve())))
      return;
    rotate(carpet::dispenserRotation(source, face));
  } else if (block.isButton() || block.isTrapdoor() || block.isFenceGate() ||
             state.is(Blocks::GRINDSTONE) || state.is(Blocks::LEVER) ||
             state.is(Blocks::REPEATER) || state.is(Blocks::COMPARATOR) ||
             state.is(Blocks::CARVED_PUMPKIN) || state.is(Blocks::JACK_O_LANTERN) ||
             state.is(Blocks::COCOA) || state.is(Blocks::DRIED_GHAST) ||
             state.is(Blocks::BIG_DRIPLEAF) || state.is(Blocks::BIG_DRIPLEAF_STEM) ||
             state.is(Blocks::LOOM) || state.nameView().ends_with("_glazed_terracotta")) {
    rotate(carpet::dispenserRotation(
        source == Direction::Down ? Direction::Down : Direction::Up, face));
  } else if (state.is(Blocks::HOPPER) && face != Direction::Down) {
    rotate(carpet::dispenserRotation(Direction::Up, face));
  }
  // Carpet also updates unsupported blocks and downward hoppers.
  world.neighborChanged(pos, block);
}

ItemStack dispenseRotator(const DispenseSource &source, const Item &,
                          ItemStack stack) {
  rotateCactusTarget(source.world, source.pos.relative(source.facing), source.facing);
  emitDispenseEvents(source.world, source.pos, source.facing,
                     LevelEvents::SOUND_DISPENSER_DISPENSE);
  return stack;
}
#endif

struct DispenserRegistry {
  std::vector<DispenseItemBehaviorFn> byItemId;

  void registerBehavior(const Item &item, DispenseItemBehaviorFn fn) {
    const std::size_t idx = static_cast<std::size_t>(item.id());
    if (idx >= byItemId.size())
      byItemId.resize(idx + 1, nullptr);
    byItemId[idx] = fn;
  }

  DispenseItemBehaviorFn find(const Item *item) const noexcept {
#ifdef TUFF_CARPET
    if (item == &Items::CACTUS && carpet::rotatorBlock)
      return &dispenseRotator;
#endif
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

} // namespace

namespace detail {

bool isPortalPlacementAtWorld(World &world, Pos pos,
                              Direction forwardDirection) {
  return isPortalPlacementAt(world, pos, forwardDirection);
}

void onShulkerBoxDispensedWorld(World &world, Pos /*pos*/,
                                const BlockState &state, Pos target,
                                const BlockState &placed,
                                const ItemStack &stack) {
  BlockState current = world.getBlock(target);
  if (current.sameBlock(placed)) {
    const BlockState modified = applyBlockStateComponent(current, stack);
    if (modified != current) {
      world.setBlock(target, modified, 2);
      current = modified;
    }
    applyTypedBlockEntityData(world, target, current, stack,
                              /*allowOpOnly=*/false);
    if (auto be = world.getBlockEntity(target)) {
      applyItemComponentsToBlockEntity(*be, stack);
      if (auto *shulker = blockEntityCast<ContainerBlockEntity>(be.get())) {
        shulker->setChanged(world);
      }
    }
  }
  world.gameEvent(GameEventId::BlockPlace, target, GameEventContext::of(state));
}

bool spawnDispensedMinecartWorld(World &world, Vec3 cartPos, const Item &item,
                                 const ItemStack &stack) {
  auto cart = createEntityById(world, item.spawnEntityType(), cartPos);
  if (!cart)
    return false;
  cart = configureDispenserSpawnedEntity(world, std::move(cart), stack);
  world.addEntity(std::move(cart));
  return true;
}

std::optional<bool> tryDropperInsertExtraWorld(World &world, Pos targetPos,
                                                 Direction /*facing*/,
                                                 const ItemStack &single) {
  if (StorageContainerAdapter storage =
          resolveStorageContainer(world, targetPos);
      storage.valid()) {
    return insertSingleIntoStorage(world, storage, single);
  }
  if (ContainerEntity *containerEntity =
          pickRandomContainerEntityAt(world, targetPos)) {
    ItemStack remainder = containerEntity->addItemToContainer(world, single);
    return remainder.empty();
  }
  return std::nullopt;
}

std::optional<ItemStack> tryHostCustomDispenseWorld(
    World &world, Pos pos, const BlockState &state, Direction facing,
    DispenserBlockEntity &entity, int slot, const Item &item,
    const ItemStack &stack) {
  const DispenseItemBehaviorFn behavior =
      resolveStackDispenseBehavior(item, stack);
  if (behavior == &defaultDispenseItemBehavior)
    return std::nullopt;
  const DispenseSource source{world, pos, state, facing, entity, slot};
  return behavior(source, item, stack);
}

std::optional<sim::SimCraftingMatch>
#ifdef TUFF_PLUGIN_LOADER
matchCrafterRecipeWorld(World &world, Pos pos, CrafterBlockEntity &crafter,
                        plugin::Production *craft) {
#else
matchCrafterRecipeWorld(World &world, Pos, CrafterBlockEntity &crafter) {
#endif
  auto match = world.recipes().matchCrafter(crafter.items, world);
  if (!match || match->result.empty())
    return std::nullopt;
  sim::SimCraftingMatch out;
  out.result = match->result;
#ifdef TUFF_PLUGIN_LOADER
  if (craft && !craft->allow(world, nullptr, TP_CRAFT, pos, out.result.id(),
                             match->recipeId, 0, out.result.count, out.result.count))
    return std::nullopt;
#endif
  applyMapPostProcessing(world, out.result);
  out.remainders =
      RecipeRegistry::remainingItemsForCrafting(crafter.items, *match);
  return out;
}

std::optional<ItemStack>
tryCrafterInsertExtraWorld(World &world, Pos targetPos,
                           const ItemStack &remaining) {
  if (StorageContainerAdapter storage =
          resolveStorageContainer(world, targetPos);
      storage.valid()) {
    return insertStackIntoStorage(world, storage, remaining);
  }
  if (ContainerEntity *containerEntity =
          pickRandomContainerEntityAt(world, targetPos)) {
    return containerEntity->addItemToContainer(world, remaining);
  }
  return std::nullopt;
}

std::optional<sim::SimSmeltingMatch>
matchFurnaceRecipeWorld(AbstractFurnaceBlockEntity &furnace,
                        const ItemStack &ingredient) {
  const CookingRecipe *recipe =
      matchFurnaceCookingRecipe(furnace, ingredient);
  if (!recipe)
    return std::nullopt;
  return sim::SimSmeltingMatch{recipe->result, recipe->cookingTime,
                               recipe->id};
}

} // namespace detail

ItemStack defaultDispenseItemBehavior(const DispenseSource &source,
                                      const Item &, ItemStack stack) {
  return sim::defaultDispenseItemBehaviorT<World,
                                           sim::ContainerWorldTraits<World>>(
      source.world, source.pos, source.facing, std::move(stack));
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
  sim::dispenserTickT<World, sim::ContainerWorldTraits<World>>(world, pos,
                                                               state);
}

void dropperTick(World &world, Pos pos, const BlockState &state, Random &) {
  sim::dropperTickT<World, sim::ContainerWorldTraits<World>>(world, pos, state);
}

BlockState crafterPlacementState(World &world, Pos pos, const BlockState &base,
                                 Direction primaryLookDir,
                                 Direction playerHorizontal) {
  return sim::crafterPlacementStateT<World, sim::ContainerWorldTraits<World>>(
      world, pos, base, primaryLookDir, playerHorizontal);
}

void crafterOnPlace(World &world, Pos pos, const BlockState &state,
                    const BlockState &oldState, bool movedByPiston) {
  sim::crafterOnPlaceT<World, sim::ContainerWorldTraits<World>>(
      world, pos, state, oldState, movedByPiston);
}

void crafterSetPlacedBy(World &world, Pos pos, const BlockState &state) {
  sim::crafterSetPlacedByT<World, sim::ContainerWorldTraits<World>>(world, pos,
                                                                    state);
}

void crafterAffectRemoval(World &world, Pos pos, const BlockState &state,
                          bool movedByPiston) {
  sim::crafterAffectRemovalT<World, sim::ContainerWorldTraits<World>>(
      world, pos, state, movedByPiston);
}

void crafterNeighborChanged(World &world, Pos pos, const BlockState &state,
                            const BlockRef &source, bool movedByPiston) {
  sim::crafterNeighborChangedT<World, sim::ContainerWorldTraits<World>>(
      world, pos, state, source, movedByPiston);
}

void crafterTick(World &world, Pos pos, const BlockState &state, Random &) {
  sim::crafterTickT<World, sim::ContainerWorldTraits<World>>(world, pos, state);
}

void crafterServerTick(World &world, Pos pos, const BlockState &state,
                       BlockEntity &be) {
  sim::crafterServerTickT<World, sim::ContainerWorldTraits<World>>(
      world, pos, state, static_cast<CrafterBlockEntity &>(be));
}

void hopperOnPlace(World &world, Pos pos, const BlockState &state,
                   const BlockState &oldState, bool movedByPiston) {
  sim::hopperOnPlaceT<World, sim::ContainerWorldTraits<World>>(
      world, pos, state, oldState, movedByPiston);
}

void hopperAffectRemoval(World &world, Pos pos, const BlockState &state,
                         bool movedByPiston) {
  sim::hopperAffectRemovalT<World, sim::ContainerWorldTraits<World>>(
      world, pos, state, movedByPiston);
}

void hopperNeighborChanged(World &world, Pos pos, const BlockState &state,
                           const BlockRef &source, bool movedByPiston) {
  sim::hopperNeighborChangedT<World, sim::ContainerWorldTraits<World>>(
      world, pos, state, source, movedByPiston);
}

void hopperEntityInside(World &world, Pos pos, const BlockState &state,
                        Entity &entity) {
  sim::hopperEntityInsideT<World, sim::ContainerWorldTraits<World>>(
      world, pos, state, entity);
}

void composterOnPlace(World &world, Pos pos, const BlockState &state,
                      const BlockState &oldState, bool movedByPiston) {
  sim::composterOnPlaceT<World, sim::ContainerWorldTraits<World>>(
      world, pos, state, oldState, movedByPiston);
}

void composterTick(World &world, Pos pos, const BlockState &state, Random &) {
  sim::composterTickT<World, sim::ContainerWorldTraits<World>>(world, pos,
                                                               state);
}

bool isCompostableItem(std::string_view itemId) {
  return sim::isCompostableItemId(itemId);
}

float composterChance(std::string_view itemId) {
  return sim::composterChanceForItem(itemId);
}

void brewingStandOnPlace(World &world, Pos pos, const BlockState &state,
                         const BlockState &oldState, bool movedByPiston) {
  sim::brewingStandOnPlaceT<World, sim::ContainerWorldTraits<World>>(
      world, pos, state, oldState, movedByPiston);
}

void brewingStandAffectRemoval(World &world, Pos pos, const BlockState &state,
                               bool movedByPiston) {
  sim::brewingStandAffectRemovalT<World, sim::ContainerWorldTraits<World>>(
      world, pos, state, movedByPiston);
}

void furnaceOnPlace(World &world, Pos pos, const BlockState &state,
                    const BlockState &oldState, bool movedByPiston) {
  sim::furnaceOnPlaceT<World, sim::ContainerWorldTraits<World>>(
      world, pos, state, oldState, movedByPiston);
}

void furnaceAffectRemoval(World &world, Pos pos, const BlockState &state,
                          bool movedByPiston) {
  sim::furnaceAffectRemovalT<World, sim::ContainerWorldTraits<World>>(
      world, pos, state, movedByPiston);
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
