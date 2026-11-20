#include "redstone/worldgen/natural_spawner.hpp"

#include "redstone/entity.hpp"
#include "redstone/entity/mob.hpp"
#include "redstone/entity_codec.hpp"
#include "redstone/worldgen/chunk_generator.hpp"
#include "redstone/worldgen/mobs_at.hpp"
#include "redstone/worldgen/random_source.hpp"
#include "redstone/worldgen/spawn_placement.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <iostream>
#include <optional>
#include <string>

namespace redstone::worldgen {
namespace {

// S-3 诊断：缺少本区块光照数据的 SPAWN 次数（跨线程原子计数）。
std::atomic<std::uint64_t> gSpawnWithoutLight{0};
std::atomic<bool> gSpawnWithoutLightLogged{false};

// 26.1 `Mth.clamp((double)x, (double)xo + width, xo + 16.0 - width)`。
// 之所以用 double：原版这里的边界是 `xo + width`（double 提升），夹紧后的 `fx/fz`
// 因此严格落在中心区块 `[xo + w, xo + 16 - w]` 内，保证不跨块写邻居。
double clampSpawnCoordinate(int value, int origin, double width) {
  return std::clamp(static_cast<double>(value),
                    static_cast<double>(origin) + width,
                    static_cast<double>(origin) + 16.0 - width);
}

int floorToBlock(double value) {
  return static_cast<int>(std::floor(value));
}

// 生成 worker 上的诊断输出：实体层/生成层没有日志框架，又不能把失败静默吞掉。
// 逐进程最多打印 8 行，避免刷屏，但绝不伪装成成功。
void logGenerationSpawnIssue(const std::string &message) {
  static std::atomic<int> remaining{8};
  if (remaining.fetch_sub(1, std::memory_order_relaxed) > 0)
    std::cerr << "redstone: chunk-generation spawn: " << message << '\n';
}

// 对应 `Entity.snapTo(x, y, z, yRot, xRot)`：写入位置与朝向，并把旧值对齐
//（`setYRot`/`setXRot` 会同步 `yRotO`/`xRotO`），头部朝向与躯干一致。
// 运行期 `Entity` 的 `setPos` 同时刷新包围盒与区段索引，因此在 worker 上安全
//（实体尚未注册进任何世界容器）。
void snapMobTo(Mob &mob, double x, double y, double z, float yaw) {
  mob.setPos(x, y, z);
  mob.yaw = yaw;
  mob.pitch = 0.0f;
  mob.oldYaw = yaw;
  mob.oldPitch = 0.0f;
  mob.setYHeadRot(yaw);
}

// 对应 `LevelReader.getLightLevelDependentMagicValue`（`LevelReader.java:114-119`）：
//   v = maxLocalRawBrightness(pos) / 15
//   curvedV = v / (4 - 3v)
//   Mth.lerp(ambientLight, curvedV, 1.0F) == curvedV（t = 1）
// 生成期 `WorldGenRegion.getSkyDarken()` 在原版恒为 0，因此这里不额外传暗化量。
float lightLevelDependentMagicValue(const WorldGenRegion &region, Pos pos) {
  const float value =
      static_cast<float>(region.maxLocalRawBrightness(pos)) / 15.0f;
  return value / (4.0f - 3.0f * value);
}

// 对应 `PathfinderMob.checkSpawnRules(level, reason)` =
// `getWalkTargetValue(blockPosition(), level) >= 0.0F`，而 26.1 CREATURE 表里的
// 全部品种都是 `Animal`，其 `getWalkTargetValue` 为
//   `below.is(GRASS_BLOCK) ? 10.0F : getPathfindingCostFromLightLevels(pos)`
//（`Animal.java:94-96`、`LevelReader.java:110-119`）。
//
// 已知边界：S-1 的 `Mob::checkSpawnRules` 仍是原版基类默认的恒 true（`Mob.java:795`），
// 运行期消费者还没有 `PathfinderMob` 层；这里在生成期先按源码实现，TODO(S-4) 把同一
// 判定搬到 `Mob` 的逐品种覆写上，避免两套语义长期分叉。
bool pathfinderCheckSpawnRulesInRegion(const WorldGenRegion &region, Pos pos) {
  const BlockState below = region.getBlock(Pos{pos.x, pos.y - 1, pos.z});
  if (below.is(Blocks::GRASS_BLOCK))
    return true;
  return lightLevelDependentMagicValue(region, pos) - 0.5f >= 0.0f;
}

} // namespace

void noteChunkGenerationSpawnLightAvailability(bool available) {
  if (available)
    return;
  gSpawnWithoutLight.fetch_add(1, std::memory_order_relaxed);
  if (!gSpawnWithoutLightLogged.exchange(true, std::memory_order_relaxed))
    std::cerr << "redstone: chunk-generation spawn skipped: light unavailable "
                 "for this chunk (async worldgen light); brightness-gated "
                 "CREATURE rules fail closed\n";
}

std::uint64_t chunkGenerationSpawnWithoutLightCount() noexcept {
  return gSpawnWithoutLight.load(std::memory_order_relaxed);
}

void resetChunkGenerationSpawnDiagnosticsForTest() noexcept {
  gSpawnWithoutLight.store(0, std::memory_order_relaxed);
  gSpawnWithoutLightLogged.store(false, std::memory_order_relaxed);
}

Aabb spawnAabb(const EntityType &type, double x, double y, double z) {
  const float scale = spawnDimensionsScale(type);
  const double halfWidth =
      static_cast<double>(scale) * static_cast<double>(type.width) / 2.0;
  const double height = static_cast<double>(scale) *
                        static_cast<double>(type.height);
  return Aabb{x - halfWidth, y, z - halfWidth, x + halfWidth, y + height,
              z + halfWidth};
}

float spawnDimensionsScale(const EntityType &type) {
  // TODO(S-4): S-0 的 `EntityType` 元数据表还没有 `spawnDimensionsScale` 列；等它加入后
  // 删除这里的硬编码，改读元数据（当前只有下面两条覆写，行为已与 26.1 一致）。
  // EntityType.java:644 / 856：只有 Slime 与 MagmaCube 调用了
  // `.spawnDimensionsScale(4.0F)`，其余实体保持 Builder 默认的 1.0F。
  if (type.name == "minecraft:slime" || type.name == "minecraft:magma_cube")
    return 4.0f;
  return 1.0f;
}

Pos getTopNonCollidingPos(const WorldGenRegion &region, const EntityType &type,
                          int x, int z) {
  return region.getTopNonCollidingPos(type, x, z);
}

std::size_t spawnMobsForChunkGeneration(
    WorldGenRegion &region, const WorldgenRegistries *registries,
    const BiomeSpawnSettings &settings, ChunkTicketPos chunkPos,
    RandomSource &random, bool spawnMobs) {
  // 源码对照 `NaturalSpawner.java:369-449`。
  const std::vector<MobSpawnerData> &entries =
      settings.spawns(MobCategory::Creature);
  // `WeightedList` 的「总权重为 0 即空表」语义由 S-2 的 `WeightedSpawnList` 提供；
  // 这里按值拷一份小表以便复用同一抽样实现（CREATURE 条目通常个位数）。
  const WeightedSpawnList mobs(entries);
  if (mobs.isEmpty() || !spawnMobs)
    return 0;

  const int xo = chunkPos.x * 16;
  const int zo = chunkPos.z * 16;
  // 26.1 的刷怪谓词读取 `level.getRandom()`（WorldGenRegion 区块级随机），与几何循环的
  // `random` 是两个独立流。这里从几何随机源派生一个确定性种子，使同一 seed/区块下
  // 结果可复现，同时保持「谓词随机」与「几何随机」不互相穿插（与源码同构）。
  Random ruleRandom(random.nextLong());
  std::size_t spawned = 0;

  while (random.nextFloat() < settings.creatureSpawnProbability) {
    const std::optional<MobSpawnerData> next = mobs.getRandom(random);
    if (!next.has_value())
      continue; // 原版 `getRandom` 为空 -> 回到 while 条件
    const MobSpawnerData &data = *next;
    const EntityType *type = entityType(data.entityType);
    if (type == nullptr || !isSupportedMobType(type->name)) {
      // 26.1 自带资产里的刷怪类型必然已注册且可创建；走到这里意味着数据包越界。
      // 显式记录并跳过，绝不生成占位实体或静默成功。
      logGenerationSpawnIssue("skipping unsupported spawner type " +
                              data.entityType);
      continue;
    }

    const int minCount = data.minCount;
    const int maxCount = data.maxCount;
    const int count = minCount + random.nextInt(1 + maxCount - minCount);
    int x = xo + random.nextInt(16);
    int z = zo + random.nextInt(16);
    const int startX = x;
    const int startZ = z;

    for (int index = 0; index < count; ++index) {
      bool success = false;
      for (int attempt = 0; !success && attempt < 4; ++attempt) {
        const Pos pos = region.getTopNonCollidingPos(*type, x, z);
        if (type->canSummon && isSpawnPositionOkInRegion(region, pos, *type)) {
          const float width = type->width;
          const double fx = clampSpawnCoordinate(x, xo, width);
          const double fz = clampSpawnCoordinate(z, zo, width);
          const Aabb spawnBox = spawnAabb(*type, fx, pos.y, fz);
          const Pos anchor{floorToBlock(fx), pos.y, floorToBlock(fz)};
          // 注意控制流：Java 在这里 `continue`，会**跳过**循环体末尾的漂移代码
          //（下一次尝试仍从同一列开始）。C++ 的 `continue` 同样跳到 for 的 update
          // 表达式，因此这段是逐字对照。
          if (!region.noCollision(spawnBox) ||
              !spawnCheckSpawnRulesInRegion(
                  *type, region, registries,
                  EntitySpawnReason::ChunkGeneration, anchor, ruleRandom)) {
            continue;
          }

          std::shared_ptr<Mob> mob =
              createMob(std::string_view(type->name));
          if (!mob)
            continue; // createMob 已向 stderr 记录拒绝原因

          snapMobTo(*mob, fx, static_cast<double>(pos.y), fz,
                    random.nextFloat() * 360.0f);
          // 26.1：`mob.checkSpawnRules(level, CHUNK_GENERATION) &&
          // mob.checkSpawnObstruction(level)`。
          // WorldGenRegion.getEntities() 恒空，因此 `isUnobstructed` 恒真，
          // `checkSpawnObstruction` 只剩 `!containsAnyLiquid(boundingBox)`。
          if (pathfinderCheckSpawnRulesInRegion(region, anchor) &&
              !region.containsAnyLiquid(mob->boundingBox())) {
            mob->finalizeSpawn(ruleRandom, EntitySpawnReason::ChunkGeneration);
            // 生成期实体必须先有可持久化 UUID：主线程安装时 `addEntity` 只对
            // 全零 UUID 重新分配，而 `decodeEntityNbt` 会保留标签里的值。
            mob->uuid = generateEntityUuid();
            std::string error;
            nbt::Tag tag = entity_codec::encodeEntityNbt(*mob, error);
            if (tag.type != 10) {
              logGenerationSpawnIssue("cannot encode " + type->name +
                                      ": " + error);
            } else if (!region.addFreshEntity(std::move(tag), &error)) {
              logGenerationSpawnIssue("rejected " + type->name + ": " + error);
            } else {
              ++spawned;
              success = true;
            }
          }
        }

        // 对应源码：`x += random.nextInt(5) - random.nextInt(5);` 后接一个
        // 「越界就从起点重新抖动 z、并重抖 x」的 for 循环（update 表达式重抖 z）。
        x += random.nextInt(5) - random.nextInt(5);
        for (z += random.nextInt(5) - random.nextInt(5);
             x < xo || x >= xo + 16 || z < zo || z >= zo + 16;
             z = startZ + random.nextInt(5) - random.nextInt(5)) {
          x = startX + random.nextInt(5) - random.nextInt(5);
        }
      }
    }
  }
  return spawned;
}

} // namespace redstone::worldgen
