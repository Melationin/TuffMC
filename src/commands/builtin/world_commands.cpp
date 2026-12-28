#include "tuff/commands/builtin_commands.hpp"
#ifdef TUFF_CARPET
#include "mods/carpet/building.hpp"
#endif
#include "tuff/commands/command.hpp"
#include "tuff/commands/command_arguments.hpp"
#include "tuff/commands/string_reader.hpp"
#include "tuff/core/tag_registry.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/chunk/chunk_section.hpp"
#include "tuff/world/chunk/storage.hpp"
#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/recipe.hpp"
#include "tuff/world/level/dimension.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "tuff/world/level/server_worlds.hpp"
#include "tuff/world/level/tickets.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_chunk_manager.hpp"
#include "tuff/world/loot/random_sequences.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <limits>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tuff::command {
namespace {

constexpr int kMaxBlockModifications = 32768;

int resolveMaxBlockModifications(const Context &ctx,
                                 const World *world) noexcept {
  const int raw = ctx.gameRules
                      ? ctx.gameRules->maxBlockModifications
                      : (world ? world->rules.maxBlockModifications
                               : kMaxBlockModifications);
  return std::max(1, raw);
}
#ifdef TUFF_CARPET
const int &kMaxForceLoadChunks = carpet::forceloadLimit;
#else
constexpr int kMaxForceLoadChunks = 256;
#endif
constexpr int kMaxHorizontalCoord = 30000000;
constexpr int kMaxSpawnableY = 20000000;

World *resolveWorld(const Context &ctx, const Source &source) noexcept {
  return source.world ? source.world : ctx.world;
}

World *findDimensionWorld(const Context &ctx, std::string_view rawId) {
  if (!ctx.worlds)
    return nullptr;
  std::string normalized;
  try {
    normalized = normalizeDimensionId(rawId);
  } catch (...) {
    return nullptr;
  }
  if (DimensionLevel *level = ctx.worlds->find(normalized))
    return level->world.get();
  return nullptr;
}

std::string worldDimensionName(const World &world) {
  return world.dimensionId().empty() ? std::string("minecraft:overworld")
                                     : world.dimensionId();
}

bool isInWorldBounds(const World &world, Pos pos) noexcept {
  return pos.y >= world.minY() && pos.y < world.maxY() &&
         pos.x >= -kMaxHorizontalCoord && pos.x < kMaxHorizontalCoord &&
         pos.z >= -kMaxHorizontalCoord && pos.z < kMaxHorizontalCoord;
}

bool isInSpawnableBounds(Pos pos) noexcept {
  return pos.y >= -kMaxSpawnableY && pos.y < kMaxSpawnableY &&
         pos.x >= -kMaxHorizontalCoord && pos.x < kMaxHorizontalCoord &&
         pos.z >= -kMaxHorizontalCoord && pos.z < kMaxHorizontalCoord;
}

constexpr int chunkCoord(int v) noexcept { return v >> 4; }

bool checkLoadedPos(const World &world, Pos pos, Source &source) {
  if (!world.isChunkLoaded(chunkCoord(pos.x), chunkCoord(pos.z))) {
    source.failure("argument.pos.unloaded");
    return false;
  }
  if (!isInWorldBounds(world, pos)) {
    source.failure("argument.pos.outofworld");
    return false;
  }
  return true;
}

bool hasChunksAt(const World &world, Pos a, Pos b) {
  // Matches LevelReader.hasChunksAt (LevelReader.java:189-214):
  // Y-range only needs to intersect [minY, maxY - 1] (y1 >= getMinY() && y0 <= getMaxY());
  // individual out-of-build-height blocks are skipped by Level.setBlock.
  const int minY = std::min(a.y, b.y);
  const int maxY = std::max(a.y, b.y);
  if (maxY < world.minY() || minY >= world.maxY())
    return false;
  const int minX = std::min(a.x, b.x);
  const int maxX = std::max(a.x, b.x);
  const int minZ = std::min(a.z, b.z);
  const int maxZ = std::max(a.z, b.z);
  if (minX < -kMaxHorizontalCoord || maxX >= kMaxHorizontalCoord ||
      minZ < -kMaxHorizontalCoord || maxZ >= kMaxHorizontalCoord) {
    return false;
  }
  const int minCx = chunkCoord(minX);
  const int maxCx = chunkCoord(maxX);
  const int minCz = chunkCoord(minZ);
  const int maxCz = chunkCoord(maxZ);
  for (int cx = minCx; cx <= maxCx; ++cx) {
    for (int cz = minCz; cz <= maxCz; ++cz) {
      if (!world.isChunkLoaded(cx, cz))
        return false;
    }
  }
  return true;
}

// Matches ServerLevel.updateNeighboursOnBlockSet (ServerLevel.java:844-856).
void updateNeighboursOnBlockSet(World &world, Pos pos,
                                const BlockState &oldState) {
  const BlockState newState = world.getBlock(pos);
  if (!oldState.sameBlock(newState)) {
    world.affectNeighborsAfterRemoval(pos, oldState, false);
  }
  world.updateNeighborsAt(pos, newState.block());
  if (newState.block().hasAnalogOutputSignal()) {
    world.updateNeighbourForOutputSignal(pos, newState.block());
  }
}

// Matches Level.destroyBlock (Level.java:283-305).
bool destroyBlock(World &world, Pos pos, bool dropResources) {
  const BlockState blockState = world.getBlock(pos);
  if (blockState.isAir())
    return false;
  if (!blockState.is(Blocks::FIRE) && !blockState.is(Blocks::SOUL_FIRE)) {
    world.levelEventBlockState(LevelEvents::PARTICLES_DESTROY_BLOCK, pos,
                               blockState);
  }
  if (dropResources && world.rules.blockDrops) {
    BlockLootOptions opts;
    const auto be = world.getBlockEntity(pos);
    opts.blockEntity = be.get();
    world.dropBlockLoot(pos, blockState, opts);
  }
  const bool destroyed = world.removeBlock(pos, false);
  if (destroyed) {
    world.gameEvent(GameEventId::BlockDestroy, pos);
  }
  return destroyed;
}

bool nbtEqualRecursive(const nbt::Tag &a, const nbt::Tag &b) {
  if (a.type() != b.type())
    return false;
  switch (a.type()) {
  case 0:
    return true;
  case 1:
  case 2:
  case 3:
  case 4:
    return a.asNumber() == b.asNumber();
  case 5:
  case 6:
    return a.asReal() == b.asReal();
  case 7:
    return a.asBytes() == b.asBytes();
  case 8:
    return a.asString() == b.asString();
  case 9: {
    const auto &la = a.asList();
    const auto &lb = b.asList();
    if (la.size() != lb.size())
      return false;
    for (std::size_t i = 0; i < la.size(); ++i) {
      if (!nbtEqualRecursive(la[i], lb[i]))
        return false;
    }
    return true;
  }
  case 10: {
    const auto &ca = a.asCompound();
    const auto &cb = b.asCompound();
    if (ca.size() != cb.size())
      return false;
    for (const auto &[k, v] : ca) {
      const auto it = cb.find(k);
      if (it == cb.end() || !nbtEqualRecursive(v, it->second))
        return false;
    }
    return true;
  }
  case 11:
    return a.asInts() == b.asInts();
  case 12:
    return a.asLongs() == b.asLongs();
  default:
    return false;
  }
}

bool applyBlockEntityNbtAt(World &world, Pos pos, const BlockState &state,
                           const nbt::Tag &rawNbt) {
  if (!state.block().hasBlockEntity())
    return false;
  nbt::Tag full = rawNbt;
  if (!full.isCompound())
    full = nbt::Tag::makeCompound();
  full.put("x", nbt::Tag::makeInt(pos.x));
  full.put("y", nbt::Tag::makeInt(pos.y));
  full.put("z", nbt::Tag::makeInt(pos.z));
  const auto &desc = blockEntityTypeDesc(state.block().blockEntityType());
  if (!desc.id.empty() && !full.get("id")) {
    full.put("id", nbt::Tag::makeString(desc.id));
  }
  auto be = loadBlockEntityFromNbt(full, state);
  if (!be)
    return false;
  world.setBlockEntity(std::move(be));
  world.notifyBlockEntityUpdate(pos);
  return true;
}

bool placeBlockInput(World &world, Pos pos, const BlockStateInput &input,
                     int flags) {
  if (input.place(world, pos, flags))
    return true;
  // Matches BlockInput.place (BlockInput.java:80-102): when the block state
  // already matches and block-entity NBT is provided, reload the block entity
  // cleanly from the supplied NBT (do NOT merge onto existing fields, so e.g.
  // `chest{}` clears existing `Items`), then compare before vs after and only
  // report changed if the saved NBT actually mutated.
  if (!isInWorldBounds(world, pos) || !world.isLoaded(pos))
    return false;
  const BlockState existing = world.getBlock(pos);
  if (input.nbt && existing.sameBlock(input.state) &&
      existing.block().hasBlockEntity()) {
    if (auto existingBe = world.getBlockEntity(pos)) {
      const nbt::Tag before = saveBlockEntityWithId(*existingBe);
      nbt::Tag fresh =
          input.nbt->isCompound() ? *input.nbt : nbt::Tag::makeCompound();
      fresh.put("x", nbt::Tag::makeInt(pos.x));
      fresh.put("y", nbt::Tag::makeInt(pos.y));
      fresh.put("z", nbt::Tag::makeInt(pos.z));
      const auto &desc =
          blockEntityTypeDesc(existing.block().blockEntityType());
      if (!desc.id.empty()) {
        fresh.put("id", nbt::Tag::makeString(desc.id));
      }
      auto updatedBe = loadBlockEntityFromNbt(fresh, existing);
      if (!updatedBe)
        return false;
      const nbt::Tag after = saveBlockEntityWithId(*updatedBe);
      if (nbtEqualRecursive(before, after))
        return false;
      world.setBlockEntity(std::move(updatedBe));
      world.notifyBlockEntityUpdate(pos);
      return true;
    }
    return applyBlockEntityNbtAt(world, pos, existing, *input.nbt);
  }
  return false;
}

std::string formatFloat(float value) {
  char buf[64];
  std::snprintf(buf, sizeof(buf), "%g", static_cast<double>(value));
  return buf;
}

std::string formatChunkPos(const ChunkTicketPos &pos) {
  return "[" + std::to_string(pos.x) + ", " + std::to_string(pos.z) + "]";
}

bool playerIsInWorld(const World &world, const ServerPlayer *player) noexcept {
  if (!player || player->isRemoved())
    return false;
  for (const Entity *e : world.players()) {
    if (e == player)
      return true;
  }
  return false;
}

// ---------------------------------------------------------------------------
// 1. /setblock
// ---------------------------------------------------------------------------

enum class SetBlockMode { Replace, Destroy };

int executeSetBlock(const Context &ctx, Source &source, Pos pos,
                    const BlockStateInput &block, SetBlockMode mode,
                    bool keepOnly, bool strict) {
#ifdef TUFF_CARPET
  strict |= !carpet::fillUpdates;
#endif
  World *world = resolveWorld(ctx, source);
  if (!world) {
    source.failure("commands.setblock.failed");
    return 0;
  }
  if (!checkLoadedPos(*world, pos, source))
    return 0;
  if (keepOnly && !world->getBlock(pos).isAir()) {
    source.failure("commands.setblock.failed");
    return 0;
  }

  bool placeNeeded = true;
  if (mode == SetBlockMode::Destroy) {
    destroyBlock(*world, pos, true);
    placeNeeded = !block.state.isAir() || !world->getBlock(pos).isAir();
  }

  const BlockState oldState = world->getBlock(pos);
  const int flags = 2 | (strict ? 816 : 256);
  if (placeNeeded && !placeBlockInput(*world, pos, block, flags)) {
    source.failure("commands.setblock.failed");
    return 0;
  }
  if (!strict) {
    updateNeighboursOnBlockSet(*world, pos, oldState);
  }
  source.success("commands.setblock.success",
                 {std::to_string(pos.x), std::to_string(pos.y),
                  std::to_string(pos.z)},
                 true);
  return 1;
}

// ---------------------------------------------------------------------------
// 2. /fill
// ---------------------------------------------------------------------------

enum class FillMode { Replace, Outline, Hollow, Destroy };

int executeFill(const Context &ctx, Source &source, Pos fromPos, Pos toPos,
                const BlockStateInput &target, FillMode mode, bool keepOnly,
                const BlockPredicateInput *filter, bool strict) {
#ifdef TUFF_CARPET
  strict |= !carpet::fillUpdates;
#endif
  World *world = resolveWorld(ctx, source);
  if (!world) {
    source.failure("commands.fill.failed");
    return 0;
  }
  if (!checkLoadedPos(*world, fromPos, source) ||
      !checkLoadedPos(*world, toPos, source)) {
    return 0;
  }

  const int minX = std::min(fromPos.x, toPos.x);
  const int minY = std::min(fromPos.y, toPos.y);
  const int minZ = std::min(fromPos.z, toPos.z);
  const int maxX = std::max(fromPos.x, toPos.x);
  const int maxY = std::max(fromPos.y, toPos.y);
  const int maxZ = std::max(fromPos.z, toPos.z);

  const std::int64_t area = static_cast<std::int64_t>(maxX - minX + 1) *
                            static_cast<std::int64_t>(maxY - minY + 1) *
                            static_cast<std::int64_t>(maxZ - minZ + 1);
  const int maxModifications = resolveMaxBlockModifications(ctx, world);
  if (area > maxModifications) {
    source.failure("commands.fill.toobig",
                   {std::to_string(maxModifications), std::to_string(area)});
    return 0;
  }

  struct UpdatedPosition {
    Pos pos;
    BlockState oldState;
  };
  std::vector<UpdatedPosition> updatedPositions;
  int count = 0;

  const BlockStateInput hollowCore{Blocks::AIR.defaultState(), {}, std::nullopt};
  const int flags = 2 | (strict ? 816 : 256);

  for (int z = minZ; z <= maxZ; ++z) {
    for (int y = minY; y <= maxY; ++y) {
      for (int x = minX; x <= maxX; ++x) {
        const Pos pos{x, y, z};
        if (keepOnly) {
          if (!world->getBlock(pos).isAir())
            continue;
        } else if (filter && !filter->matches(*world, pos)) {
          continue;
        }

        const BlockState oldState = world->getBlock(pos);
        bool affected = false;
        if (mode == FillMode::Destroy) {
          if (destroyBlock(*world, pos, true))
            affected = true;
        }

        const bool isInterior =
            (x != minX && x != maxX && y != minY && y != maxY && z != minZ &&
             z != maxZ);

        const BlockStateInput *placement = &target;
        if (mode == FillMode::Outline && isInterior) {
          placement = nullptr;
        } else if (mode == FillMode::Hollow && isInterior) {
          placement = &hollowCore;
        }

        if (!placement) {
          if (affected)
            ++count;
        } else if (!placeBlockInput(*world, pos, *placement, flags)) {
          if (affected)
            ++count;
        } else {
          if (!strict)
            updatedPositions.push_back({pos, oldState});
          ++count;
        }
      }
    }
  }

  for (const auto &entry : updatedPositions) {
    updateNeighboursOnBlockSet(*world, entry.pos, entry.oldState);
  }

  if (count == 0) {
    source.failure("commands.fill.failed");
    return 0;
  }
  source.success("commands.fill.success", {std::to_string(count)}, true);
  return count;
}

ArgumentBuilder attachFillModes(ArgumentBuilder builder, bool hasFilter) {
  auto runWith = [hasFilter](const Context &ctx, Source &source,
                             const CommandContext &cmd, FillMode mode,
                             bool strict) -> int {
    const Pos fromPos = cmd.getCoords("from").resolveBlockPos(source);
    const Pos toPos = cmd.getCoords("to").resolveBlockPos(source);
    const BlockStateInput &block = cmd.getBlockState("block");
    const BlockPredicateInput *filter =
        hasFilter ? &cmd.getBlockPredicate("filter") : nullptr;
    return executeFill(ctx, source, fromPos, toPos, block, mode, false, filter,
                       strict);
  };

  return std::move(builder)
      .executes([runWith](const Context &ctx, Source &src,
                          const CommandContext &cmd) {
        return runWith(ctx, src, cmd, FillMode::Replace, false);
      })
      .then(literal("outline").executes(
          [runWith](const Context &ctx, Source &src,
                    const CommandContext &cmd) {
            return runWith(ctx, src, cmd, FillMode::Outline, false);
          }))
      .then(literal("hollow").executes(
          [runWith](const Context &ctx, Source &src,
                    const CommandContext &cmd) {
            return runWith(ctx, src, cmd, FillMode::Hollow, false);
          }))
      .then(literal("destroy").executes(
          [runWith](const Context &ctx, Source &src,
                    const CommandContext &cmd) {
            return runWith(ctx, src, cmd, FillMode::Destroy, false);
          }))
      .then(literal("strict").executes(
          [runWith](const Context &ctx, Source &src,
                    const CommandContext &cmd) {
            return runWith(ctx, src, cmd, FillMode::Replace, true);
          }));
}

// ---------------------------------------------------------------------------
// 3. /clone
// ---------------------------------------------------------------------------

enum class CloneFilterMode { Replace, Masked, Filtered };
enum class CloneMode { Normal, Force, Move };

struct CloneBlockInfo {
  Pos pos;
  BlockState state;
  std::optional<nbt::Tag> beNbt;
  BlockState previousStateAtDestination;
};

int executeClone(const Context &ctx, Source &source, const CommandContext &cmd,
                 bool hasSourceDim, bool hasTargetDim,
                 CloneFilterMode filterMode, CloneMode cloneMode, bool strict) {
#ifdef TUFF_CARPET
  strict |= !carpet::fillUpdates;
#endif
  World *fromWorld = hasSourceDim
                         ? findDimensionWorld(ctx, cmd.getString("sourceDimension"))
                         : resolveWorld(ctx, source);
  World *toWorld = hasTargetDim
                       ? findDimensionWorld(ctx, cmd.getString("targetDimension"))
                       : resolveWorld(ctx, source);
  if (!fromWorld || !toWorld) {
    source.failure("commands.clone.failed");
    return 0;
  }

  const Pos startPos = cmd.getCoords("begin").resolveBlockPos(source);
  const Pos endPos = cmd.getCoords("end").resolveBlockPos(source);
  const Pos destPos = cmd.getCoords("destination").resolveBlockPos(source);

  if (!checkLoadedPos(*fromWorld, startPos, source) ||
      !checkLoadedPos(*fromWorld, endPos, source) ||
      !checkLoadedPos(*toWorld, destPos, source)) {
    return 0;
  }

  const int fromMinX = std::min(startPos.x, endPos.x);
  const int fromMinY = std::min(startPos.y, endPos.y);
  const int fromMinZ = std::min(startPos.z, endPos.z);
  const int fromMaxX = std::max(startPos.x, endPos.x);
  const int fromMaxY = std::max(startPos.y, endPos.y);
  const int fromMaxZ = std::max(startPos.z, endPos.z);

  const int spanX = fromMaxX - fromMinX + 1;
  const int spanY = fromMaxY - fromMinY + 1;
  const int spanZ = fromMaxZ - fromMinZ + 1;

  const Pos destEndPos{destPos.x + spanX - 1, destPos.y + spanY - 1,
                       destPos.z + spanZ - 1};
  const int destMinX = std::min(destPos.x, destEndPos.x);
  const int destMinY = std::min(destPos.y, destEndPos.y);
  const int destMinZ = std::min(destPos.z, destEndPos.z);
  const int destMaxX = std::max(destPos.x, destEndPos.x);
  const int destMaxY = std::max(destPos.y, destEndPos.y);
  const int destMaxZ = std::max(destPos.z, destEndPos.z);

  const bool canOverlap =
      (cloneMode == CloneMode::Force || cloneMode == CloneMode::Move);
  if (!canOverlap && fromWorld == toWorld &&
      fromMinX <= destMaxX && fromMaxX >= destMinX &&
      fromMinY <= destMaxY && fromMaxY >= destMinY &&
      fromMinZ <= destMaxZ && fromMaxZ >= destMinZ) {
    source.failure("commands.clone.overlap");
    return 0;
  }

  const std::int64_t area = static_cast<std::int64_t>(spanX) *
                            static_cast<std::int64_t>(spanY) *
                            static_cast<std::int64_t>(spanZ);
  const int maxModifications = resolveMaxBlockModifications(ctx, toWorld);
  if (area > maxModifications) {
    source.failure("commands.clone.toobig",
                   {std::to_string(maxModifications), std::to_string(area)});
    return 0;
  }

  if (!hasChunksAt(*fromWorld, startPos, endPos) ||
      !hasChunksAt(*toWorld, destPos, destEndPos)) {
    source.failure("argument.pos.unloaded");
    return 0;
  }

  const BlockPredicateInput *predicate =
      (filterMode == CloneFilterMode::Filtered)
          ? &cmd.getBlockPredicate("filter")
          : nullptr;

  std::vector<CloneBlockInfo> solidList;
  std::vector<CloneBlockInfo> blockEntitiesList;
  std::vector<CloneBlockInfo> otherBlocksList;
  std::deque<Pos> clearBlocksList;

  const Pos offset{destMinX - fromMinX, destMinY - fromMinY,
                   destMinZ - fromMinZ};

  for (int z = fromMinZ; z <= fromMaxZ; ++z) {
    for (int y = fromMinY; y <= fromMaxY; ++y) {
      for (int x = fromMinX; x <= fromMaxX; ++x) {
        const Pos srcPos{x, y, z};
        const Pos dstPos{srcPos.x + offset.x, srcPos.y + offset.y,
                         srcPos.z + offset.z};
        const BlockState blockState = fromWorld->getBlock(srcPos);
        bool matches = true;
        if (filterMode == CloneFilterMode::Masked) {
          matches = !blockState.isAir();
        } else if (filterMode == CloneFilterMode::Filtered && predicate) {
          matches = predicate->matches(*fromWorld, srcPos);
        }
        if (!matches)
          continue;

        const BlockState prevDest = toWorld->getBlock(dstPos);
        if (const auto be = fromWorld->getBlockEntity(srcPos)) {
          blockEntitiesList.push_back(
              {dstPos, blockState, saveBlockEntityWithId(*be), prevDest});
          clearBlocksList.push_back(srcPos);
        } else if (stateCollisionKindId(blockState.id()) !=
                       BlockCollisionKind::FullCube &&
                   !stateBlocksMotion(blockState)) {
          otherBlocksList.push_back(
              {dstPos, blockState, std::nullopt, prevDest});
          clearBlocksList.push_front(srcPos);
        } else {
          solidList.push_back({dstPos, blockState, std::nullopt, prevDest});
          clearBlocksList.push_back(srcPos);
        }
      }
    }
  }

  // Snapshot scheduled ticks in source box before any mutation.
  std::vector<std::pair<Pos, ScheduledTick>> copiedTicks;
  for (const ScheduledTick &tick : fromWorld->scheduledTicks()) {
    if (tick.pos.x >= fromMinX && tick.pos.x <= fromMaxX &&
        tick.pos.y >= fromMinY && tick.pos.y <= fromMaxY &&
        tick.pos.z >= fromMinZ && tick.pos.z <= fromMaxZ) {
      const Pos dstTickPos{tick.pos.x + offset.x, tick.pos.y + offset.y,
                           tick.pos.z + offset.z};
      copiedTicks.emplace_back(dstTickPos, tick);
    }
  }

  const int defaultUpdateFlags = 2 | (strict ? 816 : 0);
  const BlockState barrierState = Blocks::BARRIER.defaultState();
  const BlockState airStateVal = Blocks::AIR.defaultState();

  if (cloneMode == CloneMode::Move) {
    for (const Pos &p : clearBlocksList) {
      fromWorld->setBlock(p, barrierState, defaultUpdateFlags | 816);
    }
    const int standardUpdateFlags = strict ? defaultUpdateFlags : 3;
    for (const Pos &p : clearBlocksList) {
      fromWorld->setBlock(p, airStateVal, standardUpdateFlags);
    }
  }

  std::vector<CloneBlockInfo> blockInfoList;
  blockInfoList.reserve(solidList.size() + blockEntitiesList.size() +
                        otherBlocksList.size());
  for (auto &info : solidList)
    blockInfoList.push_back(std::move(info));
  for (auto &info : blockEntitiesList)
    blockInfoList.push_back(std::move(info));
  for (auto &info : otherBlocksList)
    blockInfoList.push_back(std::move(info));

  for (auto it = blockInfoList.rbegin(); it != blockInfoList.rend(); ++it) {
    if (!isInWorldBounds(*toWorld, it->pos))
      continue;
    toWorld->setBlock(it->pos, barrierState, defaultUpdateFlags | 816);
  }

  int count = 0;
  for (const auto &info : blockInfoList) {
    if (!isInWorldBounds(*toWorld, info.pos))
      continue;
    if (toWorld->setBlock(info.pos, info.state, defaultUpdateFlags)) {
      ++count;
    }
  }

  for (const auto &info : blockInfoList) {
    if (!isInWorldBounds(*toWorld, info.pos))
      continue;
    if (info.beNbt) {
      applyBlockEntityNbtAt(*toWorld, info.pos, info.state, *info.beNbt);
      toWorld->setBlock(info.pos, info.state, defaultUpdateFlags);
    }
  }

  if (!strict) {
    for (auto it = blockInfoList.rbegin(); it != blockInfoList.rend(); ++it) {
      if (!isInWorldBounds(*toWorld, it->pos))
        continue;
      updateNeighboursOnBlockSet(*toWorld, it->pos,
                                 it->previousStateAtDestination);
    }
  }

  const std::int64_t fromTime = fromWorld->gameTime();
  for (const auto &[dstTickPos, tick] : copiedTicks) {
    if (!isInWorldBounds(*toWorld, dstTickPos))
      continue;
    const int delay =
        static_cast<int>(std::max<std::int64_t>(0, tick.trigger - fromTime));
    toWorld->scheduleTick(dstTickPos, tick.block, delay, tick.priority);
  }

  if (count == 0) {
    source.failure("commands.clone.failed");
    return 0;
  }
  source.success("commands.clone.success", {std::to_string(count)}, true);
  return count;
}

template <class BuilderT>
BuilderT attachCloneModeSuffix(BuilderT builder, bool hasSourceDim,
                               bool hasTargetDim, CloneFilterMode filterMode,
                               bool strict) {
  auto runWith = [hasSourceDim, hasTargetDim, filterMode, strict](
                     const Context &ctx, Source &src,
                     const CommandContext &cmd, CloneMode cm) {
    return executeClone(ctx, src, cmd, hasSourceDim, hasTargetDim, filterMode,
                        cm, strict);
  };
  return std::move(builder)
      .executes([runWith](const Context &ctx, Source &src,
                          const CommandContext &cmd) {
        return runWith(ctx, src, cmd, CloneMode::Normal);
      })
      .then(literal("force").executes(
          [runWith](const Context &ctx, Source &src,
                    const CommandContext &cmd) {
            return runWith(ctx, src, cmd, CloneMode::Force);
          }))
      .then(literal("move").executes(
          [runWith](const Context &ctx, Source &src,
                    const CommandContext &cmd) {
            return runWith(ctx, src, cmd, CloneMode::Move);
          }))
      .then(literal("normal").executes(
          [runWith](const Context &ctx, Source &src,
                    const CommandContext &cmd) {
            return runWith(ctx, src, cmd, CloneMode::Normal);
          }));
}

template <class BuilderT>
BuilderT attachCloneFilterSuffix(BuilderT builder, bool hasSourceDim,
                                 bool hasTargetDim, bool strict) {
  return std::move(builder)
      .executes([hasSourceDim, hasTargetDim, strict](const Context &ctx,
                                                     Source &src,
                                                     const CommandContext &cmd) {
        return executeClone(ctx, src, cmd, hasSourceDim, hasTargetDim,
                            CloneFilterMode::Replace, CloneMode::Normal,
                            strict);
      })
      .then(attachCloneModeSuffix(literal("replace"), hasSourceDim,
                                  hasTargetDim, CloneFilterMode::Replace,
                                  strict))
      .then(attachCloneModeSuffix(literal("masked"), hasSourceDim, hasTargetDim,
                                  CloneFilterMode::Masked, strict))
      .then(literal("filtered")
                .then(attachCloneModeSuffix(
                    argument("filter", Node::ArgumentKind::BlockPredicate),
                    hasSourceDim, hasTargetDim, CloneFilterMode::Filtered,
                    strict)));
}

ArgumentBuilder buildCloneDestinationAndSuffix(bool hasSourceDim,
                                               bool hasTargetDim) {
  return attachCloneFilterSuffix(
             argument("destination", Node::ArgumentKind::BlockPos),
             hasSourceDim, hasTargetDim, false)
      .then(attachCloneFilterSuffix(literal("strict"), hasSourceDim,
                                    hasTargetDim, true));
}

ArgumentBuilder buildCloneBeginEnd(bool hasSourceDim) {
  return argument("begin", Node::ArgumentKind::BlockPos)
      .then(argument("end", Node::ArgumentKind::BlockPos)
                .then(buildCloneDestinationAndSuffix(hasSourceDim, false))
                .then(literal("to").then(
                    argument("targetDimension", Node::ArgumentKind::Dimension)
                        .then(buildCloneDestinationAndSuffix(hasSourceDim,
                                                             true)))));
}

// ---------------------------------------------------------------------------
// 4. /forceload
// ---------------------------------------------------------------------------

std::vector<ChunkTicketPos> collectForcedChunks(const WorldChunkManager &cm) {
  std::set<ChunkTicketPos> unique;
  const auto &storage = cm.ticketSources().tickets().storage();
  for (const auto &[pos, ticket] : storage.persistentTickets()) {
    if (ticket.type() == ticket_types::Forced &&
        storage.hasForcedTicket(pos)) {
      unique.insert(pos);
    }
  }
  std::vector<ChunkTicketPos> result(unique.begin(), unique.end());
  std::sort(result.begin(), result.end(),
            [](const ChunkTicketPos &a, const ChunkTicketPos &b) {
              return a.pack() < b.pack();
            });
  return result;
}

int executeForceLoadChange(const Context &ctx, Source &source, Pos fromPos,
                           Pos toPos, bool add) {
  World *world = resolveWorld(ctx, source);
  WorldChunkManager *cm =
      (world && ctx.chunkManagerForWorld) ? ctx.chunkManagerForWorld(world)
                                          : nullptr;
  if (!world || !cm) {
    source.failure(add ? "commands.forceload.added.failure"
                       : "commands.forceload.removed.failure");
    return 0;
  }

  const int minX = std::min(fromPos.x, toPos.x);
  const int minZ = std::min(fromPos.z, toPos.z);
  const int maxX = std::max(fromPos.x, toPos.x);
  const int maxZ = std::max(fromPos.z, toPos.z);

  if (minX < -kMaxHorizontalCoord || minZ < -kMaxHorizontalCoord ||
      maxX >= kMaxHorizontalCoord || maxZ >= kMaxHorizontalCoord) {
    source.failure("argument.pos.outofworld");
    return 0;
  }

  const int minChunkX = chunkCoord(minX);
  const int minChunkZ = chunkCoord(minZ);
  const int maxChunkX = chunkCoord(maxX);
  const int maxChunkZ = chunkCoord(maxZ);

  const std::int64_t chunkCount =
      static_cast<std::int64_t>(maxChunkX - minChunkX + 1) *
      static_cast<std::int64_t>(maxChunkZ - minChunkZ + 1);
  if (chunkCount > kMaxForceLoadChunks) {
    source.failure("commands.forceload.toobig",
                   {std::to_string(kMaxForceLoadChunks),
                    std::to_string(chunkCount)});
    return 0;
  }

  std::optional<ChunkTicketPos> firstChanged;
  int changedCount = 0;
  for (int x = minChunkX; x <= maxChunkX; ++x) {
    for (int z = minChunkZ; z <= maxChunkZ; ++z) {
      const ChunkTicketPos cp{x, z};
      const TicketSystemUpdate upd = cm->setForced(cp, add);
      if (upd.changed()) {
        ++changedCount;
        if (!firstChanged)
          firstChanged = cp;
      }
    }
  }

  if (changedCount == 0) {
    source.failure(add ? "commands.forceload.added.failure"
                       : "commands.forceload.removed.failure");
    return 0;
  }

  const std::string dimName = worldDimensionName(*world);
  if (changedCount == 1) {
    source.success(add ? "commands.forceload.added.single"
                       : "commands.forceload.removed.single",
                   {formatChunkPos(*firstChanged), dimName}, true);
  } else {
    const ChunkTicketPos minCp{minChunkX, minChunkZ};
    const ChunkTicketPos maxCp{maxChunkX, maxChunkZ};
    source.success(add ? "commands.forceload.added.multiple"
                       : "commands.forceload.removed.multiple",
                   {std::to_string(changedCount), dimName,
                    formatChunkPos(minCp), formatChunkPos(maxCp)},
                   true);
  }
  return changedCount;
}

int executeForceLoadRemoveAll(const Context &ctx, Source &source) {
  World *world = resolveWorld(ctx, source);
  WorldChunkManager *cm =
      (world && ctx.chunkManagerForWorld) ? ctx.chunkManagerForWorld(world)
                                          : nullptr;
  if (!world || !cm) {
    source.failure("commands.forceload.removed.failure");
    return 0;
  }
  const auto forced = collectForcedChunks(*cm);
  for (const ChunkTicketPos &cp : forced) {
    (void)cm->setForced(cp, false);
  }
  source.success("commands.forceload.removed.all",
                 {worldDimensionName(*world)}, true);
  return 0;
}

int executeForceLoadQueryAll(const Context &ctx, Source &source) {
  World *world = resolveWorld(ctx, source);
  WorldChunkManager *cm =
      (world && ctx.chunkManagerForWorld) ? ctx.chunkManagerForWorld(world)
                                          : nullptr;
  if (!world || !cm) {
    source.failure("commands.forceload.added.none", {"minecraft:overworld"});
    return 0;
  }
  const auto forced = collectForcedChunks(*cm);
  const std::string dimName = worldDimensionName(*world);
  const int chunkCount = static_cast<int>(forced.size());
  if (chunkCount == 0) {
    source.failure("commands.forceload.added.none", {dimName});
    return 0;
  }
  std::string joined;
  for (std::size_t i = 0; i < forced.size(); ++i) {
    if (i > 0)
      joined += ", ";
    joined += formatChunkPos(forced[i]);
  }
  if (chunkCount == 1) {
    source.success("commands.forceload.list.single", {dimName, joined}, false);
  } else {
    source.success("commands.forceload.list.multiple",
                   {std::to_string(chunkCount), dimName, joined}, false);
  }
  return chunkCount;
}

int executeForceLoadQueryOne(const Context &ctx, Source &source, Pos pos) {
  World *world = resolveWorld(ctx, source);
  WorldChunkManager *cm =
      (world && ctx.chunkManagerForWorld) ? ctx.chunkManagerForWorld(world)
                                          : nullptr;
  if (!world || !cm) {
    source.failure("commands.forceload.query.failure",
                   {formatChunkPos({chunkCoord(pos.x), chunkCoord(pos.z)}),
                    "minecraft:overworld"});
    return 0;
  }
  const ChunkTicketPos cp{chunkCoord(pos.x), chunkCoord(pos.z)};
  const std::string dimName = worldDimensionName(*world);
  if (cm->ticketSources().tickets().storage().hasForcedTicket(cp)) {
    source.success("commands.forceload.query.success",
                   {formatChunkPos(cp), dimName}, false);
    return 1;
  }
  source.failure("commands.forceload.query.failure",
                 {formatChunkPos(cp), dimName});
  return 0;
}

// ---------------------------------------------------------------------------
// 6. /particle
// ---------------------------------------------------------------------------

bool closerToCenterThan(Pos blockPos, Vec3 target, double maxDist) noexcept {
  const double dx = static_cast<double>(blockPos.x) + 0.5 - target.x;
  const double dy = static_cast<double>(blockPos.y) + 0.5 - target.y;
  const double dz = static_cast<double>(blockPos.z) + 0.5 - target.z;
  return dx * dx + dy * dy + dz * dz < maxDist * maxDist;
}

int executeParticle(const Context &ctx, Source &source,
                    const ParticleInput &particle, Vec3 pos, Vec3 delta,
                    float speed, int count, bool force,
                    const EntitySelector *viewersSelector) {
  World *world = resolveWorld(ctx, source);
  if (!world) {
    source.failure("commands.particle.failed");
    return 0;
  }

  const double maxDist = force ? 512.0 : 32.0;
  int sent = 0;

  if (viewersSelector) {
    const auto viewers = viewersSelector->findPlayers(ctx, source);
    for (ServerPlayer *sp : viewers) {
      if (!playerIsInWorld(*world, sp))
        continue;
      if (!closerToCenterThan(sp->blockPosition(), pos, maxDist))
        continue;
      world->sendParticles(particle.particleId, pos, count, delta, speed,
                           particle.payload, force, false, sp->id);
      ++sent;
    }
  } else if (!world->players().empty()) {
    for (Entity *e : world->players()) {
      if (!e || e->isRemoved())
        continue;
      if (!closerToCenterThan(e->blockPosition(), pos, maxDist))
        continue;
      world->sendParticles(particle.particleId, pos, count, delta, speed,
                           particle.payload, force, false, e->id);
      ++sent;
    }
  } else {
    // Headless world without players: still emit once so world observers record it.
    world->sendParticles(particle.particleId, pos, count, delta, speed,
                         particle.payload, force, false, std::nullopt);
    sent = 1;
  }

  if (sent == 0) {
    source.failure("commands.particle.failed");
    return 0;
  }
  source.success("commands.particle.success", {particle.particleId}, true);
  return sent;
}

LiteralBuilder attachParticleModeBranch(const char *modeName, bool force) {
  return literal(modeName)
      .executes([force](const Context &ctx, Source &src,
                        const CommandContext &cmd) {
        return executeParticle(ctx, src, cmd.getParticle("name"),
                               cmd.getCoords("pos").resolve(src),
                               cmd.getCoords("delta").resolve(src),
                               cmd.getFloat("speed"), cmd.getInt("count"),
                               force, nullptr);
      })
      .then(argument("viewers", Node::ArgumentKind::Players)
                .executes([force](const Context &ctx, Source &src,
                                  const CommandContext &cmd) {
                  return executeParticle(
                      ctx, src, cmd.getParticle("name"),
                      cmd.getCoords("pos").resolve(src),
                      cmd.getCoords("delta").resolve(src),
                      cmd.getFloat("speed"), cmd.getInt("count"), force,
                      &cmd.getSelector("viewers"));
                }));
}

// ---------------------------------------------------------------------------
// 7. /playsound
// ---------------------------------------------------------------------------

int executePlaySound(const Context &ctx, Source &source,
                     std::string_view soundId, SoundSource soundSource,
                     const EntitySelector *targetsSelector, Vec3 position,
                     float volume, float pitch, float minVolume) {
  World *world = resolveWorld(ctx, source);
  if (!world) {
    source.failure("commands.playsound.failed");
    return 0;
  }

  std::vector<ServerPlayer *> candidates;
  if (targetsSelector) {
    candidates = targetsSelector->findPlayers(ctx, source);
  } else if (auto *callingPlayer = dynamic_cast<ServerPlayer *>(source.entity)) {
    candidates.push_back(callingPlayer);
  }

  const float range = volume > 1.0f ? 16.0f * volume : 16.0f;
  const double maxDistSqr = static_cast<double>(range) * range;
  const std::string canonicalSound = canonicalName(std::string(soundId));

  std::vector<ServerPlayer *> playedFor;
  for (ServerPlayer *player : candidates) {
    if (!playerIsInWorld(*world, player))
      continue;
    const double dx = position.x - player->position.x;
    const double dy = position.y - player->position.y;
    const double dz = position.z - player->position.z;
    const double distSqr = dx * dx + dy * dy + dz * dz;
    Vec3 localPos = position;
    float localVolume = volume;
    if (distSqr > maxDistSqr) {
      if (minVolume <= 0.0f)
        continue;
      const double distance = std::sqrt(distSqr);
      localPos = Vec3{player->position.x + dx / distance * 2.0,
                      player->position.y + dy / distance * 2.0,
                      player->position.z + dz / distance * 2.0};
      localVolume = minVolume;
    }
    world->playSound(canonicalSound, soundSource, localPos, localVolume, pitch);
    playedFor.push_back(player);
  }

  const int count = static_cast<int>(playedFor.size());
  if (count == 0) {
    source.failure("commands.playsound.failed");
    return 0;
  }
  if (count == 1) {
    source.success("commands.playsound.success.single",
                   {canonicalSound, playedFor.front()->username}, true);
  } else {
    source.success("commands.playsound.success.multiple",
                   {canonicalSound, std::to_string(count)}, true);
  }
  return count;
}

LiteralBuilder buildPlaySoundSourceNode(const char *literalName,
                                        SoundSource soundSource) {
  return literal(literalName)
      .executes([soundSource](const Context &ctx, Source &src,
                              const CommandContext &cmd) {
        return executePlaySound(ctx, src, cmd.getString("sound"), soundSource,
                                nullptr, src.position, 1.0f, 1.0f, 0.0f);
      })
      .then(
          argument("targets", Node::ArgumentKind::Players)
              .executes([soundSource](const Context &ctx, Source &src,
                                      const CommandContext &cmd) {
                return executePlaySound(ctx, src, cmd.getString("sound"),
                                        soundSource,
                                        &cmd.getSelector("targets"),
                                        src.position, 1.0f, 1.0f, 0.0f);
              })
              .then(
                  argument("pos", Node::ArgumentKind::Vec3)
                      .executes([soundSource](const Context &ctx, Source &src,
                                              const CommandContext &cmd) {
                        return executePlaySound(
                            ctx, src, cmd.getString("sound"), soundSource,
                            &cmd.getSelector("targets"),
                            cmd.getCoords("pos").resolve(src), 1.0f, 1.0f,
                            0.0f);
                      })
                      .then(
                          argument("volume", Node::ArgumentKind::Float)
                              .min(0.0)
                              .executes([soundSource](
                                            const Context &ctx, Source &src,
                                            const CommandContext &cmd) {
                                return executePlaySound(
                                    ctx, src, cmd.getString("sound"),
                                    soundSource, &cmd.getSelector("targets"),
                                    cmd.getCoords("pos").resolve(src),
                                    cmd.getFloat("volume"), 1.0f, 0.0f);
                              })
                              .then(
                                  argument("pitch", Node::ArgumentKind::Float)
                                      .bounds(0.0, 2.0)
                                      .executes([soundSource](
                                                    const Context &ctx,
                                                    Source &src,
                                                    const CommandContext &cmd) {
                                        return executePlaySound(
                                            ctx, src, cmd.getString("sound"),
                                            soundSource,
                                            &cmd.getSelector("targets"),
                                            cmd.getCoords("pos").resolve(src),
                                            cmd.getFloat("volume"),
                                            cmd.getFloat("pitch"), 0.0f);
                                      })
                                      .then(
                                          argument("minVolume",
                                                   Node::ArgumentKind::Float)
                                              .bounds(0.0, 1.0)
                                              .executes([soundSource](
                                                            const Context &ctx,
                                                            Source &src,
                                                            const CommandContext
                                                                &cmd) {
                                                return executePlaySound(
                                                    ctx, src,
                                                    cmd.getString("sound"),
                                                    soundSource,
                                                    &cmd.getSelector("targets"),
                                                    cmd.getCoords("pos").resolve(
                                                        src),
                                                    cmd.getFloat("volume"),
                                                    cmd.getFloat("pitch"),
                                                    cmd.getFloat("minVolume"));
                                              }))))));
}

// ---------------------------------------------------------------------------
// 8. /setworldspawn
// ---------------------------------------------------------------------------

// Matches LevelData.RespawnData.of (LevelData.java:57-59).
float wrapRespawnDegrees(float deg) noexcept {
  float f = std::fmod(deg, 360.0f);
  if (f >= 180.0f)
    f -= 360.0f;
  if (f < -180.0f)
    f += 360.0f;
  return f;
}

int executeSetWorldSpawn(const Context &ctx, Source &source, Pos pos, float yaw,
                         float pitch) {
  if (!isInSpawnableBounds(pos)) {
    source.failure("argument.pos.outofbounds");
    return 0;
  }
  const float wrappedYaw = wrapRespawnDegrees(yaw);
  const float clampedPitch = std::clamp(pitch, -90.0f, 90.0f);
  World *world = resolveWorld(ctx, source);
  const std::string dimName =
      world ? worldDimensionName(*world) : std::string("minecraft:overworld");
  if (world) {
    world->setWorldSpawn(pos);
    world->setWorldSpawnDimension(dimName);
    world->setWorldSpawnRotation(wrappedYaw, clampedPitch);
  }
  if (ctx.worlds) {
    setWorldMetadataSpawn(ctx.worlds->metadata(), pos, dimName, wrappedYaw,
                          clampedPitch);
    for (const auto &level : ctx.worlds->levels()) {
      if (level && level->world) {
        level->world->setWorldSpawn(pos);
        level->world->setWorldSpawnDimension(dimName);
        level->world->setWorldSpawnRotation(wrappedYaw, clampedPitch);
      }
    }
  }
  if (ctx.setWorldSpawnEx) {
    ctx.setWorldSpawnEx(pos, dimName, wrappedYaw, clampedPitch);
  } else if (ctx.setWorldSpawn) {
    ctx.setWorldSpawn(pos, wrappedYaw);
  }
  source.success("commands.setworldspawn.success",
                 {std::to_string(pos.x), std::to_string(pos.y),
                  std::to_string(pos.z), formatFloat(wrappedYaw),
                  formatFloat(clampedPitch), dimName},
                 true);
  return 1;
}

// ---------------------------------------------------------------------------
// 9. /defaultgamemode
// ---------------------------------------------------------------------------

const char *gameModeIdName(GameMode mode) noexcept {
  switch (mode) {
  case GameMode::Survival:
    return "survival";
  case GameMode::Creative:
    return "creative";
  case GameMode::Adventure:
    return "adventure";
  case GameMode::Spectator:
    return "spectator";
  }
  return "survival";
}

// ---------------------------------------------------------------------------
// 10. /help
// ---------------------------------------------------------------------------

std::string nodeUsageText(const Node &node) {
  if (node.kind == Node::Kind::Literal)
    return node.name;
  return "<" + node.name + ">";
}

std::vector<const Node *> visibleChildren(const Node &node,
                                          const Source &source) {
  std::vector<const Node *> out;
  for (const auto &child : node.children) {
    if (!child)
      continue;
    if (child->requirement && !child->requirement(source))
      continue;
    out.push_back(child.get());
  }
  return out;
}

std::optional<std::string> buildSmartUsageSingle(const Node &node,
                                                 const Source &source,
                                                 bool optional, bool deep) {
  const bool selfOptional = optional || node.executable();
  const char open = selfOptional ? '[' : '(';
  const char close = selfOptional ? ']' : ')';

  if (node.redirectTarget != nullptr) {
    std::string self = nodeUsageText(node) + " -> ...";
    if (optional)
      return "[" + self + "]";
    return self;
  }

  const auto children = visibleChildren(node, source);
  if (children.empty()) {
    std::string text = nodeUsageText(node);
    return optional ? ("[" + text + "]") : text;
  }

  if (children.size() == 1) {
    auto childUsage =
        buildSmartUsageSingle(*children.front(), source, node.executable(), deep);
    std::string combined = nodeUsageText(node);
    if (childUsage)
      combined += " " + *childUsage;
    return optional ? ("[" + combined + "]") : combined;
  }

  if (!deep) {
    std::vector<std::string> childSummaries;
    childSummaries.reserve(children.size());
    for (const Node *child : children) {
      if (auto sub = buildSmartUsageSingle(*child, source, false, true)) {
        childSummaries.push_back(std::move(*sub));
      }
    }
    if (!childSummaries.empty()) {
      std::string joined;
      for (std::size_t i = 0; i < childSummaries.size(); ++i) {
        if (i > 0)
          joined += "|";
        joined += childSummaries[i];
      }
      std::string res = nodeUsageText(node) + " " + open + joined + close;
      return optional ? ("[" + res + "]") : res;
    }
  }

  std::string joined;
  for (std::size_t i = 0; i < children.size(); ++i) {
    if (i > 0)
      joined += "|";
    joined += nodeUsageText(*children[i]);
  }
  std::string res = nodeUsageText(node) + " " + open + joined + close;
  return optional ? ("[" + res + "]") : res;
}

std::vector<std::string> collectSmartUsage(const Node &parent,
                                           const Source &source) {
  std::vector<std::string> lines;
  for (const Node *child : visibleChildren(parent, source)) {
    if (auto usage = buildSmartUsageSingle(*child, source, false, false)) {
      lines.push_back(std::move(*usage));
    }
  }
  return lines;
}

const Node *resolveHelpTargetNode(const Node &root, std::string_view input,
                                  const Source &source,
                                  std::string &matchedPrefix) {
  StringReader reader(input);
  reader.skipWhitespace();
  if (!reader.canRead())
    return nullptr;

  const Node *current = &root;
  std::size_t depth = 0;
  std::size_t redirectDepth = 0;
  matchedPrefix.clear();

  while (reader.canRead() && redirectDepth <= 64) {
    reader.skipWhitespace();
    if (!reader.canRead())
      break;

    const std::size_t tokenStart = reader.cursor();
    const std::string word = reader.readUnquotedString();
    if (word.empty())
      break;

    const Node *next = nullptr;
    for (const Node *child : visibleChildren(*current, source)) {
      if (child->kind == Node::Kind::Literal && child->name == word) {
        next = child;
        break;
      }
    }
    if (!next) {
      for (const Node *child : visibleChildren(*current, source)) {
        if (child->kind == Node::Kind::Argument) {
          next = child;
          break;
        }
      }
    }

    if (!next) {
      if (current->redirectTarget != nullptr) {
        current = current->redirectTarget;
        reader.setCursor(tokenStart);
        ++redirectDepth;
        continue;
      }
      break;
    }

    if (!matchedPrefix.empty())
      matchedPrefix.push_back(' ');
    matchedPrefix += word;
    current = next;
    ++depth;
  }

  return depth > 0 ? current : nullptr;
}

} // namespace

void registerSetBlockCommand(Dispatcher &dispatcher) {
  dispatcher.registerCommand(
      literal("setblock")
          .requiresPermission(2)
          .then(
              argument("pos", Node::ArgumentKind::BlockPos)
                  .then(
                      argument("block", Node::ArgumentKind::BlockState)
                          .executes([](const Context &ctx, Source &src,
                                       const CommandContext &cmd) {
                            return executeSetBlock(
                                ctx, src,
                                cmd.getCoords("pos").resolveBlockPos(src),
                                cmd.getBlockState("block"),
                                SetBlockMode::Replace, false, false);
                          })
                          .then(literal("destroy").executes(
                              [](const Context &ctx, Source &src,
                                 const CommandContext &cmd) {
                                return executeSetBlock(
                                    ctx, src,
                                    cmd.getCoords("pos").resolveBlockPos(src),
                                    cmd.getBlockState("block"),
                                    SetBlockMode::Destroy, false, false);
                              }))
                          .then(literal("keep").executes(
                              [](const Context &ctx, Source &src,
                                 const CommandContext &cmd) {
                                return executeSetBlock(
                                    ctx, src,
                                    cmd.getCoords("pos").resolveBlockPos(src),
                                    cmd.getBlockState("block"),
                                    SetBlockMode::Replace, true, false);
                              }))
                          .then(literal("replace").executes(
                              [](const Context &ctx, Source &src,
                                 const CommandContext &cmd) {
                                return executeSetBlock(
                                    ctx, src,
                                    cmd.getCoords("pos").resolveBlockPos(src),
                                    cmd.getBlockState("block"),
                                    SetBlockMode::Replace, false, false);
                              }))
                          .then(literal("strict").executes(
                              [](const Context &ctx, Source &src,
                                 const CommandContext &cmd) {
                                return executeSetBlock(
                                    ctx, src,
                                    cmd.getCoords("pos").resolveBlockPos(src),
                                    cmd.getBlockState("block"),
                                    SetBlockMode::Replace, false, true);
                              })))));
}

void registerFillCommand(Dispatcher &dispatcher) {
  dispatcher.registerCommand(
      literal("fill")
          .requiresPermission(2)
          .then(
              argument("from", Node::ArgumentKind::BlockPos)
                  .then(
                      argument("to", Node::ArgumentKind::BlockPos)
                          .then(
                              attachFillModes(
                                  argument("block",
                                           Node::ArgumentKind::BlockState),
                                  false)
                                  .then(
                                      literal("replace")
                                          .executes([](const Context &ctx,
                                                       Source &src,
                                                       const CommandContext
                                                           &cmd) {
                                            return executeFill(
                                                ctx, src,
                                                cmd.getCoords("from")
                                                    .resolveBlockPos(src),
                                                cmd.getCoords("to")
                                                    .resolveBlockPos(src),
                                                cmd.getBlockState("block"),
                                                FillMode::Replace, false,
                                                nullptr, false);
                                          })
                                          .then(attachFillModes(
                                              argument("filter",
                                                       Node::ArgumentKind::
                                                           BlockPredicate),
                                              true)))
                                  .then(literal("keep").executes(
                                      [](const Context &ctx, Source &src,
                                         const CommandContext &cmd) {
                                        return executeFill(
                                            ctx, src,
                                            cmd.getCoords("from")
                                                .resolveBlockPos(src),
                                            cmd.getCoords("to")
                                                .resolveBlockPos(src),
                                            cmd.getBlockState("block"),
                                            FillMode::Replace, true, nullptr,
                                            false);
                                      }))))));
}

void registerCloneCommand(Dispatcher &dispatcher) {
  dispatcher.registerCommand(
      literal("clone")
          .requiresPermission(2)
          .then(buildCloneBeginEnd(false))
          .then(literal("from").then(
              argument("sourceDimension", Node::ArgumentKind::Dimension)
                  .then(buildCloneBeginEnd(true)))));
}

void registerForceLoadCommand(Dispatcher &dispatcher) {
  dispatcher.registerCommand(
      literal("forceload")
          .requiresPermission(2)
          .then(
              literal("add")
                  .then(
                      argument("from", Node::ArgumentKind::ColumnPos)
                          .executes([](const Context &ctx, Source &src,
                                       const CommandContext &cmd) {
                            const Pos p =
                                cmd.getCoords("from").resolveBlockPos(src);
                            return executeForceLoadChange(ctx, src, p, p, true);
                          })
                          .then(
                              argument("to", Node::ArgumentKind::ColumnPos)
                                  .executes([](const Context &ctx, Source &src,
                                               const CommandContext &cmd) {
                                    return executeForceLoadChange(
                                        ctx, src,
                                        cmd.getCoords("from").resolveBlockPos(
                                            src),
                                        cmd.getCoords("to").resolveBlockPos(
                                            src),
                                        true);
                                  }))))
          .then(
              literal("remove")
                  .then(
                      argument("from", Node::ArgumentKind::ColumnPos)
                          .executes([](const Context &ctx, Source &src,
                                       const CommandContext &cmd) {
                            const Pos p =
                                cmd.getCoords("from").resolveBlockPos(src);
                            return executeForceLoadChange(ctx, src, p, p,
                                                          false);
                          })
                          .then(
                              argument("to", Node::ArgumentKind::ColumnPos)
                                  .executes([](const Context &ctx, Source &src,
                                               const CommandContext &cmd) {
                                    return executeForceLoadChange(
                                        ctx, src,
                                        cmd.getCoords("from").resolveBlockPos(
                                            src),
                                        cmd.getCoords("to").resolveBlockPos(
                                            src),
                                        false);
                                  })))
                  .then(literal("all").executes(
                      [](const Context &ctx, Source &src,
                         const CommandContext &) {
                        return executeForceLoadRemoveAll(ctx, src);
                      })))
          .then(literal("query")
                    .executes([](const Context &ctx, Source &src,
                                 const CommandContext &) {
                      return executeForceLoadQueryAll(ctx, src);
                    })
                    .then(argument("pos", Node::ArgumentKind::ColumnPos)
                              .executes([](const Context &ctx, Source &src,
                                           const CommandContext &cmd) {
                                return executeForceLoadQueryOne(
                                    ctx, src,
                                    cmd.getCoords("pos").resolveBlockPos(src));
                              }))));
}

void registerSeedCommand(Dispatcher &dispatcher) {
  dispatcher.registerCommand(
      literal("seed")
          .requiresPermission(2)
          .executes([](const Context &ctx, Source &src,
                       const CommandContext &) {
            World *world = resolveWorld(ctx, src);
            const std::int64_t seed =
                (ctx.worldSeed != 0)
                    ? ctx.worldSeed
                    : (world ? static_cast<std::int64_t>(world->seed) : 0);
            src.success("commands.seed.success", {std::to_string(seed)}, false);
            return static_cast<int>(seed);
          }));
}

void registerParticleCommand(Dispatcher &dispatcher) {
  dispatcher.registerCommand(
      literal("particle")
          .requiresPermission(2)
          .then(
              argument("name", Node::ArgumentKind::Particle)
                  .suggests(vanillaParticleNames())
                  .executes([](const Context &ctx, Source &src,
                               const CommandContext &cmd) {
                    return executeParticle(ctx, src, cmd.getParticle("name"),
                                           src.position, Vec3{0.0, 0.0, 0.0},
                                           0.0f, 0, false, nullptr);
                  })
                  .then(
                      argument("pos", Node::ArgumentKind::Vec3)
                          .executes([](const Context &ctx, Source &src,
                                       const CommandContext &cmd) {
                            return executeParticle(
                                ctx, src, cmd.getParticle("name"),
                                cmd.getCoords("pos").resolve(src),
                                Vec3{0.0, 0.0, 0.0}, 0.0f, 0, false, nullptr);
                          })
                          .then(
                              argument("delta", Node::ArgumentKind::Vec3)
                                  .then(
                                      argument("speed",
                                               Node::ArgumentKind::Float)
                                          .min(0.0)
                                          .then(
                                              argument(
                                                  "count",
                                                  Node::ArgumentKind::Integer)
                                                  .min(0.0)
                                                  .executes([](const Context
                                                                   &ctx,
                                                               Source &src,
                                                               const CommandContext
                                                                   &cmd) {
                                                    return executeParticle(
                                                        ctx, src,
                                                        cmd.getParticle("name"),
                                                        cmd.getCoords("pos")
                                                            .resolve(src),
                                                        cmd.getCoords("delta")
                                                            .resolve(src),
                                                        cmd.getFloat("speed"),
                                                        cmd.getInt("count"),
                                                        false, nullptr);
                                                  })
                                                  .then(
                                                      attachParticleModeBranch(
                                                          "force", true))
                                                  .then(
                                                      attachParticleModeBranch(
                                                          "normal",
                                                          false))))))));
}

void registerPlaySoundCommand(Dispatcher &dispatcher) {
  static constexpr std::array<std::pair<const char *, SoundSource>, 10>
      kSources = {{
          {"master", SoundSource::Master},
          {"music", SoundSource::Music},
          {"record", SoundSource::Records},
          {"weather", SoundSource::Weather},
          {"block", SoundSource::Blocks},
          {"hostile", SoundSource::Hostile},
          {"neutral", SoundSource::Neutral},
          {"player", SoundSource::Players},
          {"ambient", SoundSource::Ambient},
          {"voice", SoundSource::Voice},
      }};

  auto soundArg = argument("sound", Node::ArgumentKind::Identifier)
                      .executes([](const Context &ctx, Source &src,
                                   const CommandContext &cmd) {
                        return executePlaySound(
                            ctx, src, cmd.getString("sound"),
                            SoundSource::Master, nullptr, src.position, 1.0f,
                            1.0f, 0.0f);
                      });
  for (const auto &[name, srcEnum] : kSources) {
    soundArg.then(buildPlaySoundSourceNode(name, srcEnum));
  }

  dispatcher.registerCommand(literal("playsound")
                                 .requiresPermission(2)
                                 .then(std::move(soundArg)));
}

void registerSetWorldSpawnCommand(Dispatcher &dispatcher) {
  dispatcher.registerCommand(
      literal("setworldspawn")
          .requiresPermission(2)
          .executes([](const Context &ctx, Source &src,
                       const CommandContext &) {
            const Pos pos{static_cast<int>(std::floor(src.position.x)),
                          static_cast<int>(std::floor(src.position.y)),
                          static_cast<int>(std::floor(src.position.z))};
            return executeSetWorldSpawn(ctx, src, pos, 0.0f, 0.0f);
          })
          .then(
              argument("pos", Node::ArgumentKind::BlockPos)
                  .executes([](const Context &ctx, Source &src,
                               const CommandContext &cmd) {
                    return executeSetWorldSpawn(
                        ctx, src, cmd.getCoords("pos").resolveBlockPos(src),
                        0.0f, 0.0f);
                  })
                  .then(argument("angle", Node::ArgumentKind::Angle)
                            .executes([](const Context &ctx, Source &src,
                                         const CommandContext &cmd) {
                              const float yaw = static_cast<float>(
                                  cmd.getAngle("angle").resolve(src.yaw));
                              return executeSetWorldSpawn(
                                  ctx, src,
                                  cmd.getCoords("pos").resolveBlockPos(src),
                                  yaw, 0.0f);
                            }))
                  .then(argument("rotation", Node::ArgumentKind::Rotation)
                            .executes([](const Context &ctx, Source &src,
                                         const CommandContext &cmd) {
                              const auto [yaw, pitch] =
                                  cmd.getRotation("rotation").resolve(src);
                              return executeSetWorldSpawn(
                                  ctx, src,
                                  cmd.getCoords("pos").resolveBlockPos(src),
                                  yaw, pitch);
                            }))));
}

void registerDefaultGameModeCommand(Dispatcher &dispatcher) {
  dispatcher.registerCommand(
      literal("defaultgamemode")
          .requiresPermission(2)
          .then(argument("gamemode", Node::ArgumentKind::GameMode)
                    .executes([](const Context &ctx, Source &src,
                                 const CommandContext &cmd) {
                      const GameMode mode = cmd.getGameMode("gamemode");
                      const int modeInt = static_cast<int>(mode);
                      if (ctx.setDefaultGameMode) {
                        ctx.setDefaultGameMode(modeInt);
                      }
                      src.success("commands.defaultgamemode.success",
                                  {std::string("gameMode.") +
                                   gameModeIdName(mode)},
                                  true);
                      return 1;
                    })));
}

void registerHelpCommand(Dispatcher &dispatcher) {
  const Node *root = &dispatcher.root();
  dispatcher.registerCommand(
      literal("help")
          .requiresPermission(0)
          .executes([root](const Context &, Source &src,
                           const CommandContext &) {
            const auto lines = collectSmartUsage(*root, src);
            for (const std::string &line : lines) {
              src.success("/" + line, {}, false);
            }
            return static_cast<int>(lines.size());
          })
          .then(argument("command", Node::ArgumentKind::StringGreedy)
                    .executes([root](const Context &, Source &src,
                                     const CommandContext &cmd) {
                      const std::string &query = cmd.getString("command");
                      std::string prefix;
                      const Node *target =
                          resolveHelpTargetNode(*root, query, src, prefix);
                      if (!target) {
                        src.failure("commands.help.failed");
                        return 0;
                      }
                      const auto lines = collectSmartUsage(*target, src);
                      if (lines.empty()) {
                        if (target->executable()) {
                          src.success("/" + prefix, {}, false);
                          return 1;
                        }
                        src.failure("commands.help.failed");
                        return 0;
                      }
                      for (const std::string &line : lines) {
                      src.success("/" + prefix + " " + line, {}, false);
                    }
                    return static_cast<int>(lines.size());
                  })));
}

namespace {

std::string normalizeResourceName(std::string_view raw) {
  if (raw.find(':') != std::string_view::npos)
    return std::string(raw);
  return std::string("minecraft:") + std::string(raw);
}

StopwatchStore &resolveStopwatchStore(const Context &ctx) {
  if (ctx.stopwatches)
    return *ctx.stopwatches;
  static StopwatchStore fallbackStore;
  return fallbackStore;
}

int executeFillBiomeImpl(const Context &ctx, Source &src, Pos rawFrom, Pos rawTo,
                         std::string_view biomeRaw,
                         std::optional<std::string_view> filterRaw) {
  World *world = resolveWorld(ctx, src);
  if (!world) {
    src.failure("commands.fillbiome.failed");
    return 0;
  }
  auto quantize = [](int v) noexcept { return (v >> 2) << 2; };
  const int fx = quantize(rawFrom.x);
  const int fy = quantize(rawFrom.y);
  const int fz = quantize(rawFrom.z);
  const int tx = quantize(rawTo.x);
  const int ty = quantize(rawTo.y);
  const int tz = quantize(rawTo.z);

  const int bMinX = std::min(fx, tx);
  const int bMinY = std::min(fy, ty);
  const int bMinZ = std::min(fz, tz);
  const int bMaxX = std::max(fx, tx);
  const int bMaxY = std::max(fy, ty);
  const int bMaxZ = std::max(fz, tz);

  const std::int64_t volume = static_cast<std::int64_t>(bMaxX - bMinX + 1) *
                              static_cast<std::int64_t>(bMaxY - bMinY + 1) *
                              static_cast<std::int64_t>(bMaxZ - bMinZ + 1);
  const int limit = resolveMaxBlockModifications(ctx, world);
  if (volume > limit) {
    src.failure("commands.fillbiome.toobig",
                {std::to_string(limit), std::to_string(volume)});
    return 0;
  }

  const int minCx = bMinX >> 4;
  const int maxCx = bMaxX >> 4;
  const int minCz = bMinZ >> 4;
  const int maxCz = bMaxZ >> 4;
  for (int cz = minCz; cz <= maxCz; ++cz) {
    for (int cx = minCx; cx <= maxCx; ++cx) {
      if (!world->isChunkLoaded(cx, cz)) {
        src.failure("argument.pos.unloaded");
        return 0;
      }
    }
  }

  const std::string targetBiome = normalizeResourceName(biomeRaw);
  bool filterIsTag = false;
  std::string filterId;
  if (filterRaw.has_value()) {
    if (filterRaw->starts_with('#')) {
      filterIsTag = true;
      filterId = normalizeResourceName(filterRaw->substr(1));
    } else {
      filterId = normalizeResourceName(*filterRaw);
    }
  }
  auto matchesFilter = [&](std::string_view curBiome) -> bool {
    if (!filterRaw.has_value())
      return true;
    if (filterIsTag)
      return world->hasBiomeTag(curBiome, filterId).value_or(false);
    return curBiome == filterId;
  };

  const int qMinX = bMinX >> 2;
  const int qMaxX = bMaxX >> 2;
  const int qMinY = std::max(bMinY >> 2, world->minY() >> 2);
  const int qMaxY = std::min(bMaxY >> 2, (world->maxY() - 1) >> 2);
  const int qMinZ = bMinZ >> 2;
  const int qMaxZ = bMaxZ >> 2;

  const int minSy = qMinY >> 2;
  const int maxSy = qMaxY >> 2;
  int changedCount = 0;

  for (int cz = minCz; cz <= maxCz; ++cz) {
    for (int cx = minCx; cx <= maxCx; ++cx) {
      for (int sy = minSy; sy <= maxSy; ++sy) {
        std::array<std::string, 64> cells;
        bool sectionModified = false;
        for (int ly = 0; ly < 4; ++ly) {
          const int qy = sy * 4 + ly;
          for (int lz = 0; lz < 4; ++lz) {
            const int qz = cz * 4 + lz;
            for (int lx = 0; lx < 4; ++lx) {
              const int qx = cx * 4 + lx;
              const std::size_t idx = BiomePaletteContainer::index(lx, ly, lz);
              std::string cur(world->getNoiseBiome(qx, qy, qz));
              if (qx >= qMinX && qx <= qMaxX && qy >= qMinY && qy <= qMaxY &&
                  qz >= qMinZ && qz <= qMaxZ && matchesFilter(cur)) {
                ++changedCount;
                if (cur != targetBiome) {
                  cur = targetBiome;
                  sectionModified = true;
                }
              }
              cells[idx] = std::move(cur);
            }
          }
        }
        if (sectionModified) {
          std::array<BiomeId, 64> cellIds{};
          for (std::size_t i = 0; i < 64; ++i)
            cellIds[i] = internBiomeId(cells[i]);
          world->setSectionBiomes(cx, sy, cz,
                                  BiomePalettedContainer::fromValues(cellIds));
        }
      }
    }
  }

  src.success("commands.fillbiome.success.count",
              {std::to_string(changedCount), std::to_string(bMinX),
               std::to_string(bMinY), std::to_string(bMinZ),
               std::to_string(bMaxX), std::to_string(bMaxY),
               std::to_string(bMaxZ)},
              true);
  return changedCount;
}

int executeRandomSample(const Context &ctx, Source &src,
                        const NumberRange &range,
                        std::optional<std::string_view> seqRaw, bool announce) {
  World *world = resolveWorld(ctx, src);
  if (!world) {
    src.failure("commands.random.error.range_too_small");
    return 0;
  }
  const int minVal = range.min.has_value()
                         ? static_cast<int>(std::floor(*range.min))
                         : std::numeric_limits<int>::min();
  const int maxVal = range.max.has_value()
                         ? static_cast<int>(std::floor(*range.max))
                         : std::numeric_limits<int>::max();
  const std::int64_t span =
      static_cast<std::int64_t>(maxVal) - static_cast<std::int64_t>(minVal);
  if (span <= 0) {
    src.failure("commands.random.error.range_too_small");
    return 0;
  }
  if (span >= 2147483647LL) {
    src.failure("commands.random.error.range_too_large");
    return 0;
  }
  const int bound = static_cast<int>(span + 1);
  int value = minVal;
  if (seqRaw.has_value()) {
    const std::string seqId = normalizeResourceName(*seqRaw);
    auto seq = world->randomSequences().get(seqId, world->randomSequenceSeed());
    value = static_cast<int>(static_cast<std::int64_t>(minVal) +
                             seq.nextInt(bound));
  } else {
    value = static_cast<int>(static_cast<std::int64_t>(minVal) +
                             world->random.nextInt(bound));
  }
  if (announce) {
    const std::string rollKey = "commands.random.roll";
    src.success(rollKey,
                {src.name, std::to_string(value), std::to_string(minVal),
                 std::to_string(maxVal)},
                false);
    if (ctx.broadcastChat) {
      ctx.broadcastChat("<" + src.name + "> rolled " + std::to_string(value) +
                        " (from " + std::to_string(minVal) + " to " +
                        std::to_string(maxVal) + ")");
    }
  } else {
    src.success("commands.random.sample.success", {std::to_string(value)},
                false);
  }
  return value;
}

} // namespace

void registerFillBiomeCommand(Dispatcher &dispatcher) {
  std::vector<std::string> biomeSuggestions;
  for (std::string_view b : vanillaBiomeNames())
    biomeSuggestions.emplace_back(b);

  dispatcher.registerCommand(
      literal("fillbiome")
          .requiresPermission(2)
          .then(
              argument("from", Node::ArgumentKind::BlockPos)
                  .then(
                      argument("to", Node::ArgumentKind::BlockPos)
                          .then(
                              argument("biome", Node::ArgumentKind::Resource)
                                  .registry("minecraft:worldgen/biome")
                                  .suggests(biomeSuggestions)
                                  .executes([](const Context &ctx, Source &src,
                                               const CommandContext &cmd) {
                                    return executeFillBiomeImpl(
                                        ctx, src,
                                        cmd.getCoords("from")
                                            .resolveBlockPos(src),
                                        cmd.getCoords("to").resolveBlockPos(
                                            src),
                                        cmd.getString("biome"), std::nullopt);
                                  })
                                  .then(literal("replace").then(
                                      argument(
                                          "filter",
                                          Node::ArgumentKind::ResourceOrTag)
                                          .registry("minecraft:worldgen/biome")
                                          .executes([](const Context &ctx,
                                                       Source &src,
                                                       const CommandContext &cmd) {
                                            return executeFillBiomeImpl(
                                                ctx, src,
                                                cmd.getCoords("from")
                                                    .resolveBlockPos(src),
                                                cmd.getCoords("to")
                                                    .resolveBlockPos(src),
                                                cmd.getString("biome"),
                                                cmd.getString("filter"));
                                          })))))));
}

void registerRandomCommand(Dispatcher &dispatcher) {
  auto suggestSeqs = [](const Context *ctx, const Source &src,
                        const CommandContext &) -> std::vector<std::string> {
    World *w = src.world ? src.world : (ctx ? ctx->world : nullptr);
    if (!w)
      return {};
    std::vector<std::string> out;
    w->randomSequences().forAllSequences(
        [&](std::string_view key, const RandomSequence &) {
          out.emplace_back(key);
        });
    return out;
  };

  auto drawTree = [&](const char *litName, bool announce) {
    return literal(litName).then(
        argument("range", Node::ArgumentKind::IntRange)
            .executes([announce](const Context &ctx, Source &src,
                                 const CommandContext &cmd) {
              return executeRandomSample(ctx, src, cmd.getRange("range"),
                                         std::nullopt, announce);
            })
            .then(argument("sequence", Node::ArgumentKind::Identifier)
                      .requiresPermission(2)
                      .suggests(suggestSeqs)
                      .executes([announce](const Context &ctx, Source &src,
                                           const CommandContext &cmd) {
                        return executeRandomSample(
                            ctx, src, cmd.getRange("range"),
                            cmd.getString("sequence"), announce);
                      })));
  };

  auto resetAllExec = [](const Context &ctx, Source &src,
                         std::optional<std::int32_t> seed, bool includeWorldSeed,
                         bool includeSeqId) -> int {
    World *w = resolveWorld(ctx, src);
    if (!w)
      return 0;
    if (seed.has_value())
      w->randomSequences().setSeedDefaults(*seed, includeWorldSeed, includeSeqId);
    const int count = w->randomSequences().clear();
    src.success("commands.random.reset.all.success", {std::to_string(count)},
                false);
    return count;
  };

  auto resetOneExec = [](const Context &ctx, Source &src,
                         std::string_view rawSeq,
                         std::optional<std::int32_t> seed, bool includeWorldSeed,
                         bool includeSeqId) -> int {
    World *w = resolveWorld(ctx, src);
    if (!w)
      return 0;
    const std::string seqId = normalizeResourceName(rawSeq);
    if (seed.has_value()) {
      w->randomSequences().reset(seqId, w->randomSequenceSeed(), *seed,
                                 includeWorldSeed, includeSeqId);
    } else {
      w->randomSequences().reset(seqId, w->randomSequenceSeed());
    }
    src.success("commands.random.reset.success", {seqId}, false);
    return 1;
  };

  dispatcher.registerCommand(
      literal("random")
          .then(drawTree("value", false))
          .then(drawTree("roll", true))
          .then(
              literal("reset")
                  .requiresPermission(2)
                  .then(
                      literal("*")
                          .executes([resetAllExec](const Context &ctx,
                                                   Source &src,
                                                   const CommandContext &) {
                            return resetAllExec(ctx, src, std::nullopt, true,
                                                true);
                          })
                          .then(
                              argument("seed", Node::ArgumentKind::Integer)
                                  .executes([resetAllExec](
                                                const Context &ctx, Source &src,
                                                const CommandContext &cmd) {
                                    return resetAllExec(
                                        ctx, src, cmd.getInt("seed"), true,
                                        true);
                                  })
                                  .then(
                                      argument("includeWorldSeed",
                                               Node::ArgumentKind::Bool)
                                          .executes([resetAllExec](
                                                        const Context &ctx,
                                                        Source &src,
                                                        const CommandContext &
                                                            cmd) {
                                            return resetAllExec(
                                                ctx, src, cmd.getInt("seed"),
                                                cmd.getBool("includeWorldSeed"),
                                                true);
                                          })
                                          .then(
                                              argument("includeSequenceId",
                                                       Node::ArgumentKind::Bool)
                                                  .executes([resetAllExec](
                                                                const Context &
                                                                    ctx,
                                                                Source &src,
                                                                const CommandContext &
                                                                    cmd) {
                                                    return resetAllExec(
                                                        ctx, src,
                                                        cmd.getInt("seed"),
                                                        cmd.getBool(
                                                            "includeWorldSeed"),
                                                        cmd.getBool(
                                                            "includeSequenceI"
                                                            "d"));
                                                  })))))
                  .then(
                      argument("sequence", Node::ArgumentKind::Identifier)
                          .suggests(suggestSeqs)
                          .executes([resetOneExec](const Context &ctx,
                                                   Source &src,
                                                   const CommandContext &cmd) {
                            return resetOneExec(
                                ctx, src, cmd.getString("sequence"),
                                std::nullopt, true, true);
                          })
                          .then(
                              argument("seed", Node::ArgumentKind::Integer)
                                  .executes([resetOneExec](
                                                const Context &ctx, Source &src,
                                                const CommandContext &cmd) {
                                    return resetOneExec(
                                        ctx, src, cmd.getString("sequence"),
                                        cmd.getInt("seed"), true, true);
                                  })
                                  .then(
                                      argument("includeWorldSeed",
                                               Node::ArgumentKind::Bool)
                                          .executes([resetOneExec](
                                                        const Context &ctx,
                                                        Source &src,
                                                        const CommandContext &
                                                            cmd) {
                                            return resetOneExec(
                                                ctx, src,
                                                cmd.getString("sequence"),
                                                cmd.getInt("seed"),
                                                cmd.getBool("includeWorldSeed"),
                                                true);
                                          })
                                          .then(
                                              argument("includeSequenceId",
                                                       Node::ArgumentKind::Bool)
                                                  .executes([resetOneExec](
                                                                const Context &
                                                                    ctx,
                                                                Source &src,
                                                                const CommandContext &
                                                                    cmd) {
                                                    return resetOneExec(
                                                        ctx, src,
                                                        cmd.getString(
                                                            "sequence"),
                                                        cmd.getInt("seed"),
                                                        cmd.getBool(
                                                            "includeWorldSeed"),
                                                        cmd.getBool(
                                                            "includeSequenceI"
                                                            "d"));
                                                  })))))));
}

void registerReturnCommand(Dispatcher &dispatcher) {
  dispatcher.registerCommand(
      literal("return")
          .requiresPermission(2)
          .then(argument("value", Node::ArgumentKind::Integer)
                    .executes([](const Context &, Source &src,
                                 const CommandContext &cmd) -> int {
                      const int val = cmd.getInt("value");
                      if (src.returnFrame) {
                        src.returnFrame->returned = true;
                        src.returnFrame->success = true;
                        src.returnFrame->value = val;
                      }
                      return val;
                    }))
          .then(literal("fail").executes([](const Context &, Source &src,
                                            const CommandContext &) -> int {
            src.hadFailure = true;
            if (src.returnFrame) {
              src.returnFrame->returned = true;
              src.returnFrame->success = false;
              src.returnFrame->value = 0;
            }
            return 0;
          }))
          .then(literal("run").redirect(
              dispatcher.root(),
              [](const Context &, const Source &src,
                 const CommandContext &) -> std::vector<Source> {
                Source child = src;
                child.isReturnChain = true;
                if (!child.returnFrame)
                  child.returnFrame = std::make_shared<Source::ReturnFrame>();
                return {std::move(child)};
              })));
}

void registerStopwatchCommand(Dispatcher &dispatcher) {
  auto suggestIds = [](const Context *ctx, const Source &,
                       const CommandContext &) -> std::vector<std::string> {
    if (!ctx || !ctx->stopwatches)
      return {};
    std::vector<std::string> out;
    out.reserve(ctx->stopwatches->entries.size());
    for (const auto &[k, _] : ctx->stopwatches->entries)
      out.push_back(k);
    return out;
  };

  auto queryFn = [](const Context &ctx, Source &src, std::string_view rawId,
                    double scale) -> int {
    StopwatchStore &store = resolveStopwatchStore(ctx);
    const std::string id = normalizeResourceName(rawId);
    const StopwatchEntry *entry = store.get(id);
    if (!entry) {
      src.failure("commands.stopwatch.does_not_exist", {id});
      return 0;
    }
    const double elapsedSec = entry->elapsedSeconds(store.nowMs());
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.3f", elapsedSec);
    src.success("commands.stopwatch.query", {id, std::string(buf)}, true);
    return static_cast<int>(elapsedSec * scale);
  };

  dispatcher.registerCommand(
      literal("stopwatch")
          .requiresPermission(2)
          .then(literal("create").then(
              argument("id", Node::ArgumentKind::Identifier)
                  .executes([](const Context &ctx, Source &src,
                               const CommandContext &cmd) {
                    StopwatchStore &store = resolveStopwatchStore(ctx);
                    const std::string id =
                        normalizeResourceName(cmd.getString("id"));
                    if (!store.create(id)) {
                      src.failure("commands.stopwatch.already_exists", {id});
                      return 0;
                    }
                    src.success("commands.stopwatch.create.success", {id}, true);
                    return 1;
                  })))
          .then(literal("query").then(
              argument("id", Node::ArgumentKind::Identifier)
                  .suggests(suggestIds)
                  .executes([queryFn](const Context &ctx, Source &src,
                                      const CommandContext &cmd) {
                    return queryFn(ctx, src, cmd.getString("id"), 1.0);
                  })
                  .then(argument("scale", Node::ArgumentKind::Double)
                            .executes([queryFn](const Context &ctx, Source &src,
                                                const CommandContext &cmd) {
                              return queryFn(ctx, src, cmd.getString("id"),
                                             cmd.getDouble("scale"));
                            }))))
          .then(literal("restart").then(
              argument("id", Node::ArgumentKind::Identifier)
                  .suggests(suggestIds)
                  .executes([](const Context &ctx, Source &src,
                               const CommandContext &cmd) {
                    StopwatchStore &store = resolveStopwatchStore(ctx);
                    const std::string id =
                        normalizeResourceName(cmd.getString("id"));
                    if (!store.restart(id)) {
                      src.failure("commands.stopwatch.does_not_exist", {id});
                      return 0;
                    }
                    src.success("commands.stopwatch.restart.success", {id},
                                true);
                    return 1;
                  })))
          .then(literal("remove").then(
              argument("id", Node::ArgumentKind::Identifier)
                  .suggests(suggestIds)
                  .executes([](const Context &ctx, Source &src,
                               const CommandContext &cmd) {
                    StopwatchStore &store = resolveStopwatchStore(ctx);
                    const std::string id =
                        normalizeResourceName(cmd.getString("id"));
                    if (!store.remove(id)) {
                      src.failure("commands.stopwatch.does_not_exist", {id});
                      return 0;
                    }
                    src.success("commands.stopwatch.remove.success", {id}, true);
                    return 1;
                  }))));
}

void registerSetIdleTimeoutCommand(Dispatcher &dispatcher) {
  dispatcher.registerCommand(
      literal("setidletimeout")
          .requiresPermission(3)
          .then(argument("minutes", Node::ArgumentKind::Integer)
                    .min(0)
                    .executes([](const Context &ctx, Source &src,
                                 const CommandContext &cmd) -> int {
                      const int minutes = cmd.getInt("minutes");
                      if (ctx.setPlayerIdleTimeout)
                        ctx.setPlayerIdleTimeout(minutes);
                      if (minutes > 0) {
                        src.success("commands.setidletimeout.success",
                                    {std::to_string(minutes)}, true);
                      } else {
                        src.success("commands.setidletimeout.success.disabled",
                                    {}, true);
                      }
                      return minutes;
                    })));
}

void registerRecipeCommand(Dispatcher &dispatcher) {
  auto runRecipe = [](const Context &ctx, Source &src,
                      const CommandContext &cmd, std::string_view recipeKey,
                      bool give) -> int {
    auto players = cmd.getSelector("targets").findPlayers(ctx, src);
    if (players.empty()) {
      src.failure("argument.entity.notfound.player");
      return 0;
    }
    const bool isWildcard = (recipeKey == "*");
    int total = 0;
    int maxPerPlayer = 0;
    if (ctx.modifyRecipes) {
      const std::string normalized =
          isWildcard ? std::string("*") : normalizeResourceName(recipeKey);
      for (ServerPlayer *p : players) {
        const int changed = ctx.modifyRecipes(*p, normalized, give);
        total += changed;
        if (changed > maxPerPlayer)
          maxPerPlayer = changed;
      }
    }
    if (total == 0) {
      src.failure(give ? "commands.recipe.give.failed"
                       : "commands.recipe.take.failed");
      return 0;
    }
    // Matches RecipeCommand.java:56-98: feedback reports the number of
    // selected recipes (`recipes.size()`), not total changes summed across all
    // players, while the command still returns `total`.
    int selectedRecipeCount = 1;
    if (isWildcard) {
      int regCount = 0;
      if (World *w = resolveWorld(ctx, src)) {
        const RecipeRegistry &reg = w->recipes();
        const std::size_t vectorCount =
            reg.craftingRecipeCount() + reg.cookingRecipeCount() +
            reg.stonecutterRecipeCount() + reg.smithingRecipeCount() +
            (reg.hasRepairItemRecipe() ? std::size_t{1} : std::size_t{0});
        const std::size_t totalLoaded =
            std::max(reg.diagnostics().loadedCount, vectorCount);
        regCount = static_cast<int>(totalLoaded);
      }
      // Include datapack recipes active in modifyRecipes even if they outnumber
      // the world's RecipeRegistry count.
      selectedRecipeCount = std::max(regCount, maxPerPlayer);
    }
    const std::string countStr = std::to_string(selectedRecipeCount);
    if (players.size() == 1) {
      src.success(give ? "commands.recipe.give.success.single"
                       : "commands.recipe.take.success.single",
                  {countStr, players.front()->username}, true);
    } else {
      src.success(give ? "commands.recipe.give.success.multiple"
                       : "commands.recipe.take.success.multiple",
                  {countStr, std::to_string(players.size())}, true);
    }
    return total;
  };

  auto makeTargets = [&](bool give) {
    return argument("targets", Node::ArgumentKind::Players)
        .then(argument("recipe", Node::ArgumentKind::ResourceKey)
                  .registry("minecraft:recipe")
                  .executes([runRecipe, give](const Context &ctx, Source &src,
                                              const CommandContext &cmd) {
                    return runRecipe(ctx, src, cmd, cmd.getString("recipe"),
                                     give);
                  }))
        .then(literal("*").executes([runRecipe, give](
                                        const Context &ctx, Source &src,
                                        const CommandContext &cmd) {
          return runRecipe(ctx, src, cmd, "*", give);
        }));
  };

  dispatcher.registerCommand(literal("recipe")
                                   .requiresPermission(2)
                                   .then(literal("give").then(makeTargets(true)))
                                   .then(literal("take").then(makeTargets(false))));
}

} // namespace tuff::command
