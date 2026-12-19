#include "tuff/world/entity/item/falling_block.hpp"
#include "tuff/world/entity/mob/creaking.hpp"
#include "tuff/world/entity/mob/golems.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/block/entity/containers.hpp"

#include "tuff/commands/builtin_commands.hpp"
#include "tuff/commands/command.hpp"
#include "tuff/commands/command_arguments.hpp"
#include "tuff/core/json.hpp"
#include "tuff/core/codec.hpp"
#include "tuff/core/shapes.hpp"
#include "tuff/world/block/block_drops.hpp"
#include "tuff/world/block/block_nbt_codec.hpp"
#include "tuff/world/block/block_tags.hpp"
#include "tuff/world/block/block_transform.hpp"
#include "tuff/world/block/redstone.hpp"
#include "tuff/world/chunk/data_fixer.hpp"
#include "tuff/world/entity/decoration/display_entities.hpp"
#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/mob_base.hpp"
#include "tuff/world/entity/mob/bee.hpp"
#include "tuff/world/entity/mob/illagers.hpp"
#include "tuff/world/entity/mob/piglin.hpp"
#include "tuff/world/entity/mob/villager.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectile/projectile.hpp"
#include "tuff/world/fluid/fluid.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_nbt_codec.hpp"
#include "tuff/world/item/item_tags.hpp"
#include "tuff/world/item/item_use.hpp"
#include "tuff/world/item/recipe.hpp"
#include "tuff/world/level/block_entity_tickers.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "tuff/world/level/spawning/natural_spawner.hpp"
#include "tuff/world/level/spawning/spawn_placement.hpp"
#include "tuff/world/chunk/heightmap.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_observers.hpp"
#include "tuff/world/levelgen/jigsaw.hpp"
#include "tuff/world/levelgen/noise_router.hpp"
#include "tuff/world/loot/loot_context.hpp"
#include "tuff/world/loot/loot_table.hpp"
#include "tuff/world/loot/loot_table_registry.hpp"
#include "tuff/world/scores/scoreboard.hpp"
#include "storage_entities_detail.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <map>
#include <mutex>
#include <numbers>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace tuff {
using namespace storage_detail;

// ===========================================================================
// create 工厂
// ===========================================================================
namespace storage_detail {

template <class T>
std::shared_ptr<BlockEntity> createStorage(Pos pos, const BlockState &state) {
  auto be = std::make_shared<T>(pos, state);
  be->cachedState = state;
  return be;
}

std::shared_ptr<BlockEntity> createSign(Pos pos, const BlockState &state) {
  auto be = std::make_shared<SignBlockEntity>(BlockEntityType::Sign, pos, state);
  be->cachedState = state;
  return be;
}

std::shared_ptr<BlockEntity> createHangingSign(Pos pos,
                                               const BlockState &state) {
  auto be =
      std::make_shared<SignBlockEntity>(BlockEntityType::HangingSign, pos, state);
  be->cachedState = state;
  return be;
}

std::shared_ptr<BlockEntity> createBanner(Pos pos, const BlockState &state) {
  return createStorage<BannerBlockEntity>(pos, state);
}
std::shared_ptr<BlockEntity> createSkull(Pos pos, const BlockState &state) {
  return createStorage<SkullBlockEntity>(pos, state);
}
std::shared_ptr<BlockEntity> createBed(Pos pos, const BlockState &state) {
  return createStorage<BedBlockEntity>(pos, state);
}
std::shared_ptr<BlockEntity> createCampfire(Pos pos, const BlockState &state) {
  return createStorage<CampfireBlockEntity>(pos, state);
}
std::shared_ptr<BlockEntity> createBeehive(Pos pos, const BlockState &state) {
  return createStorage<BeehiveBlockEntity>(pos, state);
}
std::shared_ptr<BlockEntity> createLectern(Pos pos, const BlockState &state) {
  return createStorage<LecternBlockEntity>(pos, state);
}
std::shared_ptr<BlockEntity> createJukebox(Pos pos, const BlockState &state) {
  return createStorage<JukeboxBlockEntity>(pos, state);
}
std::shared_ptr<BlockEntity> createDecoratedPot(Pos pos,
                                                const BlockState &state) {
  return createStorage<DecoratedPotBlockEntity>(pos, state);
}
std::shared_ptr<BlockEntity> createChiseledBookshelf(Pos pos,
                                                     const BlockState &state) {
  return createStorage<ChiseledBookShelfBlockEntity>(pos, state);
}
std::shared_ptr<BlockEntity> createShelf(Pos pos, const BlockState &state) {
  return createStorage<ShelfBlockEntity>(pos, state);
}
std::shared_ptr<BlockEntity> createBrushable(Pos pos, const BlockState &state) {
  return createStorage<BrushableBlockEntity>(pos, state);
}
std::shared_ptr<BlockEntity> createCopperGolemStatue(Pos pos,
                                                     const BlockState &state) {
  return createStorage<CopperGolemStatueBlockEntity>(pos, state);
}
std::shared_ptr<BlockEntity> createBell(Pos pos, const BlockState &state) {
  return createStorage<BellBlockEntity>(pos, state);
}
std::shared_ptr<BlockEntity> createEnderChest(Pos pos,
                                              const BlockState &state) {
  return createStorage<EnderChestBlockEntity>(pos, state);
}
std::shared_ptr<BlockEntity> createEndGateway(Pos pos,
                                              const BlockState &state) {
  return createStorage<EndGatewayBlockEntity>(pos, state);
}
std::shared_ptr<BlockEntity> createDaylightDetector(Pos pos,
                                                    const BlockState &state) {
  return createStorage<DaylightDetectorBlockEntity>(pos, state);
}
std::shared_ptr<BlockEntity> createEnchantingTable(Pos pos,
                                                   const BlockState &state) {
  return createStorage<EnchantingTableBlockEntity>(pos, state);
}

std::shared_ptr<BlockEntity> createBeacon(Pos pos, const BlockState &state) {
  auto beacon = createStorage<BeaconBlockEntity>(pos, state);
  // 对应 `setLevel`：`lastCheckY = level.getMinY() - 1`。这里没有 World 可读，
  // 首次 tick 时再按运行时 `minY` 初始化（`checkInitialized`）。
  return beacon;
}

std::shared_ptr<BlockEntity> createSpawner(Pos pos, const BlockState &state) {
  return createStorage<SpawnerBlockEntity>(pos, state);
}

std::shared_ptr<BlockEntity> createCreakingHeart(Pos pos,
                                                 const BlockState &state) {
  return createStorage<CreakingHeartBlockEntity>(pos, state);
}

std::shared_ptr<BlockEntity> createConduit(Pos pos, const BlockState &state) {
  return createStorage<ConduitBlockEntity>(pos, state);
}

std::shared_ptr<BlockEntity> createTrialSpawner(Pos pos,
                                                const BlockState &state) {
  return createStorage<TrialSpawnerBlockEntity>(pos, state);
}
std::shared_ptr<BlockEntity> createEndPortal(Pos pos, const BlockState &state) {
  return createStorage<EndPortalBlockEntity>(pos, state);
}

// ===========================================================================
// preRemoveSideEffects
//
// 对应 26.1 `BlockBehaviour.BlockStateBase` 在 `LevelChunk.setBlockState` 里
// 对「方块类型改变且 `(flags & 256) == 0`」调用的 `BlockEntity.preRemoveSideEffects`。
// ===========================================================================

// 基类默认实现：容器掉落内容物；非容器什么都不做。
// `SignBlockEntity` / `BannerBlockEntity` / `SkullBlockEntity` / `BedBlockEntity` /
// `BeehiveBlockEntity` / `CopperGolemStatueBlockEntity` 都没有覆写 → 保持空实现。
void signPreRemove(World &, Pos, const BlockState &, BlockEntity &, bool) {}
void bannerPreRemove(World &, Pos, const BlockState &, BlockEntity &, bool) {}
void skullPreRemove(World &, Pos, const BlockState &, BlockEntity &, bool) {}
void bedPreRemove(World &, Pos, const BlockState &, BlockEntity &, bool) {}
void beehivePreRemove(World &, Pos, const BlockState &, BlockEntity &, bool) {}
void copperGolemStatuePreRemove(World &, Pos, const BlockState &, BlockEntity &,
                                bool) {}
void bellPreRemove(World &, Pos, const BlockState &, BlockEntity &, bool) {}

// `CampfireBlockEntity.preRemoveSideEffects`：
//   Containers.dropContents(level, pos, getItems());
void campfirePreRemove(World &world, Pos pos, const BlockState &,
                       BlockEntity &be, bool dropItems) {
  auto &campfire = static_cast<CampfireBlockEntity &>(be);
  for (ItemStack &stack : campfire.items) {
    if (stack.empty())
      continue;
    // dropItems == false 对应 `LevelChunk.setBlockState` 的 `UPDATE_SUPPRESS_DROPS`：
    // 物品被静默销毁，不产生物品实体（与原版 Containers 只在非抑制路径被调用一致）。
    if (dropItems)
      world.spawnItem(pos, stack);
    stack = {};
  }
}

void jukeboxApplyItemChange(World &world, Pos pos, const BlockState &state,
                            JukeboxBlockEntity &jukebox, ItemStack newItem,
                            bool forRemoval = false);

// `JukeboxBlockEntity.preRemoveSideEffects` + `setRemoved`：
// `popOutTheItem()` 经 `setTheItem(EMPTY)` 触发 `notifyItemChangedInJukebox` 与停播，
// 再掉落唱片；`setRemoved()` 无条件派发 `JUKEBOX_STOP_PLAY` 与 1011。
void jukeboxPreRemove(World &world, Pos pos, const BlockState &state,
                      BlockEntity &be, bool dropItems) {
  auto &jukebox = static_cast<JukeboxBlockEntity &>(be);
  const ItemStack popped = jukebox.item;
  if (dropItems && !popped.empty()) {
    jukeboxApplyItemChange(world, pos, state, jukebox, ItemStack{},
                           /*forRemoval=*/true);
    const Vec3 dropPos{pos.x + 0.5, pos.y + 1.01, pos.z + 0.5};
    world.spawnItemAt(dropPos, popped);
  } else {
    jukebox.item = {};
    jukebox.stopSong();
  }
  // 对应 `JukeboxBlockEntity.setRemoved`：无论先前是否仍在播放，均无条件发出停播事件。
  world.gameEvent(GameEventId::JukeboxStopPlay, pos,
                  GameEventContext::of(state));
  world.levelEvent(LevelEvents::SOUND_STOP_JUKEBOX_SONG, pos, 0);
}

// `LecternBlockEntity.preRemoveSideEffects`：有书时把书从 y+1 处按朝向偏移抛出。
void lecternPreRemove(World &world, Pos pos, const BlockState &state,
                      BlockEntity &be, bool dropItems) {
  auto &lectern = static_cast<LecternBlockEntity &>(be);
  if (!dropItems) {
    lectern.book = {};
    lectern.page = 0;
    return;
  }
  if (state.hasProperty("has_book") && propertyValue(state, PropertyKind::HasBook, 0) == 0)
    return;
  if (lectern.book.empty())
    return;
  const Direction direction = directionOf(state, Direction::North);
  const Pos step = Pos{0, 0, 0}.relative(direction);
  const float xo = 0.25f * static_cast<float>(step.x);
  const float zo = 0.25f * static_cast<float>(step.z);
  const Vec3 dropPos{pos.x + 0.5 + xo, pos.y + 1.0, pos.z + 0.5 + zo};
  world.spawnItemAt(dropPos, lectern.book);
  lectern.book = {};
  lectern.page = 0;
}

// `DecoratedPotBlockEntity` 没有覆写 `preRemoveSideEffects`；它实现的是
// `BlockContainerSingleItem`（`Container`），因此走**基类默认实现**：
//   `if (this instanceof Container container) Containers.dropContents(level, pos, container);
void decoratedPotPreRemove(World &world, Pos pos, const BlockState &,
                           BlockEntity &be, bool dropItems) {
  auto &pot = static_cast<DecoratedPotBlockEntity &>(be);
  if (!dropItems) {
    pot.lootTable.reset();
    pot.lootTableSeed = 0;
    pot.item = {};
    return;
  }
  unpackDecoratedPotLoot(world, pos, pot);
  if (pot.item.empty())
    return;
  world.spawnItem(pos, pot.item);
  pot.item = {};
}

// `ChiseledBookShelfBlockEntity` 实现 ListBackedContainer → 基类默认实现掉落 6 格。
void chiseledBookshelfPreRemove(World &world, Pos pos, const BlockState &,
                                BlockEntity &be, bool dropItems) {
  auto &shelf = static_cast<ChiseledBookShelfBlockEntity &>(be);
  for (ItemStack &stack : shelf.items) {
    if (stack.empty())
      continue;
    if (dropItems)
      world.spawnItem(pos, stack);
    stack = {};
  }
}

// `ShelfBlockEntity` 实现 ListBackedContainer → 基类默认实现掉落 3 格。
void shelfPreRemove(World &world, Pos pos, const BlockState &, BlockEntity &be,
                    bool dropItems) {
  auto &shelf = static_cast<ShelfBlockEntity &>(be);
  for (ItemStack &stack : shelf.items) {
    if (stack.empty())
      continue;
    if (dropItems)
      world.spawnItem(pos, stack);
    stack = {};
  }
}

// `BrushableBlockEntity` 不是 Container（`item` 只是被刷出来的战利品），
// 原版**没有**覆写 `preRemoveSideEffects` → 丢弃内容物而不是掉落。
// 这条与「刷完才掉落」的语义一致：未刷出的物品不该被玩家用镐子薅走。
void brushablePreRemove(World &, Pos, const BlockState &, BlockEntity &be, bool) {
  auto &brushable = static_cast<BrushableBlockEntity &>(be);
  brushable.item = {};
}

// ===========================================================================
// analogOutput
// ===========================================================================
// `LecternBlock.getAnalogOutputSignal`：只在 `HAS_BOOK` 时问 BE。
int lecternAnalogOutput(World &world, Pos pos, const BlockState &state,
                        const BlockEntity &) {
  if (state.hasProperty("has_book") &&
      propertyValue(state, PropertyKind::HasBook, 0) == 0)
    return 0;
  auto lectern = lecternEntityAt(world, pos);
  return lectern ? lectern->getRedstoneSignal() : 0;
}

// `JukeboxBlock.getAnalogOutputSignal`
int jukeboxAnalogOutput(World &world, Pos pos, const BlockState &,
                        const BlockEntity &) {
  auto jukebox = jukeboxEntityAt(world, pos);
  return jukebox ? jukebox->getComparatorOutput() : 0;
}

// `ChiseledBookShelfBlock.getAnalogOutputSignal`：`getLastInteractedSlot() + 1`
int chiseledBookshelfAnalogOutput(World &world, Pos pos, const BlockState &,
                                  const BlockEntity &) {
  auto shelf = chiseledBookshelfEntityAt(world, pos);
  return shelf ? shelf->getRedstoneSignal() : 0;
}

// `DecoratedPotBlock.getAnalogOutputSignal`：`getRedstoneSignalFromBlockEntity`
int decoratedPotAnalogOutput(World &world, Pos pos, const BlockState &,
                             const BlockEntity &) {
  auto pot = decoratedPotEntityAt(world, pos);
  if (!pot)
    return 0;
  unpackDecoratedPotLoot(world, pos, *pot);
  return pot->comparatorSignal();
}

int beehiveAnalogOutput(World &, Pos, const BlockState &state,
                        const BlockEntity &) {
  return propertyValue(state, PropertyKind::HoneyLevel, 0);
}

// ===========================================================================
// 方块实体刻
// ===========================================================================
// `CampfireBlock.getTicker`（服务端分支）：
//   点燃 → `CampfireBlockEntity.cookTick`
//   熄灭 → `CampfireBlockEntity.cooldownTick`
void campfireTickServer(World &world, Pos pos, const BlockState &state,
                        BlockEntity &be) {
  auto &campfire = static_cast<CampfireBlockEntity &>(be);
  if (litOf(state)) {
    (void)campfire.cookTick(world, pos, state);
    return;
  }
  if (campfire.cooldownTick())
    storageSetChanged(world, pos, BlockEntityType::Campfire);
}

void beehiveTickServer(World &world, Pos pos, const BlockState &state,
                       BlockEntity &be) {
  auto &hive = static_cast<BeehiveBlockEntity &>(be);
  bool changed = false;
  for (auto it = hive.bees.begin(); it != hive.bees.end();) {
    nbt::Tag &occ = *it;
    if (!occ.isCompound()) {
      it = hive.bees.erase(it);
      changed = true;
      continue;
    }
    int ticksInHive =
        static_cast<int>(nbt_util::getInt(occ, "ticks_in_hive").value_or(0));
    const int minTicksInHive = static_cast<int>(
        nbt_util::getInt(occ, "min_ticks_in_hive").value_or(600));
    // 对应 `BeehiveBlockEntity.BeeData.tick()`（BeehiveBlockEntity.java:347-349）：
    // `return this.ticksInHive++ > this.occupant.minTicksInHive;`
    const bool readyToRelease = ticksInHive++ > minTicksInHive;
    nbt_util::putTag(occ, "ticks_in_hive", nbt_util::intTag(3, ticksInHive));
    if (readyToRelease) {
      const nbt::Tag *entityData = occ.get("entity_data");
      const bool hasNectar =
          entityData && nbt_util::getBool(*entityData, "HasNectar").value_or(false);
      const BeeReleaseStatus releaseStatus =
          hasNectar ? BeeReleaseStatus::HoneyDelivered
                    : BeeReleaseStatus::BeeReleased;
      // 对应 `BeehiveBlockEntity.tickOccupants`：循环内始终传递刻初捕获的 `state`。
      if (hive.releaseOccupant(world, pos, state, occ, releaseStatus)) {
        changed = true;
        it = hive.bees.erase(it);
        continue;
      }
    }
    ++it;
  }
  if (changed)
    storageSetChanged(world, pos, BlockEntityType::Beehive);
  if (!hive.bees.empty() && world.random.nextDouble() < 0.005) {
    world.playSound(
        "minecraft:block.beehive.work", SoundSource::Blocks,
        Vec3{pos.x + 0.5, static_cast<double>(pos.y), pos.z + 0.5}, 1.0f,
        1.0f);
  }
}

// `JukeboxBlock.getTicker`：只在 `HAS_RECORD` 时注册；`JukeboxBlockEntity.tick`
// 推进 `JukeboxSongPlayer`。
void jukeboxTickServer(World &world, Pos pos, const BlockState &state,
                       BlockEntity &be) {
  auto &jukebox = static_cast<JukeboxBlockEntity &>(be);
  if (propertyValue(state, PropertyKind::HasRecord, 0) == 0)
    return;
  if (!jukebox.isPlaying())
    return;
  const std::int64_t tickBefore = jukebox.ticksSinceSongStarted;
  if (jukebox.tickSong()) {
    world.gameEvent(GameEventId::JukeboxStopPlay, pos,
                    GameEventContext::of(state));
    world.levelEvent(LevelEvents::SOUND_STOP_JUKEBOX_SONG, pos, 0);
    world.updateNeighborsAt(pos, BlockRef(state.block()));
    storageSetChanged(world, pos, BlockEntityType::Jukebox);
  } else if (tickBefore % 20 == 0) {
    world.gameEvent(GameEventId::JukeboxPlay, pos, GameEventContext::of(state));
    const std::uint64_t hash =
        static_cast<std::uint64_t>(static_cast<std::uint32_t>(pos.x)) *
            0x9E3779B97F4A7C15ULL ^
        static_cast<std::uint64_t>(static_cast<std::uint32_t>(pos.z)) *
            0xBF58476D1CE4E5B9ULL ^
        static_cast<std::uint64_t>(tickBefore);
    const float randomColor = static_cast<float>((hash >> 32) & 3ULL) / 24.0f;
    world.sendParticles("minecraft:note",
                        Vec3{pos.x + 0.5, pos.y + 1.2, pos.z + 0.5}, 0,
                        Vec3{static_cast<double>(randomColor), 0.0, 0.0}, 1.0f);
  }
}

namespace {

bool bellCloserToCenterThan(Pos pos, Vec3 point, double radius) noexcept {
  const double dx = (pos.x + 0.5) - point.x;
  const double dy = (pos.y + 0.5) - point.y;
  const double dz = (pos.z + 0.5) - point.z;
  return dx * dx + dy * dy + dz * dz < radius * radius;
}

template <class Fn>
void bellForEachNearbyLiving(World &world, const BellBlockEntity &bell,
                             Fn &&fn) {
  if (bell.nearbyEntityIds.empty())
    return;
  for (const auto &entity : world.entities) {
    if (!entity || !entity->isLiving())
      continue;
    if (std::find(bell.nearbyEntityIds.begin(), bell.nearbyEntityIds.end(),
                  entity->id) == bell.nearbyEntityIds.end()) {
      continue;
    }
    fn(static_cast<LivingEntity &>(*entity));
  }
}

bool isBellRaiderEntity(const World &world, const LivingEntity &living) {
  const std::string_view id = living.typeName();
  if (const auto tagged = world.hasEntityTypeTag(id, "minecraft:raiders"))
    return *tagged;
  return id == "minecraft:evoker" || id == "minecraft:pillager" ||
         id == "minecraft:ravager" || id == "minecraft:vindicator" ||
         id == "minecraft:illusioner" || id == "minecraft:witch";
}

bool bellIsRaiderWithinRange(const World &world, Pos pos,
                             const LivingEntity &living, double range) {
  return living.isAlive() && !living.isRemoved() &&
         bellCloserToCenterThan(pos, living.position, range) &&
         isBellRaiderEntity(world, living);
}

void bellUpdateEntities(World &world, Pos pos, BellBlockEntity &bell) {
  const std::int64_t now = world.gameTime();
  if (now > bell.lastRingTimestamp + 60 || !bell.nearbyEntitiesPopulated) {
    bell.lastRingTimestamp = now;
    bell.nearbyEntitiesPopulated = true;
    bell.nearbyEntityIds.clear();
    const Aabb aabb{static_cast<double>(pos.x) - 48.0,
                    static_cast<double>(pos.y) - 48.0,
                    static_cast<double>(pos.z) - 48.0,
                    static_cast<double>(pos.x + 1) + 48.0,
                    static_cast<double>(pos.y + 1) + 48.0,
                    static_cast<double>(pos.z + 1) + 48.0};
    for (Entity *entity : world.entitiesIn(aabb)) {
      if (entity && entity->isLiving())
        bell.nearbyEntityIds.push_back(entity->id);
    }
  }
  bellForEachNearbyLiving(world, bell, [&](LivingEntity &living) {
    if (!living.isAlive() || living.isRemoved())
      return;
    if (!bellCloserToCenterThan(pos, living.position, 32.0))
      return;
    if (auto *villager = dynamic_cast<Villager *>(&living))
      villager->brain().setMemory(MemoryModuleType::HeardBellTime, now);
  });
}

bool bellAreRaidersNearby(World &world, Pos pos, const BellBlockEntity &bell) {
  bool found = false;
  bellForEachNearbyLiving(world, bell, [&](LivingEntity &living) {
    if (!found && bellIsRaiderWithinRange(world, pos, living, 32.0))
      found = true;
  });
  return found;
}

void bellMakeRaidersGlow(World &world, Pos pos, const BellBlockEntity &bell) {
  bellForEachNearbyLiving(world, bell, [&](LivingEntity &living) {
    if (!bellIsRaiderWithinRange(world, pos, living, 48.0))
      return;
    MobEffectInstance glowing;
    glowing.effect = MobEffectId::Glowing;
    glowing.duration = 60;
    living.addEffect(std::move(glowing));
  });
}

} // namespace

// 推进 `BellBlockEntity.tick` 摇铃计时与袭击者探测/高亮共鸣（`BellBlockEntity.java:56-163`）。
void bellTickServer(World &world, Pos pos, const BlockState &, BlockEntity &be) {
  auto &bell = static_cast<BellBlockEntity &>(be);
  if (bell.shaking)
    ++bell.ticks;
  if (bell.ticks >= 50) {
    bell.shaking = false;
    bell.ticks = 0;
  }
  if (bell.ticks >= 5 && bell.resonationTicks == 0 &&
      bellAreRaidersNearby(world, pos, bell)) {
    bell.resonating = true;
    world.playSound("minecraft:block.bell.resonate", SoundSource::Blocks, pos,
                    1.0f, 1.0f);
  }
  if (bell.resonating) {
    if (bell.resonationTicks < 40) {
      ++bell.resonationTicks;
    } else {
      bellMakeRaidersGlow(world, pos, bell);
      bell.resonating = false;
    }
  }
}

// 推进 `TheEndGatewayBlockEntity.portalTick` 的 age 与传送冷却。
void endGatewayTickServer(World &world, Pos pos, const BlockState &state,
                          BlockEntity &be) {
  auto &gw = static_cast<EndGatewayBlockEntity &>(be);
  const bool spawning = gw.isSpawning();
  const bool coolingDown = gw.isCoolingDown();
  ++gw.age;
  if (coolingDown) {
    --gw.teleportCooldown;
  } else if (gw.age % EndGatewayBlockEntity::kAttentionInterval == 0) {
    EndGatewayBlockEntity::triggerCooldown(world, pos, state, gw);
  }
  if (spawning != gw.isSpawning() || coolingDown != gw.isCoolingDown()) {
    storageSetChanged(world, pos, BlockEntityType::EndGateway);
  }
}

bool decoratedPotTriggerEvent(World &world, Pos, const BlockState &,
                              BlockEntity &be, int type, int data) {
  auto *pot = blockEntityCast<DecoratedPotBlockEntity>(&be);
  if (!pot || type != 1 || (data != 0 && data != 1))
    return false;
  pot->wobbleStartedAtTick = world.gameTime();
  pot->lastWobbleStyle = static_cast<DecoratedPotWobbleStyle>(data);
  return true;
}

bool bellTriggerEvent(World &world, Pos pos, const BlockState &, BlockEntity &be,
                      int type, int data) {
  auto *bell = blockEntityCast<BellBlockEntity>(&be);
  if (!bell || type != 1 || data < 0 || data > 5)
    return false;
  bell->resonationTicks = 0;
  bell->clickDirection = static_cast<Direction>(data);
  bell->ticks = 0;
  bell->shaking = true;
  bellUpdateEntities(world, pos, *bell);
  return true;
}

bool enderChestTriggerEvent(World &, Pos, const BlockState &, BlockEntity &be,
                            int type, int data) {
  auto *ec = blockEntityCast<EnderChestBlockEntity>(&be);
  if (!ec || type != 1)
    return false;
  ec->lidShouldBeOpen = (data > 0);
  return true;
}

bool endGatewayTriggerEvent(World &, Pos, const BlockState &, BlockEntity &be,
                            int type, int) {
  auto *gw = blockEntityCast<EndGatewayBlockEntity>(&be);
  if (!gw || type != EndGatewayBlockEntity::kEventCooldown)
    return false;
  gw->teleportCooldown = EndGatewayBlockEntity::kCooldownTime;
  return true;
}


// --- Spawner 运行时（`BaseSpawner.serverTick` / `onEventTriggered`）---------
namespace {

// `SpawnData.getEntityToSpawn().getString("id")`：实体 id 在 `SpawnData.entity.id`。
std::string entityIdOfSpawnData(const std::optional<nbt::Tag> &spawnData) {
  if (!spawnData || !spawnData->isCompound())
    return {};
  const nbt::Tag *entity = spawnData->get("entity");
  if (entity && entity->isCompound()) {
    if (const nbt::Tag *id = entity->get("id"); id && id->isString())
      return std::string(id->asStringView());
  }
  // 兼容把实体字段平铺在 SpawnData 顶层的旧形态。
  if (const nbt::Tag *id = spawnData->get("id"); id && id->isString())
    return std::string(id->asStringView());
  return {};
}

// 对应 `WeightedList.getRandom(random)`：按 `weight`（缺省 1）加权挑选
// `[{weight, data}]` 里的 `data`。
const nbt::Tag *pickSpawnPotential(World &world, const nbt::Tag &potentials) {
  if (!potentials.isList())
    return nullptr;
  const auto &entries = potentials.asList();
  std::vector<int> weights;
  weights.reserve(entries.size());
  int totalWeight = 0;
  for (const nbt::Tag &entry : entries) {
    int weight = 1;
    if (entry.isCompound()) {
      if (const nbt::Tag *w = entry.get("weight"); w && w->isInteger())
        weight = static_cast<int>(w->asNumber());
    }
    weights.push_back(std::max(weight, 0));
    totalWeight += weights.back();
  }
  if (totalWeight <= 0)
    return nullptr;
  int roll = world.random.nextInt(totalWeight);
  for (std::size_t i = 0; i < entries.size(); ++i) {
    if (roll < weights[i]) {
      const nbt::Tag &entry = entries[i];
      if (entry.isCompound()) {
        if (const nbt::Tag *data = entry.get("data"))
          return data;
      }
      return &entry;
    }
    roll -= weights[i];
  }
  return nullptr;
}

struct CustomSpawnRules {
  int blockLightMin = 0;
  int blockLightMax = 15;
  int skyLightMin = 0;
  int skyLightMax = 15;

  bool isValidPosition(World &world, Pos pos) const {
    const int blockLight = blockLightAt(world, pos);
    // Matches SpawnData.CustomSpawnRules.isValidPosition (SpawnData.java:72-75)
    // -> LevelReader.getEffectiveSkyBrightness (rawSkyLight - skyDarken, signed;
    // negative values MUST NOT be clamped to 0).
    const int effSkyLight = skyLightAt(world, pos) - world.skyDarken;
    return blockLight >= blockLightMin && blockLight <= blockLightMax &&
           effSkyLight >= skyLightMin && effSkyLight <= skyLightMax;
  }
};

std::optional<std::pair<int, int>> parseLightRange(const nbt::Tag *tag) {
  if (!tag)
    return std::make_pair(0, 15);
  int minV = 0;
  int maxV = 15;
  if (tag->isInteger()) {
    minV = maxV = static_cast<int>(tag->asNumber());
  } else if (tag->isList() && tag->asList().size() == 2 &&
             tag->asList()[0].isInteger() && tag->asList()[1].isInteger()) {
    minV = static_cast<int>(tag->asList()[0].asNumber());
    maxV = static_cast<int>(tag->asList()[1].asNumber());
  } else if (tag->isCompound()) {
    const nbt::Tag *minTag = tag->get("min_inclusive");
    const nbt::Tag *maxTag = tag->get("max_inclusive");
    if (!minTag || !maxTag || !minTag->isInteger() || !maxTag->isInteger())
      return std::nullopt;
    minV = static_cast<int>(minTag->asNumber());
    maxV = static_cast<int>(maxTag->asNumber());
  } else {
    return std::nullopt;
  }
  if (minV < 0 || maxV > 15 || minV > maxV)
    return std::nullopt;
  return std::make_pair(minV, maxV);
}

std::optional<CustomSpawnRules>
parseCustomSpawnRules(const nbt::Tag &spawnData) {
  if (!spawnData.isCompound())
    return std::nullopt;
  const nbt::Tag *rulesTag = spawnData.get("custom_spawn_rules");
  if (!rulesTag || !rulesTag->isCompound())
    return std::nullopt;
  const auto blockRange = parseLightRange(rulesTag->get("block_light_limit"));
  const auto skyRange = parseLightRange(rulesTag->get("sky_light_limit"));
  if (!blockRange || !skyRange)
    return CustomSpawnRules{};
  return CustomSpawnRules{blockRange->first, blockRange->second,
                          skyRange->first, skyRange->second};
}

Vec3 spawnerCandidatePos(World &world, Pos pos, const nbt::Tag &spawnData,
                         int spawnRange) {
  if (auto explicitPos = storage_detail::spawnDataPosition(spawnData))
    return *explicitPos;
  return Vec3{
      pos.x + (world.random.nextDouble() - world.random.nextDouble()) *
                  static_cast<double>(spawnRange) +
          0.5,
      static_cast<double>(pos.y + world.random.nextInt(3) - 1),
      pos.z + (world.random.nextDouble() - world.random.nextDouble()) *
                  static_cast<double>(spawnRange) +
          0.5};
}

bool spawnerInLineOfSight(World &world, Vec3 origin, Vec3 dest) {
  // Matches PlayerDetector.inLineOfSight / TrialSpawner.inLineOfSight
  // (PlayerDetector.java:55-58, TrialSpawner.java:293-295): ClipContext.Block.VISUAL.
  const BlockHitResult hit = world.clipBlockVisual(dest, origin);
  if (!hit.hit)
    return true;
  const Pos originPos{static_cast<int>(std::floor(origin.x)),
                      static_cast<int>(std::floor(origin.y)),
                      static_cast<int>(std::floor(origin.z))};
  return hit.pos == originPos;
}

// Matches BaseSpawner.java:139-144 `EntityTypeTest.forExactClass(entity.getClass())`:
// regular wood boats share `Boat.class`, chest wood boats share `ChestBoat.class`,
// while bamboo_raft (`Raft.class`), bamboo_chest_raft (`ChestRaft.class`), and all
// other entity types each have their own distinct runtime class.
std::string_view spawnerRuntimeClassKey(std::string_view typeId) noexcept {
  if (typeId == "minecraft:acacia_boat" || typeId == "minecraft:birch_boat" ||
      typeId == "minecraft:cherry_boat" ||
      typeId == "minecraft:dark_oak_boat" ||
      typeId == "minecraft:jungle_boat" ||
      typeId == "minecraft:mangrove_boat" || typeId == "minecraft:oak_boat" ||
      typeId == "minecraft:pale_oak_boat" ||
      typeId == "minecraft:spruce_boat") {
    return "#class:boat";
  }
  if (typeId == "minecraft:acacia_chest_boat" ||
      typeId == "minecraft:birch_chest_boat" ||
      typeId == "minecraft:cherry_chest_boat" ||
      typeId == "minecraft:dark_oak_chest_boat" ||
      typeId == "minecraft:jungle_chest_boat" ||
      typeId == "minecraft:mangrove_chest_boat" ||
      typeId == "minecraft:oak_chest_boat" ||
      typeId == "minecraft:pale_oak_chest_boat" ||
      typeId == "minecraft:spruce_chest_boat") {
    return "#class:chest_boat";
  }
  return typeId;
}

} // namespace

// Matches DefaultDispenseItemBehavior.spawnItem(level, item, 2, Direction.UP,
// Vec3.atBottomCenterOf(pos).relative(Direction.UP, 1.2))
// (DefaultDispenseItemBehavior.java:31-49, TrialSpawner.java:247, VaultState.java:124).
void dispenseRewardItemUpward(World &world, Pos pos, ItemStack stack) {
  if (stack.empty())
    return;
  // Direction.UP: position.y = pos.y + 1.2, minus 0.125 for Axis.Y => pos.y + 1.075.
  const Vec3 dropPos{static_cast<double>(pos.x) + 0.5,
                     static_cast<double>(pos.y) + 1.075,
                     static_cast<double>(pos.z) + 0.5};
  auto itemEntity =
      std::make_shared<ItemEntity>(world, dropPos, std::move(stack));
  itemEntity->pickupDelay = 0;
  // Consume `pow = random.nextDouble() * 0.1 + 0.2` (stepX = stepZ = 0 for UP)
  // and apply Java `random.triangle(mean, 0.0172275 * accuracy)` with accuracy = 2.
  (void)(world.random.nextDouble() * 0.1 + 0.2);
  constexpr double kSpread = 0.0172275 * 2.0;
  auto triangle = [&](double mean) {
    return mean + kSpread * (world.random.nextDouble() - world.random.nextDouble());
  };
  itemEntity->setDeltaMovement(triangle(0.0), triangle(0.2), triangle(0.0));
  world.addEntity(itemEntity);
}

namespace {

// `BaseSpawner.delay(level, pos)`
void spawnerDelay(World &world, Pos pos, const BlockState &state,
                  SpawnerBlockEntity &spawner) {
  if (spawner.maxSpawnDelay <= spawner.minSpawnDelay) {
    spawner.spawnDelay = spawner.minSpawnDelay;
  } else {
    spawner.spawnDelay =
        spawner.minSpawnDelay +
        world.random.nextInt(spawner.maxSpawnDelay - spawner.minSpawnDelay);
  }
  if (spawner.spawnPotentials.has_value() &&
      spawner.spawnPotentials->isList() &&
      !spawner.spawnPotentials->asList().empty()) {
    if (const nbt::Tag *picked =
            pickSpawnPotential(world, *spawner.spawnPotentials)) {
      spawner.spawnData = *picked;
      // 匿名子类 `setNextSpawnData` -> `sendBlockUpdated(pos, state, state, 260)`。
      world.notifyBlockEntityUpdate(pos);
    }
  }
  // `BaseSpawner.broadcastEvent` -> `level.blockEvent(pos, Blocks.SPAWNER, 1, 0)`。
  world.blockEvent(pos, state.block(), SpawnerBlockEntity::kEventSpawn, 0);
}

// 对应 `ServerLevel.isSpawnerBlockEnabled()` = `GameRules.SPAWNER_BLOCKS_WORK`。
bool spawnerBlockEnabled(const World &world) {
  return world.rules.spawnerBlocksWork;
}

// 对应 `ServerLevel.tryAddFreshEntityWithPassengers`：整棵骑乘树预检 UUID 唯一性与
// 可注册性，任一节点冲突时整棵拒绝，避免根实体落入世界而乘客丢失。
bool tryAddFreshEntityWithPassengers(World &world,
                                     const std::shared_ptr<Entity> &root) {
  if (!root || root->isRemoved())
    return false;
  std::vector<std::shared_ptr<Entity>> tree;
  std::set<const Entity *> seenPtrs;
  auto collect = [&](auto &self, const std::shared_ptr<Entity> &node) -> bool {
    if (!node || !seenPtrs.insert(node.get()).second)
      return true;
    if (node->isRemoved())
      return false;
    tree.push_back(node);
    for (const auto &passenger : node->getPassengers()) {
      if (passenger && !self(self, passenger))
        return false;
    }
    return true;
  };
  if (!collect(collect, root))
    return false;

  constexpr std::array<std::int32_t, 4> kZeroUuid{};
  std::set<std::array<std::int32_t, 4>> seenUuids;
  for (const auto &node : tree) {
    if (std::find(world.entities.begin(), world.entities.end(), node) !=
        world.entities.end()) {
      return false;
    }
    if (node->uuid != kZeroUuid) {
      if (world.hasEntityUuid(node->uuid) || !seenUuids.insert(node->uuid).second)
        return false;
    }
  }

  std::vector<std::shared_ptr<Entity>> added;
  added.reserve(tree.size());
  for (const auto &node : tree) {
    if (!world.addEntity(node)) {
      for (auto it = added.rbegin(); it != added.rend(); ++it) {
        if (*it)
          (*it)->discard();
      }
      return false;
    }
    added.push_back(node);
  }
  return true;
}

} // namespace

void spawnerTickServer(World &world, Pos pos, const BlockState &state,
                       BlockEntity &be) {
  auto &spawner = static_cast<SpawnerBlockEntity &>(be);

  // `this.isNearPlayer(level, pos) && level.isSpawnerBlockEnabled()`
  const Vec3 center{pos.x + 0.5, pos.y + 0.5, pos.z + 0.5};
  const double range = static_cast<double>(spawner.requiredPlayerRange);
  bool nearPlayer = false;
  for (Entity *player : world.players()) {
    if (!player || !player->isAlive() || player->isSpectator())
      continue;
    if (player->distanceToSqr(center) <= range * range) {
      nearPlayer = true;
      break;
    }
  }
  if (!nearPlayer || !spawnerBlockEnabled(world))
    return;

  if (spawner.spawnDelay == -1)
    spawnerDelay(world, pos, state, spawner);

  if (spawner.spawnDelay > 0) {
    --spawner.spawnDelay;
    return;
  }

  // `getOrCreateNextSpawnData(level, random, pos)`：缺失时优先从
  // `SpawnPotentials` 抽取，否则物化默认空 `SpawnData`（`{entity: {}}`）。
  if (!spawner.spawnData.has_value()) {
    const nbt::Tag *picked = nullptr;
    if (spawner.spawnPotentials.has_value() &&
        spawner.spawnPotentials->isList() &&
        !spawner.spawnPotentials->asList().empty()) {
      picked = pickSpawnPotential(world, *spawner.spawnPotentials);
    }
    if (picked != nullptr) {
      spawner.spawnData = *picked;
    } else {
      nbt::Tag emptySpawnData = nbt::Tag::makeCompound();
      emptySpawnData.put("entity", nbt::Tag::makeCompound());
      spawner.spawnData = std::move(emptySpawnData);
    }
    world.notifyBlockEntityUpdate(pos);
  }

  bool didSpawn = false;
  for (int count = 0; count < spawner.spawnCount; ++count) {
    const std::string entityId = entityIdOfSpawnData(spawner.spawnData);
    const EntityType *et = entityId.empty() ? nullptr : entityType(entityId);
    if (entityId.empty() || (et == nullptr && !canCreateEntityById(entityId))) {
      // `entityType.isEmpty()` -> `this.delay(level, pos); return;`
      spawnerDelay(world, pos, state, spawner);
      return;
    }
    const Vec3 spawnPos =
        spawnerCandidatePos(world, pos, *spawner.spawnData, spawner.spawnRange);
    if (et != nullptr) {
      if (!world.noCollision(
              worldgen::spawnAabb(*et, spawnPos.x, spawnPos.y, spawnPos.z)))
        continue;
    } else {
      const Pos fallbackPos{static_cast<int>(std::floor(spawnPos.x)),
                            static_cast<int>(std::floor(spawnPos.y)),
                            static_cast<int>(std::floor(spawnPos.z))};
      const BlockState spawnState = world.getBlock(fallbackPos);
      if (!spawnState.isAir() &&
          !collisionShape(world, fallbackPos, spawnState).empty())
        continue;
    }

    const Pos spawnBlockPos{static_cast<int>(std::floor(spawnPos.x)),
                            static_cast<int>(std::floor(spawnPos.y)),
                            static_cast<int>(std::floor(spawnPos.z))};
    const auto customRules = parseCustomSpawnRules(*spawner.spawnData);
    if (customRules.has_value()) {
      if (et && !mobCategorySettings(et->category).friendly &&
          world.difficulty == Difficulty::Peaceful) {
        continue;
      }
      if (!customRules->isValidPosition(world, spawnBlockPos))
        continue;
    } else if (et != nullptr) {
      if (!spawnCheckSpawnRules(*et, world, world.spawnRegistries,
                                EntitySpawnReason::Spawner, spawnBlockPos,
                                world.random)) {
        continue;
      }
    }

    // `EntityType.loadEntityRecursive(input, level, SPAWNER, ...)`
    auto loaded = loadSpawnedEntity(world, *spawner.spawnData, entityId, spawnPos);
    auto entity = std::move(loaded.entity);
    if (!entity) {
      spawnerDelay(world, pos, state, spawner);
      return;
    }
    entity->setPos(spawnPos);
    entity->oldPosition = spawnPos;
    entity->yaw = world.random.nextFloat() * 360.0f;
    entity->pitch = 0.0f;
    entity->setYHeadRot(entity->yaw);

    // `level.getEntities(forExactClass, AABB(pos, pos+1).inflate(spawnRange),
    //   NO_SPECTATORS).size()`
    const Aabb nearbyBox{static_cast<double>(pos.x), static_cast<double>(pos.y),
                         static_cast<double>(pos.z),
                         static_cast<double>(pos.x) + 1.0,
                         static_cast<double>(pos.y) + 1.0,
                         static_cast<double>(pos.z) + 1.0};
    const Aabb query =
        nearbyBox.inflate(static_cast<double>(spawner.spawnRange));
    int nearBy = 0;
    const std::string_view spawnedClass =
        spawnerRuntimeClassKey(entity->typeName());
    for (Entity *other : world.entitiesIn(query)) {
      if (!other || other == entity.get() || other->isSpectator() ||
          other->isRemoved())
        continue;
      if (spawnerRuntimeClassKey(other->typeName()) == spawnedClass)
        ++nearBy;
    }
    if (nearBy >= spawner.maxNearbyEntities) {
      spawnerDelay(world, pos, state, spawner);
      return;
    }

    if (auto *mob = dynamic_cast<Mob *>(entity.get())) {
      if ((!customRules.has_value() &&
           !mob->checkSpawnRules(world, EntitySpawnReason::Spawner)) ||
          !mob->checkSpawnObstruction(world)) {
        continue;
      }
      if (loaded.hasNoConfiguration) {
        mob->finalizeSpawn(world, SpawnGroupData{},
                           EntitySpawnReason::Spawner);
      }
      applySpawnDataEquipment(world, *mob, *spawner.spawnData);
    }

    // `level.tryAddFreshEntityWithPassengers(entity)` + levelEvent(2004) +
    // `GameEvent.ENTITY_PLACE`。
    if (!tryAddFreshEntityWithPassengers(world, entity)) {
      spawnerDelay(world, pos, state, spawner);
      return;
    }
    world.levelEvent(2004, pos, 0);
    world.gameEvent(GameEventId::EntityPlace, spawnBlockPos,
                    GameEventContext::of(entity.get()));
    didSpawn = true;
  }

  if (didSpawn) {
    spawnerDelay(world, pos, state, spawner);
    storageSetChanged(world, pos, BlockEntityType::MobSpawner);
  }
}

bool spawnerTriggerEvent(World &, Pos, const BlockState &, BlockEntity &be,
                         int type, int) {
  auto *spawner = blockEntityCast<SpawnerBlockEntity>(&be);
  if (!spawner || type != SpawnerBlockEntity::kEventSpawn)
    return false;
  // `BaseSpawner.onEventTriggered`：服务端只返回 true 以便广播事件 1 给客户端
  // （原版仅客户端侧把 spawnDelay 设为 minSpawnDelay；服务端已在 spawnerDelay()
  // 中按 [minSpawnDelay, maxSpawnDelay) 随机重排，绝不能在此覆盖）。
  return true;
}

// ===========================================================================
// TrialSpawner 运行时（`TrialSpawner.java` + `TrialSpawnerState.java`）
// ===========================================================================
namespace {

TrialSpawnerBlockEntity *asTrialSpawner(BlockEntity &be) {
  return blockEntityCast<TrialSpawnerBlockEntity>(&be);
}

Entity *findEntityByUuid(World &world, const std::array<std::int32_t, 4> &uuid) {
  for (const auto &entity : world.entities) {
    if (entity && !entity->isRemoved() && entity->uuid == uuid)
      return entity.get();
  }
  return nullptr;
}

} // namespace
ServerPlayer *playerByUuid(World &world,
                           const std::array<std::int32_t, 4> &uuid) {
  for (Entity *entity : world.players()) {
    auto *player = dynamic_cast<ServerPlayer *>(entity);
    if (player && player->uuid == uuid)
      return player;
  }
  return nullptr;
}

namespace {
// 对应 `PlayerDetector.NO_CREATIVE_PLAYERS`：严格方块坐标距离
// `p.blockPosition().closerThan(pos, requiredPlayerRange)` + 非创造/旁观。
bool trialPlayerInRange(const Entity *entity, Pos spawnerPos, double range) {
  const auto *player = dynamic_cast<const ServerPlayer *>(entity);
  if (!player || !player->isAlive() || player->isRemoved())
    return false;
  if (player->creative || player->spectator)
    return false;
  const Pos playerPos = player->blockPosition();
  const double dx = static_cast<double>(playerPos.x - spawnerPos.x);
  const double dy = static_cast<double>(playerPos.y - spawnerPos.y);
  const double dz = static_cast<double>(playerPos.z - spawnerPos.z);
  return dx * dx + dy * dy + dz * dz < range * range;
}

std::vector<std::array<std::int32_t, 4>>
detectTrialPlayers(World &world, Pos pos, double range,
                   bool requireLineOfSight) {
  const Vec3 center{pos.x + 0.5, pos.y + 0.5, pos.z + 0.5};
  std::vector<std::array<std::int32_t, 4>> out;
  for (Entity *entity : world.players()) {
    if (!trialPlayerInRange(entity, pos, range))
      continue;
    if (requireLineOfSight &&
        !spawnerInLineOfSight(world, center, entity->eyePosition())) {
      continue;
    }
    out.push_back(entity->uuid);
  }
  return out;
}

void resetTrialSpawnerStatistics(TrialSpawnerBlockEntity &spawner) {
  spawner.registeredPlayers.clear();
  spawner.totalMobsSpawned = 0;
  spawner.nextMobSpawnsAt = 0;
  spawner.cooldownEndsAt = 0;
}

void applyTrialSpawnerState(World &world, Pos pos, BlockState &state,
                            TrialSpawnerBlockEntity &spawner,
                            TrialSpawnerState next) {
  BlockState updated =
      state.with(PropertyKind::TrialSpawnerState,
                 static_cast<std::uint8_t>(next));
  if (!(updated == state))
    world.setBlock(pos, updated, 3);
  state = updated;
  spawner.cachedState = updated;
  storageSetChanged(world, pos, BlockEntityType::TrialSpawner);
}

// `TrialSpawner.applyOminous` + `TrialSpawnerStateData.resetAfterBecomingOminous`。
void applyTrialSpawnerOminous(World &world, Pos pos, BlockState &state,
                              TrialSpawnerBlockEntity &spawner) {
  if (spawner.ominous)
    return;
  BlockState updated = state.with(PropertyKind::Ominous, std::uint8_t{1});
  if (!(updated == state))
    world.setBlock(pos, updated, 3);
  state = updated;
  spawner.cachedState = updated;
  world.levelEvent(LevelEvents::PARTICLES_TRIAL_SPAWNER_BECOME_OMINOUS, pos, 1);
  spawner.ominous = true;
  for (const auto &uuid : spawner.currentMobs) {
    if (Entity *entity = findEntityByUuid(world, uuid)) {
      world.levelEvent(LevelEvents::PARTICLES_TRIAL_SPAWNER_SPAWN_MOB_AT,
                       entity->blockPosition(), 0);
      if (auto *mob = dynamic_cast<Mob *>(entity)) {
        for (EquipmentSlot slot :
             {EquipmentSlot::MainHand, EquipmentSlot::OffHand,
              EquipmentSlot::Feet, EquipmentSlot::Legs, EquipmentSlot::Chest,
              EquipmentSlot::Head, EquipmentSlot::Body,
              EquipmentSlot::Saddle}) {
          ItemStack stack = mob->getItemBySlot(slot);
          if (!stack.empty() && mob->dropChance(slot) > 1.0f) {
            mob->setItemSlot(slot, ItemStack{});
            mob->spawnAtLocation(world, stack);
          }
        }
      }
      entity->discard();
    }
  }
  if (spawner.ominousConfig.spawnPotentials &&
      spawner.ominousConfig.spawnPotentials->isList() &&
      !spawner.ominousConfig.spawnPotentials->asList().empty()) {
    spawner.spawnData.reset();
  }
  spawner.totalMobsSpawned = 0;
  spawner.currentMobs.clear();
  spawner.nextMobSpawnsAt =
      world.gameTime() + spawner.ominousConfig.ticksBetweenSpawn;
  spawner.cooldownEndsAt =
      world.gameTime() + TrialSpawnerConfig::kTicksBetweenItemSpawners;
  spawner.cachedState = state;
  storageSetChanged(world, pos, BlockEntityType::TrialSpawner);
  world.notifyBlockEntityUpdate(pos);
}

// `TrialSpawnerStateData.tryDetectPlayers`（分离可见玩家扫描与后续无视线参与者扫描）。
void tryDetectTrialPlayers(World &world, Pos pos, BlockState &state,
                           TrialSpawnerBlockEntity &spawner) {
  if ((blockPosAsLong(pos) + world.gameTime()) % 20 != 0)
    return;
  const TrialSpawnerState currentState = trialSpawnerStateOf(state);
  if (currentState == TrialSpawnerState::Cooldown && spawner.ominous)
    return;

  const double range = static_cast<double>(spawner.requiredPlayerRange);
  const auto inLineOfSightPlayers =
      detectTrialPlayers(world, pos, range, /*requireLineOfSight=*/true);

  bool becameOminous = false;
  if (!spawner.ominous && !inLineOfSightPlayers.empty()) {
    ServerPlayer *trialOmenPlayer = nullptr;
    ServerPlayer *badOmenPlayer = nullptr;
    for (const auto &uuid : inLineOfSightPlayers) {
      ServerPlayer *player = playerByUuid(world, uuid);
      if (!player)
        continue;
      if (player->hasEffect(MobEffectId::TrialOmen)) {
        trialOmenPlayer = player;
        break;
      }
      if (player->hasEffect(MobEffectId::BadOmen))
        badOmenPlayer = player;
    }
    if (ServerPlayer *ominousPlayer =
            trialOmenPlayer ? trialOmenPlayer : badOmenPlayer) {
      if (!trialOmenPlayer && badOmenPlayer) {
        // `transformBadOmenIntoTrialOmen`：duration = 18000 * (amp + 1)。
        const MobEffectInstance *badOmen =
            badOmenPlayer->getEffect(MobEffectId::BadOmen);
        const int amplifier = badOmen ? badOmen->amplifier + 1 : 1;
        badOmenPlayer->removeEffect(MobEffectId::BadOmen);
        badOmenPlayer->addEffect(MobEffectInstance(
            MobEffectId::TrialOmen,
            TrialSpawnerBlockEntity::kTrialOmenPerBadOmenLevel * amplifier));
      }
      const Vec3 eyePos = ominousPlayer->eyePosition();
      const Pos eyeBlockPos{static_cast<int>(std::floor(eyePos.x)),
                            static_cast<int>(std::floor(eyePos.y)),
                            static_cast<int>(std::floor(eyePos.z))};
      world.levelEvent(LevelEvents::PARTICLES_TRIAL_SPAWNER_BECOME_OMINOUS,
                       eyeBlockPos, 0);
      applyTrialSpawnerOminous(world, pos, state, spawner);
      becameOminous = true;
    }
  }

  if (currentState != TrialSpawnerState::Cooldown || becameOminous) {
    const bool isSearchingForFirstPlayer = spawner.registeredPlayers.empty();
    const auto foundPlayers =
        isSearchingForFirstPlayer
            ? inLineOfSightPlayers
            : detectTrialPlayers(world, pos, range,
                                 /*requireLineOfSight=*/false);
    bool added = false;
    for (const auto &uuid : foundPlayers) {
      const bool known =
          std::find(spawner.registeredPlayers.begin(),
                    spawner.registeredPlayers.end(),
                    uuid) != spawner.registeredPlayers.end();
      if (!known) {
        spawner.registeredPlayers.push_back(uuid);
        added = true;
      }
    }
    if (added) {
      spawner.nextMobSpawnsAt =
          std::max(world.gameTime() +
                       TrialSpawnerBlockEntity::kDetectPlayerSpawnBuffer,
                   spawner.nextMobSpawnsAt);
      if (!becameOminous) {
        world.levelEvent(
            spawner.ominous
                ? LevelEvents::PARTICLES_TRIAL_SPAWNER_DETECT_PLAYER_OMINOUS
                : LevelEvents::PARTICLES_TRIAL_SPAWNER_DETECT_PLAYER,
            pos, static_cast<int>(spawner.registeredPlayers.size()));
      }
    }
  }
}

// 对应 `TrialSpawner.canSpawnInLevel`。
bool trialSpawnerCanSpawnInLevel(const World &world) noexcept {
  if (!world.rules.spawnerBlocksWork)
    return false;
  if (world.difficulty == Difficulty::Peaceful)
    return false;
  return world.rules.spawnMobs;
}

std::optional<std::array<std::int32_t, 4>>
spawnTrialSpawnerMob(World &world, Pos pos,
                     TrialSpawnerBlockEntity &spawner) {
  if (!trialSpawnerCanSpawnInLevel(world))
    return std::nullopt;
  const auto &config = spawner.activeConfig();
  if (!spawner.spawnData && config.spawnPotentials) {
    if (const nbt::Tag *picked =
            pickWeightedData(world, *config.spawnPotentials)) {
      spawner.spawnData = *picked;
    }
  }
  if (!spawner.spawnData)
    return std::nullopt;
  const std::string entityId = spawner.entityId();
  if (entityId.empty())
    return std::nullopt;

  const Vec3 spawnPos =
      spawnerCandidatePos(world, pos, *spawner.spawnData, config.spawnRange);
  const EntityType *et = entityType(entityId);
  if (et != nullptr &&
      !world.noCollision(
          worldgen::spawnAabb(*et, spawnPos.x, spawnPos.y, spawnPos.z))) {
    return std::nullopt;
  }
  const Vec3 center{pos.x + 0.5, pos.y + 0.5, pos.z + 0.5};
  if (!spawnerInLineOfSight(world, center, spawnPos))
    return std::nullopt;

  const Pos spawnBlockPos{static_cast<int>(std::floor(spawnPos.x)),
                          static_cast<int>(std::floor(spawnPos.y)),
                          static_cast<int>(std::floor(spawnPos.z))};
  if (et != nullptr &&
      !spawnCheckSpawnRules(*et, world, world.spawnRegistries,
                            EntitySpawnReason::TrialSpawner, spawnBlockPos,
                            world.random)) {
    return std::nullopt;
  }
  if (const auto customRules = parseCustomSpawnRules(*spawner.spawnData)) {
    if (!customRules->isValidPosition(world, spawnBlockPos))
      return std::nullopt;
  }

  auto loaded = loadSpawnedEntity(world, *spawner.spawnData, entityId, spawnPos);
  auto entity = std::move(loaded.entity);
  if (!entity)
    return std::nullopt;
  entity->setPos(spawnPos);
  entity->oldPosition = spawnPos;
  entity->yaw = world.random.nextFloat() * 360.0f;
  entity->pitch = 0.0f;
  entity->setYHeadRot(entity->yaw);
  if (auto *mob = dynamic_cast<Mob *>(entity.get())) {
    if (!mob->checkSpawnObstruction(world))
      return std::nullopt;
    if (loaded.hasNoConfiguration) {
      mob->finalizeSpawn(world, SpawnGroupData{},
                         EntitySpawnReason::TrialSpawner);
    }
    mob->setPersistenceRequired();
    applySpawnDataEquipment(world, *mob, *spawner.spawnData);
  }
  if (!tryAddFreshEntityWithPassengers(world, entity))
    return std::nullopt;
  const int flame = spawner.ominous ? 1 : 0;
  world.levelEvent(LevelEvents::PARTICLES_TRIAL_SPAWNER_SPAWN, pos, flame);
  world.levelEvent(LevelEvents::PARTICLES_TRIAL_SPAWNER_SPAWN_MOB_AT,
                   spawnBlockPos, flame);
  world.gameEvent(GameEventId::EntityPlace, spawnBlockPos,
                  GameEventContext::of(entity.get()));
  return entity->uuid;
}

// 对应 `TrialSpawner.ejectReward`：只弹射战利品表实际产物；空结果不弹射、不发 3014。
void ejectTrialSpawnerReward(World &world, Pos pos,
                             TrialSpawnerBlockEntity &,
                             std::string_view lootTableId) {
  std::vector<ItemStack> loot;
  if (const LootTable *table = world.lootTables().find(lootTableId)) {
    LootParams params;
    params.world = &world;
    params.origin = Vec3{pos.x + 0.5, pos.y + 0.5, pos.z + 0.5};
    loot = table->getRandomItems(params);
    loot.erase(std::remove_if(loot.begin(), loot.end(),
                              [](const ItemStack &s) { return s.empty(); }),
               loot.end());
  }
  if (loot.empty())
    return;
  for (ItemStack &stack : loot)
    storage_detail::dispenseRewardItemUpward(world, pos, std::move(stack));
  world.levelEvent(LevelEvents::ANIMATION_TRIAL_SPAWNER_EJECT_ITEM, pos, 0);
}

std::optional<std::string>
pickTrialSpawnerLootTable(World &world,
                          const TrialSpawnerBlockEntity &spawner) {
  const auto &entries = spawner.activeConfig().lootTablesToEject;
  if (entries.empty())
    return std::nullopt;
  int totalWeight = 0;
  for (const auto &entry : entries)
    totalWeight += std::max(entry.weight, 0);
  if (totalWeight <= 0)
    return std::nullopt;
  int roll = world.random.nextInt(totalWeight);
  for (const auto &entry : entries) {
    const int weight = std::max(entry.weight, 0);
    if (roll < weight)
      return entry.id;
    roll -= weight;
  }
  return entries.front().id;
}

// 对应 `TrialSpawnerStateData.getDispensingItems` + `lowResolutionPosition`。
const std::vector<TrialSpawnerBlockEntity::DispensingItemEntry> &
getTrialDispensingItems(World &world, const TrialSpawnerConfig &config,
                        Pos pos, TrialSpawnerBlockEntity &spawner) {
  static const std::vector<TrialSpawnerBlockEntity::DispensingItemEntry> kEmpty;
  if (spawner.dispensingLoaded)
    return spawner.dispensing;
  const LootTable *table = world.lootTables().find(config.itemsToDropWhenOminous);
  if (!table &&
      config.itemsToDropWhenOminous.find(':') == std::string::npos) {
    table = world.lootTables().find("minecraft:" + config.itemsToDropWhenOminous);
  }
  if (!table)
    return kEmpty;
  const Pos lowRes{
      static_cast<int>(std::floor(static_cast<float>(pos.x) / 30.0f)),
      static_cast<int>(std::floor(static_cast<float>(pos.y) / 20.0f)),
      static_cast<int>(std::floor(static_cast<float>(pos.z) / 30.0f))};
  const std::int64_t seed =
      static_cast<std::int64_t>(world.seed) + blockPosAsLong(lowRes);
  LootParams params;
  params.world = &world;
  std::vector<ItemStack> lootDrops = table->getRandomItems(params, seed);
  lootDrops.erase(std::remove_if(lootDrops.begin(), lootDrops.end(),
                                 [](const ItemStack &s) { return s.empty(); }),
                  lootDrops.end());
  if (lootDrops.empty())
    return kEmpty;
  spawner.dispensing.clear();
  spawner.dispensing.reserve(lootDrops.size());
  for (const ItemStack &drop : lootDrops) {
    ItemStack single = drop;
    single.count = 1;
    spawner.dispensing.push_back(
        {std::move(single), std::max(drop.count, 1)});
  }
  spawner.dispensingLoaded = true;
  return spawner.dispensing;
}

ItemStack pickTrialDispensingItem(
    World &world,
    const std::vector<TrialSpawnerBlockEntity::DispensingItemEntry> &entries) {
  if (entries.empty())
    return {};
  int totalWeight = 0;
  for (const auto &entry : entries)
    totalWeight += std::max(entry.weight, 0);
  if (totalWeight <= 0)
    return {};
  int roll = world.random.nextInt(totalWeight);
  for (const auto &entry : entries) {
    const int weight = std::max(entry.weight, 0);
    if (roll < weight)
      return entry.item;
    roll -= weight;
  }
  return entries.front().item;
}

// 对应 `TrialSpawnerState.calculatePositionAbove`。
std::optional<Vec3> calculateOminousItemPosAbove(const Entity &entity,
                                                 World &world) {
  const Vec3 entityPos = entity.position;
  const Aabb bb = entity.boundingBox();
  const double entityHeight = std::max(0.0, bb.maxY - bb.minY);
  const Vec3 trySpawnPos{
      entityPos.x,
      entityPos.y + entityHeight + 2.0 +
          static_cast<double>(world.random.nextInt(4)),
      entityPos.z};
  const BlockHitResult hit = world.clipBlockVisual(entityPos, trySpawnPos);
  const Pos hitPos =
      hit.hit ? hit.pos
              : Pos{static_cast<int>(std::floor(trySpawnPos.x)),
                    static_cast<int>(std::floor(trySpawnPos.y)),
                    static_cast<int>(std::floor(trySpawnPos.z))};
  const Vec3 down{static_cast<double>(hitPos.x) + 0.5,
                  static_cast<double>(hitPos.y) - 0.5,
                  static_cast<double>(hitPos.z) + 0.5};
  const Pos blockPosDown{hitPos.x, hitPos.y - 1, hitPos.z};
  if (!collisionShape(world, blockPosDown, world.getBlock(blockPosDown))
           .empty()) {
    return std::nullopt;
  }
  return down;
}

// 对应 `TrialSpawnerState.spawnOminousOminousItemSpawner` +
// `calculatePositionToSpawnSpawner` + `selectEntityToSpawnItemAbove`。
void spawnOminousItemSpawner(World &world, Pos spawnerPos,
                             TrialSpawnerBlockEntity &spawner) {
  const auto &dispensingItems =
      getTrialDispensingItems(world, spawner.activeConfig(), spawnerPos,
                              spawner);
  const ItemStack itemToDispense =
      pickTrialDispensingItem(world, dispensingItems);
  if (itemToDispense.empty())
    return;
  if (world.gameTime() < spawner.cooldownEndsAt)
    return;

  const Vec3 center{spawnerPos.x + 0.5, spawnerPos.y + 0.5,
                    spawnerPos.z + 0.5};
  const double rangeSq = static_cast<double>(spawner.requiredPlayerRange) *
                         static_cast<double>(spawner.requiredPlayerRange);
  std::vector<Entity *> nearbyPlayers;
  for (const auto &uuid : spawner.registeredPlayers) {
    ServerPlayer *player = playerByUuid(world, uuid);
    if (!player || player->creative || player->spectator ||
        !player->isAlive() || player->isRemoved()) {
      continue;
    }
    if (player->distanceToSqr(center) <= rangeSq)
      nearbyPlayers.push_back(player);
  }
  if (nearbyPlayers.empty())
    return;

  std::vector<Entity *> nearbyMobs;
  for (const auto &uuid : spawner.currentMobs) {
    Entity *mob = findEntityByUuid(world, uuid);
    if (!mob || !mob->isAlive() || mob->isRemoved())
      continue;
    if (mob->distanceToSqr(center) <= rangeSq)
      nearbyMobs.push_back(mob);
  }

  const auto &eligibleEntities =
      (world.random.nextInt(2) != 0) ? nearbyMobs : nearbyPlayers;
  if (eligibleEntities.empty())
    return;
  const Entity *target =
      eligibleEntities.size() == 1
          ? eligibleEntities.front()
          : eligibleEntities[static_cast<std::size_t>(
                world.random.nextInt(
                    static_cast<int>(eligibleEntities.size())))];
  if (!target)
    return;

  const auto spawnPos = calculateOminousItemPosAbove(*target, world);
  if (!spawnPos)
    return;

  auto itemSpawner = OminousItemSpawnerEntity::create(world, itemToDispense);
  itemSpawner->setPos(*spawnPos);
  itemSpawner->oldPosition = *spawnPos;
  world.addEntity(itemSpawner);
  const float pitch =
      (world.random.nextFloat() - world.random.nextFloat()) * 0.2f + 1.0f;
  const Pos soundPos{static_cast<int>(std::floor(spawnPos->x)),
                     static_cast<int>(std::floor(spawnPos->y)),
                     static_cast<int>(std::floor(spawnPos->z))};
  world.playSound("minecraft:block.trial_spawner.spawn_item_begin",
                  SoundSource::Blocks, soundPos, 1.0f, pitch);
  spawner.cooldownEndsAt =
      world.gameTime() + TrialSpawnerConfig::kTicksBetweenItemSpawners;
}

TrialSpawnerState tickTrialSpawnerState(World &world, Pos pos,
                                        BlockState &state,
                                        TrialSpawnerBlockEntity &spawner) {
  const TrialSpawnerState current = trialSpawnerStateOf(state);
  const bool canSpawn = trialSpawnerCanSpawnInLevel(world);
  switch (current) {
  case TrialSpawnerState::Inactive:
    // `INACTIVE`：有可生成生物（nextSpawnData 或 spawn_potentials）才进入
    // `waiting_for_players`；否则保持未激活。
    return spawner.hasMobToSpawn() ? TrialSpawnerState::WaitingForPlayers
                                   : TrialSpawnerState::Inactive;
  case TrialSpawnerState::WaitingForPlayers: {
    if (!canSpawn) {
      resetTrialSpawnerStatistics(spawner);
      return current;
    }
    if (!spawner.hasMobToSpawn())
      return TrialSpawnerState::Inactive;
    tryDetectTrialPlayers(world, pos, state, spawner);
    return spawner.registeredPlayers.empty() ? current
                                             : TrialSpawnerState::Active;
  }
  case TrialSpawnerState::Active: {
    if (!canSpawn) {
      resetTrialSpawnerStatistics(spawner);
      return TrialSpawnerState::WaitingForPlayers;
    }
    if (!spawner.hasMobToSpawn())
      return TrialSpawnerState::Inactive;
    const int additionalPlayers =
        std::max(0, static_cast<int>(spawner.registeredPlayers.size()) - 1);
    tryDetectTrialPlayers(world, pos, state, spawner);
    if (spawner.ominous)
      spawnOminousItemSpawner(world, pos, spawner);

    const auto &config = spawner.activeConfig();
    const int totalMobs = config.calculateTargetTotalMobs(additionalPlayers);
    const int simultaneousMobs =
        config.calculateTargetSimultaneousMobs(additionalPlayers);
    if (spawner.totalMobsSpawned >= totalMobs) {
      if (spawner.currentMobs.empty()) {
        // 对齐 `TrialSpawnerState.java:94-97`：以遭遇结束时刻锚定唯一冷却截止点。
        spawner.cooldownEndsAt =
            world.gameTime() + spawner.targetCooldownLength;
        spawner.totalMobsSpawned = 0;
        spawner.nextMobSpawnsAt = 0;
        return TrialSpawnerState::WaitingForRewardEjection;
      }
    } else if (world.gameTime() >= spawner.nextMobSpawnsAt &&
               static_cast<int>(spawner.currentMobs.size()) <
                   simultaneousMobs) {
      if (auto uuid = spawnTrialSpawnerMob(world, pos, spawner)) {
        spawner.currentMobs.push_back(*uuid);
        ++spawner.totalMobsSpawned;
        spawner.nextMobSpawnsAt =
            world.gameTime() + config.ticksBetweenSpawn;
        // 对齐 `TrialSpawnerState.java:104-107`：每次成功生成后重抽下一条加权实体配置。
        if (config.spawnPotentials && config.spawnPotentials->isList() &&
            !config.spawnPotentials->asList().empty()) {
          if (const nbt::Tag *picked =
                  pickWeightedData(world, *config.spawnPotentials)) {
            spawner.spawnData = *picked;
            storageSetChanged(world, pos, BlockEntityType::TrialSpawner);
            world.notifyBlockEntityUpdate(pos);
          }
        }
      }
    }
    return current;
  }
  case TrialSpawnerState::WaitingForRewardEjection: {
    // `isReadyToOpenShutter(serverLevel, 40.0F, targetCooldownLength)`
    const std::int64_t cooldownStartedAt =
        spawner.cooldownEndsAt - spawner.targetCooldownLength;
    if (static_cast<float>(world.gameTime()) >=
        static_cast<float>(cooldownStartedAt) +
            static_cast<float>(
                TrialSpawnerBlockEntity::kDelayBeforeEjectAfterKillingLastMob)) {
      world.playSound("minecraft:block.trial_spawner.open_shutter",
                      SoundSource::Blocks, pos, 1.0f, 1.0f);
      return TrialSpawnerState::EjectingReward;
    }
    return current;
  }
  case TrialSpawnerState::EjectingReward: {
    // `isReadyToEjectItems(serverLevel, TIME_BETWEEN_EACH_EJECTION, targetCooldownLength)`
    const std::int64_t cooldownStartedAt =
        spawner.cooldownEndsAt - spawner.targetCooldownLength;
    if (std::fmod(
            static_cast<float>(world.gameTime() - cooldownStartedAt),
            static_cast<float>(
                TrialSpawnerBlockEntity::kTimeBetweenEachEjection)) != 0.0f) {
      return current;
    }
    if (spawner.registeredPlayers.empty()) {
      world.playSound("minecraft:block.trial_spawner.close_shutter",
                      SoundSource::Blocks, pos, 1.0f, 1.0f);
      spawner.ejectingLootTable.reset();
      return TrialSpawnerState::Cooldown;
    }
    if (!spawner.ejectingLootTable)
      spawner.ejectingLootTable = pickTrialSpawnerLootTable(world, spawner);
    if (spawner.ejectingLootTable)
      ejectTrialSpawnerReward(world, pos, spawner,
                              *spawner.ejectingLootTable);
    spawner.registeredPlayers.erase(spawner.registeredPlayers.begin());
    return current;
  }
  case TrialSpawnerState::Cooldown: {
    // 对齐 `TrialSpawnerState.java:139-151`：普通冷却期间继续节流检测不祥之兆并可直接转入 ACTIVE。
    tryDetectTrialPlayers(world, pos, state, spawner);
    if (!spawner.registeredPlayers.empty()) {
      spawner.totalMobsSpawned = 0;
      spawner.nextMobSpawnsAt = 0;
      return TrialSpawnerState::Active;
    }
    if (world.gameTime() >= spawner.cooldownEndsAt) {
      if (spawner.ominous) {
        BlockState updated = state.with(PropertyKind::Ominous,
                                        std::uint8_t{0});
        if (!(updated == state))
          world.setBlock(pos, updated, 3);
        state = updated;
        spawner.cachedState = updated;
        spawner.ominous = false;
      }
      spawner.currentMobs.clear();
      spawner.spawnData.reset();
      resetTrialSpawnerStatistics(spawner);
      return TrialSpawnerState::WaitingForPlayers;
    }
    return current;
  }
  }
  return current;
}

} // namespace

void trialSpawnerTickServer(World &world, Pos pos, const BlockState &state,
                            BlockEntity &be) {
  auto *spawner = asTrialSpawner(be);
  if (!spawner)
    return;
  BlockState currentState = state;
  spawner->ominous = currentState.getView("ominous", "false") == "true";

  // `TrialSpawner.tickServer` 开头：丢弃已死亡/被移除/过远的生物记录。
  bool untracked = false;
  for (auto it = spawner->currentMobs.begin();
       it != spawner->currentMobs.end();) {
    Entity *entity = findEntityByUuid(world, *it);
    bool tooFar = false;
    if (entity) {
      const Pos entityPos = entity->blockPosition();
      const double dx = static_cast<double>(entityPos.x - pos.x);
      const double dy = static_cast<double>(entityPos.y - pos.y);
      const double dz = static_cast<double>(entityPos.z - pos.z);
      tooFar = dx * dx + dy * dy + dz * dz >
               TrialSpawnerBlockEntity::kMaxMobTrackingDistance *
                   TrialSpawnerBlockEntity::kMaxMobTrackingDistance;
    }
    const bool drop = entity == nullptr || !entity->isAlive() ||
                      entity->isRemoved() || tooFar;
    if (drop) {
      it = spawner->currentMobs.erase(it);
      untracked = true;
    } else {
      ++it;
    }
  }
  if (untracked) {
    spawner->nextMobSpawnsAt =
        world.gameTime() + spawner->activeConfig().ticksBetweenSpawn;
  }

  const TrialSpawnerState current = trialSpawnerStateOf(currentState);
  const TrialSpawnerState next =
      tickTrialSpawnerState(world, pos, currentState, *spawner);
  if (next != current)
    applyTrialSpawnerState(world, pos, currentState, *spawner, next);
}

// ===========================================================================
// Vault（`VaultBlockEntity.java` + vault 包）
// ===========================================================================
} // namespace storage_detail

namespace {

// `ItemStack.CODEC.listOf()`：`items_to_eject` 是 compound 列表。
nbt::Tag encodeVaultItemList(const std::vector<ItemStack> &items) {
  nbt::Tag list = nbt::Tag::makeList(10);
  for (const ItemStack &stack : items) {
    if (stack.empty())
      continue;
    list.asList().push_back(encodeItemStackField(stack));
  }
  return list;
}

std::vector<ItemStack> decodeVaultItemList(const nbt::Tag *tag) {
  std::vector<ItemStack> items;
  if (!tag || !tag->isList())
    return items;
  for (const nbt::Tag &entry : tag->asList()) {
    if (auto stack = decodeItemStackField(entry))
      items.push_back(std::move(*stack));
  }
  return items;
}

double readVaultDouble(const nbt::Tag &tag, std::string_view key,
                       double fallback) {
  const nbt::Tag *value = tag.get(std::string(key));
  if (!value || !value->isNumeric())
    return fallback;
  return value->isInteger() ? static_cast<double>(value->asNumber())
                            : value->asReal();
}

std::int64_t readVaultLong(const nbt::Tag &tag, std::string_view key,
                           std::int64_t fallback) {
  const nbt::Tag *value = tag.get(std::string(key));
  return value && value->isInteger()
             ? static_cast<std::int64_t>(value->asNumber())
             : fallback;
}

std::int32_t readVaultInt(const nbt::Tag &tag, std::string_view key,
                          std::int32_t fallback) {
  const nbt::Tag *value = tag.get(std::string(key));
  return value && value->isInteger() ? static_cast<std::int32_t>(value->asNumber())
                                     : fallback;
}

const ItemStack *vaultHeldItem(const BlockUseContext &ctx) {
  return (ctx.heldItem && !ctx.heldItem->empty()) ? ctx.heldItem : nullptr;
}

bool vaultBoolProperty(const BlockState &state, std::string_view name) {
  return state.getView(name, "false") == "true";
}

const LootTable *vaultLootTable(World &world, std::string_view id) {
  if (id.empty())
    return nullptr;
  return world.lootTables().find(std::string(id));
}

std::vector<ItemStack> vaultRollLoot(World &world, Pos pos,
                                     std::string_view tableId,
                                     const ServerPlayer *player,
                                     const ItemStack *tool = nullptr) {
  std::vector<ItemStack> loot;
  const LootTable *table = vaultLootTable(world, tableId);
  if (!table)
    return loot;
  LootParams params;
  params.world = &world;
  params.origin = Vec3{pos.x + 0.5, pos.y + 0.5, pos.z + 0.5};
  if (player) {
    params.thisEntity = const_cast<ServerPlayer *>(player);
    params.luck = static_cast<float>(player->attributeValue(AttributeId::Luck));
  }
  if (tool)
    params.tool = tool;
  loot = table->getRandomItems(params);
  loot.erase(std::remove_if(loot.begin(), loot.end(),
                            [](const ItemStack &stack) {
                              return stack.empty();
                            }),
             loot.end());
  return loot;
}

// `VaultBlockEntity.Server.cycleDisplayItemFromLootTable`：ACTIVE 且配置有钥匙时按
// `override_loot_table_to_display` 优先的 loot table 轮换展示物品。
bool vaultCycleDisplayItem(World &world, Pos pos, VaultBlockEntity &vault,
                           VaultState state, bool /*ominous*/) {
  if (state != VaultState::Active || vault.config.keyItem.empty()) {
    if (!vault.sharedData.displayItem.empty()) {
      vault.sharedData.displayItem = ItemStack{};
      return true;
    }
    return false;
  }
  const std::string &tableId = vault.config.overrideLootTableToDisplay
                                   ? *vault.config.overrideLootTableToDisplay
                                   : vault.config.lootTable;
  std::vector<ItemStack> results = vaultRollLoot(world, pos, tableId, nullptr);
  ItemStack display;
  if (!results.empty()) {
    display = results[static_cast<std::size_t>(
        world.random.nextInt(static_cast<int>(results.size())))];
  }
  if (vault.sharedData.displayItem == display)
    return false;
  vault.sharedData.displayItem = std::move(display);
  return true;
}

// `VaultSharedData.updateConnectedPlayersWithinRange`：收集未奖励过的
// 非旁观者玩家（对应 VaultConfig.java:45 `PlayerDetector.INCLUDING_CREATIVE_PLAYERS`）。
bool vaultUpdateConnectedPlayers(World &world, Pos pos, VaultBlockEntity &vault,
                                 double range) {
  std::vector<VaultUuid> connected;
  for (Entity *entity : world.players()) {
    auto *player = dynamic_cast<ServerPlayer *>(entity);
    if (!player || !player->isAlive() || player->isRemoved() ||
        player->spectator)
      continue;
    const Pos playerPos = player->blockPosition();
    const double dx = static_cast<double>(playerPos.x - pos.x);
    const double dy = static_cast<double>(playerPos.y - pos.y);
    const double dz = static_cast<double>(playerPos.z - pos.z);
    // `BlockPos.closerThan(pos, range)` 是严格小于。
    if (dx * dx + dy * dy + dz * dz >= range * range)
      continue;
    if (vault.serverData.hasRewardedPlayer(player->uuid))
      continue;
    if (std::find(connected.begin(), connected.end(), player->uuid) !=
        connected.end())
      continue;
    connected.push_back(player->uuid);
  }
  if (connected == vault.sharedData.connectedPlayers)
    return false;
  vault.sharedData.connectedPlayers = std::move(connected);
  return true;
}

void vaultPlaySound(World &world, Pos pos, std::string_view soundId) {
  world.playSound(soundId, SoundSource::Blocks, pos, 1.0f, 1.0f);
}

// `VaultBlockEntity.Server.playInsertFailSound`：15 刻节流。
void vaultPlayInsertFailSound(World &world, Pos pos, VaultBlockEntity &vault,
                              std::string_view soundId) {
  if (world.gameTime() >= vault.serverData.lastInsertFailTimestamp + 15) {
    vaultPlaySound(world, pos, soundId);
    vault.serverData.lastInsertFailTimestamp = world.gameTime();
  }
}

// `VaultState.onTransition`：先 onExit(from)，再 `setBlock` 并 onEnter(to)。
void vaultApplyState(World &world, Pos pos, const BlockState &from,
                     VaultState to, VaultBlockEntity &vault, bool ominous) {
  const VaultState previous = vaultStateOf(from);
  // EJECTING.onExit：关闸门。
  if (previous == VaultState::Ejecting)
    vaultPlaySound(world, pos, "minecraft:block.vault.close_shutter");

  BlockState updated =
      from.with(PropertyKind::VaultState, static_cast<std::uint8_t>(to));
  world.setBlock(pos, updated, 3);
  vault.cachedState = updated;

  switch (to) {
  case VaultState::Inactive:
    // INACTIVE.onEnter：清空展示物品并发出 3016。
    vault.sharedData.displayItem = ItemStack{};
    world.levelEvent(LevelEvents::ANIMATION_VAULT_DEACTIVATE, pos,
                     ominous ? 1 : 0);
    vaultPlaySound(world, pos, "minecraft:block.vault.deactivate");
    break;
  case VaultState::Active:
    // ACTIVE.onEnter：没有展示物品时立刻从战利品表补一个，并发出 3015。
    if (!vault.sharedData.hasDisplayItem())
      vaultCycleDisplayItem(world, pos, vault, VaultState::Active, ominous);
    world.levelEvent(LevelEvents::ANIMATION_VAULT_ACTIVATE, pos,
                     ominous ? 1 : 0);
    vaultPlaySound(world, pos, "minecraft:block.vault.activate");
    break;
  case VaultState::Unlocking:
    vaultPlaySound(world, pos, "minecraft:block.vault.insert_item");
    break;
  case VaultState::Ejecting:
    vaultPlaySound(world, pos, "minecraft:block.vault.open_shutter");
    break;
  }
  storageSetChanged(world, pos, BlockEntityType::Vault);
  world.notifyBlockEntityUpdate(pos);
}

// `VaultState.EJECTING` 的产物弹射：物品实体 + 3017 + 音效。
void vaultEjectResultItem(World &world, Pos pos, ItemStack stack,
                          float ejectionProgress) {
  if (stack.empty())
    return;
  storage_detail::dispenseRewardItemUpward(world, pos, std::move(stack));
  world.levelEvent(LevelEvents::ANIMATION_VAULT_EJECT_ITEM, pos, 0);
  const float pitch = 0.8f + 0.4f * ejectionProgress;
  world.playSound("minecraft:block.vault.eject_item", SoundSource::Blocks, pos,
                  1.0f, pitch);
}

} // namespace

// --- VaultState ------------------------------------------------------------
std::string_view vaultStateName(VaultState state) noexcept {
  switch (state) {
  case VaultState::Inactive:
    return "inactive";
  case VaultState::Active:
    return "active";
  case VaultState::Unlocking:
    return "unlocking";
  case VaultState::Ejecting:
    return "ejecting";
  }
  return "inactive";
}

VaultState vaultStateFromName(std::string_view name) noexcept {
  if (name == "active")
    return VaultState::Active;
  if (name == "unlocking")
    return VaultState::Unlocking;
  if (name == "ejecting")
    return VaultState::Ejecting;
  return VaultState::Inactive;
}

VaultState vaultStateOf(const BlockState &state) noexcept {
  return vaultStateFromName(state.getView("vault_state", "inactive"));
}

// --- VaultConfig.cpp 对应实现 ---------------------------------------------
VaultConfig VaultConfig::defaults() { return VaultConfig{}; }

VaultConfig VaultConfig::fromTag(const nbt::Tag &tag) {
  VaultConfig config = defaults();
  if (!tag.isCompound())
    return config;
  if (const nbt::Tag *table = tag.get("loot_table"); table && table->isString())
    config.lootTable = std::string(table->asStringView());
  config.activationRange =
      readVaultDouble(tag, "activation_range", config.activationRange);
  config.deactivationRange =
      readVaultDouble(tag, "deactivation_range", config.deactivationRange);
  // `ItemStack.lenientOptionalFieldOf("key_item")`：存在 `config` 但省略 `key_item`
  // 时解码为空物品（禁用奖励）；只有整个 `config` 键缺失时才用 `VaultConfig::defaults()`。
  config.keyItem = ItemStack{};
  if (const nbt::Tag *key = tag.get("key_item")) {
    if (auto decoded = decodeItemStackField(*key))
      config.keyItem = std::move(*decoded);
  }
  config.overrideLootTableToDisplay.reset();
  if (const nbt::Tag *override = tag.get("override_loot_table_to_display");
      override && override->isString()) {
    config.overrideLootTableToDisplay =
        std::string(override->asStringView());
  }
  return config;
}

nbt::Tag VaultConfig::toTag() const {
  nbt::Tag out = nbt::Tag::makeCompound();
  const VaultConfig def = defaults();
  // `Codec.optionalFieldOf(name, default)` 在值等于缺省时不写键。
  if (lootTable != def.lootTable)
    nbt_util::putTag(out, "loot_table", nbt_util::strTag(lootTable));
  if (activationRange != def.activationRange)
    nbt_util::putTag(out, "activation_range",
                     nbt::Tag::makeDouble(activationRange));
  if (deactivationRange != def.deactivationRange)
    nbt_util::putTag(out, "deactivation_range",
                     nbt::Tag::makeDouble(deactivationRange));
  if (!keyItem.empty())
    nbt_util::putTag(out, "key_item", encodeItemStackField(keyItem));
  if (overrideLootTableToDisplay)
    nbt_util::putTag(out, "override_loot_table_to_display",
                     nbt_util::strTag(*overrideLootTableToDisplay));
  return out;
}

bool VaultConfig::operator==(const VaultConfig &other) const {
  return lootTable == other.lootTable &&
         activationRange == other.activationRange &&
         deactivationRange == other.deactivationRange &&
         keyItem == other.keyItem &&
         overrideLootTableToDisplay == other.overrideLootTableToDisplay;
}

// --- VaultSharedData ------------------------------------------------------
VaultSharedData VaultSharedData::fromTag(const nbt::Tag &tag) {
  VaultSharedData data;
  if (!tag.isCompound())
    return data;
  if (const nbt::Tag *display = tag.get("display_item")) {
    if (auto decoded = decodeItemStackField(*display))
      data.displayItem = std::move(*decoded);
  }
  data.connectedPlayers =
      storage_detail::decodeUuidList(tag.get("connected_players"));
  data.connectedParticlesRange = readVaultDouble(
      tag, "connected_particles_range", data.connectedParticlesRange);
  return data;
}

nbt::Tag VaultSharedData::toTag() const {
  nbt::Tag out = nbt::Tag::makeCompound();
  if (!displayItem.empty())
    nbt_util::putTag(out, "display_item", encodeItemStackField(displayItem));
  if (!connectedPlayers.empty())
    nbt_util::putTag(out, "connected_players",
                     storage_detail::encodeUuidList(connectedPlayers));
  if (connectedParticlesRange != kDefaultConnectedParticlesRange)
    nbt_util::putTag(out, "connected_particles_range",
                     nbt::Tag::makeDouble(connectedParticlesRange));
  return out;
}

bool VaultSharedData::isDefault() const {
  return displayItem.empty() && connectedPlayers.empty() &&
         connectedParticlesRange == kDefaultConnectedParticlesRange;
}

// --- VaultServerData ------------------------------------------------------
VaultServerData VaultServerData::fromTag(const nbt::Tag &tag) {
  VaultServerData data;
  if (!tag.isCompound())
    return data;
  data.rewardedPlayers =
      storage_detail::decodeUuidList(tag.get("rewarded_players"));
  data.stateUpdatingResumesAt =
      readVaultLong(tag, "state_updating_resumes_at", 0);
  data.itemsToEject = decodeVaultItemList(tag.get("items_to_eject"));
  data.totalEjectionsNeeded =
      readVaultInt(tag, "total_ejections_needed", 0);
  return data;
}

nbt::Tag VaultServerData::toTag() const {
  nbt::Tag out = nbt::Tag::makeCompound();
  if (!rewardedPlayers.empty())
    nbt_util::putTag(out, "rewarded_players",
                     storage_detail::encodeUuidList(rewardedPlayers));
  if (stateUpdatingResumesAt != 0)
    nbt_util::putTag(out, "state_updating_resumes_at",
                     nbt::Tag::makeLong(stateUpdatingResumesAt));
  if (!itemsToEject.empty())
    nbt_util::putTag(out, "items_to_eject", encodeVaultItemList(itemsToEject));
  if (totalEjectionsNeeded != 0)
    nbt_util::putTag(out, "total_ejections_needed",
                     nbt::Tag::makeInt(totalEjectionsNeeded));
  return out;
}

bool VaultServerData::isDefault() const {
  return rewardedPlayers.empty() && stateUpdatingResumesAt == 0 &&
         itemsToEject.empty() && totalEjectionsNeeded == 0;
}

bool VaultServerData::hasRewardedPlayer(const VaultUuid &uuid) const {
  return std::find(rewardedPlayers.begin(), rewardedPlayers.end(), uuid) !=
         rewardedPlayers.end();
}

void VaultServerData::addToRewardedPlayer(const VaultUuid &uuid) {
  if (hasRewardedPlayer(uuid)) {
    isDirty = true;
    return;
  }
  rewardedPlayers.push_back(uuid);
  // `VaultServerData.MAX_REWARD_PLAYERS` 的 FIFO 淘汰（LinkedOpenHashSet 迭代序）。
  while (static_cast<int>(rewardedPlayers.size()) > kMaxRewardPlayers)
    rewardedPlayers.erase(rewardedPlayers.begin());
  isDirty = true;
}

void VaultServerData::setItemsToEject(std::vector<ItemStack> items) {
  itemsToEject = std::move(items);
  totalEjectionsNeeded = static_cast<int>(itemsToEject.size());
  isDirty = true;
}

ItemStack VaultServerData::nextItemToEject() const {
  return itemsToEject.empty() ? ItemStack{} : itemsToEject.back();
}

ItemStack VaultServerData::popNextItemToEject() {
  if (itemsToEject.empty())
    return ItemStack{};
  ItemStack stack = std::move(itemsToEject.back());
  itemsToEject.pop_back();
  isDirty = true;
  return stack;
}

float VaultServerData::ejectionProgress() const {
  if (totalEjectionsNeeded <= 1)
    return 1.0f;
  const float inverse = static_cast<float>(
      static_cast<int>(itemsToEject.size()) - 1) /
      static_cast<float>(totalEjectionsNeeded - 1);
  return std::clamp(1.0f - inverse, 0.0f, 1.0f);
}

// --- VaultBlockEntity -----------------------------------------------------
ItemStack VaultBlockEntity::effectiveKeyItem(bool /*ominous*/) const {
  // 对齐 `VaultBlockEntity.Server.isValidToInsert`：始终直接比较 `config.keyItem`，
  // 不因方块状态 `ominous=true` 静默替换或丢弃组件。
  return config.keyItem;
}

namespace storage_detail {

// --- 持久化 ---------------------------------------------------------------
void vaultSave(const BlockEntity &be, nbt::Tag &out) {
  const auto &vault = static_cast<const VaultBlockEntity &>(be);
  // 三个子 compound 都是 `lenientOptionalFieldOf`：等于缺省时整块省略，
  // 保证空状态（`{id,x,y,z}`）逐字节往返。
  if (!(vault.config == VaultConfig::defaults()))
    nbt_util::putTag(out, "config", vault.config.toTag());
  if (!vault.sharedData.isDefault())
    nbt_util::putTag(out, "shared_data", vault.sharedData.toTag());
  if (!vault.serverData.isDefault())
    nbt_util::putTag(out, "server_data", vault.serverData.toTag());
}

void vaultLoad(BlockEntity &be, const nbt::Tag &in) {
  auto &vault = static_cast<VaultBlockEntity &>(be);
  vault.config = VaultConfig::defaults();
  vault.sharedData = VaultSharedData{};
  vault.serverData = VaultServerData{};
  if (const nbt::Tag *config = in.get("config"); config && !config->isEnd())
    vault.config = VaultConfig::fromTag(*config);
  if (const nbt::Tag *shared = in.get("shared_data");
      shared && !shared->isEnd()) {
    vault.sharedData = VaultSharedData::fromTag(*shared);
  }
  if (const nbt::Tag *server = in.get("server_data");
      server && !server->isEnd()) {
    vault.serverData = VaultServerData::fromTag(*server);
  }
}

bool vaultBuildUpdateTag(const BlockEntity &be, nbt::Tag &out) {
  const auto &vault = static_cast<const VaultBlockEntity &>(be);
  // `VaultBlockEntity.getUpdateTag`：`tag.store("shared_data", ...)`。
  // 只同步 `shared_data`，`server_data` 的奖励名单永不出网。
  nbt_util::putTag(out, "shared_data", vault.sharedData.toTag());
  return true;
}

// --- CommandBlock（CommandBlockEntity.java + BaseCommandBlock.java）-----
void commandBlockSave(const BlockEntity &be, nbt::Tag &out) {
  const auto &cmd = static_cast<const CommandBlockEntity &>(be);
  // 字段顺序严格对照 CommandBlockEntity.saveAdditional：
  // super.saveAdditional -> commandBlock.save(...) -> powered/conditionMet/auto。
  nbt_util::putTag(out, "Command", nbt_util::strTag(cmd.command));
  nbt_util::putTag(out, "SuccessCount", nbt::Tag::makeInt(cmd.successCount));
  // storeNullable(CustomName, ...)：未设置时整键省略。
  if (cmd.customName)
    nbt_util::putTag(out, "CustomName", *cmd.customName);
  nbt_util::putTag(out, "TrackOutput",
                   nbt::Tag::makeByte(cmd.trackOutput ? 1 : 0));
  // if (trackOutput) storeNullable("LastOutput", ...)。
  if (cmd.trackOutput && cmd.lastOutput)
    nbt_util::putTag(out, "LastOutput", *cmd.lastOutput);
  nbt_util::putTag(out, "UpdateLastExecution",
                   nbt::Tag::makeByte(cmd.updateLastExecution ? 1 : 0));
  // if (updateLastExecution && lastExecution != -1L) putLong(...)。
  if (cmd.updateLastExecution && cmd.lastExecution != -1)
    nbt_util::putTag(out, "LastExecution",
                     nbt::Tag::makeLong(cmd.lastExecution));
  nbt_util::putTag(out, "powered", nbt::Tag::makeByte(cmd.powered ? 1 : 0));
  nbt_util::putTag(out, "conditionMet",
                   nbt::Tag::makeByte(cmd.conditionMet ? 1 : 0));
  nbt_util::putTag(out, "auto", nbt::Tag::makeByte(cmd.automatic ? 1 : 0));
}

int commandBlockAnalogOutput(World &, Pos, const BlockState &,
                             const BlockEntity &be) {
  const auto &cmd = static_cast<const CommandBlockEntity &>(be);
  // 对齐 `CommandBlock.getAnalogOutputSignal`：直接返回未截断的 `successCount`。
  return cmd.successCount;
}

void commandBlockLoad(BlockEntity &be, const nbt::Tag &in) {
  auto &cmd = static_cast<CommandBlockEntity &>(be);
  cmd.command = std::string(nbt_util::getString(in, "Command").value_or(""));
  cmd.successCount = static_cast<int>(
      nbt_util::getInt(in, "SuccessCount").value_or(0));
  cmd.customName.reset();
  if (const nbt::Tag *name = in.get("CustomName"); name && tagHasText(*name))
    cmd.customName = *name;
  cmd.trackOutput = nbt_util::getBool(in, "TrackOutput").value_or(true);
  cmd.lastOutput.reset();
  // if (trackOutput) lastOutput = parse(...) else lastOutput = null。
  if (cmd.trackOutput) {
    if (const nbt::Tag *last = in.get("LastOutput"); last && tagHasText(*last))
      cmd.lastOutput = *last;
  }
  cmd.updateLastExecution =
      nbt_util::getBool(in, "UpdateLastExecution").value_or(true);
  cmd.lastExecution = cmd.updateLastExecution
                          ? nbt_util::getInt(in, "LastExecution").value_or(-1)
                          : -1;
  cmd.powered = nbt_util::getBool(in, "powered").value_or(false);
  cmd.conditionMet = nbt_util::getBool(in, "conditionMet").value_or(false);
  cmd.automatic = nbt_util::getBool(in, "auto").value_or(false);
}

// --- 服务端刻 -------------------------------------------------------------
void vaultTickServer(World &world, Pos pos, const BlockState &state,
                     BlockEntity &be) {
  auto &vault = static_cast<VaultBlockEntity &>(be);
  const bool ominous = vaultBoolProperty(state, "ominous");
  const VaultState current = vaultStateOf(state);

  bool sharedDirty = false;
  bool serverDirty = false;

  // `shouldCycleDisplayItem`：`gameTime % 20 == 0 && state == ACTIVE`，
  // 与状态更新暂停无关（原版在 tick 开头单独执行）。
  if (world.gameTime() % 20 == 0 && current == VaultState::Active) {
    if (vaultCycleDisplayItem(world, pos, vault, current, ominous))
      sharedDirty = true;
  }

  // `if (serverLevel.getGameTime() >= serverData.stateUpdatingResumesAt())`
  if (world.gameTime() >= vault.serverData.stateUpdatingResumesAt) {
    VaultState next = current;
    switch (current) {
    case VaultState::Inactive:
    case VaultState::Active: {
      const double range = current == VaultState::Inactive
                               ? vault.config.activationRange
                               : vault.config.deactivationRange;
      if (vaultUpdateConnectedPlayers(world, pos, vault, range))
        sharedDirty = true;
      vault.serverData.stateUpdatingResumesAt =
          world.gameTime() + VaultBlockEntity::kUpdateConnectedPlayersTickRate;
      serverDirty = true;
      next = vault.sharedData.hasConnectedPlayers() ? VaultState::Active
                                                    : VaultState::Inactive;
      break;
    }
    case VaultState::Unlocking:
      vault.serverData.stateUpdatingResumesAt =
          world.gameTime() +
          VaultBlockEntity::kDelayBeforeFirstEjectionTicks;
      serverDirty = true;
      next = VaultState::Ejecting;
      break;
    case VaultState::Ejecting:
      if (vault.serverData.itemsToEject.empty()) {
        vault.serverData.markEjectionFinished();
        // 原版在这一分支重跑 updateStateForConnectedPlayers(deactivationRange)，
        // 已被奖励的玩家不会再把 vault 重新点亮。
        if (vaultUpdateConnectedPlayers(world, pos, vault,
                                        vault.config.deactivationRange))
          sharedDirty = true;
        vault.serverData.stateUpdatingResumesAt =
            world.gameTime() +
            VaultBlockEntity::kUpdateConnectedPlayersTickRate;
        serverDirty = true;
        next = vault.sharedData.hasConnectedPlayers() ? VaultState::Active
                                                      : VaultState::Inactive;
      } else {
        const float progress = vault.serverData.ejectionProgress();
        ItemStack stack = vault.serverData.popNextItemToEject();
        vaultEjectResultItem(world, pos, std::move(stack), progress);
        vault.sharedData.displayItem = vault.serverData.nextItemToEject();
        sharedDirty = true;
        serverDirty = true;
        vault.serverData.stateUpdatingResumesAt =
            world.gameTime() +
            VaultBlockEntity::kDelayBetweenEjectionsTicks;
        next = VaultState::Ejecting;
      }
      break;
    }
    if (next != current) {
      vaultApplyState(world, pos, state, next, vault, ominous);
      sharedDirty = true;
      serverDirty = true;
    }
  }

  if (serverDirty || sharedDirty) {
    storageSetChanged(world, pos, BlockEntityType::Vault);
    if (sharedDirty)
      world.notifyBlockEntityUpdate(pos);
    vault.serverData.isDirty = false;
  }
}

// --- `VaultBlock.useItemOn` + `VaultBlockEntity.Server.tryInsertKey` ------
bool vaultUseItemOn(World &world, Pos pos, const BlockState &state,
                    const BlockUseContext &ctx) {
  auto vault = vaultEntityAt(world, pos);
  if (!vault)
    return false;
  const ItemStack *held = vaultHeldItem(ctx);
  if (!held || !held->item())
    return false;
  // 原版只在 `state == ACTIVE` 且手持非空时尝试插入。
  if (vaultStateOf(state) != VaultState::Active)
    return false;
  auto *player = dynamic_cast<ServerPlayer *>(ctx.sourceEntity);
  if (!player)
    return false;

  const ItemStack &key = vault->config.keyItem;
  // `canEjectReward`：空钥匙的 config 直接不处理。
  if (key.empty())
    return false;
  // `isValidToInsert`：同物品同组件且数量足够。
  if (!held->isSameItemSameComponents(key) || held->count < key.count) {
    vaultPlayInsertFailSound(world, pos, *vault,
                             "minecraft:block.vault.insert_item_fail");
    return true;
  }
  if (vault->serverData.hasRewardedPlayer(player->uuid)) {
    vaultPlayInsertFailSound(world, pos, *vault,
                             "minecraft:block.vault.reject_rewarded_player");
    return true;
  }

  std::vector<ItemStack> items = vaultRollLoot(
      world, pos, vault->config.lootTable, player, held);
  // 对应 `VaultBlockEntity.Server.tryInsertKey`：空结果不扣钥匙、不解锁、不记名。
  if (items.empty())
    return true;

  // `stackToInsert.consume(config.keyItem().getCount(), player)`：非创造模式
  // 才消耗；交互层通过 `consumeHeldItem` / `consumeHeldCount` 按配置数量扣减。
  if (!ctx.creative) {
    if (ctx.consumeHeldItem)
      *ctx.consumeHeldItem = true;
    if (ctx.consumeHeldCount)
      *ctx.consumeHeldCount = key.count;
  }

  vault->serverData.setItemsToEject(std::move(items));
  vault->sharedData.displayItem = vault->serverData.nextItemToEject();
  vault->serverData.addToRewardedPlayer(player->uuid);
  vault->serverData.stateUpdatingResumesAt =
      world.gameTime() + VaultBlockEntity::kUnlockingDelayTicks;
  // `sharedData.updateConnectedPlayersWithinRange(..., deactivationRange())`：
  // 刚被奖励的玩家立刻从连接集合里移除。
  vaultUpdateConnectedPlayers(world, pos, *vault,
                              vault->config.deactivationRange);

  BlockState updated = state.with(PropertyKind::VaultState,
                                  static_cast<std::uint8_t>(
                                      VaultState::Unlocking));
  world.setBlock(pos, updated, 3);
  vault->cachedState = updated;
  // 对齐 `VaultState.UNLOCKING.onEnter`：仅播放 `insert_item`；
  // `open_shutter` 仅在 +14 刻进入 `EJECTING` 回调时播放一次。
  vaultPlaySound(world, pos, "minecraft:block.vault.insert_item");
  storageSetChanged(world, pos, BlockEntityType::Vault);
  world.notifyBlockEntityUpdate(pos);
  return true;
}

std::shared_ptr<BlockEntity> createVault(Pos pos, const BlockState &state) {
  auto be = std::make_shared<VaultBlockEntity>(pos, state);
  be->cachedState = state;
  return be;
}

std::shared_ptr<BlockEntity> createCommandBlock(Pos pos, const BlockState &state) {
  auto be = std::make_shared<CommandBlockEntity>(pos, state);
  be->cachedState = state;
  // 对应 CommandBlock.newBlockEntity 后的 setAutomatic(this.automatic)：
  // 只有循环命令方块（REPEATING_COMMAND_BLOCK）的 automatic 为 true。
  // 原版 setAutomatic 在排刻前会 markConditionMet()；这里在创建时直接给出等价
  // 的首刻前置状态，保证放置后第一次 tick 就执行。
  be->automatic = state.is(Blocks::REPEATING_COMMAND_BLOCK);
  be->conditionMet = be->automatic;
  return be;
}

// ===========================================================================
// CreakingHeart 运行时（`CreakingHeartBlockEntity.java`）
// ===========================================================================
namespace {

Creaking *resolveBoundCreaking(
    World &world, const std::array<std::int32_t, 4> &uuid) {
  for (const auto &entity : world.entities) {
    if (!entity || entity->isRemoved() || entity->uuid != uuid)
      continue;
    if (auto *creaking = dynamic_cast<Creaking *>(entity.get()))
      return creaking;
  }
  return nullptr;
}

// 对应 `SpawnUtil.moveToPossibleSpawnPosition` + `ON_TOP_OF_COLLIDER_NO_LEAVES`
// (SpawnUtil.java:56-75, 98-100).
bool moveToPossibleSpawnPosition(World &world, int spawnRangeY, Pos &searchPos) {
  Pos abovePos = searchPos;
  BlockState aboveState = world.getBlock(abovePos);
  for (int y = spawnRangeY; y >= -spawnRangeY; --y) {
    searchPos.y -= 1;
    abovePos = searchPos.relative(Direction::Up);
    const BlockState currentState = world.getBlock(searchPos);
    const bool aboveFree =
        collisionShape(world, abovePos, aboveState).empty();
    const bool floorFull =
        faceSturdy(world, searchPos, currentState, Direction::Up,
                   SupportType::Full);
    const bool notLeaves =
        !currentState.block().isLeaves() &&
        !world.hasBlockTag(currentState, "minecraft:leaves").value_or(false);
    if (aboveFree && floorFull && notLeaves) {
      searchPos.y += 1;
      return true;
    }
    aboveState = currentState;
  }
  return false;
}

// 对应 `CreakingHeartBlockEntity.spawnProtector`（SpawnUtil.trySpawnMob 的
// SPAWNER / 5 次 / XZ=16 / Y=8 / ON_TOP_OF_COLLIDER_NO_LEAVES / checkCollisions=true）。
Creaking *spawnProtector(World &world, Pos pos) {
  const EntityType *creakingType = entityType("minecraft:creaking");
  for (int attempt = 0; attempt < CreakingHeartBlockEntity::kAttemptsPerSpawn;
       ++attempt) {
    const int dx = world.random.nextInt(
                       CreakingHeartBlockEntity::kSpawnRangeXZ * 2 + 1) -
                   CreakingHeartBlockEntity::kSpawnRangeXZ;
    const int dz = world.random.nextInt(
                       CreakingHeartBlockEntity::kSpawnRangeXZ * 2 + 1) -
                   CreakingHeartBlockEntity::kSpawnRangeXZ;
    Pos searchPos{pos.x + dx,
                  pos.y + CreakingHeartBlockEntity::kSpawnRangeY, pos.z + dz};
    if (!isWithinWorldBorder(searchPos) ||
        !moveToPossibleSpawnPosition(world, CreakingHeartBlockEntity::kSpawnRangeY,
                                     searchPos)) {
      continue;
    }
    const Vec3 spawnPos{searchPos.x + 0.5, static_cast<double>(searchPos.y),
                        searchPos.z + 0.5};
    if (creakingType != nullptr) {
      if (!world.noCollision(worldgen::spawnAabb(*creakingType, spawnPos.x,
                                                 spawnPos.y, spawnPos.z))) {
        continue;
      }
    } else {
      bool blocked = false;
      for (int dy = 0; dy < 3 && !blocked; ++dy) {
        const Pos cell{searchPos.x, searchPos.y + dy, searchPos.z};
        if (!collisionShape(world, cell, world.getBlock(cell)).empty())
          blocked = true;
      }
      if (blocked)
        continue;
    }

    auto entity = createEntityById(world, "minecraft:creaking", spawnPos);
    auto *creaking = dynamic_cast<Creaking *>(entity.get());
    if (!creaking)
      continue;
    entity->setPos(spawnPos);
    entity->oldPosition = spawnPos;
    entity->yaw = world.random.nextFloat() * 360.0f;
    entity->pitch = 0.0f;
    entity->setYHeadRot(entity->yaw);
    if (!creaking->checkSpawnRules(world, EntitySpawnReason::Spawner) ||
        !creaking->checkSpawnObstruction(world)) {
      creaking->discard();
      continue;
    }
    world.addEntity(entity);
    world.gameEvent(GameEventId::EntityPlace, spawnPos,
                    GameEventContext::of(creaking));
    world.broadcastEntityEvent(*creaking, std::uint8_t{60});
    creaking->setTransient(pos);
    return creaking;
  }
  return nullptr;
}

// 对应 `Util.shuffledCopy(Direction.values(), random)`。
std::array<Direction, 6> shuffledDirections(World &world) {
  std::array<Direction, 6> dirs{Direction::Down,  Direction::Up,
                                Direction::North, Direction::South,
                                Direction::West,  Direction::East};
  for (int i = static_cast<int>(dirs.size()) - 1; i > 0; --i) {
    const int j = world.random.nextInt(i + 1);
    std::swap(dirs[static_cast<std::size_t>(i)],
              dirs[static_cast<std::size_t>(j)]);
  }
  return dirs;
}

std::string_view multifaceFaceName(Direction dir) noexcept {
  switch (dir) {
  case Direction::Down:
    return "down";
  case Direction::Up:
    return "up";
  case Direction::North:
    return "north";
  case Direction::South:
    return "south";
  case Direction::West:
    return "west";
  case Direction::East:
    return "east";
  }
  return "up";
}

bool multifaceHasFace(const BlockState &state, Direction dir) {
  return state.getView(multifaceFaceName(dir), "false") == "true";
}

// 对应 `CreakingHeartBlockEntity.spreadResin`：从心 2 层 BFS，在相邻的空气/
// 水源面放置 `resin_clump`。成功返回放置位置。
std::optional<Pos> spreadResin(World &world, Pos origin) {
  std::vector<std::pair<Pos, int>> queue;
  std::vector<Pos> visited;
  queue.emplace_back(origin, 0);
  visited.push_back(origin);
  std::size_t head = 0;
  while (head < queue.size() &&
         queue.size() < static_cast<std::size_t>(
                             CreakingHeartBlockEntity::kMaxCount)) {
    const auto [node, depth] = queue[head++];
    // breadthFirstTraversal 的 visitor：把相邻的苍白橡木原木加入队列。
    if (depth < CreakingHeartBlockEntity::kMaxDepth) {
      for (Direction dir : shuffledDirections(world)) {
        const Pos neighbour = node.relative(dir);
        if (world.hasBlockTag(world.getBlock(neighbour),
                              "minecraft:pale_oak_logs")
                .value_or(false) &&
            std::find(visited.begin(), visited.end(), neighbour) ==
                visited.end()) {
          visited.push_back(neighbour);
          queue.emplace_back(neighbour, depth + 1);
        }
      }
    }
    // 只有原木节点才会尝试在相邻面放置树脂。
    if (!world.hasBlockTag(world.getBlock(node), "minecraft:pale_oak_logs")
             .value_or(false)) {
      continue;
    }
    for (Direction dir : shuffledDirections(world)) {
      const Pos neighbour = node.relative(dir);
      const Direction oppositeDir = opposite(dir);
      BlockState neighbourState = world.getBlock(neighbour);
      if (neighbourState.isAir()) {
        neighbourState = Blocks::RESIN_CLUMP.defaultState();
      } else if (neighbourState.is(Blocks::WATER) &&
                 spawnFluidStateAt(world, neighbour).isSource()) {
        neighbourState =
            Blocks::RESIN_CLUMP.defaultState().with("waterlogged", "true");
      }
      if (neighbourState.is(Blocks::RESIN_CLUMP) &&
          !multifaceHasFace(neighbourState, oppositeDir)) {
        world.setBlock(
            neighbour,
            neighbourState.with(multifaceFaceName(oppositeDir), "true"), 3);
        return neighbour;
      }
    }
  }
  return std::nullopt;
}

void emitCreakingTrailParticles(World &world, Pos pos, Creaking &creaking,
                                int count, bool towardsCreaking) {
  const std::int32_t rgb = towardsCreaking ? 16545810 : 6250335;
  const Aabb box = creaking.boundingBox();
  const double sx = box.maxX - box.minX;
  const double sy = box.maxY - box.minY;
  const double sz = box.maxZ - box.minZ;
  for (int i = 0; i < count; ++i) {
    Vec3 source{box.minX + world.random.nextDouble() * sx,
                box.minY + world.random.nextDouble() * sy,
                box.minZ + world.random.nextDouble() * sz};
    Vec3 destination{static_cast<double>(pos.x) + world.random.nextDouble(),
                     static_cast<double>(pos.y) + world.random.nextDouble(),
                     static_cast<double>(pos.z) + world.random.nextDouble()};
    if (towardsCreaking)
      std::swap(source, destination);
    const std::int32_t duration = world.random.nextInt(40) + 10;
    world.sendParticles("minecraft:trail", source, 1, Vec3{0.0, 0.0, 0.0}, 0.0f,
                        TrailParticlePayload{destination, rgb, duration},
                        /*overrideLimiter=*/true, /*alwaysShow=*/true);
  }
}

} // namespace


// --- CreakingHeart 运行时 --------------------------------------------------
void creakingHeartTickServer(World &world, Pos pos, const BlockState &state,
                             BlockEntity &be) {
  auto *heart = blockEntityCast<CreakingHeartBlockEntity>(&be);
  if (!heart)
    return;

  ++heart->ticksExisted;
  const int computedOutputSignal = heart->computeAnalogOutputSignal(world);
  if (heart->outputSignal != computedOutputSignal) {
    heart->outputSignal = computedOutputSignal;
    world.updateNeighbourForOutputSignal(pos, BlockRef(state.block()));
  }

  if (heart->hurtCooldown > 0)
    --heart->hurtCooldown;

  if (heart->emitter > 0) {
    if (heart->emitter > 50) {
      if (auto *creaking = heart->liveProtector(world)) {
        emitCreakingTrailParticles(world, pos, *creaking, 1, true);
        emitCreakingTrailParticles(world, pos, *creaking, 1, false);
      }
    }
    if (heart->emitter % CreakingHeartBlockEntity::kHurtCallInterval == 0 &&
        heart->emitterTarget.has_value()) {
      if (auto *creaking = heart->liveProtector(world)) {
        const auto box = creaking->boundingBox();
        heart->emitterTarget = Vec3{(box.minX + box.maxX) * 0.5,
                                    (box.minY + box.maxY) * 0.5,
                                    (box.minZ + box.maxZ) * 0.5};
      }
      const Vec3 heartPosition{pos.x + 0.5, static_cast<double>(pos.y) + 0.5,
                               pos.z + 0.5};
      const float progress =
          0.2f + 0.8f * static_cast<float>(
                             CreakingHeartBlockEntity::kHurtCallTotalTicks -
                             heart->emitter) /
                     100.0f;
      const Vec3 soundLocation =
          (heartPosition - *heart->emitterTarget) * progress +
          *heart->emitterTarget;
      const Pos soundPos{static_cast<int>(std::floor(soundLocation.x)),
                         static_cast<int>(std::floor(soundLocation.y)),
                         static_cast<int>(std::floor(soundLocation.z))};
      const float volume =
          static_cast<float>(heart->emitter) / 2.0f / 100.0f + 0.5f;
      world.playSound("minecraft:block.creaking_heart.hurt",
                      SoundSource::Blocks, soundPos, volume, 1.0f);
    }
    --heart->emitter;
  }

  if (heart->ticker-- >= 0)
    return;

  heart->ticker = CreakingHeartBlockEntity::kUpdateTicks +
                  world.random.nextInt(
                      CreakingHeartBlockEntity::kUpdateTicksVariance);

  // 对应 `CreakingHeartBlockEntity.updateCreakingState`：
  // 只有既缺少合格原木、又没有守护者引用时才转入 uprooted；已绑定的守护者按常规规则自行存活/消散。
  BlockState updatedState = state;
  if (!heart->hasRequiredLogs(world, pos, state) && !heart->creakingUuid) {
    updatedState = state.with("creaking_heart_state", "uprooted");
  } else {
    updatedState = state.with("creaking_heart_state",
                              heart->isCreakingActive(world) ? "awake"
                                                             : "dormant");
  }
  if (updatedState != state) {
    world.setBlock(pos, updatedState, 3);
    if (updatedState.getView("creaking_heart_state") == "uprooted")
      return;
  }

  if (!heart->creakingUuid) {
    if (updatedState.getView("creaking_heart_state") != "awake")
      return;
    // `serverLevel.isSpawningMonsters()` + `level.getNearestPlayer(pos.getX(), pos.getY(), pos.getZ(), 32.0, false)`：
    // 不排除创造模式玩家（仅排除旁观者），且以整数方块坐标为原点、严格 `< 32.0 * 32.0`。
    if (!world.rules.spawnMobs || !world.rules.spawnMonsters ||
        world.difficulty == Difficulty::Peaceful) {
      return;
    }
    bool playerNearby = false;
    const Vec3 heartOrigin{static_cast<double>(pos.x),
                           static_cast<double>(pos.y),
                           static_cast<double>(pos.z)};
    const double maxDistSqr =
        static_cast<double>(CreakingHeartBlockEntity::kPlayerDetectionRange) *
        static_cast<double>(CreakingHeartBlockEntity::kPlayerDetectionRange);
    for (const auto &entity : world.entities) {
      if (!entity || entity->isRemoved() || entity->isSpectator())
        continue;
      const auto *player = dynamic_cast<ServerPlayer *>(entity.get());
      if (!player)
        continue;
      if (player->distanceToSqr(heartOrigin) < maxDistSqr) {
        playerNearby = true;
        break;
      }
    }
    if (!playerNearby)
      return;
    if (auto *creaking = spawnProtector(world, pos)) {
      heart->creakingUuid = creaking->uuid;
      heart->ticksExisted = 0;
      world.playSound("minecraft:block.creaking_heart.spawn",
                      SoundSource::Blocks, pos, 1.0f, 1.0f);
      storageSetChanged(world, pos, BlockEntityType::CreakingHeart);
    }
    return;
  }

  auto *creaking = heart->liveProtector(world);
  if (!creaking)
    return;
  const double distance = std::sqrt(creaking->distanceToSqr(
      Vec3{pos.x + 0.5, static_cast<double>(pos.y), pos.z + 0.5}));
  if ((!heart->isCreakingActive(world) && !creaking->persistenceRequired) ||
      distance > static_cast<double>(
                     CreakingHeartBlockEntity::kDistanceCreakingTooFar) ||
      creaking->playerIsStuckInYou()) {
    creaking->tearDown(world);
    heart->creakingUuid.reset();
    storageSetChanged(world, pos, BlockEntityType::CreakingHeart);
  }
}

void creakingHeartRemoveProtector(World &world, CreakingHeartBlockEntity &heart,
                                  const DamageSource *damageSource) {
  if (!heart.creakingUuid)
    return;
  if (auto *creaking = resolveBoundCreaking(world, *heart.creakingUuid)) {
    if (damageSource == nullptr) {
      // Matches CreakingHeartBlockEntity.removeProtector(null) -> creaking.tearDown().
      creaking->tearDown(world);
    } else {
      // Matches CreakingHeartBlockEntity.removeProtector(damageSource)
      // (CreakingHeartBlockEntity.java:318-321) + Creaking.creakingDeathEffects
      // (Creaking.java:322-326): blame source, die(source), twitch sound,
      // setTearingDown(), setHealth(0.0f) -> 45-tick teardown in tickDeath().
      Entity *responsible = damageSource->causingEntity
                                ? damageSource->causingEntity
                                : damageSource->directEntity;
      if (responsible) {
        if (auto shared = responsible->weak_from_this().lock()) {
          if (dynamic_cast<ServerPlayer *>(responsible) != nullptr) {
            creaking->setLastHurtByPlayer(shared, 100);
          } else if (auto living =
                         std::dynamic_pointer_cast<LivingEntity>(shared)) {
            creaking->setLastHurtByMob(living);
          }
        }
      }
      creaking->die(world, *damageSource);
      world.playEntitySound("minecraft:entity.creaking.twitch",
                            SoundSource::Hostile, *creaking, 1.0f, 1.0f);
      creaking->setTearingDown();
      creaking->setHealth(0.0f);
    }
  }
  heart.creakingUuid.reset();
}

void creakingHeartPreRemove(World &world, Pos, const BlockState &,
                            BlockEntity &be, bool) {
  auto *heart = blockEntityCast<CreakingHeartBlockEntity>(&be);
  if (!heart)
    return;
  creakingHeartRemoveProtector(world, *heart, nullptr);
}

int creakingHeartAnalogOutput(World &, Pos, const BlockState &state,
                              const BlockEntity &be) {
  const auto *heart = blockEntityCast<CreakingHeartBlockEntity>(&be);
  if (!heart)
    return 0;
  // `CreakingHeartBlock.getAnalogOutputSignal`：uprooted 恒为 0。
  if (state.getView("creaking_heart_state") == "uprooted")
    return 0;
  return heart->outputSignal;
}

void creakingHeartHurt(World &world, Pos pos, CreakingHeartBlockEntity &heart) {
  if (!heart.creakingUuid)
    return;
  BlockState heartState = world.getBlock(pos);
  if (!heartState.is(Blocks::CREAKING_HEART))
    heartState = heart.cachedState;
  auto *creaking = resolveBoundCreaking(world, *heart.creakingUuid);
  if (!creaking)
    return;
  // `if (this.emitter <= 0)`：脉冲期间不能再次喷树脂（不再限制 natural 属性）。
  if (heart.emitter > 0 || heart.hurtCooldown > 0)
    return;
  emitCreakingTrailParticles(world, pos, *creaking, 20, false);
  if (heartState.getView("creaking_heart_state") == "awake") {
    // `nextIntBetweenInclusive(2, 3)`
    const int numberOfClumps = 2 + world.random.nextInt(2);
    for (int i = 0; i < numberOfClumps; ++i) {
      if (auto placed = spreadResin(world, pos)) {
        world.playSound("minecraft:block.resin.place", SoundSource::Blocks,
                        *placed, 1.0f, 1.0f);
        world.gameEvent(GameEventId::BlockPlace, *placed,
                        GameEventContext::of(heartState));
      }
    }
  }
  const auto box = creaking->boundingBox();
  heart.emitter = CreakingHeartBlockEntity::kHurtCallTotalTicks;
  heart.hurtCooldown = CreakingHeartBlockEntity::kHurtCallTotalTicks;
  heart.emitterTarget = Vec3{(box.minX + box.maxX) * 0.5,
                             (box.minY + box.maxY) * 0.5,
                             (box.minZ + box.maxZ) * 0.5};
}

bool isCreakingHeartWorldActive(const World &world) {
  // 26.1 `Timelines.OVERWORLD_DAY` 的 `CREAKING_ACTIVE` 轨道（12600..23400）；
  // `WeatherAttributes.THUNDER` 不修改 `CREAKING_ACTIVE`。
  if (!world.dimension().hasSkyLight || world.dimension().hasCeiling ||
      world.dimension().hasFixedTime)
    return false;
  std::int64_t dayTicks = world.dayTime() % 24000;
  if (dayTicks < 0)
    dayTicks += 24000;
  return dayTicks >= 12600 && dayTicks < 23401;
}

BlockState creakingHeartUpdateState(const BlockState &state, const World &world,
                                    Pos pos) {
  const bool hasLogs =
      CreakingHeartBlockEntity{}.hasRequiredLogs(world, pos, state);
  const bool disabled =
      state.getView("creaking_heart_state", "uprooted") == "uprooted";
  if (!hasLogs || !disabled)
    return state;
  return state.with("creaking_heart_state",
                    isCreakingHeartWorldActive(world) ? "awake" : "dormant");
}

std::optional<BlockState>
creakingHeartGetStateForPlacement(World &world, const Block &block,
                                 const BlockPlaceContext &ctx) {
  std::string_view axis = "y";
  if (ctx.clickedFace == Direction::East || ctx.clickedFace == Direction::West)
    axis = "x";
  else if (ctx.clickedFace == Direction::North ||
           ctx.clickedFace == Direction::South)
    axis = "z";
  return creakingHeartUpdateState(block.defaultState().with("axis", axis),
                                  world, ctx.targetPos);
}

BlockState creakingHeartUpdateShape(World &world, Pos pos,
                                    const BlockState &state, Direction, Pos,
                                    const BlockState &) {
  world.scheduleTick(pos, BlockRef(state.block()), 1);
  return state;
}

void creakingHeartTick(World &world, Pos pos, const BlockState &state,
                       Random &) {
  const BlockState newState = creakingHeartUpdateState(state, world, pos);
  if (!(newState == state))
    world.setBlock(pos, newState, 3);
}

void creakingHeartAffectNeighborsAfterRemoval(World &world, Pos pos,
                                              const BlockState &state, bool) {
  world.updateNeighbourForOutputSignal(pos, BlockRef(state.block()));
}

void creakingHeartPlayerWillDestroy(World &world, Pos pos,
                                    const BlockState &state, bool creative) {
  if (auto be = world.getBlockEntity<CreakingHeartBlockEntity>(pos)) {
    // Matches CreakingHeartBlock.playerWillDestroy (CreakingHeartBlock.java:178-185):
    // attribute protector removal to playerAttack damage so Creaking enters its
    // 45-tick teardown/death state instead of immediate discard.
    ServerPlayer *breaker = nullptr;
    const Vec3 center{pos.x + 0.5, pos.y + 0.5, pos.z + 0.5};
    double bestDistSq = std::numeric_limits<double>::max();
    for (Entity *e : world.players()) {
      auto *sp = dynamic_cast<ServerPlayer *>(e);
      if (!sp || sp->isRemoved() || sp->isSpectator())
        continue;
      const double d2 = sp->distanceToSqr(center);
      if (d2 < bestDistSq) {
        bestDistSq = d2;
        breaker = sp;
      }
    }
    const DamageSource source =
        DamageSource::fromKind(DamageKind::PlayerAttack, breaker, breaker);
    creakingHeartRemoveProtector(world, *be, &source);
    if (!creative && state.getView("natural", "false") == "true") {
      popBlockExperience(world, pos, 20 + world.random.nextInt(5));
    }
  }
}

void creakingHeartOnExplosionHit(World &world, Pos pos, const BlockState &state,
                                 const ExplosionHitContext &ctx) {
  if (ctx.interaction == ExplosionBlockInteraction::Destroy) {
    if (auto be = world.getBlockEntity<CreakingHeartBlockEntity>(pos)) {
      // Matches CreakingHeartBlock.onExplosionHit (CreakingHeartBlock.java:162-175):
      // attribute protector removal to the explosion's DamageSource.
      LivingEntity *indirect = explosionBlockIndirectSource(world, ctx);
      Entity *causing =
          indirect ? static_cast<Entity *>(indirect) : ctx.sourceEntity;
      const DamageSource source = DamageSource::fromKind(
          DamageKind::Explosion, ctx.sourceEntity, causing);
      creakingHeartRemoveProtector(world, *be, &source);
      if (const auto *player = dynamic_cast<const ServerPlayer *>(indirect)) {
        if (!player->creative && !player->isSpectator() &&
            state.getView("natural", "false") == "true") {
          popBlockExperience(world, pos, 20 + world.random.nextInt(5));
        }
      }
    }
    defaultExplosionDestroy(world, pos, state, ctx);
  }
}

// ===========================================================================
// BeaconBlockEntity.tick（服务端）
// ===========================================================================
namespace {

// BeaconBeamBlock 的 getColor().getTextureDiffuseColor()：信标本体为白色，
// 染色玻璃 / 染色玻璃板为对应 DyeColor 的 diffuse 颜色。
std::optional<int> beaconBeamTint(const BlockState &state) {
  if (state.is(Blocks::BEACON))
    return 0xFFFFFF;
  std::string_view name = state.nameView();
  constexpr std::string_view kPrefix = "minecraft:";
  if (name.starts_with(kPrefix))
    name.remove_prefix(kPrefix.size());
  constexpr std::string_view kPane = "_pane";
  if (name.ends_with(kPane))
    name.remove_suffix(kPane.size());
  struct Tint {
    std::string_view name;
    int color;
  };
  static constexpr Tint kTints[] = {
      {"white_stained_glass", 16383998},     {"orange_stained_glass", 16351261},
      {"magenta_stained_glass", 13061821},   {"light_blue_stained_glass", 3847130},
      {"yellow_stained_glass", 16701501},    {"lime_stained_glass", 8439583},
      {"pink_stained_glass", 15961002},      {"gray_stained_glass", 4673362},
      {"light_gray_stained_glass", 10329495},
      {"cyan_stained_glass", 1481884},       {"purple_stained_glass", 8991416},
      {"blue_stained_glass", 3949738},       {"brown_stained_glass", 8606770},
      {"green_stained_glass", 6192150},      {"red_stained_glass", 11546150},
      {"black_stained_glass", 1908001}};
  for (const Tint &tint : kTints)
    if (name == tint.name)
      return tint.color;
  return std::nullopt;
}

// ARGB.average：逐通道取平均（输入均已不透明）。
int beaconAverageColor(int a, int b) noexcept {
  const int ar = (a >> 16) & 0xFF, ag = (a >> 8) & 0xFF, ab = a & 0xFF;
  const int br = (b >> 16) & 0xFF, bg = (b >> 8) & 0xFF, bb = b & 0xFF;
  return ((ar + br) / 2) << 16 | ((ag + bg) / 2) << 8 | ((ab + bb) / 2);
}

// updateBase：逐层检查 y-step 平面上 (2*step+1)^2 个方块是否都在
// #minecraft:beacon_base_blocks 中。
int beaconUpdateBase(const World &world, int x, int y, int z) {
  int levels = 0;
  for (int step = 1; step <= BeaconBlockEntity::kMaxLevels; ++step) {
    const int ly = y - step;
    if (ly < world.minY())
      break;
    bool ok = true;
    for (int lx = x - step; lx <= x + step && ok; ++lx) {
      for (int lz = z - step; lz <= z + step; ++lz) {
        if (!world
                 .hasBlockTag(world.getBlock({lx, ly, lz}),
                              "minecraft:beacon_base_blocks")
                 .value_or(false)) {
          ok = false;
          break;
        }
      }
    }
    if (!ok)
      break;
    levels = step;
  }
  return levels;
}

// applyEffects（BeaconBlockEntity.java:240-268）
void beaconApplyEffects(World &world, Pos pos, int levels,
                        std::optional<MobEffectId> primaryPower,
                        std::optional<MobEffectId> secondaryPower) {
  if (!primaryPower)
    return;
  const double range = levels * 10.0 + 10.0;
  const int durationTicks = (9 + levels * 2) * 20;
  const int baseAmp =
      (levels >= 4 && primaryPower == secondaryPower) ? 1 : 0;
  const double worldHeight =
      static_cast<double>(world.maxY() - world.minY());
  // `new AABB(worldPosition).inflate(range).expandTowards(0.0, level.getHeight(), 0.0)`
  const Aabb bb = Aabb{static_cast<double>(pos.x), static_cast<double>(pos.y),
                       static_cast<double>(pos.z),
                       static_cast<double>(pos.x + 1),
                       static_cast<double>(pos.y + 1),
                       static_cast<double>(pos.z + 1)}
                      .inflate(range)
                      .expandTowards(Vec3{0.0, worldHeight, 0.0});
  std::vector<ServerPlayer *> players;
  for (Entity *entity : world.players()) {
    auto *player = dynamic_cast<ServerPlayer *>(entity);
    if (!player || player->isRemoved() || player->isSpectator() ||
        !player->boundingBox().intersects(bb))
      continue;
    players.push_back(player);
  }
  for (ServerPlayer *player : players) {
    player->addEffect(MobEffectInstance(*primaryPower, durationTicks, baseAmp,
                                        true, true));
  }
  if (levels >= 4 && primaryPower != secondaryPower && secondaryPower) {
    for (ServerPlayer *player : players) {
      player->addEffect(
          MobEffectInstance(*secondaryPower, durationTicks, 0, true, true));
    }
  }
}

void beaconPlaySound(World &world, Pos pos, std::string_view sound) {
  world.playSound(sound, SoundSource::Blocks, pos, 1.0f, 1.0f);
}

} // namespace

void beaconTickServer(World &world, Pos pos, const BlockState &,
                      BlockEntity &be) {
  auto &beacon = static_cast<BeaconBlockEntity &>(be);
  const int x = pos.x, y = pos.y, z = pos.z;
  if (!beacon.checkInitialized) {
    beacon.lastCheckY = world.minY() - 1;
    beacon.checkInitialized = true;
  }

  Pos checkPos;
  if (beacon.lastCheckY < y) {
    checkPos = pos;
    beacon.checkingBeamSections.clear();
    beacon.lastCheckY = pos.y - 1;
  } else {
    checkPos = {x, beacon.lastCheckY + 1, z};
  }

  int lastSection = beacon.checkingBeamSections.empty()
                        ? -1
                        : static_cast<int>(beacon.checkingBeamSections.size()) -
                              1;
  const int lastSetBlock =
      world.getHeight(HeightmapType::WorldSurface, x, z);

  for (int i = 0; i < BeaconBlockEntity::kBlocksCheckPerTick &&
                  checkPos.y <= lastSetBlock;
       ++i) {
    const BlockState state = world.getBlock(checkPos);
    if (const auto tint = beaconBeamTint(state)) {
      if (beacon.checkingBeamSections.size() <= 1) {
        beacon.checkingBeamSections.push_back(BeaconBeamSection{*tint, 1});
        lastSection = static_cast<int>(beacon.checkingBeamSections.size()) - 1;
      } else if (lastSection >= 0) {
        auto &section =
            beacon.checkingBeamSections[static_cast<std::size_t>(lastSection)];
        if (*tint == section.color) {
          ++section.height;
        } else {
          beacon.checkingBeamSections.push_back(BeaconBeamSection{
              beaconAverageColor(section.color, *tint), 1});
          lastSection =
              static_cast<int>(beacon.checkingBeamSections.size()) - 1;
        }
      }
    } else {
      const bool blocksLight =
          blockLightProperties(state).dampening >= 15 &&
          !state.is(Blocks::BEDROCK);
      if (lastSection < 0 || blocksLight) {
        beacon.checkingBeamSections.clear();
        beacon.lastCheckY = lastSetBlock;
        break;
      }
      ++beacon.checkingBeamSections[static_cast<std::size_t>(lastSection)]
          .height;
    }
    checkPos.y += 1;
    ++beacon.lastCheckY;
  }

  const int previousLevels = beacon.levels;
  if (world.gameTime() % BeaconBlockEntity::kAmbientIntervalTicks == 0) {
    if (!beacon.beamSections.empty())
      beacon.levels = beaconUpdateBase(world, x, y, z);
    if (beacon.levels > 0 && !beacon.beamSections.empty()) {
      beaconApplyEffects(world, pos, beacon.levels, beacon.primaryPower,
                         beacon.secondaryPower);
      beaconPlaySound(world, pos, "minecraft:block.beacon.ambient");
    }
  }

  if (beacon.lastCheckY >= lastSetBlock) {
    beacon.lastCheckY = world.minY() - 1;
    const bool wasActive = previousLevels > 0;
    beacon.beamSections = beacon.checkingBeamSections;
    const bool isActive = beacon.levels > 0;
    if (!wasActive && isActive) {
      beaconPlaySound(world, pos, "minecraft:block.beacon.activate");
      // Matches BeaconBlockEntity.java:196-198:
      // new AABB(x, y, z, x, y - 4, z).inflate(10.0, 5.0, 10.0)
      // -> CriteriaTriggers.CONSTRUCT_BEACON.trigger(player, entity.levels).
      const Aabb triggerBox =
          Aabb{static_cast<double>(x), static_cast<double>(y - 4),
               static_cast<double>(z), static_cast<double>(x),
               static_cast<double>(y), static_cast<double>(z)}
              .inflate(10.0, 5.0, 10.0);
      for (Entity *entity : world.entitiesIn(triggerBox)) {
        auto *player = dynamic_cast<ServerPlayer *>(entity);
        if (!player || player->isRemoved())
          continue;
        if (beacon.levels >= 1) {
          auto &prog = player->advancements["minecraft:nether/create_beacon"];
          prog.obtainedCriteria.insert("beacon");
          prog.done = true;
        }
        if (beacon.levels == 4) {
          auto &prog =
              player->advancements["minecraft:nether/create_full_beacon"];
          prog.obtainedCriteria.insert("beacon");
          prog.done = true;
        }
        if (player->onConstructBeacon)
          player->onConstructBeacon(beacon.levels);
      }
    } else if (wasActive && !isActive) {
      beaconPlaySound(world, pos, "minecraft:block.beacon.deactivate");
    }
  }
}

void beaconPreRemove(World &world, Pos pos, const BlockState &, BlockEntity &be,
                     bool) {
  const auto &beacon = static_cast<const BeaconBlockEntity &>(be);
  if (beacon.levels > 0 && !beacon.beamSections.empty())
    beaconPlaySound(world, pos, "minecraft:block.beacon.deactivate");
}

namespace {

bool conduitIsWaterAt(const World &world, Pos pos) {
  return fluidHasTag(fluidStateOf(world.getBlock(pos)).getType(),
                     FluidTag::Water);
}

// 对应 `Entity.isInWaterOrRain()`：`isInWater() || isInRain()`，其中
// `isInRain()` 检查脚部方块与包围盒顶部的降雨。
bool conduitIsInWaterOrRain(World &world, Entity &entity) {
  if (entity.isInWater(world))
    return true;
  const Pos base = entity.blockPosition();
  if (world.isRainingAt(base))
    return true;
  const Aabb box = entity.boundingBox();
  const int top = static_cast<int>(std::floor(box.maxY));
  return world.isRainingAt(Pos{base.x, top, base.z});
}

// 对应 `ConduitBlockEntity.updateShape`：3x3x3 必须全是水；5x5x5 的
// 3 个正交 5x5 环上统计 VALID_BLOCKS；>= 16 激活。
bool conduitUpdateShape(World &world, Pos worldPosition,
                        std::vector<Pos> &effectBlocks) {
  effectBlocks.clear();

  for (int ox = -1; ox <= 1; ++ox)
    for (int oy = -1; oy <= 1; ++oy)
      for (int oz = -1; oz <= 1; ++oz)
        if (!conduitIsWaterAt(world, Pos{worldPosition.x + ox,
                                         worldPosition.y + oy,
                                         worldPosition.z + oz}))
          return false;

  for (int ox = -2; ox <= 2; ++ox) {
    for (int oy = -2; oy <= 2; ++oy) {
      for (int oz = -2; oz <= 2; ++oz) {
        const int ax = std::abs(ox);
        const int ay = std::abs(oy);
        const int az = std::abs(oz);
        const bool inRing =
            (ax > 1 || ay > 1 || az > 1) &&
            ((ox == 0 && (ay == 2 || az == 2)) ||
             (oy == 0 && (ax == 2 || az == 2)) ||
             (oz == 0 && (ax == 2 || ay == 2)));
        if (!inRing)
          continue;
        const Pos testPos{worldPosition.x + ox, worldPosition.y + oy,
                          worldPosition.z + oz};
        const BlockState testBlock = world.getBlock(testPos);
        if (testBlock.is(Blocks::PRISMARINE) ||
            testBlock.is(Blocks::PRISMARINE_BRICKS) ||
            testBlock.is(Blocks::SEA_LANTERN) ||
            testBlock.is(Blocks::DARK_PRISMARINE))
          effectBlocks.push_back(testPos);
      }
    }
  }

  return effectBlocks.size() >=
         static_cast<std::size_t>(ConduitBlockEntity::kMinActiveSize);
}

// 对应 `ConduitBlockEntity.applyEffects`：range = size / 7 * 16。
void conduitApplyEffects(World &world, Pos worldPosition,
                         const std::vector<Pos> &effectBlocks) {
  const int effectRange =
      static_cast<int>(effectBlocks.size()) /
          ConduitBlockEntity::kEffectRangeStep *
      ConduitBlockEntity::kEffectRangeUnit;
  const double worldHeight =
      static_cast<double>(world.maxY() - world.minY());
  const Aabb bb{static_cast<double>(worldPosition.x),
                static_cast<double>(worldPosition.y),
                static_cast<double>(worldPosition.z),
                static_cast<double>(worldPosition.x + 1),
                static_cast<double>(worldPosition.y + 1),
                static_cast<double>(worldPosition.z + 1)};
  const Aabb query = bb.inflate(static_cast<double>(effectRange))
                         .expandTowards(Vec3{0.0, worldHeight, 0.0});
  const double rangeSqr =
      static_cast<double>(effectRange) * static_cast<double>(effectRange);
  for (Entity *entity : world.players()) {
    auto *player = dynamic_cast<ServerPlayer *>(entity);
    if (!player || player->isRemoved() || !player->boundingBox().intersects(query))
      continue;
    const Pos playerPos = player->blockPosition();
    const double dx = static_cast<double>(playerPos.x - worldPosition.x);
    const double dy = static_cast<double>(playerPos.y - worldPosition.y);
    const double dz = static_cast<double>(playerPos.z - worldPosition.z);
    if (dx * dx + dy * dy + dz * dz >= rangeSqr)
      continue;
    if (!conduitIsInWaterOrRain(world, *player))
      continue;
    player->addEffect(MobEffectInstance(MobEffectId::ConduitPower,
                                        ConduitBlockEntity::kEffectDuration, 0,
                                        /*ambient=*/true, /*visible=*/true));
  }
}

LivingEntity *conduitFindByUuid(World &world,
                               const std::array<std::int32_t, 4> &uuid) {
  for (const auto &entity : world.entities) {
    if (entity && entity->uuid == uuid)
      return dynamic_cast<LivingEntity *>(entity.get());
  }
  return nullptr;
}

// Matches Java `input instanceof Enemy` (ConduitBlockEntity.java:215):
// `Monster` subclasses plus `Slime`/`MagmaCube`, `Ghast`, `Phantom`, `Shulker`,
// `Hoglin`, and `EnderDragon`. Excludes non-`Enemy` monsters such as `ZombieNautilus`.
bool isConduitEnemy(const LivingEntity &living) {
  if (dynamic_cast<const Monster *>(&living) != nullptr)
    return true;
  const std::string_view id = living.typeName();
  return id == "minecraft:slime" || id == "minecraft:magma_cube" ||
         id == "minecraft:ghast" || id == "minecraft:phantom" ||
         id == "minecraft:shulker" || id == "minecraft:hoglin" ||
         id == "minecraft:ender_dragon";
}

// 对应 `ConduitBlockEntity.selectNewTarget`：8 格 AABB 内的存活敌对生物（Enemy），
// 且处于水中/雨中；随机取一个。
std::optional<std::array<std::int32_t, 4>>
conduitSelectNewTarget(World &world, Pos pos) {
  const Aabb query = Aabb{static_cast<double>(pos.x), static_cast<double>(pos.y),
                          static_cast<double>(pos.z),
                          static_cast<double>(pos.x + 1),
                          static_cast<double>(pos.y + 1),
                          static_cast<double>(pos.z + 1)}
                         .inflate(static_cast<double>(
                             ConduitBlockEntity::kKillRange));
  std::vector<LivingEntity *> candidates;
  for (Entity *entity : world.entitiesIn(query)) {
    auto *living = dynamic_cast<LivingEntity *>(entity);
    if (!living || !living->isAlive())
      continue;
    if (!isConduitEnemy(*living))
      continue;
    if (!conduitIsInWaterOrRain(world, *living))
      continue;
    candidates.push_back(living);
  }
  if (candidates.empty())
    return std::nullopt;
  const int index = world.random.nextInt(static_cast<int>(candidates.size()));
  return candidates[static_cast<std::size_t>(index)]->uuid;
}

// 对应 `ConduitBlockEntity.updateDestroyTarget`。
std::optional<std::array<std::int32_t, 4>>
conduitUpdateDestroyTarget(World &world, Pos pos,
                           const std::optional<std::array<std::int32_t, 4>> &target,
                           bool isActive) {
  if (!isActive)
    return std::nullopt;
  if (!target)
    return conduitSelectNewTarget(world, pos);
  LivingEntity *targetEntity = conduitFindByUuid(world, *target);
  if (!targetEntity || !targetEntity->isAlive())
    return std::nullopt;
  const Pos targetPos = targetEntity->blockPosition();
  const double dx = static_cast<double>(targetPos.x - pos.x);
  const double dy = static_cast<double>(targetPos.y - pos.y);
  const double dz = static_cast<double>(targetPos.z - pos.z);
  const double range = static_cast<double>(ConduitBlockEntity::kKillRange);
  return dx * dx + dy * dy + dz * dz < range * range
             ? target
             : std::nullopt;
}

void conduitUpdateAndAttackTarget(World &world, Pos pos,
                                  ConduitBlockEntity &conduit,
                                  bool hunting) {
  const auto newTarget = conduitUpdateDestroyTarget(world, pos,
                                                    conduit.targetUuid, hunting);
  LivingEntity *targetEntity =
      newTarget ? conduitFindByUuid(world, *newTarget) : nullptr;
  if (targetEntity) {
    world.playSound("minecraft:block.conduit.attack.target",
                    SoundSource::Blocks, targetEntity->position, 1.0f, 1.0f);
    targetEntity->hurtServer(world, DamageSource::fromKind(DamageKind::Magic),
                             4.0f);
  }
  if (newTarget != conduit.targetUuid) {
    conduit.targetUuid = newTarget;
    world.notifyBlockEntityUpdate(pos);
  }
}

void conduitPlaySound(World &world, Pos pos, std::string_view sound) {
  world.playSound(sound, SoundSource::Blocks, pos, 1.0f, 1.0f);
}

} // namespace

void conduitTickServer(World &world, Pos pos, const BlockState &,
                       BlockEntity &be) {
  auto &conduit = static_cast<ConduitBlockEntity &>(be);
  ++conduit.tickCount;
  const std::int64_t gameTime = world.gameTime();
  if (gameTime % 40 == 0) {
    const bool active = conduitUpdateShape(world, pos, conduit.effectBlocks);
    if (active != conduit.isActive)
      conduitPlaySound(world, pos,
                       active ? "minecraft:block.conduit.activate"
                              : "minecraft:block.conduit.deactivate");
    conduit.isActive = active;
    conduit.isHunting =
        conduit.effectBlocks.size() >=
        static_cast<std::size_t>(ConduitBlockEntity::kMinKillSize);
    // 对应 `ConduitBlockEntity.serverTick`（ConduitBlockEntity.java:106-109）：
    // 仅在 `active` 时应用效果并更新/清空 `destroyTarget`；失活时不清空已存目标 UUID。
    if (active) {
      conduitApplyEffects(world, pos, conduit.effectBlocks);
      conduitUpdateAndAttackTarget(world, pos, conduit, conduit.isHunting);
    }
  }

  if (conduit.isActive) {
    if (gameTime % 80 == 0)
      conduitPlaySound(world, pos, "minecraft:block.conduit.ambient");
    if (gameTime > conduit.nextAmbientSoundActivation) {
      conduit.nextAmbientSoundActivation =
          gameTime + 60 + world.random.nextInt(40);
      conduitPlaySound(world, pos, "minecraft:block.conduit.ambient.short");
    }
  }
}

} // namespace storage_detail

} // namespace tuff
