#ifdef TUFF_PLUGIN_LOADER
#include "mods/plugin_loader/bridge/action.hpp"
#endif
#include "tuff/world/entity/decoration/armor_stand.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/mob/bee.hpp"
#include "tuff/world/entity/mob/pathfinder_mob.hpp"
#include "tuff/world/entity/ai/navigation/ground_path_navigation.hpp"
#include "tuff/world/entity/vehicle/boat.hpp"
#include "world/entity/entity_nbt_helpers.hpp"

#include "tuff/core/hash.hpp"
#include "tuff/core/shapes.hpp"
#include "tuff/world/item/enchantment.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_observers.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <numbers>
#include <set>
#include <string>
#include <string_view>

namespace tuff {

Mob::~Mob() = default;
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
    makeMobSpec("minecraft:copper_golem", kSup | kNoDesp, {12.0, 0.2, 16.0, 2.0, 0.0, 1.0}),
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
    makeMobSpec("minecraft:husk", kZom | kWater, {20.0, 0.23, 35.0, 3.0, 2.0, 0.6}, 4, 1.0f, kZombieBabyDims),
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
    makeMobSpec("minecraft:zombie", kZom | kWater, {20.0, 0.23, 35.0, 3.0, 2.0, 0.6}, 4, 1.0f, kZombieBabyDims),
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
    map.emplace("minecraft:copper_golem", &makeMobOf<CopperGolem>);
    map.emplace("minecraft:chicken", &makeMobOf<Chicken>);
    map.emplace("minecraft:pig", &makeMobOf<Pig>);
    map.emplace("minecraft:cow", &makeMobOf<Cow>);
    map.emplace("minecraft:mooshroom", &makeMobOf<Mooshroom>);
    map.emplace("minecraft:sheep", &makeMobOf<Sheep>);
    map.emplace("minecraft:strider", &makeMobOf<Strider>);
    map.emplace("minecraft:axolotl", &makeMobOf<Axolotl>);
    map.emplace("minecraft:dolphin", &makeMobOf<Dolphin>);
    map.emplace("minecraft:fox", &makeMobOf<Fox>);
    map.emplace("minecraft:parrot", &makeMobOf<Parrot>);
    map.emplace("minecraft:goat", &makeMobOf<Goat>);
    map.emplace("minecraft:armadillo", &makeMobOf<Armadillo>);
    map.emplace("minecraft:glow_squid", &makeMobOf<GlowSquid>);
    map.emplace("minecraft:nautilus", &makeMobOf<Nautilus>);
    map.emplace("minecraft:squid", &makeMobOf<Squid>);
    map.emplace("minecraft:cod", &makeMobOf<Cod>);
    map.emplace("minecraft:guardian", &makeMobOf<Guardian>);
    map.emplace("minecraft:elder_guardian", &makeMobOf<ElderGuardian>);
    map.emplace("minecraft:pufferfish", &makeMobOf<Pufferfish>);
    map.emplace("minecraft:salmon", &makeMobOf<Salmon>);
    map.emplace("minecraft:tropical_fish", &makeMobOf<TropicalFish>);
    map.emplace("minecraft:hoglin", &makeMobOf<Hoglin>);
    map.emplace("minecraft:zombie_horse", &makeMobOf<ZombieHorse>);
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
    map.emplace("minecraft:frog", &makeMobOf<Frog>);
    map.emplace("minecraft:mule", &makeMobOf<Mule>);
    map.emplace("minecraft:skeleton_horse", &makeMobOf<SkeletonHorse>);
    map.emplace("minecraft:horse", &makeMobOf<Horse>);
    map.emplace("minecraft:donkey", &makeMobOf<Donkey>);
    map.emplace("minecraft:camel", &makeMobOf<Camel>);
    map.emplace("minecraft:llama", &makeMobOf<Llama>);
    map.emplace("minecraft:trader_llama", &makeMobOf<TraderLlama>);
    map.emplace("minecraft:panda", &makeMobOf<Panda>);
    map.emplace("minecraft:polar_bear", &makeMobOf<PolarBear>);
    map.emplace("minecraft:turtle", &makeMobOf<Turtle>);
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
        if (sunBlocker.hurtAndBreak(dmg, false, &world.random)) {
          broadcastBreakEvent(world, EquipmentSlot::Head);
        }
      }
      setItemSlot(EquipmentSlot::Head, std::move(sunBlocker));
    }
  } else {
    igniteForSeconds(8.0f);
  }
}

void Mob::spawnAnim(World &world) {
  world.broadcastEntityEvent(*this, EntityEvent::SilverfishMergeAnim);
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
  // Matches Mob.tick (Mob.java:348-353): refresh mount/controller goal control
  // flags every 5 ticks. Ravager manages its own control flags in aiStep.
  if (tickCount % 5 == 0 && typeName() != "minecraft:ravager") {
    updateMobControlFlags();
  }
  if (isAlive() && !isNoAi()) {
    ensureAiInitialized();
    bodyRotationControl_->clientTick();
  }
}

void Mob::updateMobControlFlags() {
  // Matches Mob.updateControlFlags (Mob.java:355-361).
  const auto controller = getControllingPassenger();
  const bool noController =
      dynamic_cast<const Mob *>(controller.get()) == nullptr;
  const auto vehicle = getVehicle();
  const bool notInBoat =
      dynamic_cast<const AbstractBoat *>(vehicle.get()) == nullptr;
  goalSelector_.setControlFlag(Goal::Flag::Move, noController);
  goalSelector_.setControlFlag(Goal::Flag::Jump, noController && notInBoat);
  goalSelector_.setControlFlag(Goal::Flag::Look, noController);
}

namespace {

bool isHumanoidArmorSlot(EquipmentSlot slot) noexcept {
  return slot == EquipmentSlot::Head || slot == EquipmentSlot::Chest ||
         slot == EquipmentSlot::Legs || slot == EquipmentSlot::Feet;
}

std::optional<EquipmentSlot> resolveMobEquipSlot(const ItemStack &stack) {
  const Item *item = stack.item();
  if (!item)
    return std::nullopt;
  switch (item->equipSlot()) {
  case EquipSlotKind::Head:
    return EquipmentSlot::Head;
  case EquipSlotKind::Chest:
    return EquipmentSlot::Chest;
  case EquipSlotKind::Legs:
    return EquipmentSlot::Legs;
  case EquipSlotKind::Feet:
    return EquipmentSlot::Feet;
  case EquipSlotKind::OffHand:
    return EquipmentSlot::OffHand;
  case EquipSlotKind::Body:
  case EquipSlotKind::Saddle:
    return std::nullopt;
  case EquipSlotKind::MainHand:
  case EquipSlotKind::None:
    return EquipmentSlot::MainHand;
  }
  return EquipmentSlot::MainHand;
}

bool canReplaceEqualEquipment(const ItemStack &newItem,
                              const ItemStack &current) {
  const auto *newEnch =
      newItem.components ? newItem.components->get<ComponentId::Enchantments>() : nullptr;
  const auto *curEnch =
      current.components ? current.components->get<ComponentId::Enchantments>() : nullptr;
  const std::size_t newEnchCount = newEnch ? newEnch->size() : 0u;
  const std::size_t curEnchCount = curEnch ? curEnch->size() : 0u;
  if (newEnchCount != curEnchCount)
    return newEnchCount > curEnchCount;
  const int newDmg = newItem.damageValue();
  const int curDmg = current.damageValue();
  if (newDmg != curDmg)
    return newDmg < curDmg;
  const bool newHasName =
      newItem.components && newItem.components->has(ComponentId::CustomName);
  const bool curHasName =
      current.components && current.components->has(ComponentId::CustomName);
  return newHasName && !curHasName;
}

bool canReplaceCurrentEquipment(const ItemStack &newItem,
                                const ItemStack &current,
                                EquipmentSlot slot) {
  if (current.empty())
    return true;
  if (isHumanoidArmorSlot(slot)) {
    if (current.enchantmentLevel("minecraft:binding_curse") > 0)
      return false;
    const float newDef = itemArmorValue(newItem);
    const float oldDef = itemArmorValue(current);
    if (newDef != oldDef)
      return newDef > oldDef;
    const float newTough = itemArmorToughness(newItem);
    const float oldTough = itemArmorToughness(current);
    if (newTough != oldTough)
      return newTough > oldTough;
    return canReplaceEqualEquipment(newItem, current);
  }
  if (slot == EquipmentSlot::MainHand) {
    const float newAtk = itemAttackDamageBonus(newItem);
    const float oldAtk = itemAttackDamageBonus(current);
    if (newAtk != oldAtk)
      return newAtk > oldAtk;
    return canReplaceEqualEquipment(newItem, current);
  }
  return false;
}

} // namespace

void Mob::setItemSlotAndDropWhenKilled(EquipmentSlot slot, ItemStack stack) {
  setItemSlot(slot, std::move(stack));
  setGuaranteedDrop(slot);
  persistenceRequired = true;
}

ItemStack Mob::equipItemIfPossibleDefault(World &world,
                                          const ItemStack &stack) {
  // Matches Mob.equipItemIfPossible (Mob.java:540-566).
  if (stack.empty())
    return {};
  const auto slotOpt = resolveMobEquipSlot(stack);
  if (!slotOpt.has_value())
    return {};
  EquipmentSlot slot = *slotOpt;
  ItemStack current = getItemBySlot(slot);
  bool canReplace = canReplaceCurrentEquipment(stack, current, slot);
  if (isHumanoidArmorSlot(slot) && !canReplace) {
    slot = EquipmentSlot::MainHand;
    current = getItemBySlot(slot);
    canReplace = current.empty();
  }
  if (!canReplace || !canHoldItem(stack))
    return {};
  const float dc = dropChance(slot);
  if (!current.empty() &&
      std::max(world.random.nextFloat() - 0.1f, 0.0f) < dc) {
    spawnAtLocation(world, current);
  }
  ItemStack toEquip = stack;
  if (isHumanoidArmorSlot(slot) || slot == EquipmentSlot::Body ||
      slot == EquipmentSlot::Saddle) {
    toEquip.count = 1;
  }
  setItemSlotAndDropWhenKilled(slot, toEquip);
  return toEquip;
}

void Mob::pickUpItem(World &world, ItemEntity &itemEntity) {
  // Matches Mob.pickUpItem (Mob.java:527-538).
#ifdef TUFF_PLUGIN_LOADER
  plugin::Action pickup(world, this, TP_PICKUP);
  if (pickup) {
    pickup.pos = itemEntity.blockPosition();
    pickup.text = itemEntity.item.id();
    pickup.data = typeName();
    pickup.value = itemEntity.item.count;
    if (!pickup.allow())
      return;
  }
#endif
  const ItemStack equipped = equipItemIfPossibleDefault(world, itemEntity.item);
  if (!equipped.empty()) {
    itemEntity.notifyPickup(world, *this);
    if (world.observers().entityTakenObserver)
      world.observers().entityTakenObserver(id, itemEntity.id, equipped.count);
    itemEntity.item.count -= equipped.count;
    if (itemEntity.item.count <= 0)
      itemEntity.discard();
    else
      itemEntity.syncDataFields();
  }
#ifdef TUFF_PLUGIN_LOADER
  if (pickup) {
    pickup.flags = itemEntity.isRemoved() ? 0u : static_cast<uint32_t>(itemEntity.item.count);
    pickup.value -= pickup.flags;
    pickup.finish(pickup.value > 0);
  }
#endif
}

void Mob::aiStep(World &world) {
  LivingEntity::aiStep(world);
  // Matches LivingEntity.aiStep (LivingEntity.java:3057-3061): when controlled
  // by a living player passenger, execute ridden travel even if NoAI skipped
  // the ordinary isEffectiveAi() travel branch in LivingEntity::aiStep.
  if (isNoAi() && !isPassenger() && isAlive()) {
    if (auto controller = getControllingPassenger();
        controller && controller->isPlayer()) {
      const auto *player = static_cast<const ServerPlayer *>(controller.get());
      const Vec3 riddenInput{
          static_cast<double>(player->xxa != 0.0f ? player->xxa : xxa),
          static_cast<double>(player->yya != 0.0f ? player->yya : yya),
          static_cast<double>(player->zza != 0.0f ? player->zza : zza)};
      travel(world, riddenInput);
      applyEffectsFromBlocks(world);
    }
  }
  // Matches Mob.aiStep looting stage (Mob.java:469-482).
  // Subclasses with their own dedicated pickup loops after calling base
  // aiStep() (Piglin, PiglinBrute, Villager, Allay, Fox, Pillager) handle
  // pickup themselves so base Mob::aiStep does not steal items first.
  const std::string_view mobId = typeName();
  const bool usesCustomPickupLoop =
      mobId == "minecraft:piglin" || mobId == "minecraft:piglin_brute" ||
      mobId == "minecraft:villager" || mobId == "minecraft:allay" ||
      mobId == "minecraft:fox" || mobId == "minecraft:pillager";
  if (!usesCustomPickupLoop && isAlive() && canPickUpLoot() &&
      world.rules.mobGriefing) {
    const Aabb searchBox = boundingBox().inflate(1.0, 0.0, 1.0);
    for (Entity *e : world.entitiesIn(searchBox)) {
      if (!e || e->isRemoved() || !e->isItemEntity())
        continue;
      auto *itemEnt = static_cast<ItemEntity *>(e);
      // Matches !entity.hasPickUpDelay() (ItemEntity.java:406-408): pickupDelay <= 0.
      if (itemEnt->item.empty() || itemEnt->pickupDelay > 0)
        continue;
      if (wantsToPickUpItem(world, itemEnt->item)) {
        pickUpItem(world, *itemEnt);
      }
    }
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
  // 源码对照 `Mob.addAdditionalSaveData`（26.1 `Mob.java:374-397`）。
  LivingEntity::addAdditionalSaveData(compound);
  addTag(compound, "PersistenceRequired",
         intTag(1, persistenceRequired ? 1 : 0));
  addTag(compound, "NoAI", intTag(1, isNoAi() ? 1 : 0));
  addTag(compound, "LeftHanded", intTag(1, isLeftHanded() ? 1 : 0));
  addTag(compound, "CanPickUpLoot", intTag(1, canPickUpLoot_ ? 1 : 0));
  nbt::Tag dc = nbt::Tag::makeCompound();
  bool hasNonDefaultDropChance = false;
  for (const auto &[slot, key] : kEquipmentSlotNames) {
    const float ch = dropChance(slot);
    if (ch != 0.085f) {
      addTag(dc, key, realTag(5, ch));
      hasNonDefaultDropChance = true;
    }
  }
  if (hasNonDefaultDropChance)
    addTag(compound, "drop_chances", std::move(dc));
  if (hasHome()) {
    addTag(compound, "home_radius", intTag(3, homeRadius_));
    addTag(compound, "home_pos",
           makeIntArray({homePosition_.x, homePosition_.y, homePosition_.z}));
  }
  if (leashHolderUuid_.has_value()) {
    nbt::Tag leashTag = nbt::Tag::makeCompound();
    leashTag.put("UUID", makeIntArray({(*leashHolderUuid_)[0],
                                        (*leashHolderUuid_)[1],
                                        (*leashHolderUuid_)[2],
                                        (*leashHolderUuid_)[3]}));
    addTag(compound, "leash", std::move(leashTag));
  } else if (leashed && (!extraNbt || extraNbt->get("leash") == nullptr)) {
    addTag(compound, "Leashed", intTag(1, 1));
  }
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
  // Mob.readAdditionalSaveData uses false even for a mob whose constructor
  // enabled pickup (e.g. /summon villager with only VillagerData).
  setCanPickUpLoot(integerField(compound, "CanPickUpLoot").value_or(0) != 0);
  noActionTime = 0;

  dropChances_.fill(0.085f);
  if (const nbt::Tag *dc = field(compound, "drop_chances");
      dc && dc->isCompound()) {
    for (const auto &[slot, key] : kEquipmentSlotNames) {
      if (auto v = realField(*dc, key))
        setDropChance(slot, std::max(0.0f, static_cast<float>(*v)));
    }
  } else {
    if (const nbt::Tag *hdc = field(compound, "HandDropChances");
        hdc && hdc->isList()) {
      static constexpr std::array<EquipmentSlot, 2> kHandSlots{
          EquipmentSlot::MainHand, EquipmentSlot::OffHand};
      const auto &items = hdc->asList();
      for (std::size_t i = 0; i < std::min(items.size(), kHandSlots.size());
           ++i) {
        if ((items[i].isFloat() || items[i].isDouble()) &&
            std::isfinite(items[i].asReal())) {
          setDropChance(kHandSlots[i],
                        std::max(0.0f, static_cast<float>(items[i].asReal())));
        }
      }
    }
    if (const nbt::Tag *adc = field(compound, "ArmorDropChances");
        adc && adc->isList()) {
      static constexpr std::array<EquipmentSlot, 4> kArmorSlots{
          EquipmentSlot::Feet, EquipmentSlot::Legs, EquipmentSlot::Chest,
          EquipmentSlot::Head};
      const auto &items = adc->asList();
      for (std::size_t i = 0; i < std::min(items.size(), kArmorSlots.size());
           ++i) {
        if ((items[i].isFloat() || items[i].isDouble()) &&
            std::isfinite(items[i].asReal())) {
          setDropChance(kArmorSlots[i],
                        std::max(0.0f, static_cast<float>(items[i].asReal())));
        }
      }
    }
  }

  if (auto hr = integerField(compound, "home_radius"); hr && *hr >= 0) {
    Pos hp{};
    if (const nbt::Tag *hpTag = field(compound, "home_pos");
        hpTag && hpTag->isIntArray() && hpTag->asInts().size() == 3) {
      const auto &ints = hpTag->asInts();
      hp = Pos{ints[0], ints[1], ints[2]};
    }
    setHomeTo(hp, static_cast<int>(*hr));
  } else {
    clearHome();
  }

  leashHolderUuid_.reset();
  if (const nbt::Tag *leashTag = field(compound, "leash")) {
    setLeashed(true);
    if (leashTag->isCompound()) {
      if (const nbt::Tag *uuidTag = leashTag->get("UUID");
          uuidTag && uuidTag->isIntArray() && uuidTag->asInts().size() == 4) {
        const auto &ints = uuidTag->asInts();
        leashHolderUuid_ = EntityUuid{ints[0], ints[1], ints[2], ints[3]};
      }
    }
  } else if (auto le = integerField(compound, "Leashed")) {
    setLeashed(*le != 0);
  }
}

bool Mob::readAdditionalSaveDataChecked(World &world, const nbt::Tag &compound,
                                        bool &unsupported, std::string &error) {
  (void)world;
  using namespace entity_nbt;
  static const std::set<std::string> allowed{
      // Entity.saveWithoutId (Entity.java:1988-2048)
      "id", "UUID", "Pos", "Motion", "Rotation", "fall_distance", "FallDistance",
      "Fire", "Air", "OnGround", "Invulnerable", "PortalCooldown", "CustomName",
      "CustomNameVisible", "Silent", "NoGravity", "Glowing", "TicksFrozen",
      "HasVisualFire", "Invisible", "Tags", "data", "Passengers",
      // LivingEntity (LivingEntity.java:734-815) & legacy 1.20/1.21
      "Health", "HurtTime", "HurtByTimestamp", "DeathTime", "AbsorptionAmount",
      "current_impulse_context_reset_grace_time", "current_explosion_impact_pos",
      "attributes", "active_effects", "FallFlying", "sleeping_pos",
      "SleepingX", "SleepingY", "SleepingZ", "Brain", "last_hurt_by_player",
      "last_hurt_by_player_memory_time", "last_hurt_by_mob",
      "ticks_since_last_hurt_by_mob", "equipment", "locator_bar_icon", "Team",
      "ArmorItems", "HandItems", "ArmorDropChances", "HandDropChances",
      // Mob (Mob.java:374-415) & shared base sub-fields
      "CanPickUpLoot", "PersistenceRequired", "drop_chances", "leash", "Leashed",
      "home_radius", "home_pos", "LeftHanded", "DeathLootTable",
      "DeathLootTableSeed", "NoAI", "NoActionTime", "Age", "IsBaby", "Size",
      "DespawnDelay"};
  static const std::set<std::string> consumedOrStripped{
      "id", "UUID", "Pos", "Motion", "Rotation", "fall_distance", "FallDistance",
      "Fire", "Air", "OnGround", "Invulnerable", "PortalCooldown", "CustomName",
      "CustomNameVisible", "Silent", "NoGravity", "Glowing", "TicksFrozen",
      "HasVisualFire", "Invisible", "Tags", "Passengers",
      "Health", "HurtTime", "HurtByTimestamp", "DeathTime", "AbsorptionAmount",
      "attributes", "active_effects", "FallFlying", "sleeping_pos",
      "last_hurt_by_player", "last_hurt_by_player_memory_time",
      "SleepingX", "SleepingY", "SleepingZ", "equipment",
      "ArmorItems", "HandItems", "ArmorDropChances", "HandDropChances",
      "CanPickUpLoot", "PersistenceRequired", "drop_chances", "Leashed",
      "home_radius", "home_pos", "LeftHanded", "NoAI", "NoActionTime",
      "Age", "IsBaby", "Size", "DespawnDelay"};
  // Preserve registry keys not modeled by a subclass in extraNbt.
  const auto &type = typeName();
  const bool livestock = type == "minecraft:pig" || type == "minecraft:cow";
  for (const auto &[name, value] : compound.asCompound()) {
    if ((name == "variant" && livestock) ||
        (name == "sound_variant" &&
         (livestock || type == "minecraft:chicken" ||
          type == "minecraft:cat" || type == "minecraft:wolf"))) {
      if (!value.isString() || value.asStringView().empty()) {
        unsupported = false;
        error = "invalid mob registry key: " + name;
        return false;
      }
      continue;
    }
    if (!allowed.contains(name) && !isAllowedAdditionalSaveField(name)) {
      unsupported = true;
      error = "unsupported mob field: " + name;
      return false;
    }
  }
  if (const nbt::Tag *name = field(compound, "CustomName")) {
    // Matches Entity.java:2091-2092 + ComponentSerialization.java:93-110:
    // 26.1 text components serialize as TAG_String, TAG_Compound, or TAG_List.
    if (!name->isString() && !name->isCompound() && !name->isList()) {
      unsupported = false;
      error = "mob CustomName must be TAG_String, TAG_Compound, or TAG_List";
      return false;
    }
  }
  if (const nbt::Tag *attrs = field(compound, "attributes")) {
    if (!attrs->isList()) {
      unsupported = false;
      error = "mob attributes must be TAG_List";
      return false;
    }
  }
  if (const nbt::Tag *effs = field(compound, "active_effects")) {
    if (!effs->isList()) {
      unsupported = false;
      error = "mob active_effects must be TAG_List";
      return false;
    }
  }
  if (const nbt::Tag *dc = field(compound, "drop_chances")) {
    if (!dc->isCompound()) {
      unsupported = false;
      error = "mob drop_chances must be TAG_Compound";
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
  extraNbt.reset();
  if (compound.isCompound()) {
    for (const auto &[key, val] : compound.asCompound()) {
      if (consumedOrStripped.contains(key) || isAllowedAdditionalSaveField(key))
        continue;
      if (!extraNbt)
        extraNbt = std::make_unique<nbt::Tag>(nbt::Tag::makeCompound());
      nbt_util::putTag(*extraNbt, key, val);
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
  (void)reason;
  // 对应 PathfinderMob.java:28-31：PathfinderMob 子类检查 getWalkTargetValue >= 0.0F。
  if (const auto *pathfinder = dynamic_cast<const PathfinderMob *>(this))
    return pathfinder->getWalkTargetValue(world, blockPosition()) >= 0.0f;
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
  if (typeName() == "minecraft:ocelot")
    return checkOcelotSpawnObstruction(world);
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
  if (target->isRemoved() || !target->isAlive())
    return nullptr;
  if (lastWorld_ != nullptr) {
    const World *targetWorld = target->lastWorldPtr();
    if (targetWorld != nullptr && targetWorld != lastWorld_)
      return nullptr;
    if (targetWorld == nullptr && target->id > 0 &&
        !lastWorld_->hasEntityUuid(target->uuid)) {
      return nullptr;
    }
  }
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
  if (target.isRemoved())
    return false;
  if (const World *targetWorld = target.lastWorldPtr();
      targetWorld != nullptr && targetWorld != &world) {
    return false;
  }
  if (target.lastWorldPtr() == nullptr && target.id > 0 &&
      !world.hasEntityUuid(target.uuid)) {
    return false;
  }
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

namespace {

std::optional<DamageKind> mobWeaponDamageKind(const ItemStack &weapon,
                                       std::string &type) {
  if (weapon.empty() || !weapon.components ||
      itemIsComponentRemoved(weapon, "minecraft:damage_type")) {
    return std::nullopt;
  }
  const nbt::Tag *tag = weapon.components->getExtra(ComponentId::DamageType);
  if (!tag || !tag->isString())
    return std::nullopt;
  const std::string id = canonicalName(std::string(tag->asStringView()));
  type = id;
  if (id == "minecraft:in_fire" || id == "minecraft:campfire")
    return DamageKind::Fire;
  if (id == "minecraft:on_fire")
    return DamageKind::OnFire;
  if (id == "minecraft:lava")
    return DamageKind::Lava;
  if (id == "minecraft:hot_floor")
    return DamageKind::HotFloor;
  if (id == "minecraft:explosion" || id == "minecraft:player_explosion" ||
      id == "minecraft:bad_respawn_point" || id == "minecraft:fireworks")
    return DamageKind::Explosion;
  if (id == "minecraft:falling_block")
    return DamageKind::FallingBlock;
  if (id == "minecraft:falling_anvil")
    return DamageKind::Anvil;
  if (id == "minecraft:falling_stalactite")
    return DamageKind::FallingStalactite;
  if (id == "minecraft:arrow" || id == "minecraft:trident" ||
      id == "minecraft:mob_projectile" || id == "minecraft:spit" ||
      id == "minecraft:wind_charge" || id == "minecraft:fireball" ||
      id == "minecraft:unattributed_fireball" || id == "minecraft:wither_skull" ||
      id == "minecraft:thrown")
    return DamageKind::Projectile;
  if (id == "minecraft:magic" || id == "minecraft:indirect_magic" ||
      id == "minecraft:dragon_breath" || id == "minecraft:sonic_boom")
    return DamageKind::Magic;
  if (id == "minecraft:fall" || id == "minecraft:stalagmite")
    return DamageKind::Fall;
  if (id == "minecraft:fly_into_wall")
    return DamageKind::FlyIntoWall;
  if (id == "minecraft:ender_pearl")
    return DamageKind::EnderPearl;
  if (id == "minecraft:mace_smash")
    return DamageKind::MaceSmash;
  if (id == "minecraft:player_attack" || id == "minecraft:spear")
    return DamageKind::PlayerAttack;
  if (id == "minecraft:mob_attack" || id == "minecraft:mob_attack_no_aggro" ||
      id == "minecraft:sting")
    return DamageKind::MobAttack;
  if (id == "minecraft:cramming")
    return DamageKind::Cramming;
  if (id == "minecraft:drown" || id == "minecraft:dry_out")
    return DamageKind::Drown;
  if (id == "minecraft:freeze")
    return DamageKind::Freeze;
  if (id == "minecraft:starve")
    return DamageKind::Starve;
  if (id == "minecraft:cactus")
    return DamageKind::Cactus;
  if (id == "minecraft:sweet_berry_bush")
    return DamageKind::SweetBerryBush;
  if (id == "minecraft:in_wall")
    return DamageKind::InWall;
  if (id == "minecraft:outside_border")
    return DamageKind::OutOfBorder;
  if (id == "minecraft:out_of_world")
    return DamageKind::FellOutOfWorld;
  if (id == "minecraft:wither")
    return DamageKind::Wither;
  if (id == "minecraft:generic_kill")
    return DamageKind::GenericKill;
  if (id == "minecraft:lightning_bolt")
    return DamageKind::LightningBolt;
  if (id == "minecraft:thorns")
    return DamageKind::Thorns;
  return DamageKind::Generic;
}

void applyMobMaceSmashEffects(World &world, Mob &attacker,
                              LivingEntity &victim, double smashFallDist) {
  // Matches MaceItem.hurtEnemy (MaceItem.java:52-74, 116-148).
  if (attacker.deltaMovement.y < 0.01) {
    attacker.deltaMovement.y = 0.01;
    attacker.hurtMarked = true;
    ++attacker.motionRevision;
  }
  const Vec3 impactPos =
      (attacker.isIgnoringFallDamageFromCurrentImpulse() &&
       attacker.currentImpulseImpactPos().y <= attacker.position.y)
          ? attacker.currentImpulseImpactPos()
          : attacker.position;
  attacker.setIgnoreFallDamageFromCurrentImpulse(true, impactPos);
  if (victim.onGround) {
    const std::string_view sound = smashFallDist > 5.0
                                       ? "minecraft:item.mace.smash_ground_heavy"
                                       : "minecraft:item.mace.smash_ground";
    world.playSound(sound, SoundSource::Hostile, attacker.position, 1.0f, 1.0f);
  } else {
    world.playSound("minecraft:item.mace.smash_air", SoundSource::Hostile,
                    attacker.position, 1.0f, 1.0f);
  }
  world.levelEvent(LevelEvents::PARTICLES_SMASH_ATTACK, victim.getOnPos(world),
                   750);
  const Aabb waveBox = victim.boundingBox().inflate(3.5, 3.5, 3.5);
  for (Entity *nearby : world.entitiesIn(waveBox)) {
    if (!nearby || nearby == &attacker || nearby == &victim ||
        nearby->isRemoved() || !nearby->isLiving() || !nearby->isAlive() ||
        nearby->isSpectator() || attacker.isAlliedTo(*nearby)) {
      continue;
    }
    if (const auto *as = dynamic_cast<const ArmorStand *>(nearby);
        as && as->isMarker()) {
      continue;
    }
    if (const auto *sp = dynamic_cast<const ServerPlayer *>(nearby);
        sp && sp->creative && sp->flying) {
      continue;
    }
    if (victim.distanceToSqr(*nearby) > 3.5 * 3.5)
      continue;
    auto *livingNearby = static_cast<LivingEntity *>(nearby);
    const Vec3 direction = livingNearby->position - victim.position;
    const double dirLen = direction.length();
    const double kbResist =
        livingNearby->attributeValue(AttributeId::KnockbackResistance);
    const double power = (3.5 - dirLen) * 0.7 *
                         (smashFallDist > 5.0 ? 2.0 : 1.0) * (1.0 - kbResist);
    if (power > 0.0) {
      const Vec3 unit =
          (dirLen > 1.0e-7) ? (direction * (1.0 / dirLen)) : Vec3{};
      livingNearby->push(unit.x * power, 0.7, unit.z * power);
      livingNearby->hurtMarked = true;
    }
  }
}

} // namespace

bool Mob::doHurtTarget(World &world, Entity &target) {
  // Matches Mob.doHurtTarget (Mob.java:1367-1388) and
  // LivingEntity.causeExtraKnockback (LivingEntity.java:2680-2685).
  if (target.isRemoved())
    return false;
  if (const World *targetWorld = target.lastWorldPtr();
      targetWorld != nullptr && targetWorld != &world) {
    return false;
  }
  if (target.lastWorldPtr() == nullptr && target.id > 0 &&
      !world.hasEntityUuid(target.uuid)) {
    return false;
  }
  const ItemStack &weapon = getItemBySlot(EquipmentSlot::MainHand);
  const bool isMace =
      weapon.item() != nullptr &&
      weapon.item()->behavior() == ItemBehaviorKind::Mace;
  const bool isMaceSmash = isMace && fallDistance > 1.5 && !isFallFlying();
  const double smashFallDist = fallDistance;

  std::string type;
  const DamageKind attackKind =
      mobWeaponDamageKind(weapon, type).value_or(
          isMaceSmash ? DamageKind::MaceSmash : DamageKind::MobAttack);
  DamageSource damageSource = DamageSource::fromKind(
      attackKind, this, this, std::nullopt, std::move(type));

  const float baseDmg =
      static_cast<float>(attributeValue(AttributeId::AttackDamage)) +
      itemAttackDamageBonus(weapon);
  float dmg =
      EnchantmentHelper::modifyDamage(weapon, target, damageSource, baseDmg);
  if (isMaceSmash) {
    double smashBonus = 0.0;
    if (smashFallDist <= 3.0) {
      smashBonus = 4.0 * smashFallDist;
    } else if (smashFallDist <= 8.0) {
      smashBonus = 12.0 + 2.0 * (smashFallDist - 3.0);
    } else {
      smashBonus = 22.0 + (smashFallDist - 8.0);
    }
    smashBonus += static_cast<double>(EnchantmentHelper::modifyFallBasedDamage(
        weapon, target, damageSource, smashFallDist, 0.0f));
    dmg += static_cast<float>(smashBonus);
  }

  // Note: LivingEntity::hurtServer already dispatches
  // EnchantmentHelper::doPostAttackEffects (Fire Aspect / Thorns / etc.), so
  // we do not re-invoke it here.
  const bool wasHurt = target.hurtServer(world, damageSource, dmg);
  if (wasHurt) {
    const float baseKb =
        static_cast<float>(attributeValue(AttributeId::AttackKnockback));
    const float knockbackPower =
        EnchantmentHelper::modifyKnockback(weapon, baseKb);
    if (knockbackPower > 0.0f) {
      if (auto *livingTarget = dynamic_cast<LivingEntity *>(&target)) {
        const double rad = static_cast<double>(yaw) * (std::numbers::pi / 180.0);
        livingTarget->knockback(world, static_cast<double>(knockbackPower),
                                std::sin(rad), -std::cos(rad));
        deltaMovement.x *= 0.6;
        deltaMovement.z *= 0.6;
        ++motionRevision;
      }
    }
    if (auto *livingTarget = dynamic_cast<LivingEntity *>(&target)) {
      if (isMaceSmash) {
        applyMobMaceSmashEffects(world, *this, *livingTarget, smashFallDist);
      }
    }
  }
  if (wasHurt)
    setLastHurtMob(target);
  postPiercingAttack(world, EquipmentSlot::MainHand);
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

int Mob::computeBaseExperienceReward(World &world, int baseXp) const {
  if (baseXp <= 0)
    return baseXp;
  int result = baseXp;
  for (EquipmentSlot slot : {EquipmentSlot::MainHand, EquipmentSlot::OffHand,
                             EquipmentSlot::Feet, EquipmentSlot::Legs,
                             EquipmentSlot::Chest, EquipmentSlot::Head,
                             EquipmentSlot::Body}) {
    const ItemStack &item = getItemBySlot(slot);
    if (!item.empty() && dropChance(slot) <= 1.0f)
      result += 1 + world.random.nextInt(3);
  }
  return result;
}

int Mob::getBaseExperienceReward(World &world) const {
  return computeBaseExperienceReward(world, xpReward_);
}

void Mob::dropCustomDeathLoot(World &world, const DamageSource &source,
                              bool killedByPlayer) {
  LivingEntity::dropCustomDeathLoot(world, source, killedByPlayer);
  for (EquipmentSlot slot : {EquipmentSlot::MainHand, EquipmentSlot::OffHand,
                             EquipmentSlot::Feet, EquipmentSlot::Legs,
                             EquipmentSlot::Chest, EquipmentSlot::Head,
                             EquipmentSlot::Body, EquipmentSlot::Saddle}) {
    ItemStack stack = getItemBySlot(slot);
    float chance = dropChance(slot);
    if (chance != 0.0f) {
      const bool preserve = chance > 1.0f;
      if (source.causingEntity && source.causingEntity->isLiving()) {
        chance = EnchantmentHelper::processEquipmentDropChance(
            world, *this, source, chance);
      }
      if (!stack.empty() && !EnchantmentHelper::shouldVanishOnDeath(stack) &&
          (killedByPlayer || preserve) && world.random.nextFloat() < chance) {
        if (!preserve && stack.isDamageableItem()) {
          const int maxDmg = stack.maxDamage();
          const int bound = std::max(maxDmg - 3, 1);
          const int dmgVal =
              maxDmg - world.random.nextInt(1 + world.random.nextInt(bound));
          ItemComponentData data =
              stack.components ? *stack.components : ItemComponentData{};
          data.set<ComponentId::Damage>(std::max(0, dmgVal));
          stack = withItemComponents(std::move(stack), std::move(data));
        }
        spawnAtLocation(world, stack);
        setItemSlot(slot, ItemStack{});
      }
    }
  }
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
