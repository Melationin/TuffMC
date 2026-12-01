#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/mob/bee.hpp"
#include "tuff/world/entity/ai/navigation/ground_path_navigation.hpp"
#include "world/entity/entity_nbt_helpers.hpp"

#include "tuff/core/hash.hpp"
#include "tuff/core/shapes.hpp"
#include "tuff/world/item/enchantment.hpp"
#include "tuff/world/level/world.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <numbers>
#include <set>
#include <string>
#include <string_view>

namespace tuff {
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
    makeMobSpec("minecraft:allay", kSup | kNoDesp, {20.0, 0.1, 16.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:armadillo", kAge | kNoDesp, {12.0, 0.14, 16.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:axolotl", kAge | kWater, {14.0, 1.0, 16.0, 2.0, 0.0, 1.0}, 4, 1.0f, {0.5f, 0.5f, 0.25f, 0.2f}),
    makeMobSpec("minecraft:bat", kSup, {6.0, 0.7, 16.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:bee", kAge, {10.0, 0.3, 16.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:blaze", kSup, {20.0, 0.23, 48.0, 6.0, 0.0, 0.6}),
    makeMobSpec("minecraft:bogged", kSup, {16.0, 0.25, 16.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:breeze", kSup, {30.0, 0.63, 24.0, 3.0, 0.0, 0.6}),
    makeMobSpec("minecraft:camel", kAge | kNoDesp, {32.0, 0.09, 16.0, 2.0, 0.0, 1.5}),
    makeMobSpec("minecraft:camel_husk", kSup | kBaby16, {32.0, 0.09, 16.0, 2.0, 0.0, 1.5}),
    makeMobSpec("minecraft:cat", kAge | F::CatOrOcelot, {10.0, 0.3, 16.0, 3.0, 0.0, 0.6}),
    makeMobSpec("minecraft:cave_spider", kSup, {12.0, 0.3, 16.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:chicken", kAge, {4.0, 0.25, 16.0, 2.0, 0.0, 0.6}, 4, 1.0f, {0.5f, 0.3f, 0.4f, 0.28f}),
    makeMobSpec("minecraft:cod", kSup | kWater, {3.0, 0.7, 16.0, 2.0, 0.0, 0.6}, 8),
    makeMobSpec("minecraft:cow", kAge, {10.0, 0.2, 16.0, 2.0, 0.0, 0.6}, 4, 1.0f, kCowBabyDims),
    makeMobSpec("minecraft:creaking", kSup, {1.0, 0.4, 32.0, 3.0, 0.0, 1.0625}),
    makeMobSpec("minecraft:creeper", kSup, {20.0, 0.25, 16.0, 2.0, 0.0, 0.6}),
    // TODO: dolphin air-breathing AI
    makeMobSpec("minecraft:dolphin", kSup | kBaby16 | kWater, {10.0, 1.2, 16.0, 3.0, 0.0, 0.6}),
    makeMobSpec("minecraft:donkey", kAge, {53.0, 0.175, 16.0, 2.0, 0.0, 1.0}, 6, 1.0f, kHorseBabyDims),
    makeMobSpec("minecraft:drowned", kZom | kWater, {20.0, 0.23, 35.0, 3.0, 2.0, 1.0}, 4, 1.0f, kZombieBabyDims),
    makeMobSpec("minecraft:elder_guardian", kSup | kWater | kNoDesp, {80.0, 0.3, 16.0, 8.0, 0.0, 0.6}),
    makeMobSpec("minecraft:ender_dragon", kSup | kNoDesp, {200.0, 0.7, 16.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:enderman", kSup, {40.0, 0.3, 64.0, 7.0, 0.0, 1.0}),
    makeMobSpec("minecraft:endermite", kSup, {8.0, 0.25, 16.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:evoker", kSup, {24.0, 0.5, 12.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:fox", kAge, {10.0, 0.3, 32.0, 2.0, 0.0, 0.6}, 4, 1.0f, {0.6f, 0.0f, 0.0f, 0.2975f}),
    makeMobSpec("minecraft:frog", kAge, {10.0, 1.0, 16.0, 10.0, 0.0, 1.0}),
    makeMobSpec("minecraft:ghast", kSup, {10.0, 0.7, 100.0, 2.0, 0.0, 0.6}, 1),
    makeMobSpec("minecraft:giant", kSup, {100.0, 0.5, 16.0, 50.0, 0.0, 0.6}),
    makeMobSpec("minecraft:glow_squid", kSup | kBaby16 | kWater, {10.0, 0.7, 16.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:goat", kAge, {10.0, 0.2, 16.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:guardian", kSup | kWater, {30.0, 0.5, 16.0, 6.0, 0.0, 0.6}),
    makeMobSpec("minecraft:happy_ghast", kAge, {20.0, 0.05, 16.0, 2.0, 0.0, 0.6}, 1),
    makeMobSpec("minecraft:hoglin", kAge, {40.0, 0.3, 16.0, 6.0, 0.0, 0.6}),
    makeMobSpec("minecraft:horse", kAge, {53.0, 0.225, 16.0, 2.0, 0.0, 1.0}, 6, 1.0f, kHorseBabyDims),
    makeMobSpec("minecraft:husk", kZom, {20.0, 0.23, 35.0, 3.0, 2.0, 0.6}, 4, 1.0f, kZombieBabyDims),
    makeMobSpec("minecraft:illusioner", kSup, {32.0, 0.5, 18.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:iron_golem", kSup | kNoDesp, {100.0, 0.25, 16.0, 15.0, 0.0, 1.0}),
    makeMobSpec("minecraft:llama", kAge, {53.0, 0.175, 16.0, 2.0, 0.0, 1.0}, 6),
    makeMobSpec("minecraft:magma_cube", kSup | F::SlimeFamily | F::MagmaCube, {1.0, 0.3, 16.0, 1.0, 3.0, 0.6}, 4, 4.0f),
    makeMobSpec("minecraft:mooshroom", kAge, {10.0, 0.2, 16.0, 2.0, 0.0, 0.6}, 4, 1.0f, kCowBabyDims),
    makeMobSpec("minecraft:mule", kAge, {53.0, 0.175, 16.0, 2.0, 0.0, 1.0}),
    makeMobSpec("minecraft:nautilus", kSup | kBaby16 | kWater, {15.0, 1.0, 16.0, 3.0, 0.0, 0.6}),
    makeMobSpec("minecraft:ocelot", kAge | F::CatOrOcelot, {10.0, 0.3, 16.0, 3.0, 0.0, 0.6}),
    makeMobSpec("minecraft:panda", kAge, {20.0, 0.15, 16.0, 6.0, 0.0, 0.6}),
    makeMobSpec("minecraft:parched", kSup, {16.0, 0.25, 16.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:parrot", kAge, {6.0, 0.2, 16.0, 3.0, 0.0, 0.6}),
    makeMobSpec("minecraft:phantom", kSup, {20.0, 0.7, 16.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:pig", kAge, {10.0, 0.25, 16.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:piglin", kSup | F::Piglin, {16.0, 0.35, 16.0, 5.0, 0.0, 0.6}),
    makeMobSpec("minecraft:piglin_brute", kSup, {50.0, 0.35, 12.0, 7.0, 0.0, 0.6}),
    makeMobSpec("minecraft:pillager", kSup, {24.0, 0.35, 32.0, 5.0, 0.0, 0.6}, 1),
    makeMobSpec("minecraft:polar_bear", kAge, {30.0, 0.25, 20.0, 6.0, 0.0, 0.6}),
    makeMobSpec("minecraft:pufferfish", kSup | kWater, {3.0, 0.7, 16.0, 2.0, 0.0, 0.6}, 8),
    makeMobSpec("minecraft:rabbit", kAge, {3.0, 0.3, 16.0, 3.0, 0.0, 0.6}, 4, 1.0f, {0.5f, 0.24f, 0.4f, 0.39f}),
    makeMobSpec("minecraft:ravager", kSup, {100.0, 0.3, 32.0, 12.0, 0.0, 1.0}),
    makeMobSpec("minecraft:salmon", kSup | kWater, {3.0, 0.7, 16.0, 2.0, 0.0, 0.6}, 5),
    makeMobSpec("minecraft:sheep", kAge, {8.0, 0.23, 16.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:shulker", kSup | kNoDesp, {30.0, 0.7, 16.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:silverfish", kSup, {8.0, 0.25, 16.0, 1.0, 0.0, 0.6}),
    makeMobSpec("minecraft:skeleton", kSup, {20.0, 0.25, 16.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:skeleton_horse", kAge, {15.0, 0.2, 16.0, 2.0, 0.0, 1.0}),
    makeMobSpec("minecraft:slime", kSup | F::SlimeFamily, {1.0, 0.3, 16.0, 1.0, 0.0, 0.6}, 4, 4.0f),
    makeMobSpec("minecraft:sniffer", kAge | kNoDesp, {14.0, 0.1, 16.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:snow_golem", kSup | kNoDesp, {4.0, 0.2, 16.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:spider", kSup | F::Spider, {16.0, 0.3, 16.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:squid", kSup | kBaby16 | kWater, {10.0, 0.7, 16.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:stray", kSup, {20.0, 0.25, 16.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:strider", kAge, {20.0, 0.175, 16.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:tadpole", kSup | kBaby16 | kWater, {6.0, 1.0, 16.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:trader_llama", kAge, {53.0, 0.175, 16.0, 2.0, 0.0, 1.0}, 6),
    makeMobSpec("minecraft:tropical_fish", kSup | kWater, {3.0, 0.7, 16.0, 2.0, 0.0, 0.6}, 8),
    makeMobSpec("minecraft:turtle", kAge | kWater, {30.0, 0.25, 16.0, 2.0, 0.0, 1.0}, 4, 1.0f, {0.3f, 0.0f, 0.0f, -1.0f}),
    makeMobSpec("minecraft:vex", kSup, {14.0, 0.7, 16.0, 4.0, 0.0, 0.6}),
    makeMobSpec("minecraft:villager", kSup | kBaby16 | kNoDesp, {20.0, 0.5, 16.0, 2.0, 0.0, 0.6}, 4, 1.0f, {0.5f, 0.49f, 0.99f, 0.63f}),
    makeMobSpec("minecraft:vindicator", kSup, {24.0, 0.35, 12.0, 5.0, 0.0, 0.6}),
    makeMobSpec("minecraft:wandering_trader", kSup | kBaby16 | F::WanderingTrader | kNoDesp, {20.0, 0.7, 16.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:warden", kSup | kNoDesp, {500.0, 0.3, 24.0, 30.0, 0.0, 0.6}),
    makeMobSpec("minecraft:witch", kSup, {26.0, 0.25, 16.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:wither", kSup | kNoDesp, {300.0, 0.6, 40.0, 2.0, 4.0, 0.6}),
    makeMobSpec("minecraft:wither_skeleton", kSup, {20.0, 0.25, 16.0, 2.0, 0.0, 0.6}),
    makeMobSpec("minecraft:wolf", kAge, {8.0, 0.3, 16.0, 4.0, 0.0, 0.6}, 8),
    makeMobSpec("minecraft:zoglin", kSup | kBaby16, {40.0, 0.3, 16.0, 6.0, 0.0, 0.6}),
    makeMobSpec("minecraft:zombie", kZom, {20.0, 0.23, 35.0, 3.0, 2.0, 0.6}, 4, 1.0f, kZombieBabyDims),
    makeMobSpec("minecraft:zombie_horse", kAge, {25.0, 0.225, 16.0, 2.0, 0.0, 1.0}, 4, 1.0f, kHorseBabyDims),
    makeMobSpec("minecraft:zombie_nautilus", kSup | kBaby16 | kWater, {15.0, 1.1, 16.0, 3.0, 0.0, 0.6}),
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
    map.emplace("minecraft:drowned", &makeMobOf<Drowned>);
    map.emplace("minecraft:husk", &makeMobOf<Zombie>);
    map.emplace("minecraft:zombie_villager", &makeMobOf<ZombieVillager>);
    map.emplace("minecraft:villager", &makeMobOf<Villager>);
    map.emplace("minecraft:zombified_piglin", &makeMobOf<ZombifiedPiglin>);
    map.emplace("minecraft:spider", &makeMobOf<Spider>);
    map.emplace("minecraft:cave_spider", &makeMobOf<CaveSpider>);
    map.emplace("minecraft:piglin", &makeMobOf<Piglin>);
    map.emplace("minecraft:piglin_brute", &makeMobOf<PiglinBrute>);
    map.emplace("minecraft:wandering_trader", &makeMobOf<WanderingTrader>);
    map.emplace("minecraft:cat", &makeMobOf<Cat>);
    map.emplace("minecraft:ocelot", &makeMobOf<Ocelot>);
    map.emplace("minecraft:wolf", &makeMobOf<Wolf>);
    map.emplace("minecraft:rabbit", &makeMobOf<Rabbit>);
    map.emplace("minecraft:iron_golem", &makeMobOf<IronGolem>);
    map.emplace("minecraft:snow_golem", &makeMobOf<SnowGolem>);
    map.emplace("minecraft:chicken", &makeMobOf<Chicken>);
    map.emplace("minecraft:pig", &makeMobOf<Pig>);
    map.emplace("minecraft:cow", &makeMobOf<Cow>);
    map.emplace("minecraft:mooshroom", &makeMobOf<Cow>);
    map.emplace("minecraft:sheep", &makeMobOf<Sheep>);
    map.emplace("minecraft:strider", &makeMobOf<Strider>);
    map.emplace("minecraft:axolotl", &makeMobOf<AgeableWaterCreature>);
    map.emplace("minecraft:dolphin", &makeMobOf<AgeableWaterCreature>);
    map.emplace("minecraft:glow_squid", &makeMobOf<GlowSquid>);
    map.emplace("minecraft:nautilus", &makeMobOf<AgeableWaterCreature>);
    map.emplace("minecraft:squid", &makeMobOf<Squid>);
    map.emplace("minecraft:cod", &makeMobOf<Cod>);
    map.emplace("minecraft:guardian", &makeMobOf<Guardian>);
    map.emplace("minecraft:elder_guardian", &makeMobOf<ElderGuardian>);
    map.emplace("minecraft:pufferfish", &makeMobOf<Pufferfish>);
    map.emplace("minecraft:salmon", &makeMobOf<Salmon>);
    map.emplace("minecraft:tropical_fish", &makeMobOf<TropicalFish>);
    map.emplace("minecraft:hoglin", &makeMobOf<Hoglin>);
    map.emplace("minecraft:zombie_horse", &makeMobOf<AgeableMob>);
    map.emplace("minecraft:blaze", &makeMobOf<Blaze>);
    map.emplace("minecraft:bogged", &makeMobOf<Bogged>);
    map.emplace("minecraft:creeper", &makeMobOf<Creeper>);
    map.emplace("minecraft:enderman", &makeMobOf<Enderman>);
    map.emplace("minecraft:parched", &makeMobOf<Parched>);
    map.emplace("minecraft:pillager", &makeMobOf<Pillager>);
    map.emplace("minecraft:vindicator", &makeMobOf<Vindicator>);
    map.emplace("minecraft:evoker", &makeMobOf<Evoker>);
    map.emplace("minecraft:vex", &makeMobOf<Vex>);
    map.emplace("minecraft:illusioner", &makeMobOf<Illusioner>);
    map.emplace("minecraft:ravager", &makeMobOf<Ravager>);
    map.emplace("minecraft:skeleton", &makeMobOf<Skeleton>);
    map.emplace("minecraft:stray", &makeMobOf<Stray>);
    map.emplace("minecraft:witch", &makeMobOf<Witch>);
    map.emplace("minecraft:wither_skeleton", &makeMobOf<WitherSkeleton>);
    map.emplace("minecraft:endermite", &makeMobOf<Endermite>);
    map.emplace("minecraft:shulker", &makeMobOf<Shulker>);
    map.emplace("minecraft:wither", &makeMobOf<WitherBoss>);
    map.emplace("minecraft:warden", &makeMobOf<Warden>);
    map.emplace("minecraft:ender_dragon", &makeMobOf<EnderDragon>);
    map.emplace("minecraft:breeze", &makeMobOf<Breeze>);
    map.emplace("minecraft:creaking", &makeMobOf<Creaking>);
    map.emplace("minecraft:giant", &makeMobOf<Giant>);
    map.emplace("minecraft:silverfish", &makeMobOf<Silverfish>);
    map.emplace("minecraft:zoglin", &makeMobOf<Zoglin>);
    map.emplace("minecraft:bee", &makeMobOf<Bee>);
    map.emplace("minecraft:allay", &makeMobOf<Allay>);
    map.emplace("minecraft:sniffer", &makeMobOf<Sniffer>);
    map.emplace("minecraft:tadpole", &makeMobOf<Tadpole>);
    map.emplace("minecraft:mule", &makeMobOf<Mule>);
    map.emplace("minecraft:skeleton_horse", &makeMobOf<SkeletonHorse>);
    map.emplace("minecraft:happy_ghast", &makeMobOf<HappyGhast>);
    map.emplace("minecraft:camel_husk", &makeMobOf<CamelHusk>);
    map.emplace("minecraft:zombie_nautilus", &makeMobOf<ZombieNautilus>);
    map.emplace("minecraft:bat", &makeMobOf<Bat>);
    map.emplace("minecraft:ghast", &makeMobOf<Ghast>);
    map.emplace("minecraft:phantom", &makeMobOf<Phantom>);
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
  attributes_.ensure(AttributeId::AttackKnockback);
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

void Mob::onSyncedDataUpdated(std::uint8_t id) {
  LivingEntity::onSyncedDataUpdated(id);
  if (id == kDataMobFlagsId) {
    cachedMobFlags_ = entityData_.get<std::int8_t>(kDataMobFlagsId);
  }
}

bool Mob::canBreatheUnderwater() const {
  return mobSpec_ != nullptr && mobSpec_->breathesUnderwater();
}

float Mob::getLightLevelDependentMagicValue(const World &world) const {
  const Pos eyeBlock{static_cast<int>(std::floor(position.x)),
                     static_cast<int>(std::floor(eyePosition().y)),
                     static_cast<int>(std::floor(position.z))};
  const float v =
      static_cast<float>(world.maxLocalRawBrightness(eyeBlock)) / 15.0f;
  const float curvedV = v / (4.0f - 3.0f * v);
  return curvedV + world.dimension().ambientLight * (1.0f - curvedV);
}

bool Mob::isSunBurnTick(World &world) const {
  if (!world.dimension().hasSkyLight || world.dimension().hasFixedTime ||
      world.skyDarken >= 4) {
    return false;
  }
  const float br = getLightLevelDependentMagicValue(world);
  const Pos roundedPos{static_cast<int>(std::floor(position.x)),
                       static_cast<int>(std::floor(eyePosition().y)),
                       static_cast<int>(std::floor(position.z))};
  const bool isInNonBurnableBlock = isInWater() ||
                                    world.isRainingAt(blockPosition()) ||
                                    world.isRainingAt(roundedPos) ||
                                    isInPowderSnow || wasInPowderSnow;
  return br > 0.5f &&
         world.random.nextFloat() * 30.0f < (br - 0.4f) * 2.0f &&
         !isInNonBurnableBlock && world.canSeeSky(roundedPos);
}

void Mob::burnUndeadIfSunBurn(World &world) {
  if (!isAlive() || !isSunBurnTick(world))
    return;
  ItemStack sunBlocker = getItemBySlot(EquipmentSlot::Head);
  if (!sunBlocker.empty()) {
    if (sunBlocker.isDamageableItem()) {
      const int dmg = world.random.nextInt(2);
      if (dmg > 0) {
        sunBlocker.hurtAndBreak(dmg, false, &world.random);
      }
      setItemSlot(EquipmentSlot::Head, std::move(sunBlocker));
    }
  } else {
    igniteForSeconds(8.0f);
  }
}

bool Mob::canSerialize() const {
  return mobSpec_ != nullptr && mobSpec_->isSupported();
}

bool Mob::isEffectiveAi() const {
  return LivingEntity::isEffectiveAi() && !isNoAi();
}

EntityDimensions Mob::getDimensions(Pose pose) const {
  if (pose == Pose::Sleeping) {
    return EntityDimensions{0.2f, 0.2f, 0.2f, true};
  }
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

void Mob::ensureAiInitialized() {
  if (aiInitialized_)
    return;
  aiInitialized_ = true;
  navigation_ = createNavigation();
  moveControl_ = createMoveControl();
  lookControl_ = createLookControl();
  jumpControl_ = createJumpControl();
  bodyRotationControl_ = createBodyControl();
  sensing_ = std::make_unique<Sensing>(*this);
  registerGoals();
}

std::unique_ptr<PathNavigation> Mob::createNavigation() {
  return std::make_unique<GroundPathNavigation>(*this);
}

std::unique_ptr<MoveControl> Mob::createMoveControl() {
  return std::make_unique<MoveControl>(*this);
}

std::unique_ptr<LookControl> Mob::createLookControl() {
  return std::make_unique<LookControl>(*this);
}

std::unique_ptr<JumpControl> Mob::createJumpControl() {
  return std::make_unique<JumpControl>(*this);
}

std::unique_ptr<BodyRotationControl> Mob::createBodyControl() {
  return std::make_unique<BodyRotationControl>(*this);
}

void Mob::setSpeed(float value) noexcept {
  LivingEntity::setSpeed(value);
  zza = value;
}

void Mob::tick(World &world) {
  cachedDifficulty_ = world.difficulty;
  LivingEntity::tick(world);
  if (isAlive() && !isNoAi()) {
    ensureAiInitialized();
    bodyRotationControl_->clientTick();
  }
}

void Mob::serverAiStep(World &world) {
  ++noActionTime;
  cachedDifficulty_ = world.difficulty;
  ensureAiInitialized();
  sensing_->tick();
  const int idBasedTickCount = tickCount + id;
  if (idBasedTickCount % 2 != 0 && tickCount > 1) {
    targetSelector_.tickRunningGoals(world, false);
    goalSelector_.tickRunningGoals(world, false);
  } else {
    targetSelector_.tick(world);
    goalSelector_.tick(world);
  }
  navigation_->tick(world);
  customServerAiStep(world);
  moveControl_->tick(world);
  lookControl_->tick(world);
  jumpControl_->tick();
}

void Mob::syncDataFields() {
  LivingEntity::syncDataFields();
}

void Mob::addAdditionalSaveData(nbt::Tag &compound) const {
  using namespace entity_nbt;
  // 源码对照 `Mob.addAdditionalSaveData`（26.1 `Mob.java:373-395`）的已建模子集。
  LivingEntity::addAdditionalSaveData(compound);
  addTag(compound, "PersistenceRequired",
         intTag(1, persistenceRequired ? 1 : 0));
  addTag(compound, "NoAI", intTag(1, isNoAi() ? 1 : 0));
  addTag(compound, "LeftHanded", intTag(1, isLeftHanded() ? 1 : 0));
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
      "Age", "IsBaby", "Size", "DespawnDelay", "equipment", "sleeping_pos"};
  for (const auto &[name, value] : compound.asCompound()) {
    (void)value;
    if (!allowed.contains(name) && !isAllowedAdditionalSaveField(name)) {
      unsupported = true;
      error = "unsupported mob field: " + name;
      return false;
    }
  }
  if (const nbt::Tag *name = field(compound, "CustomName")) {
    if (!name->isString()) {
      unsupported = false;
      error = "mob CustomName must be TAG_String";
      return false;
    }
  }
  if (const nbt::Tag *eq = field(compound, "equipment")) {
    if (!eq->isCompound()) {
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

bool Mob::isSpawnUnobstructed(World &world) const {
  const Aabb box = boundingBox();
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

bool Mob::checkSpawnObstruction(World &world) const {
  return !world.containsAnyLiquid(boundingBox()) && isSpawnUnobstructed(world);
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

std::shared_ptr<LivingEntity>
Mob::asValidTarget(std::shared_ptr<LivingEntity> target) const {
  if (!target)
    return nullptr;
  if (const auto *player = dynamic_cast<const ServerPlayer *>(target.get())) {
    if (player->creative || player->spectator)
      return nullptr;
  }
  if (!canAttack(*target))
    return nullptr;
  return target;
}

std::shared_ptr<LivingEntity> Mob::getTarget() const {
  return asValidTarget(target_.lock());
}

void Mob::setTarget(std::shared_ptr<LivingEntity> target) {
  target_ = asValidTarget(std::move(target));
}

bool Mob::canAttack(World &world, const LivingEntity &target) const {
  if (target.typeName() == "minecraft:ghast")
    return false;
  return LivingEntity::canAttack(world, target);
}

bool Mob::canAttack(const LivingEntity &target) const {
  if (target.typeName() == "minecraft:ghast")
    return false;
  if (target.isPlayer() && cachedDifficulty_ == Difficulty::Peaceful)
    return false;
  return LivingEntity::canAttack(target);
}

bool Mob::doHurtTarget(World &world, Entity &target) {
  const ItemStack &weapon = getItemBySlot(EquipmentSlot::MainHand);
  const DamageSource damageSource =
      DamageSource::fromKind(DamageKind::MobAttack, this, this);
  const float baseDmg =
      static_cast<float>(attributeValue(AttributeId::AttackDamage));
  const float dmg =
      EnchantmentHelper::modifyDamage(weapon, target, damageSource, baseDmg);
  const bool wasHurt = target.hurtServer(world, damageSource, dmg);
  if (wasHurt) {
    const float baseKb =
        static_cast<float>(attributeValue(AttributeId::AttackKnockback));
    const float knockbackPower =
        EnchantmentHelper::modifyKnockback(weapon, baseKb);
    if (knockbackPower > 0.0f) {
      if (auto *livingTarget = dynamic_cast<LivingEntity *>(&target)) {
        const double rad = static_cast<double>(yaw) * (std::numbers::pi / 180.0);
        livingTarget->knockback(world,
                                static_cast<double>(knockbackPower) * 0.5,
                                std::sin(rad), -std::cos(rad));
      }
    }
  }
  return wasHurt;
}

Aabb Mob::getAttackBoundingBox(double horizontalExpansion) const {
  if (auto vehicle = getVehicle()) {
    const Aabb mountAabb = vehicle->boundingBox();
    const Aabb ownAabb = boundingBox();
    return Aabb{std::min(ownAabb.minX, mountAabb.minX),
                ownAabb.minY,
                std::min(ownAabb.minZ, mountAabb.minZ),
                std::max(ownAabb.maxX, mountAabb.maxX),
                ownAabb.maxY,
                std::max(ownAabb.maxZ, mountAabb.maxZ)}
        .inflate(horizontalExpansion, 0.0, horizontalExpansion);
  }
  return boundingBox().inflate(horizontalExpansion, 0.0, horizontalExpansion);
}

bool Mob::isWithinMeleeAttackRange(const Entity &target) const {
  static const double kDefaultAttackReach = std::sqrt(2.04) - 0.6;
  return getAttackBoundingBox(kDefaultAttackReach)
      .intersects(target.boundingBox());
}

void Mob::lookAt(const Entity &entity, float yMax, float xMax) {
  const double xd = entity.position.x - position.x;
  const double zd = entity.position.z - position.z;
  double yd = 0.0;
  if (entity.isLiving()) {
    yd = entity.eyePosition().y - eyePosition().y;
  } else {
    const Aabb bb = entity.boundingBox();
    yd = (bb.minY + bb.maxY) / 2.0 - eyePosition().y;
  }
  const double sd = std::sqrt(xd * xd + zd * zd);
  const float yRotD =
      static_cast<float>(std::atan2(zd, xd) * 180.0 / std::numbers::pi) -
      90.0f;
  const float xRotD =
      static_cast<float>(-(std::atan2(yd, sd) * 180.0 / std::numbers::pi));
  pitch = ai_control::rotateTowards(pitch, xRotD, xMax);
  yaw = ai_control::rotateTowards(yaw, yRotD, yMax);
}

int Mob::getComfortableFallDistance(float allowedDamage) const noexcept {
  return static_cast<int>(std::floor(allowedDamage + 3.0f));
}

int Mob::getMaxFallDistance() const {
  if (getTarget() == nullptr) {
    return getComfortableFallDistance(0.0f);
  }
  int sacrifice = static_cast<int>(health() - maxHealth() * 0.33f);
  sacrifice -= (3 - static_cast<int>(cachedDifficulty_)) * 4;
  if (sacrifice < 0) {
    sacrifice = 0;
  }
  return getComfortableFallDistance(static_cast<float>(sacrifice));
}

bool Mob::isWithinHome(Pos pos) const noexcept {
  if (homeRadius_ == -1)
    return true;
  const double dx = static_cast<double>(pos.x - homePosition_.x);
  const double dy = static_cast<double>(pos.y - homePosition_.y);
  const double dz = static_cast<double>(pos.z - homePosition_.z);
  return dx * dx + dy * dy + dz * dz <
         static_cast<double>(homeRadius_) * static_cast<double>(homeRadius_);
}

bool Mob::isWithinHome(Vec3 pos) const noexcept {
  if (homeRadius_ == -1)
    return true;
  const double dx = pos.x - (static_cast<double>(homePosition_.x) + 0.5);
  const double dy = pos.y - (static_cast<double>(homePosition_.y) + 0.5);
  const double dz = pos.z - (static_cast<double>(homePosition_.z) + 0.5);
  return dx * dx + dy * dy + dz * dz <
         static_cast<double>(homeRadius_) * static_cast<double>(homeRadius_);
}

std::shared_ptr<Mob> createMob(World &world, std::string_view typeId) {
  (void)world;
  return createMob(typeId);
}

std::shared_ptr<Mob> createMob(std::string_view typeId) {
  const MobTypeSpec *spec = findMobTypeSpec(typeId);
  if (spec == nullptr || !spec->isSupported()) {
    std::cerr << "tuff: createMob rejected non-mob or unsupported type: "
              << canonicalName(std::string(typeId)) << '\n';
    return nullptr;
  }
  std::shared_ptr<Mob> mob;
  const auto &factories = mobClassFactoryIndex();
  if (const auto it = factories.find(spec->id); it != factories.end()) {
    mob = it->second(spec->id);
  } else if (spec->isAgeable()) {
    mob = std::make_shared<Animal>(spec->id);
  } else {
    mob = std::make_shared<PathfinderMob>(spec->id);
  }
  if (mob)
    mob->ensureAiInitialized();
  return mob;
}

} // namespace tuff
