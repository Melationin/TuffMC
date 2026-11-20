#include "redstone/entity/mob.hpp"

#include "redstone/engine.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <string>

namespace redstone {
namespace {

constexpr double kPi = 3.14159265358979323846;

/// 对应 `Mth.wrapDegrees`：把角度差折叠回 (-180, 180]。
double wrapDegrees(double value) {
  value = std::fmod(value, 360.0);
  if (value >= 180.0)
    value -= 360.0;
  if (value < -180.0)
    value += 360.0;
  return value;
}

} // namespace

// 来源：`assets/worldgen26_1` 的群系 `spawners` 与结构 `spawn_overrides.*.spawns`
// 中出现的全部生物类型（55 条）。S-1 的 CTest `mob_spawning` 会用 S-0 的
// `WorldgenRegistries` 解析结果做集合断言（资产集合 ⊆ 本表），避免手工漏项。
const std::vector<std::string_view> &supportedMobTypeIds() {
  static const std::vector<std::string_view> kTypes = {
      "minecraft:armadillo",       "minecraft:axolotl",
      "minecraft:bat",             "minecraft:blaze",
      "minecraft:bogged",          "minecraft:camel",
      "minecraft:cat",             "minecraft:chicken",
      "minecraft:cod",             "minecraft:cow",
      "minecraft:creeper",         "minecraft:dolphin",
      "minecraft:donkey",          "minecraft:drowned",
      "minecraft:enderman",        "minecraft:fox",
      "minecraft:frog",            "minecraft:ghast",
      "minecraft:glow_squid",      "minecraft:goat",
      "minecraft:guardian",        "minecraft:hoglin",
      "minecraft:horse",           "minecraft:husk",
      "minecraft:llama",           "minecraft:magma_cube",
      "minecraft:mooshroom",       "minecraft:nautilus",
      "minecraft:ocelot",          "minecraft:panda",
      "minecraft:parched",         "minecraft:parrot",
      "minecraft:pig",             "minecraft:piglin",
      "minecraft:pillager",        "minecraft:polar_bear",
      "minecraft:pufferfish",      "minecraft:rabbit",
      "minecraft:salmon",          "minecraft:sheep",
      "minecraft:skeleton",        "minecraft:slime",
      "minecraft:spider",          "minecraft:squid",
      "minecraft:stray",           "minecraft:strider",
      "minecraft:tropical_fish",   "minecraft:turtle",
      "minecraft:witch",           "minecraft:wither_skeleton",
      "minecraft:wolf",            "minecraft:zombie",
      "minecraft:zombie_horse",    "minecraft:zombie_villager",
      "minecraft:zombified_piglin",
  };
  return kTypes;
}

bool isSupportedMobType(std::string_view typeId) {
  const std::string normalized = canonicalName(std::string(typeId));
  const auto &types = supportedMobTypeIds();
  return std::find(types.begin(), types.end(), normalized) != types.end();
}

Mob::Mob(std::string_view typeId) : LivingEntity(typeId) {
  entityData_.define(kDataMobFlagsId, EntityDataSerializer::Byte,
                     std::int8_t{0});
  attributes_.ensure(AttributeId::FollowRange);
  // TODO(S-5): 26.1 的逐品种 `DefaultAttributes`（Cow=10 HP、Zombie=20 HP、
  // Ghast=10 HP 等）尚未移植；当前全部品种沿用 LivingEntity 的通用默认值 20 HP，
  // 这不影响存档往返与清除规则，但与原版生命值/攻击力数值不一致。
}

bool Mob::isEffectiveAi() const { return LivingEntity::isEffectiveAi() && !noAi; }

void Mob::tick(World &world) {
  // LivingEntity::tick -> baseTick + aiStep；aiStep 在 isEffectiveAi() 为真时调用
  // serverAiStep（对应 `Mob.serverAiStep` 里的 noActionTime++ 与 AI 推进）。
  LivingEntity::tick(world);
  // 对应 `Mob.tick` 的 `tickCount % 5 == 0 -> updateControlFlags`：
  // TODO(S-5): 控制标志（jumping / dismount / 攀爬）依赖 MoveControl 与 GoalSelector，
  // 本阶段没有 AI，因此没有可更新的标志；重力/碰撞/流体/伤害仍由 LivingEntity 推进。
}

void Mob::serverAiStep(World &world) {
  ++noActionTime;
  // TODO(S-5): sensing / targetSelector / goalSelector / navigation / moveControl /
  // lookControl / jumpControl 与逐品种 `customServerAiStep` 均未实现。
  // 本阶段生物不使用任何 AI 输入（xxa/zza/jumping 恒为 0），只保留物理与伤害推进；
  // 这里绝不假装 AI 已运行。
  (void)world;
}

void Mob::syncDataFields() {
  LivingEntity::syncDataFields();
  std::int8_t flags = 0;
  if (noAi)
    flags |= kMobFlagNoAi;
  if (leftHanded)
    flags |= kMobFlagLeftHanded;
  entityData_.set(kDataMobFlagsId, flags);
}

bool Mob::requiresCustomPersistence() const {
  return isPassenger() || isLeashed();
}

bool Mob::removeWhenFarAway(double distSqr) const {
  (void)distSqr;
  return true;
}

bool Mob::checkSpawnRules(World &world, EntitySpawnReason reason) const {
  (void)world;
  (void)reason;
  // 26.1 `Mob.checkSpawnRules` 的默认实现返回 true；逐品种谓词（Monster 的
  // isDarkEnoughToSpawn、WaterAnimal 的水深、Bat 的地表下等）属于 S-2 `SpawnPlacements`。
  return true;
}

bool Mob::checkSpawnObstruction(World &world) const {
  // 源码对照 `Mob.java`：
  //   !level.containsAnyLiquid(this.getBoundingBox()) && level.isUnobstructed(this)
  // `Level.isUnobstructed(Entity)` 检查的是「重叠的 `blocksBuilding` 实体」而不是方块碰撞，
  // 因此这里遍历实体区段而不是调用 `World::noCollision`。
  const Aabb box = boundingBox();
  if (world.containsAnyLiquid(box))
    return false;
  for (const Entity *entity : world.entitiesIn(box)) {
    if (!entity || entity == this || entity->isRemoved())
      continue;
    if (!entity->blocksBuilding)
      continue;
    if (isPassengerOfSameVehicle(*entity))
      continue;
    if (box.intersects(entity->boundingBox()))
      return false;
  }
  return true;
}

void Mob::checkDespawn(World &world) {
  // 严格对照 `Mob.java:667-690`。
  if (world.difficulty == Difficulty::Peaceful && !type().allowedInPeaceful) {
    discard();
    return;
  }
  if (!isPersistenceRequired() && !requiresCustomPersistence()) {
    // `EntitySelector.NO_SPECTATORS`：距离无上限（maxDistance < 0）且忽略旁观者。
    Entity *player = world.getNearestPlayer(*this, -1.0);
    if (!player)
      return;
    const double distSqr = player->distanceToSqr(position);
    const MobCategorySettings &settings = mobCategorySettings(type().category);
    const double instantDespawnDistance =
        static_cast<double>(settings.despawnDistance) *
        static_cast<double>(settings.despawnDistance);
    if (distSqr > instantDespawnDistance && removeWhenFarAway(distSqr)) {
      discard();
      return;
    }
    const double noDespawnDistance = static_cast<double>(settings.noDespawnDistance) *
                                     static_cast<double>(settings.noDespawnDistance);
    if (noActionTime > kNoActionTimeDespawnThreshold &&
        world.random.nextInt(800) == 0 && distSqr > noDespawnDistance &&
        removeWhenFarAway(distSqr)) {
      discard();
    } else if (distSqr < noDespawnDistance) {
      noActionTime = 0;
    }
    return;
  }
  // 持久化生物（PersistenceRequired / 骑乘 / 拴绳）不会走上面的距离判定，
  // 原版同样把 noActionTime 归零，避免解除持久化后立刻被随机清除。
  noActionTime = 0;
}

void Mob::finalizeSpawn(World &world, EntitySpawnReason reason) {
  // 26.1 `Mob.finalizeSpawn` 的随机源是 `level.getRandom()`，运行期对应 `World::random`。
  finalizeSpawn(world.random, reason);
}

void Mob::finalizeSpawn(Random &random, EntitySpawnReason reason) {
  spawnReason_ = reason;
  // 源码对照 `Mob.finalizeSpawn`（`Mob.java:1071-1083`）：
  // follow_range 的随机加成是三角分布 `random.triangle(0.0, 0.11485000000000001)`，
  // 且同一实体只会添加一次（除非该修饰符被显式移除）。
  AttributeInstance &followRange = attributes_.ensure(AttributeId::FollowRange);
  if (!followRange.hasModifier(kRandomSpawnBonusId)) {
    const double triangle =
        (random.nextDouble() - random.nextDouble()) *
        0.11485000000000001;
    followRange.addPermanentModifier(AttributeModifier{
        std::string(kRandomSpawnBonusId), triangle,
        AttributeOp::AddMultipliedBase, true});
  }
  setLeftHanded(random.nextFloat() < 0.05f);
  // TODO(S-5): SpawnGroupData（幼体概率、羊/马/兔/狼群系变体、蜘蛛/鸡骑士、难度装备）
  // 尚未实现；本函数当前只做原版 `Mob.finalizeSpawn` 的基类部分。
}

void Mob::clampHeadRotationToBody() {
  const double limit = static_cast<double>(getMaxHeadYRot());
  const double headYRot = static_cast<double>(getYHeadRot());
  const double delta = wrapDegrees(static_cast<double>(yaw) - headYRot);
  const double targetDelta = std::clamp(delta, -limit, limit);
  setYHeadRot(static_cast<float>(headYRot + delta - targetDelta));
}

std::shared_ptr<Mob> createMob(World &world, std::string_view typeId) {
  (void)world;
  return createMob(typeId);
}

std::shared_ptr<Mob> createMob(std::string_view typeId) {
  const std::string normalized = canonicalName(std::string(typeId));
  if (!isSupportedMobType(normalized)) {
    // 实体层没有日志设施；这是一条「数据包/存档里出现了 S-1 不支持的实体」的显式记录，
    // 调用方必须把它当作失败处理（installLoaded 会拒绝整块，不静默丢弃）。
    std::cerr << "redstone: createMob rejected non-mob or unsupported type: "
              << normalized << '\n';
    return nullptr;
  }
  return std::make_shared<Mob>(normalized);
}

} // namespace redstone
