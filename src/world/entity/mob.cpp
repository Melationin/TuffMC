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
// 汇总 `supportedMobTypeIds`、`DefaultAttributes.java` 基础属性、`Mob.getMaxSpawnClusterSize`、
// `EntityType.spawnDimensionsScale`、幼体碰撞箱覆写、水下呼吸与永不清除静态元数据。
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

using MobFactoryFn = std::shared_ptr<Mob> (*)(std::string_view);

template <class T> std::shared_ptr<Mob> makeMobOf(std::string_view id) {
  return std::make_shared<T>(id);
}

const phmap::flat_hash_map<std::string_view, MobFactoryFn> &
mobClassFactoryIndex() {
  static const auto index = [] {
    phmap::flat_hash_map<std::string_view, MobFactoryFn> map;
    map.emplace("minecraft:slime", &makeMobOf<Slime>);
    map.emplace("minecraft:magma_cube", &makeMobOf<MagmaCube>);
    map.emplace("minecraft:zombie", &makeMobOf<Zombie>);
    map.emplace("minecraft:drowned", &makeMobOf<Zombie>);
    map.emplace("minecraft:husk", &makeMobOf<Zombie>);
    map.emplace("minecraft:zombie_villager", &makeMobOf<Zombie>);
    map.emplace("minecraft:zombified_piglin", &makeMobOf<Zombie>);
    map.emplace("minecraft:spider", &makeMobOf<Spider>);
    map.emplace("minecraft:piglin", &makeMobOf<Piglin>);
    map.emplace("minecraft:wandering_trader", &makeMobOf<WanderingTrader>);
    map.emplace("minecraft:cat", &makeMobOf<CatOcelot>);
    map.emplace("minecraft:ocelot", &makeMobOf<CatOcelot>);
    map.emplace("minecraft:axolotl", &makeMobOf<AgeableWaterCreature>);
    map.emplace("minecraft:dolphin", &makeMobOf<AgeableWaterCreature>);
    map.emplace("minecraft:glow_squid", &makeMobOf<AgeableWaterCreature>);
    map.emplace("minecraft:nautilus", &makeMobOf<AgeableWaterCreature>);
    map.emplace("minecraft:squid", &makeMobOf<AgeableWaterCreature>);
    map.emplace("minecraft:cod", &makeMobOf<WaterAnimal>);
    map.emplace("minecraft:guardian", &makeMobOf<WaterAnimal>);
    map.emplace("minecraft:pufferfish", &makeMobOf<WaterAnimal>);
    map.emplace("minecraft:salmon", &makeMobOf<WaterAnimal>);
    map.emplace("minecraft:tropical_fish", &makeMobOf<WaterAnimal>);
    map.emplace("minecraft:hoglin", &makeMobOf<AgeableMob>);
    map.emplace("minecraft:zombie_horse", &makeMobOf<AgeableMob>);
    map.emplace("minecraft:blaze", &makeMobOf<Monster>);
    map.emplace("minecraft:bogged", &makeMobOf<Monster>);
    map.emplace("minecraft:creeper", &makeMobOf<Monster>);
    map.emplace("minecraft:enderman", &makeMobOf<Monster>);
    map.emplace("minecraft:parched", &makeMobOf<Monster>);
    map.emplace("minecraft:pillager", &makeMobOf<Monster>);
    map.emplace("minecraft:skeleton", &makeMobOf<Monster>);
    map.emplace("minecraft:stray", &makeMobOf<Monster>);
    map.emplace("minecraft:witch", &makeMobOf<Monster>);
    map.emplace("minecraft:wither_skeleton", &makeMobOf<Monster>);
    map.emplace("minecraft:bat", &makeMobOf<Mob>);
    map.emplace("minecraft:ghast", &makeMobOf<Mob>);
    map.emplace("minecraft:phantom", &makeMobOf<Mob>);
    return map;
  }();
  return index;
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
  (void)pose;
  return type().dimensions().scale(
      static_cast<float>(attributes_.getValue(AttributeId::Scale)));
}

EntityDimensions Mob::resolveBabyDimensions() const {
  const EntityDimensions base = type().dimensions();
  const EntityDimensions dims =
      mobSpec_ ? mobSpec_->babyDimensions.resolve(base) : base.scale(0.5f);
  return dims.scale(
      static_cast<float>(attributes_.getValue(AttributeId::Scale)));
}

void Mob::snapToMob(Mob &mob, double x, double y, double z, float yaw) {
  mob.setPos(x, y, z);
  mob.yaw = yaw;
  mob.pitch = 0.0f;
  mob.oldYaw = yaw;
  mob.oldPitch = 0.0f;
  mob.setYHeadRot(yaw);
}

void Mob::setAge(int newAge) { age = newAge; }

void Mob::setBaby(bool baby) { setAge(baby ? kBabyStartAge : 0); }

void Mob::setSize(int newSize, bool updateHealth) {
  (void)updateHealth;
  size = std::clamp(newSize, 1, 127);
}

void Mob::tick(World &world) {
  // LivingEntity::tick -> baseTick + aiStep；aiStep 在 isEffectiveAi() 为真时调用
  // serverAiStep（对应 Mob.serverAiStep 里的 noActionTime++ 与 AI 推进）。
  LivingEntity::tick(world);
  // TODO(S-5): 控制标志（jumping / dismount / 攀爬）依赖 MoveControl 与 GoalSelector，
  // 本阶段没有 AI，因此没有可更新的标志；重力/碰撞/流体/伤害仍由 LivingEntity 推进。
}

void Mob::serverAiStep(World &world) {
  ++noActionTime;
  // TODO(S-5): sensing / targetSelector / goalSelector / navigation / moveControl /
  // lookControl / jumpControl 与逐品种 customServerAiStep 均未实现。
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
  // 拴绳只保存布尔标记：S-1 没有绳的物理连接，保存一个假的行位置只会丢失真实语义。
  if (leashed)
    addTag(compound, "Leashed", intTag(1, 1));
}

void Mob::readAdditionalSaveData(const nbt::Tag &compound) {
  using namespace entity_nbt;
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
  return !(mobSpec_ != nullptr && mobSpec_->neverDespawns());
}

bool Mob::checkSpawnRules(World &world, EntitySpawnReason reason) const {
  (void)world;
  (void)reason;
  return true;
}

bool Mob::checkSpawnObstruction(World &world) const {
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
  noActionTime = 0;
}

SpawnGroupData Mob::finalizeSpawn(Random &random, float specialMultiplier,
                                  SpawnGroupData groupData,
                                  EntitySpawnReason reason) {
  (void)specialMultiplier;
  setSpawnReason(reason);
  AttributeInstance &followRange = attributes().ensure(AttributeId::FollowRange);
  if (!followRange.hasModifier(kRandomSpawnBonusId)) {
    const double triangle =
        (random.nextDouble() - random.nextDouble()) * 0.11485000000000001;
    followRange.addPermanentModifier(AttributeModifier{
        std::string(kRandomSpawnBonusId), triangle,
        AttributeOp::AddMultipliedBase, true});
  }
  setLeftHanded(random.nextFloat() < 0.05f);
  return groupData;
}

SpawnGroupData Mob::finalizeSpawn(World &world, SpawnGroupData groupData,
                                  EntitySpawnReason reason) {
  // TODO(S-5): 原版传 level.getCurrentDifficultyAt(blockPosition())；
  // 本仓库的 DifficultyInstance 只保留基础难度 * 0.75（见 engine_types.hpp）。
  const Pos here{static_cast<int>(std::floor(position.x)),
                 static_cast<int>(std::floor(position.y)),
                 static_cast<int>(std::floor(position.z))};
  const float specialMultiplier =
      world.currentDifficultyAt(here).getSpecialMultiplier();
  return finalizeSpawn(world.random, specialMultiplier, groupData, reason);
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
    std::cerr << "redstone: createMob rejected non-mob or unsupported type: "
              << canonicalName(std::string(typeId)) << '\n';
    return nullptr;
  }
  const auto &factories = mobClassFactoryIndex();
  if (const auto it = factories.find(spec->id); it != factories.end())
    return it->second(spec->id);
  if (spec->isAgeable())
    return std::make_shared<Animal>(spec->id);
  return std::make_shared<PathfinderMob>(spec->id);
}

} // namespace redstone
