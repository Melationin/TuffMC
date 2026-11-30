#include "tuff/commands/builtin_commands.hpp"
#include "tuff/commands/command.hpp"
#include "tuff/commands/command_arguments.hpp"
#include "tuff/commands/string_reader.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/level/dimension.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "tuff/world/level/server_worlds.hpp"
#include "tuff/world/level/tickets.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_chunk_manager.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tuff::command {
namespace {

constexpr int kMaxBlockModifications = 32768;
constexpr int kMaxForceLoadChunks = 256;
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
  const int minY = std::min(a.y, b.y);
  const int maxY = std::max(a.y, b.y);
  if (minY < world.minY() || maxY >= world.maxY())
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

bool applyBlockEntityNbtAt(World &world, Pos pos, const BlockState &state,
                           const nbt::Tag &rawNbt) {
  if (!state.block().hasBlockEntity())
    return false;
  nbt::Tag full = rawNbt;
  full.type = 10;
  auto putInt = [&](const char *k, int v) {
    nbt::Tag t;
    t.type = 3;
    t.number = v;
    full.compound[k] = std::move(t);
  };
  putInt("x", pos.x);
  putInt("y", pos.y);
  putInt("z", pos.z);
  const auto &desc = blockEntityTypeDesc(state.block().blockEntityType());
  if (!desc.id.empty() && !full.get("id")) {
    nbt::Tag idTag;
    idTag.type = 8;
    idTag.text = std::string(desc.id);
    full.compound["id"] = std::move(idTag);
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
  const BlockState existing = world.getBlock(pos);
  if (input.place(world, pos, flags))
    return true;
  if (input.nbt && input.state.block().hasBlockEntity() &&
      existing == input.state) {
    return applyBlockEntityNbtAt(world, pos, input.state, *input.nbt);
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
  if (area > kMaxBlockModifications) {
    source.failure("commands.fill.toobig",
                   {std::to_string(kMaxBlockModifications),
                    std::to_string(area)});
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
  if (area > kMaxBlockModifications) {
    source.failure("commands.clone.toobig",
                   {std::to_string(kMaxBlockModifications),
                    std::to_string(area)});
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
    toWorld->setBlock(it->pos, barrierState, defaultUpdateFlags | 816);
  }

  int count = 0;
  for (const auto &info : blockInfoList) {
    if (toWorld->setBlock(info.pos, info.state, defaultUpdateFlags)) {
      ++count;
    }
  }

  for (const auto &info : blockInfoList) {
    if (info.beNbt) {
      applyBlockEntityNbtAt(*toWorld, info.pos, info.state, *info.beNbt);
      toWorld->setBlock(info.pos, info.state, defaultUpdateFlags);
    }
  }

  if (!strict) {
    for (auto it = blockInfoList.rbegin(); it != blockInfoList.rend(); ++it) {
      updateNeighboursOnBlockSet(*toWorld, it->pos,
                                 it->previousStateAtDestination);
    }
  }

  const std::int64_t fromTime = fromWorld->gameTime();
  for (const auto &[dstTickPos, tick] : copiedTicks) {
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

int executeSetWorldSpawn(const Context &ctx, Source &source, Pos pos, float yaw,
                         float pitch) {
  if (!isInSpawnableBounds(pos)) {
    source.failure("argument.pos.outofbounds");
    return 0;
  }
  World *world = resolveWorld(ctx, source);
  if (world) {
    world->worldSpawn = pos;
  }
  if (ctx.setWorldSpawn) {
    ctx.setWorldSpawn(pos, yaw);
  }
  const std::string dimName =
      world ? worldDimensionName(*world) : std::string("minecraft:overworld");
  source.success("commands.setworldspawn.success",
                 {std::to_string(pos.x), std::to_string(pos.y),
                  std::to_string(pos.z), formatFloat(yaw), formatFloat(pitch),
                  dimName},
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
          .requiresPermission(0)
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

} // namespace tuff::command
