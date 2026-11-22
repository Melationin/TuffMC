#include "redstone/world/entity/mob.hpp"
#include "world/entity/entity_nbt_helpers.hpp"

#include "redstone/core/hash.hpp"
#include "redstone/core/shapes.hpp"
#include "redstone/world/level/engine.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <set>
#include <string>
#include <string_view>

namespace redstone {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr int kBabyStartAge = -24000;

/// 对应 Mth.wrapDegrees：把角度差折叠回 (-180, 180]。
double wrapDegrees(double value) {
  value = std::fmod(value, 360.0);
  if (value >= 180.0)
    value -= 360.0;
  if (value < -180.0)
    value += 360.0;
  return value;
}

constexpr MobBabyDimensionsSpec kZombieBabyDims{0.5f, 0.49f, 0.99f, 0.775f};
constexpr MobBabyDimensionsSpec kCowBabyDims{0.5f, 0.0f, 0.0f, 0.665f};
constexpr MobBabyDimensionsSpec kHorseBabyDims{0.7f, 0.0f, 0.0f, -1.0f};

using F = MobSpecFlag;
constexpr F kNone = F::None;
constexpr F kSup = F::Supported;
constexpr F kBaby16 = F::HasSlot16BabyData;
constexpr F kWater = F::BreathesUnderwater;
constexpr F kNoDesp = F::NeverDespawns;
constexpr F kAge = kSup | F::Ageable | kBaby16;
constexpr F kZom = kSup | F::ZombieFamily | kBaby16;

constexpr MobTypeSpec makeMobSpec(std::string_view id, MobSpecFlag flags,
                                  MobDefaultAttributes attrs,
                                  int cluster = 4, float spawnScale = 1.0f,
                                  MobBabyDimensionsSpec babyDims = {}) {
  return {id, flags, cluster, spawnScale, babyDims, attrs};
}

// 26.1 生物品种单一事实源表（按规范资源 ID 字典序排列）。
// 汇总 `supportedMobTypeIds`（58 种，含群系/结构刷怪表 55 种 + S-5 特殊刷怪器 3 种）、
// `DefaultAttributes.java` 基础属性、`Mob.getMaxSpawnClusterSize`、`EntityType.spawnDimensionsScale`、
// 幼体碰撞箱覆写、水下呼吸与清除规则。
constexpr auto kMobTypeSpecs = std::to_array<MobTypeSpec>({
    makeMobSpec("minecraft:allay", kNoDesp, {20.0, 0.1, 16.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:armadillo", kAge | kNoDesp, {12.0, 0.14, 16.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:axolotl", kAge | kWater, {14.0, 1.0, 16.0, 2.0, 0.0, 1.0}, 4, 1.0f, {0.5f, 0.5f, 0.25f, 0.2f}),
    makeMobSpec("minecraft:bat", kSup, {6.0, 0.7, 16.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:bee", kBaby16, {10.0, 0.3, 16.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:blaze", kSup, {20.0, 0.23, 48.0, 6.0, 0.0, 0.6}),
    makeMobSpec("minecraft:bogged", kSup, {16.0, 0.25, 16.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:breeze", kNone, {30.0, 0.63, 24.0, 3.0, 0.0, 0.6}),
    makeMobSpec("minecraft:camel", kAge | kNoDesp, {32.0, 0.09, 16.0, 2.0, 0.0, 1.5}),
    makeMobSpec("minecraft:camel_husk", kBaby16, {32.0, 0.09, 16.0, 2.0, 0.0, 1.5}),
    makeMobSpec("minecraft:cat", kAge | F::CatOrOcelot, {10.0, 0.3, 16.0, 3.0, 0.0, 0.6}),
    makeMobSpec("minecraft:cave_spider", kNone, {12.0, 0.3, 16.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:chicken", kAge, {4.0, 0.25, 16.0, 2.0, 0.0, 0.6}, 4, 1.0f, {0.5f, 0.3f, 0.4f, 0.28f}),
    makeMobSpec("minecraft:cod", kSup | kWater, {3.0, 0.7, 16.0, 2.0, 0.0, 0.6}, 8),
    makeMobSpec("minecraft:cow", kAge, {10.0, 0.2, 16.0, 2.0, 0.0, 0.6}, 4, 1.0f, kCowBabyDims),
    makeMobSpec("minecraft:creaking", kNone, {1.0, 0.4, 32.0, 3.0, 0.0, 1.0625}),
    makeMobSpec("minecraft:creeper", kSup, {20.0, 0.25, 16.0, 2.0, 0.0, 0.6}),
    // TODO: dolphin air-breathing AI
    makeMobSpec("minecraft:dolphin", kSup | kBaby16 | kWater, {10.0, 1.2, 16.0, 3.0, 0.0, 0.6}),
    makeMobSpec("minecraft:donkey", kAge, {53.0, 0.175, 16.0, 2.0, 0.0, 1.0}, 6, 1.0f, kHorseBabyDims),
    makeMobSpec("minecraft:drowned", kZom | kWater, {20.0, 0.23, 35.0, 3.0, 2.0, 1.0}, 4, 1.0f, kZombieBabyDims),
    makeMobSpec("minecraft:elder_guardian", kWater | kNoDesp, {80.0, 0.3, 16.0, 8.0, 0.0, 0.6}),
    makeMobSpec("minecraft:ender_dragon", kNoDesp, {200.0, 0.7, 16.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:enderman", kSup, {40.0, 0.3, 64.0, 7.0, 0.0, 1.0}),
    makeMobSpec("minecraft:endermite", kNone, {8.0, 0.25, 16.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:evoker", kNone, {24.0, 0.5, 12.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:fox", kAge, {10.0, 0.3, 32.0, 2.0, 0.0, 0.6}, 4, 1.0f, {0.6f, 0.0f, 0.0f, 0.2975f}),
    makeMobSpec("minecraft:frog", kAge, {10.0, 1.0, 16.0, 10.0, 0.0, 1.0}),
    makeMobSpec("minecraft:ghast", kSup, {10.0, 0.7, 100.0, 2.0, 0.0, 0.6}, 1),
    makeMobSpec("minecraft:giant", kNone, {100.0, 0.5, 16.0, 50.0, 0.0, 0.6}),
    makeMobSpec("minecraft:glow_squid", kSup | kBaby16 | kWater, {10.0, 0.7, 16.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:goat", kAge, {10.0, 0.2, 16.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:guardian", kSup | kWater, {30.0, 0.5, 16.0, 6.0, 0.0, 0.6}),
    makeMobSpec("minecraft:happy_ghast", kBaby16, {20.0, 0.05, 16.0, 2.0, 0.0, 0.6}, 1),
    makeMobSpec("minecraft:hoglin", kAge, {40.0, 0.3, 16.0, 6.0, 0.0, 0.6}),
    makeMobSpec("minecraft:horse", kAge, {53.0, 0.225, 16.0, 2.0, 0.0, 1.0}, 6, 1.0f, kHorseBabyDims),
    makeMobSpec("minecraft:husk", kZom, {20.0, 0.23, 35.0, 3.0, 2.0, 0.6}, 4, 1.0f, kZombieBabyDims),
    makeMobSpec("minecraft:illusioner", kNone, {32.0, 0.5, 18.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:iron_golem", kNoDesp, {100.0, 0.25, 16.0, 15.0, 0.0, 1.0}),
    makeMobSpec("minecraft:llama", kAge, {53.0, 0.175, 16.0, 2.0, 0.0, 1.0}, 6),
    makeMobSpec("minecraft:magma_cube", kSup | F::SlimeFamily | F::MagmaCube, {1.0, 0.3, 16.0, 1.0, 3.0, 0.6}, 4, 4.0f),
    makeMobSpec("minecraft:mooshroom", kAge, {10.0, 0.2, 16.0, 2.0, 0.0, 0.6}, 4, 1.0f, kCowBabyDims),
    makeMobSpec("minecraft:mule", kBaby16, {53.0, 0.175, 16.0, 2.0, 0.0, 1.0}),
    makeMobSpec("minecraft:nautilus", kSup | kBaby16 | kWater, {15.0, 1.0, 16.0, 3.0, 0.0, 0.6}),
    makeMobSpec("minecraft:ocelot", kAge | F::CatOrOcelot, {10.0, 0.3, 16.0, 3.0, 0.0, 0.6}),
    makeMobSpec("minecraft:panda", kAge, {20.0, 0.15, 16.0, 6.0, 0.0, 0.6}),
    makeMobSpec("minecraft:parched", kSup, {16.0, 0.25, 16.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:parrot", kAge, {6.0, 0.2, 16.0, 3.0, 0.0, 0.6}),
    makeMobSpec("minecraft:phantom", kSup, {20.0, 0.7, 16.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:pig", kAge, {10.0, 0.25, 16.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:piglin", kSup | F::Piglin, {16.0, 0.35, 16.0, 5.0, 0.0, 0.6}),
    makeMobSpec("minecraft:piglin_brute", kNone, {50.0, 0.35, 12.0, 7.0, 0.0, 0.6}),
    makeMobSpec("minecraft:pillager", kSup, {24.0, 0.35, 32.0, 5.0, 0.0, 0.6}, 1),
    makeMobSpec("minecraft:polar_bear", kAge, {30.0, 0.25, 20.0, 6.0, 0.0, 0.6}),
    makeMobSpec("minecraft:pufferfish", kSup | kWater, {3.0, 0.7, 16.0, 2.0, 0.0, 0.6}, 8),
    makeMobSpec("minecraft:rabbit", kAge, {3.0, 0.3, 16.0, 3.0, 0.0, 0.6}, 4, 1.0f, {0.5f, 0.24f, 0.4f, 0.39f}),
    makeMobSpec("minecraft:ravager", kNone, {100.0, 0.3, 32.0, 12.0, 0.0, 1.0}),
    makeMobSpec("minecraft:salmon", kSup | kWater, {3.0, 0.7, 16.0, 2.0, 0.0, 0.6}, 8),
    makeMobSpec("minecraft:sheep", kAge, {8.0, 0.23, 16.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:shulker", kNoDesp, {30.0, 0.7, 16.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:silverfish", kNone, {8.0, 0.25, 16.0, 1.0, 0.0, 0.6}),
    makeMobSpec("minecraft:skeleton", kSup, {20.0, 0.25, 16.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:skeleton_horse", kBaby16, {15.0, 0.2, 16.0, 2.0, 0.0, 1.0}),
    makeMobSpec("minecraft:slime", kSup | F::SlimeFamily, {1.0, 0.3, 16.0, 1.0, 0.0, 0.6}, 4, 4.0f),
    makeMobSpec("minecraft:sniffer", kBaby16 | kNoDesp, {14.0, 0.1, 16.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:snow_golem", kNoDesp, {4.0, 0.2, 16.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:spider", kSup | F::Spider, {16.0, 0.3, 16.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:squid", kSup | kBaby16 | kWater, {10.0, 0.7, 16.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:stray", kSup, {20.0, 0.25, 16.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:strider", kAge, {20.0, 0.175, 16.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:tadpole", kBaby16 | kWater, {6.0, 1.0, 16.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:trader_llama", kAge, {53.0, 0.175, 16.0, 2.0, 0.0, 1.0}, 6),
    makeMobSpec("minecraft:tropical_fish", kSup | kWater, {3.0, 0.7, 16.0, 2.0, 0.0, 0.6}, 8),
    makeMobSpec("minecraft:turtle", kAge | kWater, {30.0, 0.25, 16.0, 2.0, 0.0, 1.0}, 4, 1.0f, {0.3f, 0.0f, 0.0f, -1.0f}),
    makeMobSpec("minecraft:vex", kNone, {14.0, 0.7, 16.0, 4.0, 0.0, 0.6}),
    makeMobSpec("minecraft:villager", kBaby16 | kNoDesp, {20.0, 0.5, 16.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:vindicator", kNone, {24.0, 0.35, 12.0, 5.0, 0.0, 0.6}),
    makeMobSpec("minecraft:wandering_trader", kSup | kBaby16 | F::WanderingTrader | kNoDesp, {20.0, 0.7, 16.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:warden", kNoDesp, {500.0, 0.3, 24.0, 30.0, 0.0, 0.6}),
    makeMobSpec("minecraft:witch", kSup, {26.0, 0.25, 16.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:wither", kNoDesp, {300.0, 0.6, 40.0, 2.0, 4.0, 0.6}),
    makeMobSpec("minecraft:wither_skeleton", kSup, {20.0, 0.25, 16.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:wolf", kAge, {8.0, 0.3, 16.0, 4.0, 0.0, 0.6}, 8),
    makeMobSpec("minecraft:zoglin", kNone, {40.0, 0.3, 16.0, 6.0, 0.0, 0.6}),
    makeMobSpec("minecraft:zombie", kZom, {20.0, 0.23, 35.0, 3.0, 2.0, 0.6}, 4, 1.0f, kZombieBabyDims),
    makeMobSpec("minecraft:zombie_horse", kAge, {25.0, 0.225, 16.0, 2.0, 0.0, 1.0}, 4, 1.0f, kHorseBabyDims),
    makeMobSpec("minecraft:zombie_nautilus", kBaby16 | kWater, {15.0, 1.1, 16.0, 3.0, 0.0, 0.6}),
    makeMobSpec("minecraft:zombie_villager", kZom, {20.0, 0.23, 35.0, 3.0, 2.0, 0.6}, 4, 1.0f, kZombieBabyDims),
    makeMobSpec("minecraft:zombified_piglin", kSup | kBaby16, {20.0, 0.23, 35.0, 5.0, 2.0, 0.6}),
});

const phmap::flat_hash_map<std::string_view, const MobTypeSpec *> &
mobTypeSpecIndex() {
  static const auto index = [] {
    phmap::flat_hash_map<std::string_view, const MobTypeSpec *> map;
    map.reserve(kMobTypeSpecs.size());
    for (const MobTypeSpec &spec : kMobTypeSpecs)
      map.emplace(spec.id, &spec);
    return map;
  }();
  return index;
}

// 对应 Entity.snapTo(x, y, z, yRot, xRot)：写入位置与朝向，并让头部朝向与躯干一致。
// 运行期 setPos 会刷新包围盒与区段索引，因此调用方必须在 addEntity 之前/之后
// 保证实体已在目标位置。
void snapTo(Mob &mob, double x, double y, double z, float yaw) {
  mob.setPos(x, y, z);
  mob.yaw = yaw;
  mob.pitch = 0.0f;
  mob.oldYaw = yaw;
  mob.oldPitch = 0.0f;
  mob.setYHeadRot(yaw);
}

/// Mob.finalizeSpawn 的基类部分（Mob.java:1071-1083）：追随范围三角分布加成 +
/// 5% 左手。返回同一份组数据（原版返回 groupData）。
SpawnGroupData mobBaseFinalize(Mob &mob, Random &random,
                               SpawnGroupData groupData,
                               EntitySpawnReason reason) {
  mob.setSpawnReason(reason);
  AttributeInstance &followRange =
      mob.attributes().ensure(AttributeId::FollowRange);
  if (!followRange.hasModifier(Mob::kRandomSpawnBonusId)) {
    const double triangle =
        (random.nextDouble() - random.nextDouble()) * 0.11485000000000001;
    followRange.addPermanentModifier(AttributeModifier{
        std::string(Mob::kRandomSpawnBonusId), triangle,
        AttributeOp::AddMultipliedBase, true});
  }
  mob.setLeftHanded(random.nextFloat() < 0.05f);
  return groupData;
}

} // namespace

const MobTypeSpec *findMobTypeSpec(std::string_view typeId) {
  const auto &index = mobTypeSpecIndex();
  if (typeId.find(':') != std::string_view::npos) {
    const auto it = index.find(typeId);
    return it == index.end() ? nullptr : it->second;
  }
  const std::string normalized = canonicalName(std::string(typeId));
  const auto it = index.find(normalized);
  return it == index.end() ? nullptr : it->second;
}

const std::vector<std::string_view> &supportedMobTypeIds() {
  static const std::vector<std::string_view> kTypes = [] {
    std::vector<std::string_view> ids;
    ids.reserve(kMobTypeSpecs.size());
    for (const MobTypeSpec &spec : kMobTypeSpecs) {
      if (spec.isSupported())
        ids.push_back(spec.id);
    }
    return ids;
  }();
  return kTypes;
}

bool isSupportedMobType(std::string_view typeId) {
  const MobTypeSpec *spec = findMobTypeSpec(typeId);
  return spec != nullptr && spec->isSupported();
}

bool isAgeableMobType(std::string_view typeId) {
  const MobTypeSpec *spec = findMobTypeSpec(typeId);
  return spec != nullptr && spec->isAgeable();
}

bool isZombieFamilyMobType(std::string_view typeId) {
  const MobTypeSpec *spec = findMobTypeSpec(typeId);
  return spec != nullptr && spec->isZombieFamily();
}

Mob::Mob(std::string_view typeId)
    : LivingEntity(typeId), mobSpec_(findMobTypeSpec(typeName())) {
  entityData_.define(kDataMobFlagsId, EntityDataSerializer::Byte,
                     std::int8_t{0});
  if (mobSpec_ != nullptr) {
    if (mobSpec_->isSlimeFamily()) {
      entityData_.define(kDataSizeId, EntityDataSerializer::Int, 1);
    } else if (mobSpec_->isPiglin()) {
      entityData_.define(kDataPiglinImmuneId, EntityDataSerializer::Boolean,
                         false);
      entityData_.define(kDataPiglinBabyId, EntityDataSerializer::Boolean,
                         false);
    } else if (mobSpec_->hasSlot16BabyData()) {
      entityData_.define(kDataBabyId, EntityDataSerializer::Boolean, false);
    }
  }

  const MobDefaultAttributes defaults =
      mobSpec_ ? mobSpec_->attributes : MobDefaultAttributes{};
  attributes_.ensure(AttributeId::FollowRange);
  attributes_.setBaseValue(AttributeId::FollowRange, defaults.followRange);
  attributes_.setBaseValue(AttributeId::MaxHealth, defaults.maxHealth);
  attributes_.setBaseValue(AttributeId::MovementSpeed, defaults.movementSpeed);
  attributes_.setBaseValue(AttributeId::AttackDamage, defaults.attackDamage);
  if (defaults.armor != 0.0)
    attributes_.setBaseValue(AttributeId::Armor, defaults.armor);
  if (defaults.stepHeight != 0.6)
    attributes_.setBaseValue(AttributeId::StepHeight, defaults.stepHeight);
  setHealth(maxHealth());
}

bool Mob::canBreatheUnderwater() const {
  return mobSpec_ != nullptr && mobSpec_->breathesUnderwater();
}

bool Mob::canSerialize() const {
  return mobSpec_ != nullptr && mobSpec_->isSupported();
}

bool Mob::isEffectiveAi() const {
  return LivingEntity::isEffectiveAi() && !noAi;
}

EntityDimensions Mob::getDimensions(Pose pose) const {
  (void)pose; // 26.1 的 Mob 子类没有 Sleeping 之外的姿势差异（玩家除外）。
  EntityDimensions dims = type().dimensions();
  if (mobSpec_ != nullptr && mobSpec_->isSlimeFamily()) {
    // Slime.getDefaultDimensions: super.getDefaultDimensions(pose).scale(getSize())。
    dims = dims.scale(static_cast<float>(size));
  } else if (isBaby()) {
    dims = mobSpec_ ? mobSpec_->babyDimensions.resolve(dims) : dims.scale(0.5f);
  }
  // LivingEntity.getDimensions: .scale(getScale())，Scale 属性默认 1。
  return dims.scale(
      static_cast<float>(attributes_.getValue(AttributeId::Scale)));
}

void Mob::setAge(int newAge) {
  const bool wasBaby = isBaby();
  age = newAge;
  const bool nowBaby = isBaby();
  if (wasBaby != nowBaby)
    refreshDimensions();
  if (mobSpec_ == nullptr)
    return;
  if (mobSpec_->isPiglin()) {
    entityData_.set(kDataPiglinBabyId, nowBaby);
  } else if (!mobSpec_->isSlimeFamily() && mobSpec_->hasSlot16BabyData()) {
    entityData_.set(kDataBabyId, nowBaby);
  }
}

void Mob::setBaby(bool baby) { setAge(baby ? kBabyStartAge : 0); }

void Mob::setSize(int newSize, bool updateHealth) {
  const int actual = std::clamp(newSize, 1, 127);
  size = actual;
  if (mobSpec_ != nullptr && mobSpec_->isSlimeFamily())
    entityData_.set(kDataSizeId, actual);
  refreshDimensions();
  attributes_.setBaseValue(AttributeId::MaxHealth,
                           static_cast<double>(actual) * actual);
  attributes_.setBaseValue(AttributeId::MovementSpeed,
                           0.2 + 0.1 * static_cast<double>(actual));
  attributes_.setBaseValue(AttributeId::AttackDamage,
                           static_cast<double>(actual));
  if (mobSpec_ != nullptr && mobSpec_->isMagmaCube())
    attributes_.setBaseValue(AttributeId::Armor, actual * 3.0);
  if (updateHealth)
    setHealth(maxHealth());
}

void Mob::tick(World &world) {
  // 对应 WanderingTrader.tick 的 despawnDelay：只在该品种且计时为正时递减，
  // 归零后 discard（交易状态与 wander target 属于 AI，TODO(S-5)）。
  if (mobSpec_ != nullptr && mobSpec_->isWanderingTrader() && despawnDelay > 0) {
    --despawnDelay;
    if (despawnDelay <= 0) {
      discard();
      return;
    }
  }
  // LivingEntity::tick -> baseTick + aiStep；aiStep 在 isEffectiveAi() 为真时调用
  // serverAiStep（对应 Mob.serverAiStep 里的 noActionTime++ 与 AI 推进）。
  LivingEntity::tick(world);
  // 对应 Mob.tick 的 tickCount % 5 == 0 -> updateControlFlags：
  // TODO(S-5): 控制标志（jumping / dismount / 攀爬）依赖 MoveControl 与 GoalSelector，
  // 本阶段没有 AI，因此没有可更新的标志；重力/碰撞/流体/伤害仍由 LivingEntity 推进。
}

void Mob::serverAiStep(World &world) {
  ++noActionTime;
  // TODO(S-5): sensing / targetSelector / goalSelector / navigation / moveControl /
  // lookControl / jumpControl 与逐品种 customServerAiStep 均未实现。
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
  if (mobSpec_ == nullptr)
    return;
  if (mobSpec_->isSlimeFamily()) {
    entityData_.set(kDataSizeId, size);
  } else if (mobSpec_->isPiglin()) {
    entityData_.set(kDataPiglinBabyId, isBaby());
  } else if (mobSpec_->hasSlot16BabyData()) {
    entityData_.set(kDataBabyId, isBaby());
  }
}

void Mob::addAdditionalSaveData(nbt::Tag &compound) const {
  using namespace entity_nbt;
  // 源码对照 `Mob.addAdditionalSaveData`（26.1 `Mob.java:373-395`）的已建模子集。
  LivingEntity::addAdditionalSaveData(compound);
  addTag(compound, "PersistenceRequired",
         intTag(1, persistenceRequired ? 1 : 0));
  addTag(compound, "NoAI", intTag(1, noAi ? 1 : 0));
  addTag(compound, "LeftHanded", intTag(1, leftHanded ? 1 : 0));
  addTag(compound, "CanPickUpLoot", intTag(1, canPickUpLoot_ ? 1 : 0));
  // 原版 26.1 `addAdditionalSaveData` 不保存 noActionTime；本实现按 S-1 任务要求
  // 额外持久化它（原版读取存档时会忽略未知字段），偏差已记入 docs S-1「未实现/偏差」。
  addTag(compound, "NoActionTime",
         intTag(2, std::clamp(noActionTime, -32768, 32767)));
  // S-5：AgeableMob.age / Zombie.IsBaby 的等价持久化。原版 AgeableMob 存 Age，
  // Zombie 存 IsBaby；这里两者都写，读取端按品种取用。
  if (age != 0)
    addTag(compound, "Age", intTag(3, age));
  if (isBaby() && mobSpec_ != nullptr && mobSpec_->isZombieFamily())
    addTag(compound, "IsBaby", intTag(1, 1));
  // Slime.size：原版存 Size，读取时 +1；这里直接存实际尺寸并在读取端直接使用。
  if (mobSpec_ != nullptr && mobSpec_->isSlimeFamily())
    addTag(compound, "Size", intTag(3, size));
  if (despawnDelay != 0)
    addTag(compound, "DespawnDelay", intTag(3, despawnDelay));
  // 拴绳只保存布尔标记：S-1 没有绳的物理连接，保存一个假的行位置只会丢失真实语义。
  if (leashed)
    addTag(compound, "Leashed", intTag(1, 1));
}

void Mob::readAdditionalSaveData(const nbt::Tag &compound) {
  using namespace entity_nbt;
  // 先恢复尺寸/年龄，再恢复 Health（Health 会被 maxHealth 钳制）。
  if (auto sz = integerField(compound, "Size"))
    setSize(static_cast<int>(*sz), true);
  if (auto ag = integerField(compound, "Age"))
    setAge(static_cast<int>(*ag));
  else if (auto baby = integerField(compound, "IsBaby"))
    setBaby(*baby != 0);
  if (auto delay = integerField(compound, "DespawnDelay"))
    setDespawnDelay(static_cast<int>(*delay));
  LivingEntity::readAdditionalSaveData(compound);
  if (auto p = integerField(compound, "PersistenceRequired"))
    persistenceRequired = *p != 0;
  if (auto n = integerField(compound, "NoAI"))
    setNoAi(*n != 0);
  if (auto l = integerField(compound, "LeftHanded"))
    setLeftHanded(*l != 0);
  if (auto c = integerField(compound, "CanPickUpLoot"))
    setCanPickUpLoot(*c != 0);
  if (auto a = integerField(compound, "NoActionTime"))
    noActionTime = static_cast<int>(*a);
  if (auto le = integerField(compound, "Leashed"))
    setLeashed(*le != 0);
}

bool Mob::readAdditionalSaveDataChecked(World &world, const nbt::Tag &compound,
                                        bool &unsupported, std::string &error) {
  (void)world;
  using namespace entity_nbt;
  // 未知字段显式拒绝：生物存档在 S-5 之前只建模了下面这一组字段，静默丢弃
  // Attributes/Brain/DeathLootTable 会让载入后的行为与原版不一致。
  static const std::set<std::string> allowed{
      "id", "UUID", "Pos", "Motion", "Rotation", "Health", "OnGround",
      "Fire", "fall_distance", "Air", "PortalCooldown", "Invulnerable",
      "NoGravity", "Silent", "Invisible", "CustomName",
      "CustomNameVisible", "PersistenceRequired", "NoAI", "LeftHanded",
      "NoActionTime", "CanPickUpLoot", "Leashed", "Passengers",
      "Age", "IsBaby", "Size", "DespawnDelay", "equipment"};
  for (const auto &[name, value] : compound.compound) {
    (void)value;
    if (!allowed.contains(name)) {
      unsupported = true;
      error = "unsupported mob field: " + name;
      return false;
    }
  }
  if (const nbt::Tag *name = field(compound, "CustomName")) {
    if (name->type != 8) {
      unsupported = false;
      error = "mob CustomName must be TAG_String";
      return false;
    }
  }
  if (const nbt::Tag *eq = field(compound, "equipment")) {
    if (eq->type != 10) {
      unsupported = false;
      error = "mob equipment must be TAG_Compound";
      return false;
    }
    for (const auto &[slot, key] : kEquipmentSlotNames) {
      (void)slot;
      if (const nbt::Tag *st = field(*eq, key)) {
        ItemStack stack;
        if (!decodeItemStackTag(*st, stack)) {
          unsupported = false;
          error = std::string("invalid mob equipment item for ") + key;
          return false;
        }
      }
    }
  }
  setSpawnReason(EntitySpawnReason::Load);
  readAdditionalSaveData(compound);
  return true;
}

bool Mob::requiresCustomPersistence() const {
  return isPassenger() || isLeashed();
}

bool Mob::removeWhenFarAway(double distSqr) const {
  (void)distSqr;
  // Cat / Ocelot: 26.1 returns !isTame() && tickCount > 2400 (or !isTrusting()).
  if (mobSpec_ != nullptr && mobSpec_->isCatOrOcelot())
    return !isPersistenceRequired() && tickCount > 2400;
  // Passive creatures, wandering trader (uses despawnDelay), golems & bosses.
  if (type().category == MobCategory::Creature)
    return false;
  if (mobSpec_ != nullptr && mobSpec_->neverDespawns())
    return false;
  return true;
}

bool Mob::checkSpawnRules(World &world, EntitySpawnReason reason) const {
  (void)world;
  (void)reason;
  // 26.1 Mob.checkSpawnRules 的默认实现返回 true；逐品种谓词（Monster 的
  // isDarkEnoughToSpawn、WaterAnimal 的水深、Bat 的地表下等）属于 S-2 SpawnPlacements。
  return true;
}

bool Mob::checkSpawnObstruction(World &world) const {
  // 源码对照 Mob.java：
  //   !level.containsAnyLiquid(boundingBox) && level.isUnobstructed(this)
  // Level.isUnobstructed 检查的是「重叠的 blocksBuilding 实体」而不是方块碰撞，
  // 因此这里遍历实体区段而不是调用 World::noCollision。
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
  // 严格对照 Mob.java:667-690。
  if (world.difficulty == Difficulty::Peaceful && !type().allowedInPeaceful) {
    discard();
    return;
  }
  if (!isPersistenceRequired() && !requiresCustomPersistence()) {
    // EntitySelector.NO_SPECTATORS：距离无上限（maxDistance < 0）且忽略旁观者。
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
    const double noDespawnDistance =
        static_cast<double>(settings.noDespawnDistance) *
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

SpawnGroupData Mob::finalizeSpawn(Random &random, float specialMultiplier,
                                  SpawnGroupData groupData,
                                  EntitySpawnReason reason) {
  if (mobSpec_ != nullptr && mobSpec_->isSlimeFamily()) {
    // Slime.finalizeSpawn（Slime.java:325-337）。
    int sizeScale = random.nextInt(3);
    if (sizeScale < 2 && random.nextFloat() < 0.5f * specialMultiplier)
      ++sizeScale;
    setSize(1 << sizeScale, true);
    return mobBaseFinalize(*this, random, groupData, reason);
  }
  if (mobSpec_ != nullptr && mobSpec_->isZombieFamily()) {
    // Zombie.finalizeSpawn（Zombie.java:444-496）：先 super（Mob），再组数据。
    groupData = mobBaseFinalize(*this, random, groupData, reason);
    if (reason != EntitySpawnReason::Conversion)
      setCanPickUpLoot(random.nextFloat() < 0.55f * specialMultiplier);
    if (!groupData.provided) {
      // Zombie.ZombieGroupData(getSpawnAsBabyOdds(random), true)
      groupData.provided = true;
      groupData.isZombieGroup = true;
      groupData.isBaby = random.nextFloat() < 0.05f;
      groupData.canSpawnJockey = true;
    }
    if (groupData.isZombieGroup && groupData.isBaby) {
      setBaby(true);
      // canBreakDoors 的字段尚未建模（无寻路），TODO(S-5)；保持随机消耗与源码一致。
      (void)(random.nextFloat() < specialMultiplier * 0.1f);
      // TODO(S-5): Zombie.populateDefaultEquipmentSlots / Enchantments，
      // 需要装备表与 EntityDataSerializer；本仓库装备持久化尚未实现，
      // 因此绝不生成"看起来有装备但存盘会丢失"的伪装备。
    }
    return groupData;
  }
  if (mobSpec_ != nullptr && mobSpec_->isSpider()) {
    // Spider.finalizeSpawn（Spider.java:146-175）：super（Mob），再骷髅骑士、
    // 然后是 SpiderEffectsGroupData。骷髅骑士需要 World（World 重载里处理）；
    // HARD + 10%*special 的随机药水效果属于 TODO(S-5)（无 MobEffect 注册表接线）。
    // 这里显式不消耗随机数，与源码的差异记录在 docs S-5。
    return mobBaseFinalize(*this, random, groupData, reason);
  }
  if (mobSpec_ != nullptr && mobSpec_->isAgeable()) {
    // AgeableMob.finalizeSpawn（AgeableMob.java:55-80）。
    if (!groupData.provided)
      groupData = defaultAgeableGroupData();
    if (groupData.shouldSpawnBaby && groupData.groupSize > 0 &&
        random.nextFloat() <= groupData.babySpawnChance)
      setAge(kBabyStartAge);
    groupData.increaseGroupSizeByOne();
    return mobBaseFinalize(*this, random, groupData, reason);
  }
  return mobBaseFinalize(*this, random, groupData, reason);
}

SpawnGroupData Mob::finalizeSpawn(World &world, SpawnGroupData groupData,
                                  EntitySpawnReason reason) {
  // TODO(S-5): 原版传 level.getCurrentDifficultyAt(blockPosition())；
  // 本仓库的 DifficultyInstance 只保留基础难度 * 0.75（见 engine_types.hpp），
  // 区域/局部难度与月相尚未接入。
  const Pos here{static_cast<int>(std::floor(position.x)),
                 static_cast<int>(std::floor(position.y)),
                 static_cast<int>(std::floor(position.z))};
  const float specialMultiplier =
      world.currentDifficultyAt(here).getSpecialMultiplier();
  SpawnGroupData result =
      finalizeSpawn(world.random, specialMultiplier, groupData, reason);
  if (mobSpec_ != nullptr && mobSpec_->isSpider()) {
    // 1% 骷髅骑士：skeleton.startRiding(spider)。
    if (world.random.nextInt(100) == 0) {
      if (std::shared_ptr<Mob> skeleton =
              createMob(world, "minecraft:skeleton")) {
        snapTo(*skeleton, position.x, position.y, position.z, yaw);
        skeleton->finalizeSpawn(world, SpawnGroupData{},
                                EntitySpawnReason::Jockey);
        world.addEntity(skeleton);
        skeleton->startRiding(*this, false, false);
      }
    }
  } else if (mobSpec_ != nullptr && mobSpec_->isZombieFamily() &&
             result.isBaby && result.canSpawnJockey) {
    // 0.25% 鸡骑士 = 5%（幼体）* 5%（骑士）；原版先尝试骑附近未被骑乘的鸡，
    // 否则新建一只鸡（Chicken.finalizeSpawn(JOCKEY, null) 在 groupSize==0 时
    // 不会变成幼体，因此原版鸡骑士的鸡是成年鸡）。
    if (world.random.nextFloat() < 0.05f) {
      Entity *nearestChicken = nullptr;
      const Aabb search = boundingBox().inflate(5.0, 3.0, 5.0);
      for (Entity *candidate : world.entitiesIn(search)) {
        if (!candidate || candidate->isRemoved() ||
            candidate->typeName() != "minecraft:chicken")
          continue;
        // EntitySelector.ENTITY_NOT_BEING_RIDDEN：检查「鸡没有乘客」而不是
        // 「鸡本身不是乘客」。
        if (candidate->isVehicle())
          continue;
        nearestChicken = candidate;
        break;
      }
      if (nearestChicken != nullptr)
        startRiding(*nearestChicken, false, false);
    } else if (world.random.nextFloat() < 0.05f) {
      // 源码对照：外层 if/else if，新建鸡只在前一个 5% 分支未命中时执行。
      if (std::shared_ptr<Mob> chicken = createMob(world, "minecraft:chicken")) {
        snapTo(*chicken, position.x, position.y, position.z, yaw);
        chicken->finalizeSpawn(world, SpawnGroupData{},
                               EntitySpawnReason::Jockey);
        world.addEntity(chicken);
        startRiding(*chicken, false, false);
      }
    }
  }
  return result;
}

void Mob::finalizeSpawn(World &world, EntitySpawnReason reason) {
  finalizeSpawn(world, SpawnGroupData{}, reason);
}

void Mob::finalizeSpawn(Random &random, EntitySpawnReason reason) {
  finalizeSpawn(random, 0.0f, SpawnGroupData{}, reason);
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
  const MobTypeSpec *spec = findMobTypeSpec(typeId);
  if (spec == nullptr || !spec->isSupported()) {
    // 实体层没有日志设施；这是一条「数据包/存档里出现了 S-1 不支持的实体」的显式记录，
    // 调用方必须把它当作失败处理（installLoaded 会拒绝整块，不静默丢弃）。
    std::cerr << "redstone: createMob rejected non-mob or unsupported type: "
              << canonicalName(std::string(typeId)) << '\n';
    return nullptr;
  }
  return std::make_shared<Mob>(spec->id);
}

} // namespace redstone
