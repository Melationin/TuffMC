#include "redstone/world/entity/mob.hpp"

#include "redstone/world/level/engine.hpp"
#include "redstone/core/shapes.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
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

bool inList(const std::vector<std::string_view> &list, std::string_view id) {
  return std::find(list.begin(), list.end(), id) != list.end();
}

/// 26.1 走 AgeableMob.finalizeSpawn 的支持类型（S-5 只覆盖 supportedMobTypeIds 内）。
const std::vector<std::string_view> &ageableMobTypes() {
  static const std::vector<std::string_view> kTypes = {
      "minecraft:armadillo",    "minecraft:axolotl",
      "minecraft:camel",        "minecraft:cat",
      "minecraft:chicken",      "minecraft:cow",
      "minecraft:donkey",       "minecraft:fox",
      "minecraft:frog",         "minecraft:goat",
      "minecraft:hoglin",       "minecraft:horse",
      "minecraft:llama",        "minecraft:mooshroom",
      "minecraft:ocelot",       "minecraft:panda",
      "minecraft:parrot",       "minecraft:pig",
      "minecraft:polar_bear",   "minecraft:rabbit",
      "minecraft:sheep",        "minecraft:strider",
      "minecraft:trader_llama", "minecraft:turtle",
      "minecraft:wolf",         "minecraft:zombie_horse",
  };
  return kTypes;
}

/// 26.1 走 Zombie.finalizeSpawn 的支持类型（Drowned / Husk / ZombieVillager 覆写后
/// 仍先调用 Zombie.finalizeSpawn，因此共享幼体与鸡骑士逻辑）。
const std::vector<std::string_view> &zombieFamilyTypes() {
  static const std::vector<std::string_view> kTypes = {
      "minecraft:zombie", "minecraft:drowned", "minecraft:husk",
      "minecraft:zombie_villager"};
  return kTypes;
}

/// 幼体碰撞箱。26.1 的默认实现是 EntityType.getDimensions().scale(getAgeScale())，
/// getAgeScale() 对幼体返回 0.5；部分品种覆写为固定值（逐条列在下面）。
EntityDimensions babyDimensionsFor(std::string_view id,
                                   const EntityDimensions &base) {
  if (id == "minecraft:axolotl")
    return EntityDimensions{0.5f, 0.25f, 0.2f, false};
  if (id == "minecraft:chicken")
    return EntityDimensions{0.3f, 0.4f, 0.28f, false};
  if (id == "minecraft:cow" || id == "minecraft:mooshroom")
    return base.scale(0.5f).withEyeHeight(0.665f);
  if (id == "minecraft:fox")
    return base.scale(0.6f).withEyeHeight(0.2975f);
  if (id == "minecraft:horse" || id == "minecraft:donkey" ||
      id == "minecraft:zombie_horse")
    return base.scale(0.7f);
  if (id == "minecraft:llama" || id == "minecraft:trader_llama" ||
      id == "minecraft:panda")
    return base.scale(0.5f);
  if (id == "minecraft:rabbit")
    return EntityDimensions{0.24f, 0.4f, 0.39f, false};
  if (id == "minecraft:turtle")
    return base.scale(0.3f);
  if (id == "minecraft:zombie" || id == "minecraft:drowned" ||
      id == "minecraft:husk" || id == "minecraft:zombie_villager")
    return EntityDimensions{0.49f, 0.99f, 0.775f, false};
  // 其余 Animal 未覆写 getDefaultDimensions，由 LivingEntity.getAgeScale() 统一 *0.5。
  // TODO(S-5): 逐品种核对 Sheep/Pig/Goat/Frog 等是否另有覆写；当前默认 0.5 与
  // LivingEntity.getDefaultDimensions 的通用实现一致。
  return base.scale(0.5f);
}

bool isSlimeType(std::string_view id) {
  return id == "minecraft:slime" || id == "minecraft:magma_cube";
}

bool hasSlot16BabyData(std::string_view id) {
  // AgeableMob (incl. Animal, AbstractVillager, AgeableWaterCreature,
  // AbstractNautilus, Strider, Hoglin, Turtle, Tadpole, etc.) + Zombie family.
  // Piglin extends AbstractPiglin so its DATA_BABY_ID is slot 17 (slot 16 is
  // DATA_IMMUNE_TO_ZOMBIFICATION).
  return isAgeableMobType(id) || isZombieFamilyMobType(id) ||
         id == "minecraft:zombified_piglin" ||
         id == "minecraft:dolphin" || id == "minecraft:squid" ||
         id == "minecraft:glow_squid" || id == "minecraft:nautilus" ||
         id == "minecraft:zombie_nautilus" ||
         id == "minecraft:wandering_trader" ||
         id == "minecraft:villager" || id == "minecraft:bee" ||
         id == "minecraft:mule" || id == "minecraft:sniffer" ||
         id == "minecraft:tadpole" || id == "minecraft:skeleton_horse" ||
         id == "minecraft:happy_ghast" || id == "minecraft:camel_husk";
}

struct SpeciesDefaultAttributes {
  double maxHealth = 20.0;
  double movementSpeed = 0.7;
  double followRange = 16.0;
  double attackDamage = 2.0;
  double armor = 0.0;
  double stepHeight = 0.6;
};

SpeciesDefaultAttributes defaultAttributesFor(std::string_view id) {
  // Matches 26.1 DefaultAttributes.java / each entity's createAttributes().
  if (id == "minecraft:allay")
    return {20.0, 0.1, 16.0, 2.0, 0.0, 0.6};
  if (id == "minecraft:armadillo")
    return {12.0, 0.14, 16.0, 2.0, 0.0, 0.6};
  if (id == "minecraft:axolotl")
    return {14.0, 1.0, 16.0, 2.0, 0.0, 1.0};
  if (id == "minecraft:bat")
    return {6.0, 0.7, 16.0, 2.0, 0.0, 0.6};
  if (id == "minecraft:bee")
    return {10.0, 0.3, 16.0, 2.0, 0.0, 0.6};
  if (id == "minecraft:blaze")
    return {20.0, 0.23, 48.0, 6.0, 0.0, 0.6};
  if (id == "minecraft:bogged" || id == "minecraft:parched")
    return {16.0, 0.25, 16.0, 2.0, 0.0, 0.6};
  if (id == "minecraft:breeze")
    return {30.0, 0.63, 24.0, 3.0, 0.0, 0.6};
  if (id == "minecraft:camel" || id == "minecraft:camel_husk")
    return {32.0, 0.09, 16.0, 2.0, 0.0, 1.5};
  if (id == "minecraft:cat" || id == "minecraft:ocelot")
    return {10.0, 0.3, 16.0, 3.0, 0.0, 0.6};
  if (id == "minecraft:cave_spider")
    return {12.0, 0.3, 16.0, 2.0, 0.0, 0.6};
  if (id == "minecraft:chicken")
    return {4.0, 0.25, 16.0, 2.0, 0.0, 0.6};
  if (id == "minecraft:cod" || id == "minecraft:salmon" ||
      id == "minecraft:tropical_fish" || id == "minecraft:pufferfish")
    return {3.0, 0.7, 16.0, 2.0, 0.0, 0.6};
  if (id == "minecraft:cow" || id == "minecraft:mooshroom")
    return {10.0, 0.2, 16.0, 2.0, 0.0, 0.6};
  if (id == "minecraft:creaking")
    return {1.0, 0.4, 32.0, 3.0, 0.0, 1.0625};
  if (id == "minecraft:creeper")
    return {20.0, 0.25, 16.0, 2.0, 0.0, 0.6};
  if (id == "minecraft:dolphin")
    return {10.0, 1.2, 16.0, 3.0, 0.0, 0.6};
  if (id == "minecraft:donkey" || id == "minecraft:mule" ||
      id == "minecraft:llama" || id == "minecraft:trader_llama")
    return {53.0, 0.175, 16.0, 2.0, 0.0, 1.0};
  if (id == "minecraft:drowned")
    return {20.0, 0.23, 35.0, 3.0, 2.0, 1.0};
  if (id == "minecraft:elder_guardian")
    return {80.0, 0.3, 16.0, 8.0, 0.0, 0.6};
  if (id == "minecraft:ender_dragon")
    return {200.0, 0.7, 16.0, 2.0, 0.0, 0.6};
  if (id == "minecraft:enderman")
    return {40.0, 0.3, 64.0, 7.0, 0.0, 1.0};
  if (id == "minecraft:endermite")
    return {8.0, 0.25, 16.0, 2.0, 0.0, 0.6};
  if (id == "minecraft:evoker")
    return {24.0, 0.5, 12.0, 2.0, 0.0, 0.6};
  if (id == "minecraft:fox")
    return {10.0, 0.3, 32.0, 2.0, 0.0, 0.6};
  if (id == "minecraft:frog")
    return {10.0, 1.0, 16.0, 10.0, 0.0, 1.0};
  if (id == "minecraft:ghast")
    return {10.0, 0.7, 100.0, 2.0, 0.0, 0.6};
  if (id == "minecraft:happy_ghast")
    return {20.0, 0.05, 16.0, 2.0, 0.0, 0.6};
  if (id == "minecraft:giant")
    return {100.0, 0.5, 16.0, 50.0, 0.0, 0.6};
  if (id == "minecraft:glow_squid" || id == "minecraft:squid")
    return {10.0, 0.7, 16.0, 2.0, 0.0, 0.6};
  if (id == "minecraft:goat")
    return {10.0, 0.2, 16.0, 2.0, 0.0, 0.6};
  if (id == "minecraft:guardian")
    return {30.0, 0.5, 16.0, 6.0, 0.0, 0.6};
  if (id == "minecraft:hoglin" || id == "minecraft:zoglin")
    return {40.0, 0.3, 16.0, 6.0, 0.0, 0.6};
  if (id == "minecraft:horse")
    return {53.0, 0.225, 16.0, 2.0, 0.0, 1.0};
  if (id == "minecraft:husk" || id == "minecraft:zombie" ||
      id == "minecraft:zombie_villager")
    return {20.0, 0.23, 35.0, 3.0, 2.0, 0.6};
  if (id == "minecraft:illusioner")
    return {32.0, 0.5, 18.0, 2.0, 0.0, 0.6};
  if (id == "minecraft:iron_golem")
    return {100.0, 0.25, 16.0, 15.0, 0.0, 1.0};
  if (id == "minecraft:magma_cube")
    return {1.0, 0.3, 16.0, 1.0, 3.0, 0.6};
  if (id == "minecraft:mooshroom")
    return {10.0, 0.2, 16.0, 2.0, 0.0, 0.6};
  if (id == "minecraft:nautilus")
    return {15.0, 1.0, 16.0, 3.0, 0.0, 0.6};
  if (id == "minecraft:zombie_nautilus")
    return {15.0, 1.1, 16.0, 3.0, 0.0, 0.6};
  if (id == "minecraft:panda")
    return {20.0, 0.15, 16.0, 6.0, 0.0, 0.6};
  if (id == "minecraft:parrot")
    return {6.0, 0.2, 16.0, 3.0, 0.0, 0.6};
  if (id == "minecraft:phantom")
    return {20.0, 0.7, 16.0, 2.0, 0.0, 0.6};
  if (id == "minecraft:pig")
    return {10.0, 0.25, 16.0, 2.0, 0.0, 0.6};
  if (id == "minecraft:piglin")
    return {16.0, 0.35, 16.0, 5.0, 0.0, 0.6};
  if (id == "minecraft:piglin_brute")
    return {50.0, 0.35, 12.0, 7.0, 0.0, 0.6};
  if (id == "minecraft:pillager")
    return {24.0, 0.35, 32.0, 5.0, 0.0, 0.6};
  if (id == "minecraft:polar_bear")
    return {30.0, 0.25, 20.0, 6.0, 0.0, 0.6};
  if (id == "minecraft:rabbit")
    return {3.0, 0.3, 16.0, 3.0, 0.0, 0.6};
  if (id == "minecraft:ravager")
    return {100.0, 0.3, 32.0, 12.0, 0.0, 1.0};
  if (id == "minecraft:sheep")
    return {8.0, 0.23, 16.0, 2.0, 0.0, 0.6};
  if (id == "minecraft:shulker")
    return {30.0, 0.7, 16.0, 2.0, 0.0, 0.6};
  if (id == "minecraft:silverfish")
    return {8.0, 0.25, 16.0, 1.0, 0.0, 0.6};
  if (id == "minecraft:skeleton" || id == "minecraft:stray" ||
      id == "minecraft:wither_skeleton")
    return {20.0, 0.25, 16.0, 2.0, 0.0, 0.6};
  if (id == "minecraft:skeleton_horse")
    return {15.0, 0.2, 16.0, 2.0, 0.0, 1.0};
  if (id == "minecraft:slime")
    return {1.0, 0.3, 16.0, 1.0, 0.0, 0.6};
  if (id == "minecraft:sniffer")
    return {14.0, 0.1, 16.0, 2.0, 0.0, 0.6};
  if (id == "minecraft:snow_golem")
    return {4.0, 0.2, 16.0, 2.0, 0.0, 0.6};
  if (id == "minecraft:spider")
    return {16.0, 0.3, 16.0, 2.0, 0.0, 0.6};
  if (id == "minecraft:strider")
    return {20.0, 0.175, 16.0, 2.0, 0.0, 0.6};
  if (id == "minecraft:tadpole")
    return {6.0, 1.0, 16.0, 2.0, 0.0, 0.6};
  if (id == "minecraft:turtle")
    return {30.0, 0.25, 16.0, 2.0, 0.0, 1.0};
  if (id == "minecraft:vex")
    return {14.0, 0.7, 16.0, 4.0, 0.0, 0.6};
  if (id == "minecraft:villager")
    return {20.0, 0.5, 16.0, 2.0, 0.0, 0.6};
  if (id == "minecraft:vindicator")
    return {24.0, 0.35, 12.0, 5.0, 0.0, 0.6};
  if (id == "minecraft:wandering_trader")
    return {20.0, 0.7, 16.0, 2.0, 0.0, 0.6};
  if (id == "minecraft:warden")
    return {500.0, 0.3, 24.0, 30.0, 0.0, 0.6};
  if (id == "minecraft:witch")
    return {26.0, 0.25, 16.0, 2.0, 0.0, 0.6};
  if (id == "minecraft:wither")
    return {300.0, 0.6, 40.0, 2.0, 4.0, 0.6};
  if (id == "minecraft:wolf")
    return {8.0, 0.3, 16.0, 4.0, 0.0, 0.6};
  if (id == "minecraft:zombie_horse")
    return {25.0, 0.225, 16.0, 2.0, 0.0, 1.0};
  if (id == "minecraft:zombified_piglin")
    return {20.0, 0.23, 35.0, 5.0, 2.0, 0.6};
  return {};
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

} // namespace

// 来源：assets/worldgen26_1 的群系 spawners 与结构 spawn_overrides.*.spawns
// 中出现的全部生物类型（55 条），加上 S-5 CustomSpawner 生成但不在刷怪表里的
// phantom / trader_llama / wandering_trader（共 58 条）。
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
      "minecraft:phantom",         "minecraft:pig",
      "minecraft:piglin",          "minecraft:pillager",
      "minecraft:polar_bear",      "minecraft:pufferfish",
      "minecraft:rabbit",          "minecraft:salmon",
      "minecraft:sheep",           "minecraft:skeleton",
      "minecraft:slime",           "minecraft:spider",
      "minecraft:squid",           "minecraft:stray",
      "minecraft:strider",         "minecraft:trader_llama",
      "minecraft:tropical_fish",   "minecraft:turtle",
      "minecraft:wandering_trader", "minecraft:witch",
      "minecraft:wither_skeleton", "minecraft:wolf",
      "minecraft:zombie",          "minecraft:zombie_horse",
      "minecraft:zombie_villager", "minecraft:zombified_piglin",
  };
  return kTypes;
}

bool isSupportedMobType(std::string_view typeId) {
  const std::string normalized = canonicalName(std::string(typeId));
  return inList(supportedMobTypeIds(), normalized);
}

bool isAgeableMobType(std::string_view typeId) {
  const std::string normalized = canonicalName(std::string(typeId));
  return inList(ageableMobTypes(), normalized);
}

bool isZombieFamilyMobType(std::string_view typeId) {
  const std::string normalized = canonicalName(std::string(typeId));
  return inList(zombieFamilyTypes(), normalized);
}

Mob::Mob(std::string_view typeId) : LivingEntity(typeId) {
  entityData_.define(kDataMobFlagsId, EntityDataSerializer::Byte,
                     std::int8_t{0});
  const std::string &id = typeName();
  if (isSlimeType(id)) {
    entityData_.define(kDataSizeId, EntityDataSerializer::Int, 1);
  } else if (id == "minecraft:piglin") {
    entityData_.define(kDataPiglinImmuneId, EntityDataSerializer::Boolean,
                       false);
    entityData_.define(kDataPiglinBabyId, EntityDataSerializer::Boolean, false);
  } else if (hasSlot16BabyData(id)) {
    entityData_.define(kDataBabyId, EntityDataSerializer::Boolean, false);
  }

  const SpeciesDefaultAttributes defaults = defaultAttributesFor(id);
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
  const std::string &id = typeName();
  // TODO: dolphin air-breathing AI
  return id == "minecraft:cod" || id == "minecraft:salmon" ||
         id == "minecraft:pufferfish" || id == "minecraft:tropical_fish" ||
         id == "minecraft:squid" || id == "minecraft:glow_squid" ||
         id == "minecraft:axolotl" || id == "minecraft:guardian" ||
         id == "minecraft:elder_guardian" || id == "minecraft:drowned" ||
         id == "minecraft:turtle" || id == "minecraft:dolphin" ||
         id == "minecraft:tadpole" || id == "minecraft:nautilus" ||
         id == "minecraft:zombie_nautilus";
}

bool Mob::isEffectiveAi() const { return LivingEntity::isEffectiveAi() && !noAi; }

EntityDimensions Mob::getDimensions(Pose pose) const {
  (void)pose; // 26.1 的 Mob 子类没有 Sleeping 之外的姿势差异（玩家除外）。
  EntityDimensions dims = type().dimensions();
  if (isSlimeType(typeName())) {
    // Slime.getDefaultDimensions: super.getDefaultDimensions(pose).scale(getSize())。
    dims = dims.scale(static_cast<float>(size));
  } else if (isBaby()) {
    dims = babyDimensionsFor(typeName(), dims);
  }
  // LivingEntity.getDimensions: .scale(getScale())，Scale 属性默认 1。
  return dims.scale(static_cast<float>(attributes_.getValue(AttributeId::Scale)));
}

void Mob::setAge(int newAge) {
  const bool wasBaby = isBaby();
  age = newAge;
  const bool nowBaby = isBaby();
  if (wasBaby != nowBaby)
    refreshDimensions();
  if (typeName() == "minecraft:piglin") {
    entityData_.set(kDataPiglinBabyId, nowBaby);
  } else if (!isSlimeType(typeName()) && hasSlot16BabyData(typeName())) {
    entityData_.set(kDataBabyId, nowBaby);
  }
}

void Mob::setBaby(bool baby) { setAge(baby ? kBabyStartAge : 0); }

void Mob::setSize(int newSize, bool updateHealth) {
  const int actual = std::clamp(newSize, 1, 127);
  size = actual;
  if (isSlimeType(typeName()))
    entityData_.set(kDataSizeId, actual);
  refreshDimensions();
  attributes_.setBaseValue(AttributeId::MaxHealth,
                           static_cast<double>(actual) * actual);
  attributes_.setBaseValue(AttributeId::MovementSpeed,
                           0.2 + 0.1 * static_cast<double>(actual));
  attributes_.setBaseValue(AttributeId::AttackDamage,
                           static_cast<double>(actual));
  if (typeName() == "minecraft:magma_cube")
    attributes_.setBaseValue(AttributeId::Armor, actual * 3.0);
  if (updateHealth)
    setHealth(maxHealth());
}

void Mob::tick(World &world) {
  // 对应 WanderingTrader.tick 的 despawnDelay：只在该品种且计时为正时递减，
  // 归零后 discard（交易状态与 wander target 属于 AI，TODO(S-5)）。
  if (typeName() == "minecraft:wandering_trader" && despawnDelay > 0) {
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
  if (isSlimeType(typeName())) {
    entityData_.set(kDataSizeId, size);
  } else if (typeName() == "minecraft:piglin") {
    entityData_.set(kDataPiglinBabyId, isBaby());
  } else if (hasSlot16BabyData(typeName())) {
    entityData_.set(kDataBabyId, isBaby());
  }
}

bool Mob::requiresCustomPersistence() const {
  return isPassenger() || isLeashed();
}

bool Mob::removeWhenFarAway(double distSqr) const {
  (void)distSqr;
  const std::string &id = typeName();
  // Cat / Ocelot: 26.1 returns !isTame() && tickCount > 2400 (or !isTrusting()).
  if (id == "minecraft:cat" || id == "minecraft:ocelot")
    return !isPersistenceRequired() && tickCount > 2400;
  // Passive creatures, wandering trader (uses despawnDelay), golems & bosses.
  if (type().category == MobCategory::Creature)
    return false;
  if (id == "minecraft:wandering_trader" || id == "minecraft:iron_golem" ||
      id == "minecraft:snow_golem" || id == "minecraft:shulker" ||
      id == "minecraft:elder_guardian" || id == "minecraft:ender_dragon" ||
      id == "minecraft:wither" || id == "minecraft:warden" ||
      id == "minecraft:allay" || id == "minecraft:camel" ||
      id == "minecraft:sniffer" || id == "minecraft:armadillo" ||
      id == "minecraft:villager") {
    return false;
  }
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

namespace {

/// Mob.finalizeSpawn 的基类部分（Mob.java:1071-1083）：追随范围三角分布加成 +
/// 5% 左手。返回同一份组数据（原版返回 groupData）。
SpawnGroupData mobBaseFinalize(Mob &mob, Random &random, SpawnGroupData groupData,
                               EntitySpawnReason reason) {
  mob.setSpawnReason(reason);
  AttributeInstance &followRange = mob.attributes().ensure(AttributeId::FollowRange);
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

SpawnGroupData Mob::finalizeSpawn(Random &random, float specialMultiplier,
                                  SpawnGroupData groupData,
                                  EntitySpawnReason reason) {
  const std::string &id = typeName();
  if (isSlimeType(id)) {
    // Slime.finalizeSpawn（Slime.java:325-337）。
    int sizeScale = random.nextInt(3);
    if (sizeScale < 2 && random.nextFloat() < 0.5f * specialMultiplier)
      ++sizeScale;
    setSize(1 << sizeScale, true);
    return mobBaseFinalize(*this, random, groupData, reason);
  }
  if (isZombieFamilyMobType(id)) {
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
  if (id == "minecraft:spider") {
    // Spider.finalizeSpawn（Spider.java:146-175）：super（Mob），再骷髅骑士、
    // 然后是 SpiderEffectsGroupData。骷髅骑士需要 World（World 重载里处理）；
    // HARD + 10%*special 的随机药水效果属于 TODO(S-5)（无 MobEffect 注册表接线）。
    // 这里显式不消耗随机数，与源码的差异记录在 docs S-5。
    return mobBaseFinalize(*this, random, groupData, reason);
  }
  if (isAgeableMobType(id)) {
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
  const std::string &id = typeName();
  if (id == "minecraft:spider") {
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
  } else if (isZombieFamilyMobType(id) && result.isBaby &&
             result.canSpawnJockey) {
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
