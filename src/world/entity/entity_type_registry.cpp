#include "world/level/internal.hpp"
#include <algorithm>
#include <array>
#include <stdexcept>

namespace redstone {
namespace {

// 157 条 26.1 `EntityType` 刷怪元数据，按 `entityRegistry()` 的注册顺序（= 协议 id）排列。
// 生成依据：只读 26.1 源码 `EntityType.java` 中每个 `register("name", EntityType.Builder...)` 调用链：
//   * category              <- `Builder.of(..., MobCategory.X)`
//   * canSpawnFarFromPlayer <- `Builder` 构造器默认值
//                              `category == CREATURE || category == MISC`，
//                              或被 `.canSpawnFarFromPlayer()` 显式置真
//   * allowedInPeaceful     <- `Builder.allowedInPeaceful = true`，或 `.notInPeaceful()` 置假
//   * immuneToBlock         <- `.immuneTo(Blocks.X)`（26.1 中每个实体最多登记一个）
// 之所以把它做成与注册表并行的独立表，而不是改写 157 行位置聚合初始化，
// 是为了让既有的宽度/高度/眼高/协议 id 等数值保持逐行可对照、零错位风险。
struct EntitySpawnMetadataRow {
  MobCategory category;
  bool canSpawnFarFromPlayer;
  bool allowedInPeaceful;
  std::string_view immuneToBlock;
};

constexpr std::array<EntitySpawnMetadataRow, 157> kEntitySpawnMetadata = {{
    {MobCategory::Misc, true, true, ""}, //   0 minecraft:acacia_boat
    {MobCategory::Misc, true, true, ""}, //   1 minecraft:acacia_chest_boat
    {MobCategory::Creature, true, true, ""}, //   2 minecraft:allay
    {MobCategory::Misc, true, true, ""}, //   3 minecraft:area_effect_cloud
    {MobCategory::Creature, true, true, ""}, //   4 minecraft:armadillo
    {MobCategory::Misc, true, true, ""}, //   5 minecraft:armor_stand
    {MobCategory::Misc, true, true, ""}, //   6 minecraft:arrow
    {MobCategory::Axolotls, false, true, ""}, //   7 minecraft:axolotl
    {MobCategory::Misc, true, true, ""}, //   8 minecraft:bamboo_chest_raft
    {MobCategory::Misc, true, true, ""}, //   9 minecraft:bamboo_raft
    {MobCategory::Ambient, false, true, ""}, //  10 minecraft:bat
    {MobCategory::Creature, true, true, ""}, //  11 minecraft:bee
    {MobCategory::Misc, true, true, ""}, //  12 minecraft:birch_boat
    {MobCategory::Misc, true, true, ""}, //  13 minecraft:birch_chest_boat
    {MobCategory::Monster, false, false, ""}, //  14 minecraft:blaze
    {MobCategory::Misc, true, true, ""}, //  15 minecraft:block_display
    {MobCategory::Monster, false, false, ""}, //  16 minecraft:bogged
    {MobCategory::Monster, false, false, ""}, //  17 minecraft:breeze
    {MobCategory::Misc, true, true, ""}, //  18 minecraft:breeze_wind_charge
    {MobCategory::Creature, true, true, ""}, //  19 minecraft:camel
    {MobCategory::Monster, false, true, ""}, //  20 minecraft:camel_husk
    {MobCategory::Creature, true, true, ""}, //  21 minecraft:cat
    {MobCategory::Monster, false, false, ""}, //  22 minecraft:cave_spider
    {MobCategory::Misc, true, true, ""}, //  23 minecraft:cherry_boat
    {MobCategory::Misc, true, true, ""}, //  24 minecraft:cherry_chest_boat
    {MobCategory::Misc, true, true, ""}, //  25 minecraft:chest_minecart
    {MobCategory::Creature, true, true, ""}, //  26 minecraft:chicken
    {MobCategory::WaterAmbient, false, true, ""}, //  27 minecraft:cod
    {MobCategory::Misc, true, true, ""}, //  28 minecraft:copper_golem
    {MobCategory::Misc, true, true, ""}, //  29 minecraft:command_block_minecart
    {MobCategory::Creature, true, true, ""}, //  30 minecraft:cow
    {MobCategory::Monster, false, false, ""}, //  31 minecraft:creaking
    {MobCategory::Monster, false, false, ""}, //  32 minecraft:creeper
    {MobCategory::Misc, true, true, ""}, //  33 minecraft:dark_oak_boat
    {MobCategory::Misc, true, true, ""}, //  34 minecraft:dark_oak_chest_boat
    {MobCategory::WaterCreature, false, true, ""}, //  35 minecraft:dolphin
    {MobCategory::Creature, true, true, ""}, //  36 minecraft:donkey
    {MobCategory::Misc, true, true, ""}, //  37 minecraft:dragon_fireball
    {MobCategory::Monster, false, false, ""}, //  38 minecraft:drowned
    {MobCategory::Misc, true, true, ""}, //  39 minecraft:egg
    {MobCategory::Monster, false, false, ""}, //  40 minecraft:elder_guardian
    {MobCategory::Monster, false, false, ""}, //  41 minecraft:enderman
    {MobCategory::Monster, false, false, ""}, //  42 minecraft:endermite
    {MobCategory::Monster, false, true, ""}, //  43 minecraft:ender_dragon
    {MobCategory::Misc, true, true, ""}, //  44 minecraft:ender_pearl
    {MobCategory::Misc, true, true, ""}, //  45 minecraft:end_crystal
    {MobCategory::Monster, false, false, ""}, //  46 minecraft:evoker
    {MobCategory::Misc, true, true, ""}, //  47 minecraft:evoker_fangs
    {MobCategory::Misc, true, true, ""}, //  48 minecraft:experience_bottle
    {MobCategory::Misc, true, true, ""}, //  49 minecraft:experience_orb
    {MobCategory::Misc, true, true, ""}, //  50 minecraft:eye_of_ender
    {MobCategory::Misc, true, true, ""}, //  51 minecraft:falling_block
    {MobCategory::Misc, true, true, ""}, //  52 minecraft:fireball
    {MobCategory::Misc, true, true, ""}, //  53 minecraft:firework_rocket
    {MobCategory::Creature, true, true, "minecraft:sweet_berry_bush"}, //  54 minecraft:fox
    {MobCategory::Creature, true, true, ""}, //  55 minecraft:frog
    {MobCategory::Misc, true, true, ""}, //  56 minecraft:furnace_minecart
    {MobCategory::Monster, false, false, ""}, //  57 minecraft:ghast
    {MobCategory::Creature, true, true, ""}, //  58 minecraft:happy_ghast
    {MobCategory::Monster, false, false, ""}, //  59 minecraft:giant
    {MobCategory::Misc, true, true, ""}, //  60 minecraft:glow_item_frame
    {MobCategory::UndergroundWaterCreature, false, true, ""}, //  61 minecraft:glow_squid
    {MobCategory::Creature, true, true, ""}, //  62 minecraft:goat
    {MobCategory::Monster, false, false, ""}, //  63 minecraft:guardian
    {MobCategory::Monster, false, true, ""}, //  64 minecraft:hoglin
    {MobCategory::Misc, true, true, ""}, //  65 minecraft:hopper_minecart
    {MobCategory::Creature, true, true, ""}, //  66 minecraft:horse
    {MobCategory::Monster, false, false, ""}, //  67 minecraft:husk
    {MobCategory::Monster, false, false, ""}, //  68 minecraft:illusioner
    {MobCategory::Misc, true, true, ""}, //  69 minecraft:interaction
    {MobCategory::Misc, true, true, ""}, //  70 minecraft:iron_golem
    {MobCategory::Misc, true, true, ""}, //  71 minecraft:item
    {MobCategory::Misc, true, true, ""}, //  72 minecraft:item_display
    {MobCategory::Misc, true, true, ""}, //  73 minecraft:item_frame
    {MobCategory::Misc, true, true, ""}, //  74 minecraft:jungle_boat
    {MobCategory::Misc, true, true, ""}, //  75 minecraft:jungle_chest_boat
    {MobCategory::Misc, true, true, ""}, //  76 minecraft:leash_knot
    {MobCategory::Misc, true, true, ""}, //  77 minecraft:lightning_bolt
    {MobCategory::Creature, true, true, ""}, //  78 minecraft:llama
    {MobCategory::Misc, true, true, ""}, //  79 minecraft:llama_spit
    {MobCategory::Monster, false, false, ""}, //  80 minecraft:magma_cube
    {MobCategory::Misc, true, true, ""}, //  81 minecraft:mangrove_boat
    {MobCategory::Misc, true, true, ""}, //  82 minecraft:mangrove_chest_boat
    {MobCategory::Misc, true, true, ""}, //  83 minecraft:mannequin
    {MobCategory::Misc, true, true, ""}, //  84 minecraft:marker
    {MobCategory::Misc, true, true, ""}, //  85 minecraft:minecart
    {MobCategory::Creature, true, true, ""}, //  86 minecraft:mooshroom
    {MobCategory::Creature, true, true, ""}, //  87 minecraft:mule
    {MobCategory::WaterCreature, false, true, ""}, //  88 minecraft:nautilus
    {MobCategory::Misc, true, true, ""}, //  89 minecraft:oak_boat
    {MobCategory::Misc, true, true, ""}, //  90 minecraft:oak_chest_boat
    {MobCategory::Creature, true, true, ""}, //  91 minecraft:ocelot
    {MobCategory::Misc, true, true, ""}, //  92 minecraft:ominous_item_spawner
    {MobCategory::Misc, true, true, ""}, //  93 minecraft:painting
    {MobCategory::Misc, true, true, ""}, //  94 minecraft:pale_oak_boat
    {MobCategory::Misc, true, true, ""}, //  95 minecraft:pale_oak_chest_boat
    {MobCategory::Creature, true, true, ""}, //  96 minecraft:panda
    {MobCategory::Monster, false, false, ""}, //  97 minecraft:parched
    {MobCategory::Creature, true, true, ""}, //  98 minecraft:parrot
    {MobCategory::Monster, false, false, ""}, //  99 minecraft:phantom
    {MobCategory::Creature, true, true, ""}, // 100 minecraft:pig
    {MobCategory::Monster, false, true, ""}, // 101 minecraft:piglin
    {MobCategory::Monster, false, false, ""}, // 102 minecraft:piglin_brute
    {MobCategory::Monster, true, false, ""}, // 103 minecraft:pillager
    {MobCategory::Creature, true, true, "minecraft:powder_snow"}, // 104 minecraft:polar_bear
    {MobCategory::Misc, true, true, ""}, // 105 minecraft:splash_potion
    {MobCategory::Misc, true, true, ""}, // 106 minecraft:lingering_potion
    {MobCategory::WaterAmbient, false, true, ""}, // 107 minecraft:pufferfish
    {MobCategory::Creature, true, true, ""}, // 108 minecraft:rabbit
    {MobCategory::Monster, false, false, ""}, // 109 minecraft:ravager
    {MobCategory::WaterAmbient, false, true, ""}, // 110 minecraft:salmon
    {MobCategory::Creature, true, true, ""}, // 111 minecraft:sheep
    {MobCategory::Monster, true, true, ""}, // 112 minecraft:shulker
    {MobCategory::Misc, true, true, ""}, // 113 minecraft:shulker_bullet
    {MobCategory::Monster, false, false, ""}, // 114 minecraft:silverfish
    {MobCategory::Monster, false, false, ""}, // 115 minecraft:skeleton
    {MobCategory::Creature, true, true, ""}, // 116 minecraft:skeleton_horse
    {MobCategory::Monster, false, false, ""}, // 117 minecraft:slime
    {MobCategory::Misc, true, true, ""}, // 118 minecraft:small_fireball
    {MobCategory::Creature, true, true, ""}, // 119 minecraft:sniffer
    {MobCategory::Misc, true, true, ""}, // 120 minecraft:snowball
    {MobCategory::Misc, true, true, "minecraft:powder_snow"}, // 121 minecraft:snow_golem
    {MobCategory::Misc, true, true, ""}, // 122 minecraft:spawner_minecart
    {MobCategory::Misc, true, true, ""}, // 123 minecraft:spectral_arrow
    {MobCategory::Monster, false, false, ""}, // 124 minecraft:spider
    {MobCategory::Misc, true, true, ""}, // 125 minecraft:spruce_boat
    {MobCategory::Misc, true, true, ""}, // 126 minecraft:spruce_chest_boat
    {MobCategory::WaterCreature, false, true, ""}, // 127 minecraft:squid
    {MobCategory::Monster, false, false, "minecraft:powder_snow"}, // 128 minecraft:stray
    {MobCategory::Creature, true, true, ""}, // 129 minecraft:strider
    {MobCategory::Creature, true, true, ""}, // 130 minecraft:tadpole
    {MobCategory::Misc, true, true, ""}, // 131 minecraft:text_display
    {MobCategory::Misc, true, true, ""}, // 132 minecraft:tnt
    {MobCategory::Misc, true, true, ""}, // 133 minecraft:tnt_minecart
    {MobCategory::Creature, true, true, ""}, // 134 minecraft:trader_llama
    {MobCategory::Misc, true, true, ""}, // 135 minecraft:trident
    {MobCategory::WaterAmbient, false, true, ""}, // 136 minecraft:tropical_fish
    {MobCategory::Creature, true, true, ""}, // 137 minecraft:turtle
    {MobCategory::Monster, false, false, ""}, // 138 minecraft:vex
    {MobCategory::Misc, true, true, ""}, // 139 minecraft:villager
    {MobCategory::Monster, false, false, ""}, // 140 minecraft:vindicator
    {MobCategory::Creature, true, true, ""}, // 141 minecraft:wandering_trader
    {MobCategory::Monster, false, false, ""}, // 142 minecraft:warden
    {MobCategory::Misc, true, true, ""}, // 143 minecraft:wind_charge
    {MobCategory::Monster, false, false, ""}, // 144 minecraft:witch
    {MobCategory::Monster, false, false, "minecraft:wither_rose"}, // 145 minecraft:wither
    {MobCategory::Monster, false, false, "minecraft:wither_rose"}, // 146 minecraft:wither_skeleton
    {MobCategory::Misc, true, true, ""}, // 147 minecraft:wither_skull
    {MobCategory::Creature, true, true, ""}, // 148 minecraft:wolf
    {MobCategory::Monster, false, false, ""}, // 149 minecraft:zoglin
    {MobCategory::Monster, false, false, ""}, // 150 minecraft:zombie
    {MobCategory::Monster, false, true, ""}, // 151 minecraft:zombie_horse
    {MobCategory::Monster, false, true, ""}, // 152 minecraft:zombie_nautilus
    {MobCategory::Monster, false, false, ""}, // 153 minecraft:zombie_villager
    {MobCategory::Monster, false, false, ""}, // 154 minecraft:zombified_piglin
    {MobCategory::Misc, true, true, ""}, // 155 minecraft:player
    {MobCategory::Misc, true, true, ""}, // 156 minecraft:fishing_bobber
}};

void applyEntitySpawnMetadata(std::vector<EntityType> &entries) {
  if (entries.size() != kEntitySpawnMetadata.size()) {
    throw std::logic_error(
        "entity spawn metadata table does not match the entity registry: " +
        std::to_string(kEntitySpawnMetadata.size()) + " metadata rows for " +
        std::to_string(entries.size()) + " registered entity types");
  }
  for (std::size_t i = 0; i < entries.size(); ++i) {
    const EntitySpawnMetadataRow &row = kEntitySpawnMetadata[i];
    EntityType &entry = entries[i];
    entry.category = row.category;
    entry.canSpawnFarFromPlayer = row.canSpawnFarFromPlayer;
    entry.allowedInPeaceful = row.allowedInPeaceful;
    entry.immuneTo.clear();
    if (!row.immuneToBlock.empty())
      entry.immuneTo.emplace_back(row.immuneToBlock);
  }
}

} // namespace

const std::vector<EntityType> &entityRegistry() {
  static const std::vector<EntityType> entries = [] {
    std::vector<EntityType> built = {
      {"minecraft:acacia_boat", 1.375f, 0.5625f, 0.5625f, false, true, 3, 10, 0, true, true},
      {"minecraft:acacia_chest_boat", 1.375f, 0.5625f, 0.5625f, false, true, 3, 10, 1, true, true},
      {"minecraft:allay", 0.35f, 0.6f, 0.36f, false, false, 2, 8, 2, true, true},
      {"minecraft:area_effect_cloud", 6.0f, 0.5f, 0.425f, true, false, 2147483647, 10, 3, true, true},
      {"minecraft:armadillo", 0.7f, 0.65f, 0.26f, false, false, 3, 10, 4, true, true},
      {"minecraft:armor_stand", 0.5f, 1.975f, 1.7775f, false, true, 3, 10, 5, true, true},
      {"minecraft:arrow", 0.5f, 0.5f, 0.13f, false, true, 20, 4, 6, true, true},
      {"minecraft:axolotl", 0.75f, 0.42f, 0.2751f, false, false, 3, 10, 7, true, true},
      {"minecraft:bamboo_chest_raft", 1.375f, 0.5625f, 0.5625f, false, true, 3, 10, 8, true, true},
      {"minecraft:bamboo_raft", 1.375f, 0.5625f, 0.5625f, false, true, 3, 10, 9, true, true},
      {"minecraft:bat", 0.5f, 0.9f, 0.45f, false, false, 3, 5, 10, true, true},
      {"minecraft:bee", 0.7f, 0.6f, 0.3f, false, false, 3, 8, 11, true, true},
      {"minecraft:birch_boat", 1.375f, 0.5625f, 0.5625f, false, true, 3, 10, 12, true, true},
      {"minecraft:birch_chest_boat", 1.375f, 0.5625f, 0.5625f, false, true, 3, 10, 13, true, true},
      {"minecraft:blaze", 0.6f, 1.8f, 1.53f, true, false, 3, 8, 14, true, true},
      {"minecraft:block_display", 0.0f, 0.0f, 0.00f, false, false, 1, 10, 15, true, true},
      {"minecraft:bogged", 0.6f, 1.99f, 1.74f, false, false, 3, 8, 16, true, true},
      {"minecraft:breeze", 0.6f, 1.77f, 1.3452f, false, false, 3, 10, 17, true, true},
      {"minecraft:breeze_wind_charge", 0.3125f, 0.3125f, 0.0f, false, false, 10, 4, 18, true, true},
      {"minecraft:camel", 1.7f, 2.375f, 2.275f, false, false, 3, 10, 19, true, true},
      {"minecraft:camel_husk", 1.7f, 2.375f, 2.275f, false, false, 3, 10, 20, true, true},
      {"minecraft:cat", 0.6f, 0.7f, 0.35f, false, false, 3, 8, 21, true, true},
      {"minecraft:cave_spider", 0.7f, 0.5f, 0.45f, false, false, 3, 8, 22, true, true},
      {"minecraft:cherry_boat", 1.375f, 0.5625f, 0.5625f, false, true, 3, 10, 23, true, true},
      {"minecraft:cherry_chest_boat", 1.375f, 0.5625f, 0.5625f, false, true, 3, 10, 24, true, true},
      {"minecraft:chest_minecart", 0.98f, 0.7f, 0.595f, false, true, 3, 8, 25, true, true},
      {"minecraft:chicken", 0.4f, 0.7f, 0.644f, false, false, 3, 10, 26, true, true},
      {"minecraft:cod", 0.5f, 0.3f, 0.195f, false, false, 3, 4, 27, true, true},
      {"minecraft:copper_golem", 0.49f, 0.98f, 0.8125f, false, false, 3, 10, 28, true, true},
      {"minecraft:command_block_minecart", 0.98f, 0.7f, 0.595f, false, false, 3, 8, 29, true, true},
      {"minecraft:cow", 0.9f, 1.4f, 1.3f, false, false, 3, 10, 30, true, true},
      {"minecraft:creaking", 0.9f, 2.7f, 2.3f, false, false, 3, 8, 31, true, true},
      {"minecraft:creeper", 0.6f, 1.7f, 1.445f, false, false, 3, 8, 32, true, true},
      {"minecraft:dark_oak_boat", 1.375f, 0.5625f, 0.5625f, false, true, 3, 10, 33, true, true},
      {"minecraft:dark_oak_chest_boat", 1.375f, 0.5625f, 0.5625f, false, true, 3, 10, 34, true, true},
      {"minecraft:dolphin", 0.9f, 0.6f, 0.3f, false, false, 3, 5, 35, true, true},
      {"minecraft:donkey", 1.3964844f, 1.5f, 1.425f, false, false, 3, 10, 36, true, true},
      {"minecraft:dragon_fireball", 1.0f, 1.0f, 0.85f, false, false, 10, 4, 37, true, true},
      {"minecraft:drowned", 0.6f, 1.95f, 1.74f, false, false, 3, 8, 38, true, true},
      {"minecraft:egg", 0.25f, 0.25f, 0.2125f, false, true, 10, 4, 39, true, true},
      {"minecraft:elder_guardian", 1.9975f, 1.9975f, 0.99875f, false, false, 3, 10, 40, true, true},
      {"minecraft:enderman", 0.6f, 2.9f, 2.55f, false, false, 3, 8, 41, true, true},
      {"minecraft:endermite", 0.4f, 0.3f, 0.13f, false, false, 3, 8, 42, true, true},
      {"minecraft:ender_dragon", 16.0f, 8.0f, 6.8f, true, false, 3, 10, 43, true, true},
      {"minecraft:ender_pearl", 0.25f, 0.25f, 0.2125f, false, true, 10, 4, 44, true, true},
      {"minecraft:end_crystal", 2.0f, 2.0f, 1.7f, true, true, 2147483647, 16, 45, true, true},
      {"minecraft:evoker", 0.6f, 1.95f, 1.6575f, false, false, 3, 8, 46, true, true},
      {"minecraft:evoker_fangs", 0.5f, 0.8f, 0.68f, false, false, 2, 6, 47, true, true},
      {"minecraft:experience_bottle", 0.25f, 0.25f, 0.2125f, false, true, 10, 4, 48, true, true},
      {"minecraft:experience_orb", 0.5f, 0.5f, 0.425f, false, true, 20, 6, 49, true, true},
      {"minecraft:eye_of_ender", 0.25f, 0.25f, 0.2125f, false, false, 4, 4, 50, true, true},
      {"minecraft:falling_block", 0.98f, 0.98f, 0.833f, false, true, 20, 10, 51, true, true},
      {"minecraft:fireball", 1.0f, 1.0f, 0.85f, false, false, 10, 4, 52, true, true},
      {"minecraft:firework_rocket", 0.25f, 0.25f, 0.2125f, false, false, 10, 4, 53, true, true},
      {"minecraft:fox", 0.6f, 0.7f, 0.4f, false, false, 3, 8, 54, true, true},
      {"minecraft:frog", 0.5f, 0.5f, 0.425f, false, false, 3, 10, 55, true, true},
      {"minecraft:furnace_minecart", 0.98f, 0.7f, 0.595f, false, true, 3, 8, 56, true, true},
      {"minecraft:ghast", 4.0f, 4.0f, 2.6f, true, false, 3, 10, 57, true, true},
      {"minecraft:happy_ghast", 4.0f, 4.0f, 2.6f, false, false, 3, 10, 58, true, true},
      {"minecraft:giant", 3.6f, 12.0f, 10.44f, false, false, 3, 10, 59, true, true},
      {"minecraft:glow_item_frame", 0.5f, 0.5f, 0.0f, false, true, 2147483647, 10, 60, true, true},
      {"minecraft:glow_squid", 0.8f, 0.8f, 0.4f, false, false, 3, 10, 61, true, true},
      {"minecraft:goat", 0.9f, 1.3f, 1.105f, false, false, 3, 10, 62, true, true},
      {"minecraft:guardian", 0.85f, 0.85f, 0.425f, false, false, 3, 8, 63, true, true},
      {"minecraft:hoglin", 1.3964844f, 1.4f, 1.19f, false, false, 3, 8, 64, true, true},
      {"minecraft:hopper_minecart", 0.98f, 0.7f, 0.595f, false, true, 3, 8, 65, true, true},
      {"minecraft:horse", 1.3964844f, 1.6f, 1.52f, false, false, 3, 10, 66, true, true},
      {"minecraft:husk", 0.6f, 1.95f, 1.74f, false, false, 3, 8, 67, true, true},
      {"minecraft:illusioner", 0.6f, 1.95f, 1.6575f, false, false, 3, 8, 68, true, true},
      {"minecraft:interaction", 0.0f, 0.0f, 0.00f, false, false, 3, 10, 69, true, true},
      {"minecraft:iron_golem", 1.4f, 2.7f, 2.295f, false, false, 3, 10, 70, true, true},
      {"minecraft:item", 0.25f, 0.25f, 0.2125f, false, true, 20, 6, 71, true, true},
      {"minecraft:item_display", 0.0f, 0.0f, 0.00f, false, false, 1, 10, 72, true, true},
      {"minecraft:item_frame", 0.5f, 0.5f, 0.0f, false, true, 2147483647, 10, 73, true, true},
      {"minecraft:jungle_boat", 1.375f, 0.5625f, 0.5625f, false, true, 3, 10, 74, true, true},
      {"minecraft:jungle_chest_boat", 1.375f, 0.5625f, 0.5625f, false, true, 3, 10, 75, true, true},
      {"minecraft:leash_knot", 0.375f, 0.5f, 0.0625f, false, false, 2147483647, 10, 76, false, true},
      {"minecraft:lightning_bolt", 0.0f, 0.0f, 0.00f, false, false, 2147483647, 16, 77, false, true},
      {"minecraft:llama", 0.9f, 1.87f, 1.7765f, false, false, 3, 10, 78, true, true},
      {"minecraft:llama_spit", 0.25f, 0.25f, 0.2125f, false, false, 10, 4, 79, true, true},
      {"minecraft:magma_cube", 0.52f, 0.52f, 0.325f, true, false, 3, 8, 80, true, true},
      {"minecraft:mangrove_boat", 1.375f, 0.5625f, 0.5625f, false, true, 3, 10, 81, true, true},
      {"minecraft:mangrove_chest_boat", 1.375f, 0.5625f, 0.5625f, false, true, 3, 10, 82, true, true},
      {"minecraft:mannequin", 0.6f, 1.8f, 1.62f, false, false, 2, 32, 83, true, true},
      {"minecraft:marker", 0.0f, 0.0f, 0.00f, false, false, 3, 0, 84, true, true},
      {"minecraft:minecart", 0.98f, 0.7f, 0.595f, false, true, 3, 8, 85, true, true},
      {"minecraft:mooshroom", 0.9f, 1.4f, 1.3f, false, false, 3, 10, 86, true, true},
      {"minecraft:mule", 1.3964844f, 1.6f, 1.52f, false, false, 3, 8, 87, true, true},
      {"minecraft:nautilus", 0.875f, 0.95f, 0.2751f, false, false, 3, 10, 88, true, true},
      {"minecraft:oak_boat", 1.375f, 0.5625f, 0.5625f, false, true, 3, 10, 89, true, true},
      {"minecraft:oak_chest_boat", 1.375f, 0.5625f, 0.5625f, false, true, 3, 10, 90, true, true},
      {"minecraft:ocelot", 0.6f, 0.7f, 0.595f, false, false, 3, 10, 91, true, true},
      {"minecraft:ominous_item_spawner", 0.25f, 0.25f, 0.2125f, false, false, 3, 8, 92, true, true},
      {"minecraft:painting", 0.5f, 0.5f, 0.425f, false, false, 2147483647, 10, 93, true, true},
      {"minecraft:pale_oak_boat", 1.375f, 0.5625f, 0.5625f, false, true, 3, 10, 94, true, true},
      {"minecraft:pale_oak_chest_boat", 1.375f, 0.5625f, 0.5625f, false, true, 3, 10, 95, true, true},
      {"minecraft:panda", 1.3f, 1.25f, 1.0625f, false, false, 3, 10, 96, true, true},
      {"minecraft:parched", 0.6f, 1.99f, 1.74f, false, false, 3, 8, 97, true, true},
      {"minecraft:parrot", 0.5f, 0.9f, 0.54f, false, false, 3, 8, 98, true, true},
      {"minecraft:phantom", 0.9f, 0.5f, 0.175f, false, false, 3, 8, 99, true, true},
      {"minecraft:pig", 0.9f, 0.9f, 0.765f, false, false, 3, 10, 100, true, true},
      {"minecraft:piglin", 0.6f, 1.95f, 1.79f, false, false, 3, 8, 101, true, true},
      {"minecraft:piglin_brute", 0.6f, 1.95f, 1.79f, false, false, 3, 8, 102, true, true},
      {"minecraft:pillager", 0.6f, 1.95f, 1.6575f, false, false, 3, 8, 103, true, true},
      {"minecraft:polar_bear", 1.4f, 1.4f, 1.19f, false, false, 3, 10, 104, true, true},
      {"minecraft:splash_potion", 0.25f, 0.25f, 0.2125f, false, false, 10, 4, 105, true, true},
      {"minecraft:lingering_potion", 0.25f, 0.25f, 0.2125f, false, false, 10, 4, 106, true, true},
      {"minecraft:pufferfish", 0.7f, 0.7f, 0.455f, false, false, 3, 4, 107, true, true},
      {"minecraft:rabbit", 0.49f, 0.6f, 0.59f, false, false, 3, 8, 108, true, true},
      {"minecraft:ravager", 1.95f, 2.2f, 1.87f, false, false, 3, 10, 109, true, true},
      {"minecraft:salmon", 0.7f, 0.4f, 0.26f, false, false, 3, 4, 110, true, true},
      {"minecraft:sheep", 0.9f, 1.3f, 1.235f, false, false, 3, 10, 111, true, true},
      {"minecraft:shulker", 1.0f, 1.0f, 0.5f, true, false, 3, 10, 112, true, true},
      {"minecraft:shulker_bullet", 0.3125f, 0.3125f, 0.265625f, false, false, 3, 8, 113, true, true},
      {"minecraft:silverfish", 0.4f, 0.3f, 0.13f, false, false, 3, 8, 114, true, true},
      {"minecraft:skeleton", 0.6f, 1.99f, 1.74f, false, false, 3, 8, 115, true, true},
      {"minecraft:skeleton_horse", 1.3964844f, 1.6f, 1.52f, false, false, 3, 10, 116, true, true},
      {"minecraft:slime", 0.52f, 0.52f, 0.325f, false, false, 3, 10, 117, true, true},
      {"minecraft:small_fireball", 0.3125f, 0.3125f, 0.265625f, false, false, 10, 4, 118, true, true},
      {"minecraft:sniffer", 1.9f, 1.75f, 1.05f, false, false, 3, 10, 119, true, true},
      {"minecraft:snowball", 0.25f, 0.25f, 0.2125f, false, true, 10, 4, 120, true, true},
      {"minecraft:snow_golem", 0.7f, 1.9f, 1.7f, false, false, 3, 8, 121, true, true},
      {"minecraft:spawner_minecart", 0.98f, 0.7f, 0.595f, false, false, 3, 8, 122, true, true},
      {"minecraft:spectral_arrow", 0.5f, 0.5f, 0.13f, false, true, 20, 4, 123, true, true},
      {"minecraft:spider", 1.4f, 0.9f, 0.65f, false, false, 3, 8, 124, true, true},
      {"minecraft:spruce_boat", 1.375f, 0.5625f, 0.5625f, false, true, 3, 10, 125, true, true},
      {"minecraft:spruce_chest_boat", 1.375f, 0.5625f, 0.5625f, false, true, 3, 10, 126, true, true},
      {"minecraft:squid", 0.8f, 0.8f, 0.4f, false, false, 3, 8, 127, true, true},
      {"minecraft:stray", 0.6f, 1.99f, 1.74f, false, false, 3, 8, 128, true, true},
      {"minecraft:strider", 0.9f, 1.7f, 1.445f, true, false, 3, 10, 129, true, true},
      {"minecraft:tadpole", 0.4f, 0.3f, 0.19500001f, false, false, 3, 10, 130, true, true},
      {"minecraft:text_display", 0.0f, 0.0f, 0.00f, false, false, 1, 10, 131, true, true},
      {"minecraft:tnt", 0.98f, 0.98f, 0.15f, true, true, 10, 10, 132, true, true},
      {"minecraft:tnt_minecart", 0.98f, 0.7f, 0.595f, false, true, 3, 8, 133, true, true},
      {"minecraft:trader_llama", 0.9f, 1.87f, 1.7765f, false, false, 3, 10, 134, true, true},
      {"minecraft:trident", 0.5f, 0.5f, 0.13f, false, true, 20, 4, 135, true, true},
      {"minecraft:tropical_fish", 0.5f, 0.4f, 0.26f, false, false, 3, 4, 136, true, true},
      {"minecraft:turtle", 1.2f, 0.4f, 0.34f, false, false, 3, 10, 137, true, true},
      {"minecraft:vex", 0.4f, 0.8f, 0.51875f, true, false, 3, 8, 138, true, true},
      {"minecraft:villager", 0.6f, 1.95f, 1.62f, false, false, 3, 10, 139, true, true},
      {"minecraft:vindicator", 0.6f, 1.95f, 1.6575f, false, false, 3, 8, 140, true, true},
      {"minecraft:wandering_trader", 0.6f, 1.95f, 1.62f, false, false, 3, 10, 141, true, true},
      {"minecraft:warden", 0.9f, 2.9f, 2.465f, true, false, 3, 16, 142, true, true},
      {"minecraft:wind_charge", 0.3125f, 0.3125f, 0.0f, false, true, 10, 4, 143, true, true},
      {"minecraft:witch", 0.6f, 1.95f, 1.62f, false, false, 3, 8, 144, true, true},
      {"minecraft:wither", 0.9f, 3.5f, 2.975f, true, false, 3, 10, 145, true, true},
      {"minecraft:wither_skeleton", 0.7f, 2.4f, 2.1f, true, false, 3, 8, 146, true, true},
      {"minecraft:wither_skull", 0.3125f, 0.3125f, 0.265625f, false, false, 10, 4, 147, true, true},
      {"minecraft:wolf", 0.6f, 0.85f, 0.68f, false, false, 3, 10, 148, true, true},
      {"minecraft:zoglin", 1.3964844f, 1.4f, 1.19f, true, false, 3, 8, 149, true, true},
      {"minecraft:zombie", 0.6f, 1.95f, 1.74f, false, false, 3, 8, 150, true, true},
      {"minecraft:zombie_horse", 1.3964844f, 1.6f, 1.52f, false, false, 3, 10, 151, true, true},
      {"minecraft:zombie_nautilus", 0.875f, 0.95f, 0.2751f, false, false, 3, 10, 152, true, true},
      {"minecraft:zombie_villager", 0.6f, 1.95f, 1.74f, false, false, 3, 8, 153, true, true},
      {"minecraft:zombified_piglin", 0.6f, 1.95f, 1.79f, true, false, 3, 8, 154, true, true},
      {"minecraft:player", 0.6f, 1.8f, 1.62f, false, true, 2, 32, 155, false, false},
      {"minecraft:fishing_bobber", 0.25f, 0.25f, 0.2125f, false, false, 5, 4, 156, false, false},
    };
    applyEntitySpawnMetadata(built);
    return built;
  }();
  return entries;
}

const EntityType *entityType(const std::string &name) {
  const auto n = canonical(name);
  static const auto byName = [] {
    phmap::flat_hash_map<std::string, const EntityType *, AnkerlStringHash,
                         std::equal_to<>>
        m;
    for (const auto &entry : entityRegistry())
      m.emplace(entry.name, &entry);
    return m;
  }();
  const auto it = byName.find(n);
  return it == byName.end() ? nullptr : it->second;
}

const EntityType *entityTypeByProtocolId(int protocolId) {
  const auto &entries = entityRegistry();
  if (protocolId < 0 || static_cast<std::size_t>(protocolId) >= entries.size())
    return nullptr;
  return &entries[static_cast<std::size_t>(protocolId)];
}
} // namespace redstone
