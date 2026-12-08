#include "tuff/world/levelgen/chunk_generator.hpp"

#include "tuff/world/level/chunk_map.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/light/service.hpp"
#include "tuff/core/shapes.hpp"
#include "tuff/world/levelgen/biome_source.hpp"
#include "tuff/world/levelgen/density_function.hpp"
#include "tuff/world/level/spawning/spawn_placement.hpp"
#include "tuff/world/block/entity/block_entity.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace tuff::worldgen {

bool needsShapePostProcess(const BlockState &state) noexcept {
  // 对齐 `LevelChunk.java` 的跨区块邻接形状后处理范围：墙、栅栏、栅栏门、楼梯、铁栏杆/玻璃板、门，
  // 通过扁平状态 ID 查找表保持 O(1) 判定，避免把普通草方块或海草/海带误纳入形状重算。
  static const std::vector<std::uint8_t> table = [] {
    const std::size_t count = registeredStateCount();
    std::vector<std::uint8_t> result(count, 0);
    for (std::size_t i = 0; i < count; ++i) {
      const BlockState s = BlockState::fromId(static_cast<BlockState::Id>(i));
      const Block *block = s.blockOrNull();
      if (block != nullptr &&
          (block->isWall() || block->isFence() || block->isFenceGate() ||
           block->isStairs() || block->isIronBars() || block->isDoor())) {
        result[i] = 1;
      }
    }
    return result;
  }();
  const BlockState::Id id = state.id();
  if (id < table.size()) [[likely]]
    return table[id] != 0;
  const Block *block = state.blockOrNull();
  return block != nullptr &&
         (block->isWall() || block->isFence() || block->isFenceGate() ||
          block->isStairs() || block->isIronBars() || block->isDoor());
}

namespace {

inline bool needsPostProcess(const BlockState &state) noexcept {
  return blockStateHasFluid(state.id()) || needsShapePostProcess(state);
}

void copySnapshotLayerToOptional(const LightSectionSnapshot *secSnap,
                                 LightLayer layer, LightLayerStorage &out) {
  if (!secSnap) {
    out.reset();
    return;
  }
  const LightLayerRef &ref = secSnap->layers[static_cast<std::size_t>(layer)];
  if (ref.isMissing()) {
    out.reset();
    return;
  }
  if (ref.isUniform()) {
    const std::uint8_t v = static_cast<std::uint8_t>(ref.uniformValue() & 15u);
    out.emplace().fill(static_cast<std::uint8_t>(v | (v << 4)));
    return;
  }
  ref.readPacked(out.emplace());
}

} // namespace

WorldGenRegion::WorldGenRegion(
    const ChunkStep &step, ProtoChunk &center,
    std::vector<BaseChunk *> squareCache, int radius, std::int64_t worldSeed,
    std::vector<std::shared_ptr<BaseChunk>> pinnedChunks,
    bool skyLightEnabled, std::shared_ptr<const LightOpticalTable> optical,
    std::shared_ptr<const WorldTagBundle> tags,
    std::vector<std::uint8_t> readOnlyCache)
    : step_(step), center_(center), cache_(std::move(squareCache)),
      readOnlyCache_(std::move(readOnlyCache)),
      pinned_(std::move(pinnedChunks)), centerX_(center.pos().x),
      centerZ_(center.pos().z), radius_(radius), stride_(radius * 2 + 1),
      writeRadius_(step.blockStateWriteRadius()),
      maxDepDist_(static_cast<int>(step.directDependencies().size()) - 1),
      targetStatus_(step.targetStatus()), worldSeed_(worldSeed),
      biomeZoomSeed_(BiomeManager::obfuscateSeed(worldSeed)),
      skyLightEnabled_(skyLightEnabled), optical_(std::move(optical)),
      tags_(tags ? std::move(tags) : vanillaTagBundle()) {
  const std::size_t expected = static_cast<std::size_t>(stride_) * stride_;
  if (cache_.size() != expected) {
    throw std::invalid_argument(
        "WorldGenRegion cache size does not match radius");
  }
  if (!readOnlyCache_.empty() && readOnlyCache_.size() != expected) {
    throw std::invalid_argument(
        "WorldGenRegion readOnlyCache size does not match radius");
  }
}

bool WorldGenRegion::isChunkReadOnly(int chunkX, int chunkZ) const noexcept {
  if (chunkX == centerX_ && chunkZ == centerZ_) {
    return !center_.isProtoChunk() ||
           chunkPersistedStatus(center_) == ChunkStatusId::Full;
  }
  const int dx = chunkX - centerX_;
  const int dz = chunkZ - centerZ_;
  if (dx < -radius_ || dx > radius_ || dz < -radius_ || dz > radius_)
    return true;
  const std::size_t idx =
      static_cast<std::size_t>(dz + radius_) * static_cast<std::size_t>(stride_) +
      static_cast<std::size_t>(dx + radius_);
  if (idx < readOnlyCache_.size() && readOnlyCache_[idx] != 0)
    return true;
  BaseChunk *chunk = cache_[idx];
  if (chunk == nullptr || !chunk->isProtoChunk())
    return true;
  return chunkPersistedStatus(*chunk) == ChunkStatusId::Full;
}

bool WorldGenRegion::hasChunk(int chunkX, int chunkZ) const noexcept {
  const int dx = std::abs(chunkX - centerX_);
  const int dz = std::abs(chunkZ - centerZ_);
  const int dist = std::max(dx, dz);
  return dist <= maxDepDist_;
}

BaseChunk *WorldGenRegion::getChunkIfAllowed(int chunkX, int chunkZ,
                                             ChunkStatusId minStatus) const {
  if (chunkX == centerX_ && chunkZ == centerZ_) [[likely]] {
    return static_cast<int>(minStatus) <= static_cast<int>(targetStatus_)
               ? &center_
               : nullptr;
  }
  const int dx = chunkX - centerX_;
  const int dz = chunkZ - centerZ_;
  const int adx = dx < 0 ? -dx : dx;
  const int adz = dz < 0 ? -dz : dz;
  const int dist = adx > adz ? adx : adz;
  if (dist > radius_ || dist > maxDepDist_)
    return nullptr;
  if (minStatus == ChunkStatusId::Empty) [[likely]] {
    const std::size_t idx =
        static_cast<std::size_t>(dz + radius_) * static_cast<std::size_t>(stride_) +
        static_cast<std::size_t>(dx + radius_);
    return cache_[idx];
  }
  const ChunkStatusId maxAllowed = step_.directDependencies().get(dist);
  if (static_cast<int>(minStatus) > static_cast<int>(maxAllowed))
    return nullptr;
  const std::size_t idx =
      static_cast<std::size_t>(dz + radius_) * static_cast<std::size_t>(stride_) +
      static_cast<std::size_t>(dx + radius_);
  BaseChunk *chunk = cache_[idx];
  if (!chunk)
    return nullptr;
  if (static_cast<int>(chunkPersistedStatus(*chunk)) <
      static_cast<int>(minStatus))
    return nullptr;
  return chunk;
}

BaseChunk &WorldGenRegion::getChunk(int chunkX, int chunkZ,
                                    ChunkStatusId minStatus) const {
  BaseChunk *chunk = getChunkIfAllowed(chunkX, chunkZ, minStatus);
  if (!chunk) {
    const int dx = chunkX - center_.pos().x;
    const int dz = chunkZ - center_.pos().z;
    const int dist = std::max(std::abs(dx), std::abs(dz));
    std::string detail = "Requested chunk (" + std::to_string(chunkX) + "," +
                         std::to_string(chunkZ) + ") minStatus=" +
                         std::to_string(static_cast<int>(minStatus)) +
                         " center=(" + std::to_string(center_.pos().x) + "," +
                         std::to_string(center_.pos().z) + ") stage=" +
                         std::to_string(static_cast<int>(step_.targetStatus())) +
                         " dist=" + std::to_string(dist) +
                         " depSize=" +
                         std::to_string(step_.directDependencies().size());
    if (std::abs(dx) <= radius_ && std::abs(dz) <= radius_) {
      const std::size_t idx =
          static_cast<std::size_t>(dz + radius_) * stride_ +
          static_cast<std::size_t>(dx + radius_);
      BaseChunk *raw = cache_[idx];
      detail += raw ? (" actualStatus=" +
                       std::to_string(static_cast<int>(chunkPersistedStatus(*raw))))
                    : " cache=null";
    }
    throw std::out_of_range(detail);
  }
  return *chunk;
}

bool WorldGenRegion::ensureCanWrite(int x, int y, int z) const noexcept {
  if (writeRadius_ < 0 || center_.isOutsideBuildHeight(y))
    return false;
  const int dx = (x >> 4) - centerX_;
  const int dz = (z >> 4) - centerZ_;
  if (dx < -writeRadius_ || dx > writeRadius_ || dz < -writeRadius_ ||
      dz > writeRadius_) {
    return false;
  }
  // 对齐 Java 26.1 `WorldGenRegion.ensureCanWrite` (lines 237-242)：
  // 升级中的旧区块（below_zero_retrogen）只允许写入 `generationMinY..generationMaxY`
  //（Y ∈ [-64, 0)），防止 Features / 结构放置覆盖 Y >= 0 既有地形。
  if (center_.isUpgrading()) {
    if (y < center_.generationMinY() || y >= center_.generationMaxY())
      return false;
  }
  return true;
}

BlockState WorldGenRegion::getBlockState(int x, int y, int z) const {
  BaseChunk &chunk = getChunk(x >> 4, z >> 4, ChunkStatusId::Empty);
  if (chunk.isWorldChunk() && chunk.resizeMutex != nullptr) {
    std::shared_lock<std::shared_mutex> lock(*chunk.resizeMutex);
    return chunk.getBlockState(x, y, z);
  }
  return chunk.getBlockState(x, y, z);
}

FluidState WorldGenRegion::getFluidState(int x, int y, int z) const {
  BaseChunk &chunk = getChunk(x >> 4, z >> 4, ChunkStatusId::Empty);
  if (chunk.isWorldChunk() && chunk.resizeMutex != nullptr) {
    std::shared_lock<std::shared_mutex> lock(*chunk.resizeMutex);
    return chunk.getFluidState(x, y, z);
  }
  return chunk.getFluidState(x, y, z);
}

namespace {

bool isPendingBeAt(const nbt::Tag &tag, int x, int y, int z) noexcept {
  if (!tag.isCompound())
    return false;
  const nbt::Tag *xt = tag.get("x");
  const nbt::Tag *yt = tag.get("y");
  const nbt::Tag *zt = tag.get("z");
  return xt && yt && zt && xt->isInteger() && yt->isInteger() &&
         zt->isInteger() && static_cast<int>(xt->asNumber()) == x &&
         static_cast<int>(yt->asNumber()) == y &&
         static_cast<int>(zt->asNumber()) == z;
}

void removePendingBlockEntityAt(ProtoChunk &proto, int x, int y, int z) {
  auto &pending = proto.pendingBlockEntities();
  pending.erase(std::remove_if(pending.begin(), pending.end(),
                               [x, y, z](const nbt::Tag &tag) {
                                 return isPendingBeAt(tag, x, y, z);
                               }),
                pending.end());
}

bool hasPendingBlockEntityAt(const ProtoChunk &proto, int x, int y, int z) {
  for (const nbt::Tag &tag : proto.pendingBlockEntities()) {
    if (isPendingBeAt(tag, x, y, z))
      return true;
  }
  return false;
}

} // namespace

bool WorldGenRegion::setBlockState(int x, int y, int z, const BlockState &state,
                                   int flags) {
  if (!ensureCanWrite(x, y, z))
    return false;
  const int chunkX = x >> 4;
  const int chunkZ = z >> 4;
  if (isChunkReadOnly(chunkX, chunkZ))
    return false;
  BaseChunk &chunk = getChunk(chunkX, chunkZ, ChunkStatusId::Empty);
  if (!chunk.isProtoChunk())
    return false;
  auto &proto = static_cast<ProtoChunk &>(chunk);
  const std::optional<BlockState> oldState =
      proto.setBlockState(x, y, z, state, flags);
  if (state.block().hasBlockEntity()) {
    // Match WorldGenRegion.java:262: record a default BE placeholder when
    // placing a block entity block (evicting any stale BE if block changed,
    // while keeping an existing pending BE if the block is unchanged).
    const bool sameBlock =
        oldState.has_value() && oldState->blockOrNull() == state.blockOrNull();
    if (!sameBlock) {
      removePendingBlockEntityAt(proto, x, y, z);
    }
    if (!hasPendingBlockEntityAt(proto, x, y, z)) {
      const BlockEntityType beType = blockEntityTypeForBlock(state);
      const std::string_view beId = beType != BlockEntityType::Unknown
                                        ? blockEntityTypeDesc(beType).id
                                        : std::string_view("DUMMY");
      nbt::Tag tag = nbt::Tag::makeCompound();
      tag.put("x", nbt::Tag::makeIntKind(3, x));
      tag.put("y", nbt::Tag::makeIntKind(3, y));
      tag.put("z", nbt::Tag::makeIntKind(3, z));
      tag.put("id", nbt::Tag::makeString(std::string(beId)));
      proto.pendingBlockEntities().push_back(std::move(tag));
    }
  } else if (oldState.has_value() && oldState->block().hasBlockEntity()) {
    removePendingBlockEntityAt(proto, x, y, z);
  }
  if ((flags & 16) == 0 && needsPostProcess(state))
    proto.markPosForPostprocessing(x, y, z);
  return true;
}

std::string_view WorldGenRegion::getNoiseBiome(int quartX, int quartY,
                                               int quartZ) const {
  const int cx = quartX >> 2;
  const int cz = quartZ >> 2;
  BaseChunk *chunk = getChunkIfAllowed(cx, cz, ChunkStatusId::Biomes);
  if (chunk != nullptr)
    return chunk->getNoiseBiome(quartX, quartY, quartZ);
  // 角落/边缘邻居未加载到 Biomes 时回退到中心区块对应边界 quart，避免抛 std::out_of_range。
  const int minQx = center_.pos().x * 4;
  const int minQz = center_.pos().z * 4;
  return center_.getNoiseBiome(std::clamp(quartX, minQx, minQx + 3), quartY,
                               std::clamp(quartZ, minQz, minQz + 3));
}

int WorldGenRegion::getHeight(HeightmapType type, int x, int z) const {
  return chunkHeight(getChunk(x >> 4, z >> 4, ChunkStatusId::Empty), type, x,
                     z);
}

std::string_view WorldGenRegion::getBiome(Pos pos) const {
  // 对应 `LevelReader.getBiome(pos)` -> `BiomeManager.getBiome(pos)`：
  // 26.1 的群系读取是「3D 抖动」（按 obfuscateSeed 的 8 角点 FiddledDistance），
  // 因此这里绝不能退化成 `getNoiseBiome(QuartPos.fromBlock(pos))` 的直接 Quart 查询。
  // `BiomeManager` 每次构造只做一次种子混淆（8 字节 SHA-256），无状态、可并发。
  // TODO(S-0 遗留/S-4): `obfuscateSeed` 每次调用做一次 8 字节 SHA-256；生成期只在
  // 每个 SPAWN 区块取一次中心群系，量级可接受。若 S-4 热路径需要，可在区域里缓存。
  const BiomeManager manager(biomeZoomSeed_);
  const BiomeManager::NoiseBiomeReader reader =
      [this](int quartX, int quartY, int quartZ) {
        return getNoiseBiome(quartX, quartY, quartZ);
      };
  return manager.getBiome(pos.x, pos.y, pos.z, reader);
}

bool WorldGenRegion::addPendingBlockEntity(nbt::Tag tag) {
  if (!tag.isCompound())
    return false;
  const nbt::Tag *xt = tag.get("x");
  const nbt::Tag *yt = tag.get("y");
  const nbt::Tag *zt = tag.get("z");
  if (!xt || !yt || !zt || !xt->isInteger() || !yt->isInteger() ||
      !zt->isInteger())
    return false;
  const int x = static_cast<int>(xt->asNumber());
  const int y = static_cast<int>(yt->asNumber());
  const int z = static_cast<int>(zt->asNumber());
  if (!ensureCanWrite(x, y, z))
    return false;
  const int chunkX = x >> 4;
  const int chunkZ = z >> 4;
  if (isChunkReadOnly(chunkX, chunkZ))
    return false;
  BaseChunk *chunk = getChunkIfAllowed(chunkX, chunkZ, ChunkStatusId::Empty);
  if (chunk == nullptr || !chunk->isProtoChunk())
    return false;
  auto *proto = static_cast<ProtoChunk *>(chunk);
  removePendingBlockEntityAt(*proto, x, y, z);
  proto->pendingBlockEntities().push_back(std::move(tag));
  return true;
}

bool WorldGenRegion::addFreshEntity(nbt::Tag tag, std::string *error) {
  const auto fail = [error](std::string message) {
    if (error != nullptr)
      *error = std::move(message);
    return false;
  };
  // 结构合法性：compound + id 已注册 + Pos[3] 有限 + UUID IntArray[4] 非零。
  // 这些字段正是主线程 `decodeEntityNbt` 物化所必需的，提前拒绝比让安装阶段
  // 整块失败更安全（绝不静默丢弃：返回 false 并带出原因）。
  if (!tag.isCompound())
    return fail("generation-time entity tag must be TAG_Compound");
  const nbt::Tag *id = tag.get("id");
  if (id == nullptr || !id->isString() || id->asStringView().empty())
    return fail("generation-time entity tag is missing a string id");
  const EntityType *type = entityType(id->asString());
  if (type == nullptr)
    return fail("generation-time entity tag has unregistered type " +
                id->asString());
  const nbt::Tag *posTag = tag.get("Pos");
  if (posTag == nullptr || !posTag->isList() || posTag->asList().size() != 3)
    return fail("generation-time entity tag is missing Pos[3]");
  double coordinates[3] = {0.0, 0.0, 0.0};
  const auto &posList = posTag->asList();
  for (int axis = 0; axis < 3; ++axis) {
    const nbt::Tag &component = posList[static_cast<std::size_t>(axis)];
    if ((!component.isFloat() && !component.isDouble()) ||
        !std::isfinite(component.asReal()))
      return fail("generation-time entity Pos component is not a finite number");
    coordinates[axis] = component.asReal();
  }
  const int chunkX =
      static_cast<int>(std::floor(coordinates[0])) >> 4;
  const int chunkZ =
      static_cast<int>(std::floor(coordinates[2])) >> 4;
  // 26.1 `Spawn` 阶段 writeRadius=-1 时仅允许写中心区块；`Features` 阶段 writeRadius=1
  // 允许跨结构/地物写入可写邻居 ProtoChunk，同时拒绝只读 Full 磁盘区块。
  const int entityWriteRadius = std::max(0, writeRadius_);
  const int dx = chunkX - centerX_;
  const int dz = chunkZ - centerZ_;
  if (dx < -entityWriteRadius || dx > entityWriteRadius ||
      dz < -entityWriteRadius || dz > entityWriteRadius) {
    return fail("generation-time entity must fall inside write radius of (" +
                std::to_string(center_.pos().x) + "," +
                std::to_string(center_.pos().z) + "), got block (" +
                std::to_string(static_cast<int>(std::floor(coordinates[0]))) +
                "," +
                std::to_string(static_cast<int>(std::floor(coordinates[2]))) +
                ")");
  }
  if (coordinates[1] < static_cast<double>(center_.minY()) ||
      coordinates[1] >= static_cast<double>(center_.maxY()))
    return fail("generation-time entity Y is outside the build height");
  if (isChunkReadOnly(chunkX, chunkZ))
    return fail("cannot add generation-time entity to read-only chunk");
  BaseChunk *targetChunk = getChunkIfAllowed(chunkX, chunkZ, ChunkStatusId::Empty);
  if (targetChunk == nullptr || !targetChunk->isProtoChunk())
    return fail("generation-time entity target chunk is unavailable or not a ProtoChunk");
  const nbt::Tag *uuid = tag.get("UUID");
  if (uuid == nullptr || !uuid->isIntArray() || uuid->asInts().size() != 4)
    return fail("generation-time entity tag UUID must be IntArray[4]");
  const auto &uuidInts = uuid->asInts();
  if (uuidInts[0] == 0 && uuidInts[1] == 0 && uuidInts[2] == 0 &&
      uuidInts[3] == 0)
    return fail("generation-time entity tag has a zero UUID");
  static_cast<ProtoChunk *>(targetChunk)->entities().push_back(std::move(tag));
  return true;
}

Pos WorldGenRegion::getTopNonCollidingPos(const EntityType &type, int x,
                                          int z) const {
  // 源码对照 `NaturalSpawner.getTopNonCollidingPos`（`NaturalSpawner.java:451-465`）。
  // 注意 `WorldGenRegion::getHeight` 在本仓库返回「最高占用方块 Y」（`chunkHeight`
  // = firstAvailable - 1），而原版此处要的是 `ChunkAccess.getHeight` + 1 —— 两者相同。
  const int firstAvailable =
      getHeight(SpawnPlacements::instance().heightmapType(type), x, z) + 1;
  Pos pos{x, firstAvailable, z};
  if (spawnContext_.hasCeiling) {
    // 先向下越过实心天花板：直到第一个空气格。
    do {
      pos.y -= 1;
    } while (pos.y > minY() && !getBlock(pos).isAir());
    // 再向下穿过空气，直到踩到天花板下方的第一个非空气格。
    do {
      pos.y -= 1;
    } while (pos.y > minY() && getBlock(pos).isAir());
  }
  return adjustSpawnPositionInRegion(*this, pos, type);
}

bool WorldGenRegion::noCollision(const Aabb &box) const {
  // 源码对照 `CollisionGetter.noBlockCollision(null, aabb)` + `BlockCollisions`：
  // 原版游标在 AABB 的整数格上再向外扩 1 格（oversized 形状如墙会伸进相邻格）。
  // 生成期没有 MOVING_PISTON（动态形状），因此静态 `collisionShape(state)` 足够。
  constexpr double kEpsilon = 1.0e-7;
  const int x0 = static_cast<int>(std::floor(box.minX - kEpsilon)) - 1;
  const int y0 = static_cast<int>(std::floor(box.minY - kEpsilon)) - 1;
  const int z0 = static_cast<int>(std::floor(box.minZ - kEpsilon)) - 1;
  const int x1 = static_cast<int>(std::floor(box.maxX + kEpsilon)) + 1;
  const int y1 = static_cast<int>(std::floor(box.maxY + kEpsilon)) + 1;
  const int z1 = static_cast<int>(std::floor(box.maxZ + kEpsilon)) + 1;
  const int yClamped0 = std::max(y0, minY());
  const int yClamped1 = std::min(y1, maxY() - 1);
  if (yClamped0 > yClamped1)
    return true;
  for (int y = yClamped0; y <= yClamped1; ++y) {
    for (int z = z0; z <= z1; ++z) {
      for (int x = x0; x <= x1; ++x) {
        BaseChunk *chunk =
            getChunkIfAllowed(x >> 4, z >> 4, ChunkStatusId::Empty);
        if (chunk == nullptr)
          continue;
        BlockState state;
        if (chunk->isWorldChunk() && chunk->resizeMutex != nullptr) {
          std::shared_lock<std::shared_mutex> lock(*chunk->resizeMutex);
          state = chunk->getBlockState(x, y, z);
        } else {
          state = chunk->getBlockState(x, y, z);
        }
        const VoxelShape &shape = collisionShape(state);
        if (shape.empty())
          continue;
        for (const ShapeBox &part : shape) {
          const double px0 = part.x0 / 16.0 + x;
          const double py0 = part.y0 / 16.0 + y;
          const double pz0 = part.z0 / 16.0 + z;
          const double px1 = part.x1 / 16.0 + x;
          const double py1 = part.y1 / 16.0 + y;
          const double pz1 = part.z1 / 16.0 + z;
          if (px1 > box.minX && px0 < box.maxX && py1 > box.minY &&
              py0 < box.maxY && pz1 > box.minZ && pz0 < box.maxZ)
            return false;
        }
      }
    }
  }
  return true;
}

bool WorldGenRegion::containsAnyLiquid(const Aabb &box) const {
  // 源码对照 `LevelReader.containsAnyLiquid(AABB)`：闭开区间逐格取流体状态。
  const int x0 = static_cast<int>(std::floor(box.minX));
  const int x1 = static_cast<int>(std::ceil(box.maxX));
  const int y0 = std::max(static_cast<int>(std::floor(box.minY)), minY());
  const int y1 = std::min(static_cast<int>(std::ceil(box.maxY)), maxY());
  const int z0 = static_cast<int>(std::floor(box.minZ));
  const int z1 = static_cast<int>(std::ceil(box.maxZ));
  for (int y = y0; y < y1; ++y)
    for (int z = z0; z < z1; ++z)
      for (int x = x0; x < x1; ++x)
        if (!getFluidState(x, y, z).isEmpty())
          return true;
  return false;
}

std::optional<int> WorldGenRegion::lightAt(LightLayer layer, Pos pos) const {
  if (center_.isOutsideBuildHeight(pos.y))
    return std::nullopt;
  BaseChunk *targetBase =
      getChunkIfAllowed(pos.x >> 4, pos.z >> 4, ChunkStatusId::Empty);
  if (targetBase == nullptr)
    return std::nullopt;

  if (targetBase->isProtoChunk()) {
    const auto &proto = static_cast<const ProtoChunk &>(*targetBase);
    const int sectionY = pos.y >> 4;
    const int sectionIndex = sectionY - proto.minSectionY();
    if (sectionIndex < 0 || sectionIndex >= proto.sectionCount())
      return std::nullopt;
    if (proto.isLightCorrect()) {
      const ProtoChunkSection &section = proto.section(sectionIndex);
      const LightLayerStorage &storage =
          layer == LightLayer::Sky ? section.skyLight : section.blockLight;
      if (storage) {
        // 与引擎 `readNibbleLight` 相同的半字节索引：(y, z, x) 打包，偶数低位/奇数高位。
        const std::size_t index =
            lightIndex(pos.x & 15, pos.y & 15, pos.z & 15);
        const auto &bytes = *storage;
        return static_cast<int>(
            (bytes[index >> 1] >> ((index & 1u) * 4u)) & 15u);
      }
    }
  }

  // 生成期未持有已计算光照时，使用零开销垂直天空柱亮度估算；
  // 方块光保守返回 0，无天空光维度（Nether 等）直接返回 0。
  if (layer == LightLayer::Block || !skyLightEnabled_)
    return 0;

  const int minChunkY = targetBase->minY();
  const int maxChunkY = targetBase->maxY();
  const int topY = std::clamp(
      getHeight(HeightmapType::WorldSurface, pos.x, pos.z), minChunkY - 1,
      maxChunkY - 1);
  if (pos.y > topY)
    return 15;

  int sky = 15;
  const LightOpticalTable *opt = optical_.get();
  auto attenuationOf = [opt](const BlockState &state) noexcept -> int {
    const BlockLightProperties &props =
        opt != nullptr ? (*opt)[opt->classForState(state.id())].properties
                       : lightPropertiesOf(state);
    return props.supported ? static_cast<int>(props.dampening) : 15;
  };

  if (targetBase->isProtoChunk()) {
    const auto &proto = static_cast<const ProtoChunk &>(*targetBase);
    const int lx = pos.x & 15;
    const int lz = pos.z & 15;
    const int minSecY = proto.minSectionY();
    for (int y = topY; y >= pos.y;) {
      const int secIdx = (y >> 4) - minSecY;
      const ProtoChunkSection &sec = proto.section(secIdx);
      if (sec.hasOnlyAir()) {
        y = (y & ~15) - 1;
        continue;
      }
      const BlockState state = sec.getBlockState(lx, y & 15, lz);
      --y;
      if (state.isAir())
        continue;
      const int dampening = attenuationOf(state);
      if (dampening > 0) {
        sky -= dampening;
        if (sky <= 0)
          return 0;
      }
    }
  } else {
    for (int y = topY; y >= pos.y; --y) {
      const BlockState state = getBlockState(pos.x, y, pos.z);
      if (state.isAir())
        continue;
      const int dampening = attenuationOf(state);
      if (dampening > 0) {
        sky -= dampening;
        if (sky <= 0)
          return 0;
      }
    }
  }
  return std::max(0, sky);
}

int WorldGenRegion::skyBrightness(Pos pos) const {
  return lightAt(LightLayer::Sky, pos).value_or(0);
}

int WorldGenRegion::blockBrightness(Pos pos) const {
  return lightAt(LightLayer::Block, pos).value_or(0);
}

int WorldGenRegion::maxLocalRawBrightness(Pos pos, int skyDarkening) const {
  // 对应 `Level.getRawBrightness` -> `LevelReader.getMaxLocalRawBrightness`。
  // `WorldGenRegion.getSkyDarken()` 在原版恒为 0；调用方仍可显式传入暗化量。
  return std::max(blockBrightness(pos), skyBrightness(pos) - skyDarkening);
}

bool WorldGenRegion::hasLightData() const {
  if (center_.isLightCorrect()) {
    for (const ProtoChunkSection &section : center_.sections())
      if (section.blockLight || section.skyLight)
        return true;
  }
  return false;
}

ChunkGenerationPipeline::ChunkGenerationPipeline(
    ChunkGenerator &generator, std::int64_t worldSeed, RawChunkStore *diskStore,
    World *residentWorld, std::shared_ptr<const WorldTagBundle> tags)
    : generator_(generator), worldSeed_(worldSeed), diskStore_(diskStore),
      residentWorld_(residentWorld),
      tags_(tags ? std::move(tags)
                 : (residentWorld_ ? residentWorld_->tagBundlePtr()
                                   : vanillaTagBundle())) {}

ChunkGenerationPipeline::~ChunkGenerationPipeline() = default;

BaseChunk *ChunkGenerationPipeline::findChunk(ChunkTicketPos pos) const {
  auto it = chunks_.find(pos);
  return it == chunks_.end() ? nullptr : it->second.get();
}

std::shared_ptr<ProtoChunk>
ChunkGenerationPipeline::takeProtoChunk(ChunkTicketPos pos) {
  auto it = chunks_.find(pos);
  if (it == chunks_.end())
    return nullptr;
  if (!it->second || !it->second->isProtoChunk())
    return nullptr;
  auto proto = std::static_pointer_cast<ProtoChunk>(it->second);
  if (ownedLightService_)
    ownedLightService_->unloadChunk(pos.x, pos.z);
  it->second.reset();
  chunks_.erase(it);
  startedLoadedFromStore_.erase(pos);
  return proto;
}

BaseChunk &ChunkGenerationPipeline::getOrLoadChunk(ChunkTicketPos pos) {
  if (auto it = chunks_.find(pos); it != chunks_.end())
    return *it->second;

  if (residentWorld_ != nullptr &&
      residentWorld_->isChunkLoaded(pos.x, pos.z)) {
    if (auto holder = residentWorld_->chunkMap().findHolder(pos)) {
      if (auto shared = holder->worldShared()) {
        BaseChunk &ref = *shared;
        chunks_.emplace(pos, std::move(shared));
        startedLoadedFromStore_[pos] = true;
        return ref;
      }
    }
  }

  if (diskStore_ != nullptr) {
    const StoreReadResult raw = diskStore_->readChunk(pos);
    if (raw.status == StoreReadStatus::Found) {
      std::string err;
      auto loaded = decodeProtoChunkNbt(raw.nbt, generator_.minY(),
                                        generator_.height(), err);
      if (!loaded) {
        throw std::runtime_error("failed to decode persisted chunk (" +
                                 std::to_string(pos.x) + "," +
                                 std::to_string(pos.z) + "): " + err);
      }
      auto ptr = std::make_shared<ProtoChunk>(std::move(*loaded));
      BaseChunk &ref = *ptr;
      chunks_.emplace(pos, std::move(ptr));
      startedLoadedFromStore_[pos] = true;
      ++stats_.chunksLoadedFromStore;
      return ref;
    }
    if (raw.status != StoreReadStatus::Missing) {
      throw std::runtime_error("disk chunk read error: " + raw.detail);
    }
  }

  auto proto = std::make_shared<ProtoChunk>(pos, generator_.chunkMinY(),
                                            generator_.chunkHeight());
  BaseChunk &ref = *proto;
  chunks_.emplace(pos, std::move(proto));
  startedLoadedFromStore_[pos] = false;
  ++stats_.chunksCreated;
  return ref;
}

BaseChunk &ChunkGenerationPipeline::ensureStatus(ChunkTicketPos pos,
                                                 ChunkStatusId targetStatus) {
  if (residentWorld_ != nullptr) {
    tags_ = residentWorld_->tagBundlePtr();
  }
  BaseChunk &chunk = getOrLoadChunk(pos);
  if (static_cast<int>(chunkPersistedStatus(chunk)) >=
      static_cast<int>(targetStatus)) {
    return chunk;
  }

  const bool fromLoaded = startedLoadedFromStore_[pos];
  const ChunkPyramid &pyramid =
      fromLoaded &&
              static_cast<int>(chunkPersistedStatus(chunk)) >=
                  static_cast<int>(ChunkStatusId::Spawn)
          ? ChunkPyramid::loadingPyramid()
          : ChunkPyramid::generationPyramid();

  while (static_cast<int>(chunkPersistedStatus(chunk)) <
         static_cast<int>(targetStatus)) {
    const ChunkStatusId nextStatus = static_cast<ChunkStatusId>(
        static_cast<int>(chunkPersistedStatus(chunk)) + 1);
    const ChunkStep &step = pyramid.getStepTo(nextStatus);
    advanceOneStep(pos, chunk, step, fromLoaded);
  }
  return chunk;
}

void ChunkGenerationPipeline::advanceOneStep(ChunkTicketPos pos,
                                             BaseChunk &chunk,
                                             const ChunkStep &step,
                                             bool) {
  if (!chunk.isProtoChunk())
    return;
  auto &proto = static_cast<ProtoChunk &>(chunk);
  const int radius = step.directDependencies().getRadius();
  const int stride = radius * 2 + 1;
  std::vector<BaseChunk *> squareCache(static_cast<std::size_t>(stride) *
                                           stride,
                                       nullptr);
  std::vector<std::uint8_t> readOnlyCache(static_cast<std::size_t>(stride) *
                                              stride,
                                          0);
  for (int dz = -radius; dz <= radius; ++dz) {
    for (int dx = -radius; dx <= radius; ++dx) {
      const int dist = std::max(std::abs(dx), std::abs(dz));
      BaseChunk *entry = nullptr;
      if (dx == 0 && dz == 0) {
        entry = &chunk;
      } else if (static_cast<std::size_t>(dist) <
                 step.directDependencies().size()) {
        const ChunkStatusId depStatus = step.directDependencies().get(dist);
        entry = &ensureStatus({pos.x + dx, pos.z + dz}, depStatus);
      }
      const std::size_t idx =
          static_cast<std::size_t>(dz + radius) * stride +
          static_cast<std::size_t>(dx + radius);
      squareCache[idx] = entry;
      if (entry != nullptr &&
          (!entry->isProtoChunk() ||
           chunkPersistedStatus(*entry) == ChunkStatusId::Full)) {
        readOnlyCache[idx] = 1;
      }
    }
  }

  const SpawnContext spawnCtx = generator_.spawnContext();
  WorldGenRegion region(step, proto, std::move(squareCache), radius,
                        worldSeed_, {}, spawnCtx.skyLightEnabled, nullptr,
                        tags_, std::move(readOnlyCache));
  if (step.targetStatus() == ChunkStatusId::Light) {
    proto.flushDirtyHeightmaps();
    lightProtoChunkWithPipelineService(region, proto);
    if (!proto.isLightCorrect()) {
      throw std::runtime_error(
          "Light stage did not complete with isLightCorrect");
    }
    proto.setPersistedStatus(ChunkStatusId::Light);
  } else {
    executeChunkGenerationStep(generator_, region, proto, step.targetStatus(),
                               worldSeed_);
  }
  ++stats_.stepsExecuted;
}

namespace {

std::optional<PersistedChunkLight>
buildPersistedLightIfLighted(const ProtoChunk &proto) {
  if (!proto.isLightCorrect() ||
      static_cast<int>(proto.persistedStatus()) <
          static_cast<int>(ChunkStatusId::Light)) {
    return std::nullopt;
  }
  PersistedChunkLight persisted;
  persisted.isLightOn = true;
  for (int s = 0; s < proto.sectionCount(); ++s) {
    const ProtoChunkSection &sec = proto.section(s);
    if (!sec.blockLight.has_value() && !sec.skyLight.has_value())
      continue;
    PersistedLightSection ls;
    ls.sectionY = sec.sectionY();
    ls.blockLight = sec.blockLight.copy();
    ls.skyLight = sec.skyLight.copy();
    persisted.sections.push_back(std::move(ls));
  }
  return persisted;
}

bool computeStandaloneChunkLight(WorldGenRegion &region, ProtoChunk &proto,
                                 bool skyLightEnabled) {
  const int minSec = proto.minSectionY();
  const int secCount = proto.sectionCount();
  if (secCount <= 0) {
    proto.setLightCorrect(false);
    return false;
  }
  LightWorkerOptions opts{};
  opts.hasSkyLight = skyLightEnabled;
  opts.batchWindowMs = 0;
  opts.deferUntilNeighborsReady = false;
  LightService light(minSec, secCount, opts);

  const ChunkTicketPos center = proto.pos();
  for (int dz = -1; dz <= 1; ++dz) {
    for (int dx = -1; dx <= 1; ++dx) {
      if (dx == 0 && dz == 0)
        continue;
      BaseChunk *nb = region.getChunkIfAllowed(center.x + dx, center.z + dz,
                                               ChunkStatusId::Empty);
      if (nb == nullptr || nb->minSectionY() != minSec ||
          nb->sectionCount() != secCount) {
        continue;
      }
      std::shared_ptr<const BaseChunk> nonOwningNb(std::shared_ptr<void>{}, nb);
      light.submitChunk(
          buildLightChunkInput(*nb, std::nullopt, std::move(nonOwningNb)));
    }
  }

  light.flushAndWait();
  std::shared_ptr<const BaseChunk> nonOwningCenter(std::shared_ptr<void>{},
                                                   &proto);
  auto fut = light.lightChunkAsync(buildLightChunkInput(
      proto, buildPersistedLightIfLighted(proto), std::move(nonOwningCenter)));
  const LightService::LightCompletionResult res = fut.get();
  light.flushAndWait();
  light.drainPublished();
  auto blockSnap = light.latestLayerChunk(LightLayer::Block, center.x, center.z);
  auto skySnap = light.latestLayerChunk(LightLayer::Sky, center.x, center.z);
  if (!blockSnap)
    blockSnap = res.block;
  if (!skySnap)
    skySnap = res.sky;
  applyLightSnapshotsToProtoChunk(proto, blockSnap.get(), skySnap.get());
  const bool complete = res.ok && res.complete;
  proto.setLightCorrect(complete);
  return complete;
}

} // namespace

void ChunkGenerationPipeline::lightProtoChunkWithPipelineService(
    WorldGenRegion &region, ProtoChunk &proto) {
  const int minSec = proto.minSectionY();
  const int secCount = proto.sectionCount();
  const bool skyEnabled = generator_.spawnContext().skyLightEnabled;
  if (secCount <= 0) {
    proto.setLightCorrect(false);
    throw std::runtime_error("Pipeline Light stage chunk has no sections");
  }
  if (!ownedLightService_ || ownedLightMinSection_ != minSec ||
      ownedLightSectionCount_ != secCount ||
      ownedLightSkyEnabled_ != skyEnabled) {
    ownedLightService_.reset();
    LightWorkerOptions opts{};
    opts.hasSkyLight = skyEnabled;
    opts.batchWindowMs = 0;
    opts.deferUntilNeighborsReady = false;
    ownedLightService_ = std::make_unique<LightService>(minSec, secCount, opts);
    ownedLightMinSection_ = minSec;
    ownedLightSectionCount_ = secCount;
    ownedLightSkyEnabled_ = skyEnabled;
  }

  const ChunkTicketPos center = proto.pos();
  for (int dz = -1; dz <= 1; ++dz) {
    for (int dx = -1; dx <= 1; ++dx) {
      if (dx == 0 && dz == 0)
        continue;
      const ChunkTicketPos nPos{center.x + dx, center.z + dz};
      if (ownedLightService_->chunkEpoch(nPos.x, nPos.z) != 0)
        continue;
      auto it = chunks_.find(nPos);
      if (it == chunks_.end() || !it->second ||
          it->second->minSectionY() != minSec ||
          it->second->sectionCount() != secCount) {
        continue;
      }
      ownedLightService_->submitChunk(
          buildLightChunkInput(*it->second, std::nullopt, it->second));
    }
  }

  std::shared_ptr<const BaseChunk> centerHandle;
  if (auto it = chunks_.find(center); it != chunks_.end() && it->second) {
    centerHandle = it->second;
  } else {
    (void)region;
    if (!computeStandaloneChunkLight(region, proto, skyEnabled)) {
      throw std::runtime_error(
          "Standalone Light stage did not complete with isLightCorrect");
    }
    return;
  }

  ownedLightService_->flushAndWait();
  auto fut = ownedLightService_->lightChunkAsync(buildLightChunkInput(
      proto, buildPersistedLightIfLighted(proto), std::move(centerHandle)));
  const LightService::LightCompletionResult res = fut.get();
  ownedLightService_->flushAndWait();
  ownedLightService_->drainPublished();
  auto blockSnap =
      ownedLightService_->latestLayerChunk(LightLayer::Block, center.x, center.z);
  auto skySnap =
      ownedLightService_->latestLayerChunk(LightLayer::Sky, center.x, center.z);
  if (!blockSnap)
    blockSnap = res.block;
  if (!skySnap)
    skySnap = res.sky;
  applyLightSnapshotsToProtoChunk(proto, blockSnap.get(), skySnap.get());
  const bool complete = res.ok && res.complete;
  proto.setLightCorrect(complete);
  if (!complete) {
    throw std::runtime_error(
        "Pipeline Light stage did not complete with isLightCorrect");
  }
}

void executeChunkGenerationStep(ChunkGenerator &generator, WorldGenRegion &region,
                                ProtoChunk &proto, ChunkStatusId targetStatus,
                                std::int64_t worldSeed) {
  switch (targetStatus) {
  case ChunkStatusId::Empty:
    break;
  case ChunkStatusId::StructureStarts:
    if (generator.generateStructuresEnabled())
      generator.createStructures(proto, worldSeed);
    break;
  case ChunkStatusId::StructureReferences:
    // 对齐 Java 26.1 `ChunkStatusTasks.generateStructureReferences` (lines 62-69)：
    // 即使禁用了新结构起点生成，仍须为半径 8 邻区内已保存的既有起点收集结构引用。
    generator.createReferences(region, proto);
    break;
  case ChunkStatusId::Biomes:
    generator.createBiomes(region, proto, worldSeed);
    break;
  case ChunkStatusId::Noise:
    generator.fillFromNoise(region, proto, worldSeed);
    if (const BelowZeroRetrogen *bzr = proto.belowZeroRetrogen()) {
      replaceOldBedrock(proto);
      if (bzr->hasBedrockHoles()) {
        applyBedrockMask(*bzr, proto);
      }
      proto.flushDirtyHeightmaps();
    }
    break;
  case ChunkStatusId::Surface:
    generator.buildSurface(region, proto, worldSeed);
    proto.flushDirtyHeightmaps();
    break;
  case ChunkStatusId::Carvers:
    generator.applyCarvers(region, proto, worldSeed);
    proto.setCachedNoiseChunkRaw(
        BaseChunk::OpaqueUniquePtr(nullptr, +[](void *) {}));
    proto.flushDirtyHeightmaps();
    break;
  case ChunkStatusId::Features: {
    const auto &finalTypes =
        ChunkStatus::byId(ChunkStatusId::Features).heightmapsAfter();
    proto.primeHeightmaps(finalTypes);
    generator.applyBiomeDecoration(region, proto, worldSeed);
    proto.flushDirtyHeightmaps();
    Blender::generateBorderTicks(region, proto);
    break;
  }
  case ChunkStatusId::InitializeLight:
    proto.primeHeightmaps(ChunkStatus::initializeLight().heightmapsAfter());
    proto.flushDirtyHeightmaps();
    break;
  case ChunkStatusId::Light:
    proto.flushDirtyHeightmaps();
    if (!computeStandaloneChunkLight(region, proto,
                                     generator.spawnContext().skyLightEnabled)) {
      throw std::runtime_error(
          "Standalone Light stage did not complete with isLightCorrect");
    }
    break;
  case ChunkStatusId::Spawn: {
    proto.flushDirtyHeightmaps();
    // 对齐 Java 26.1 `ChunkStatusTasks.generateSpawn` (lines 162-164)：
    // 低于 0 升级中的旧区块跳过生成期初始刷怪。
    if (!proto.isUpgrading()) {
      // 生成期刷怪开关必须由主线程显式提供（`ChunkGenerator::setSpawnContext`），
      // 这里把不可变快照交给 worker 本地的 `WorldGenRegion`，绝不读取全局状态。
      const SpawnContext spawnCtx = generator.spawnContext();
      region.setSpawnContext(spawnCtx);
      region.setSkyLightEnabled(spawnCtx.skyLightEnabled);
      generator.spawnOriginalMobs(region, proto, worldSeed);
    }
    break;
  }
  case ChunkStatusId::Full:
    proto.primeHeightmaps(ChunkStatus::full().heightmapsAfter());
    proto.flushDirtyHeightmaps();
    // 对齐 Java 26.1 `ChunkStatusTasks.generateFeatures` (lines 126-139) 与
    // `SerializableChunkData.copyOf` (lines 367-375)：
    // ProtoChunk 在 Features..Spawn 阶段保留雕刻掩码供部分落盘，仅在晋升 Full 时释放。
    proto.clearCarvingMask();
    break;
  }
  if (static_cast<int>(proto.persistedStatus()) <
      static_cast<int>(targetStatus)) {
    proto.setPersistedStatus(targetStatus);
  }
}

BaseChunk *ChunkGenerationPipeline::ensureForLoadingLevel(ChunkTicketPos pos,
                                                          int loadingLevel) {
  const auto target = generationStatusForLevel(loadingLevel);
  if (!target)
    return nullptr;
  return &ensureStatus(pos, *target);
}

bool ChunkGenerationPipeline::generateAndInstallIntoWorld(ChunkTicketPos pos,
                                                          World &world) {
  ensureStatus(pos, ChunkStatusId::Full);
  std::shared_ptr<ProtoChunk> proto = takeProtoChunk(pos);
  if (!proto)
    return world.isChunkLoaded(pos.x, pos.z);
  return installProtoChunkIntoWorld(std::move(proto), world);
}


void applyLightSnapshotsToProtoChunk(ProtoChunk &proto,
                                     const LightChunkSnapshot *blockSnap,
                                     const LightChunkSnapshot *skySnap) {
  if (!blockSnap && !skySnap)
    return;
  for (int s = 0; s < proto.sectionCount(); ++s) {
    ProtoChunkSection &sec = proto.section(s);
    const int secY = sec.sectionY();
    if (blockSnap)
      copySnapshotLayerToOptional(blockSnap->section(secY), LightLayer::Block,
                                  sec.blockLight);
    if (skySnap) {
      const LightSectionSnapshot *secSnap = skySnap->section(secY);
      const auto skyIdx = static_cast<std::size_t>(LightLayer::Sky);
      if (secSnap && !secSnap->layers[skyIdx].isMissing()) {
        copySnapshotLayerToOptional(secSnap, LightLayer::Sky, sec.skyLight);
      } else if (skySnap->skyLightEnabled) {
        // Materialize inherited sky light (matches LightChunkSnapshot::lightValue)
        // so persistedLight import does not misinterpret omitted open-sky
        // sections adjacent to blocks as uniform darkness (0).
        const LightSectionSnapshot *above = nullptr;
        const int maxAboveY =
            skySnap->minBlockSectionY + skySnap->blockSectionCount + 1;
        for (int aboveY = secY + 1; aboveY < maxAboveY; ++aboveY) {
          const LightSectionSnapshot *cand = skySnap->section(aboveY);
          if (cand && !cand->layers[skyIdx].isMissing()) {
            above = cand;
            break;
          }
        }
        auto &dst = sec.skyLight.emplace();
        if (!above) {
          dst.fill(0xFFu);
        } else {
          dst.fill(0u);
          for (int lz = 0; lz < 16; ++lz) {
            for (int lx = 0; lx < 16; ++lx) {
              const std::uint8_t colVal = static_cast<std::uint8_t>(
                  above->light(LightLayer::Sky, lx, 0, lz) & 15u);
              if (colVal == 0)
                continue;
              for (int ly = 0; ly < 16; ++ly) {
                const std::size_t idx = lightIndex(lx, ly, lz);
                dst[idx >> 1] |= static_cast<std::uint8_t>(
                    (idx & 1u) ? (colVal << 4) : colVal);
              }
            }
          }
        }
      } else {
        sec.skyLight.reset();
      }
    }
  }
}

void refreshProtoChunkLight(ProtoChunk &proto, LightService &lightService) {
  lightService.drainPublished();
  const auto blockSnap = lightService.latestLayerChunk(
      LightLayer::Block, proto.pos().x, proto.pos().z);
  const auto skySnap = lightService.latestLayerChunk(
      LightLayer::Sky, proto.pos().x, proto.pos().z);
  // 引擎还没算完这个区块：保留 ProtoChunk 里已有的（可能是存档读入的）光照，
  // 绝不能用一个空快照把它抹掉。
  applyLightSnapshotsToProtoChunk(proto, blockSnap.get(), skySnap.get());
}

bool installProtoChunkIntoWorld(std::shared_ptr<ProtoChunk> protoPtr,
                                World &world) {
  return world.installGeneratedProtoChunk(std::move(protoPtr));
}

void Blender::generateBorderTicks(const WorldGenRegion &region,
                                  ProtoChunk &chunk) {
  const auto blendingData =
      std::static_pointer_cast<const BlendingData>(chunk.blendingDataRaw());
  if (!blendingData)
    return;

  const ChunkTicketPos chunkPos = chunk.pos();
  const bool oldNoiseGeneration = chunk.hasBlendingData();
  const int chunkOriginX = chunkPos.x << 4;
  const int chunkOriginZ = chunkPos.z << 4;
  const int oldMinY = blendingData->minSectionY * 16;
  const int oldMaxY =
      (blendingData->minSectionY + blendingData->sectionCount) * 16 - 1;

  auto markBorderTick = [&](int wx, int y, int wz) {
    if (y < chunk.minY() || y >= chunk.maxY())
      return;
    // 对齐 Java 26.1 `Blender.generateBorderTick` (lines 309-319)：
    // 树叶与流体各自独立触发 `markPosForPostprocessing`（含水树叶须追加两次）。
    const BlockState state = chunk.getBlockState(wx, y, wz);
    if (region.hasTag(state, BlockTag::Leaves)) {
      chunk.markPosForPostprocessing(wx, y, wz);
    }
    if (!chunk.getFluidState(wx, y, wz).isEmpty()) {
      chunk.markPosForPostprocessing(wx, y, wz);
    }
  };

  if (oldNoiseGeneration) {
    for (int x = 0; x < 16; ++x) {
      for (int z = 0; z < 16; ++z) {
        markBorderTick(chunkOriginX + x, oldMinY - 1, chunkOriginZ + z);
        markBorderTick(chunkOriginX + x, oldMinY, chunkOriginZ + z);
        markBorderTick(chunkOriginX + x, oldMaxY, chunkOriginZ + z);
        markBorderTick(chunkOriginX + x, oldMaxY + 1, chunkOriginZ + z);
      }
    }
  }

  static constexpr std::array<std::pair<int, int>, 4> kHorizontalDirs = {{
      {0, -1}, // North
      {0, 1},  // South
      {-1, 0}, // West
      {1, 0},  // East
  }};
  for (const auto &[dx, dz] : kHorizontalDirs) {
    const BaseChunk *nb = region.getChunkIfAllowed(
        chunkPos.x + dx, chunkPos.z + dz, ChunkStatusId::Empty);
    if (!nb)
      continue;
    if (nb->hasBlendingData() != oldNoiseGeneration) {
      const int minX = (dx == 1) ? 15 : 0;
      const int maxX = (dx == -1) ? 0 : 15;
      const int minZ = (dz == 1) ? 15 : 0;
      const int maxZ = (dz == -1) ? 0 : 15;
      for (int x = minX; x <= maxX; ++x) {
        for (int z = minZ; z <= maxZ; ++z) {
          const int maxY =
              std::min(oldMaxY,
                       chunk.getHeight(HeightmapType::MotionBlocking, x, z)) +
              1;
          for (int y = oldMinY; y < maxY; ++y) {
            markBorderTick(chunkOriginX + x, y, chunkOriginZ + z);
          }
        }
      }
    }
  }
}

} // namespace tuff::worldgen
