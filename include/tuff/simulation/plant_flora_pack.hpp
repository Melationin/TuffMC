#pragma once
// 全量 B4 农作物、生长植物、陆生植物、树叶与眼花行为注册包（零 World /
// Entity / tuff_core 依赖）：
// 将 26.1 全部农作物/茎杆/耕地/土径、生长植物（紫颂、海带、藤蔓、竹子、仙人掌、甘蔗）、
// 花盆、花草、树苗、双格植物、菌类、垂悬植物、多面地衣、树叶及眼花注册到 `BlockBehaviourTable<W>`。
#include "tuff/simulation/block_behaviour_table.hpp"
#include "tuff/simulation/blocks/crop_and_stem_core.hpp"
#include "tuff/simulation/blocks/growing_plant_core.hpp"
#include "tuff/simulation/blocks/leaves_and_eyeblossom_core.hpp"
#include "tuff/simulation/blocks/plant_and_flora_core.hpp"
#include "tuff/world/block/block.hpp"

#include <array>

namespace tuff::plant_sim {

namespace detail {

template <class W>
inline BlockSimulationBehaviours<W>
existingOrEmpty(const BlockBehaviourTable<W> &table, const Block &block,
                BehaviourRegistrationMode mode) {
  if (mode == BehaviourRegistrationMode::AllowOverride &&
      table.supportOf(block) == BehaviourSupport::Implemented) {
    return table.entryFor(block);
  }
  return BlockSimulationBehaviours<W>{};
}

template <class W>
inline void registerStaticIfUnavailable(BlockBehaviourTable<W> &table,
                                        const Block &block) {
  if (table.supportOf(block) == BehaviourSupport::Unavailable) {
    table.registerNoOverride(block);
  }
}

inline bool isExplicitFloraBlock(const Block &block) noexcept {
  return &block == &Blocks::WITHER_ROSE ||
         &block == &Blocks::MANGROVE_PROPAGULE ||
         &block == &Blocks::CACTUS_FLOWER ||
         &block == &Blocks::OPEN_EYEBLOSSOM ||
         &block == &Blocks::CLOSED_EYEBLOSSOM ||
         &block == &Blocks::TORCHFLOWER_CROP ||
         &block == &Blocks::PITCHER_CROP || &block == &Blocks::CHORUS_FLOWER ||
         &block == &Blocks::AZALEA || &block == &Blocks::FLOWERING_AZALEA ||
         &block == &Blocks::PINK_PETALS || &block == &Blocks::WILDFLOWERS ||
         &block == &Blocks::SUNFLOWER || &block == &Blocks::LILAC ||
         &block == &Blocks::ROSE_BUSH || &block == &Blocks::PEONY ||
         &block == &Blocks::PITCHER_PLANT || &block == &Blocks::SPORE_BLOSSOM;
}

} // namespace detail

template <class W>
inline void registerPlantFloraPack(
    BlockBehaviourTable<W> &table,
    BehaviourRegistrationMode mode = BehaviourRegistrationMode::AllowOverride) {
  detail::registerStaticIfUnavailable(table, Blocks::AIR);

  // 1. 农作物、茎杆、可可豆、耕地与土径
  for (const Block *crop :
       {&Blocks::WHEAT, &Blocks::CARROTS, &Blocks::POTATOES, &Blocks::BEETROOTS,
        &Blocks::TORCHFLOWER_CROP}) {
    auto beh = detail::existingOrEmpty(table, *crop, mode);
    beh.updateShape = &cropUpdateShapeT<W>;
    table.registerBlock(*crop, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::PITCHER_CROP, mode);
    beh.updateShape = &pitcherCropUpdateShapeT<W>;
    table.registerBlock(Blocks::PITCHER_CROP, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::COCOA, mode);
    beh.updateShape = &cocoaUpdateShapeT<W>;
    table.registerBlock(Blocks::COCOA, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::SWEET_BERRY_BUSH, mode);
    beh.updateShape = &cropTaggedUpdateShapeT<W, kTagSupportsVegetation>;
    table.registerBlock(Blocks::SWEET_BERRY_BUSH, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::NETHER_WART, mode);
    beh.updateShape = &cropTaggedUpdateShapeT<W, kTagSupportsNetherWart>;
    table.registerBlock(Blocks::NETHER_WART, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::PUMPKIN_STEM, mode);
    beh.updateShape = &cropTaggedUpdateShapeT<W, kTagSupportsPumpkinStem>;
    table.registerBlock(Blocks::PUMPKIN_STEM, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::MELON_STEM, mode);
    beh.updateShape = &cropTaggedUpdateShapeT<W, kTagSupportsMelonStem>;
    table.registerBlock(Blocks::MELON_STEM, beh, mode);
  }
  {
    auto beh =
        detail::existingOrEmpty(table, Blocks::ATTACHED_PUMPKIN_STEM, mode);
    beh.updateShape =
        &attachedStemUpdateShapeT<W, &Blocks::PUMPKIN, &Blocks::PUMPKIN_STEM,
                                   kTagSupportsPumpkinStem>;
    table.registerBlock(Blocks::ATTACHED_PUMPKIN_STEM, beh, mode);
  }
  {
    auto beh =
        detail::existingOrEmpty(table, Blocks::ATTACHED_MELON_STEM, mode);
    beh.updateShape =
        &attachedStemUpdateShapeT<W, &Blocks::MELON, &Blocks::MELON_STEM,
                                   kTagSupportsMelonStem>;
    table.registerBlock(Blocks::ATTACHED_MELON_STEM, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::FARMLAND, mode);
    beh.updateShape = &farmlandUpdateShapeT<W>;
    beh.tick = &farmlandTickT<W>;
    table.registerBlock(Blocks::FARMLAND, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::DIRT_PATH, mode);
    beh.updateShape = &dirtPathUpdateShapeT<W>;
    beh.tick = &dirtPathTickT<W>;
    table.registerBlock(Blocks::DIRT_PATH, beh, mode);
  }

  // 2. 生长植物（紫颂、海带、藤蔓、竹子、仙人掌、甘蔗、海泡菜）
  {
    auto beh = detail::existingOrEmpty(table, Blocks::CHORUS_PLANT, mode);
    beh.updateShape = &chorusPlantUpdateShapeT<W>;
    beh.tick = &chorusPlantTickT<W>;
    table.registerBlock(Blocks::CHORUS_PLANT, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::CHORUS_FLOWER, mode);
    beh.updateShape = &chorusFlowerUpdateShapeT<W>;
    beh.tick = &chorusFlowerTickT<W>;
    table.registerBlock(Blocks::CHORUS_FLOWER, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::KELP, mode);
    beh.updateShape = &growingPlantHeadUpdateShapeT<W, &kKelpSpec>;
    beh.tick = &growingPlantTickT<W, &kKelpSpec>;
    table.registerBlock(Blocks::KELP, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::KELP_PLANT, mode);
    beh.updateShape = &growingPlantBodyUpdateShapeT<W, &kKelpSpec>;
    beh.tick = &growingPlantTickT<W, &kKelpSpec>;
    table.registerBlock(Blocks::KELP_PLANT, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::CAVE_VINES, mode);
    beh.updateShape = &growingPlantHeadUpdateShapeT<W, &kCaveVinesSpec>;
    beh.tick = &growingPlantTickT<W, &kCaveVinesSpec>;
    table.registerBlock(Blocks::CAVE_VINES, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::CAVE_VINES_PLANT, mode);
    beh.updateShape = &growingPlantBodyUpdateShapeT<W, &kCaveVinesSpec>;
    beh.tick = &growingPlantTickT<W, &kCaveVinesSpec>;
    table.registerBlock(Blocks::CAVE_VINES_PLANT, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::WEEPING_VINES, mode);
    beh.updateShape = &growingPlantHeadUpdateShapeT<W, &kWeepingVinesSpec>;
    beh.tick = &growingPlantTickT<W, &kWeepingVinesSpec>;
    table.registerBlock(Blocks::WEEPING_VINES, beh, mode);
  }
  {
    auto beh =
        detail::existingOrEmpty(table, Blocks::WEEPING_VINES_PLANT, mode);
    beh.updateShape = &growingPlantBodyUpdateShapeT<W, &kWeepingVinesSpec>;
    beh.tick = &growingPlantTickT<W, &kWeepingVinesSpec>;
    table.registerBlock(Blocks::WEEPING_VINES_PLANT, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::TWISTING_VINES, mode);
    beh.updateShape = &growingPlantHeadUpdateShapeT<W, &kTwistingVinesSpec>;
    beh.tick = &growingPlantTickT<W, &kTwistingVinesSpec>;
    table.registerBlock(Blocks::TWISTING_VINES, beh, mode);
  }
  {
    auto beh =
        detail::existingOrEmpty(table, Blocks::TWISTING_VINES_PLANT, mode);
    beh.updateShape = &growingPlantBodyUpdateShapeT<W, &kTwistingVinesSpec>;
    beh.tick = &growingPlantTickT<W, &kTwistingVinesSpec>;
    table.registerBlock(Blocks::TWISTING_VINES_PLANT, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::VINE, mode);
    beh.updateShape = &vineUpdateShapeT<W>;
    table.registerBlock(Blocks::VINE, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::BAMBOO, mode);
    beh.updateShape = &bambooUpdateShapeT<W>;
    beh.tick = &bambooTickT<W>;
    table.registerBlock(Blocks::BAMBOO, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::BAMBOO_SAPLING, mode);
    beh.updateShape = &bambooSaplingUpdateShapeT<W>;
    table.registerBlock(Blocks::BAMBOO_SAPLING, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::CACTUS, mode);
    beh.updateShape = &cactusUpdateShapeT<W>;
    beh.tick = &cactusTickT<W>;
    table.registerBlock(Blocks::CACTUS, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::SUGAR_CANE, mode);
    beh.updateShape = &sugarCaneUpdateShapeT<W>;
    beh.tick = &sugarCaneTickT<W>;
    table.registerBlock(Blocks::SUGAR_CANE, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::SEA_PICKLE, mode);
    beh.updateShape = &seaPickleUpdateShapeT<W>;
    table.registerBlock(Blocks::SEA_PICKLE, beh, mode);
  }

  // 3. 花盆（空花盆 + 38 种盆栽植物）
  static constexpr std::array<const Block *, 39> kFlowerPots{{
      &Blocks::FLOWER_POT,
      &Blocks::POTTED_TORCHFLOWER,
      &Blocks::POTTED_OAK_SAPLING,
      &Blocks::POTTED_SPRUCE_SAPLING,
      &Blocks::POTTED_BIRCH_SAPLING,
      &Blocks::POTTED_JUNGLE_SAPLING,
      &Blocks::POTTED_ACACIA_SAPLING,
      &Blocks::POTTED_CHERRY_SAPLING,
      &Blocks::POTTED_DARK_OAK_SAPLING,
      &Blocks::POTTED_PALE_OAK_SAPLING,
      &Blocks::POTTED_MANGROVE_PROPAGULE,
      &Blocks::POTTED_FERN,
      &Blocks::POTTED_DANDELION,
      &Blocks::POTTED_GOLDEN_DANDELION,
      &Blocks::POTTED_POPPY,
      &Blocks::POTTED_BLUE_ORCHID,
      &Blocks::POTTED_ALLIUM,
      &Blocks::POTTED_AZURE_BLUET,
      &Blocks::POTTED_RED_TULIP,
      &Blocks::POTTED_ORANGE_TULIP,
      &Blocks::POTTED_WHITE_TULIP,
      &Blocks::POTTED_PINK_TULIP,
      &Blocks::POTTED_OXEYE_DAISY,
      &Blocks::POTTED_CORNFLOWER,
      &Blocks::POTTED_LILY_OF_THE_VALLEY,
      &Blocks::POTTED_WITHER_ROSE,
      &Blocks::POTTED_RED_MUSHROOM,
      &Blocks::POTTED_BROWN_MUSHROOM,
      &Blocks::POTTED_DEAD_BUSH,
      &Blocks::POTTED_CACTUS,
      &Blocks::POTTED_BAMBOO,
      &Blocks::POTTED_CRIMSON_FUNGUS,
      &Blocks::POTTED_WARPED_FUNGUS,
      &Blocks::POTTED_CRIMSON_ROOTS,
      &Blocks::POTTED_WARPED_ROOTS,
      &Blocks::POTTED_AZALEA_BUSH,
      &Blocks::POTTED_FLOWERING_AZALEA_BUSH,
      &Blocks::POTTED_OPEN_EYEBLOSSOM,
      &Blocks::POTTED_CLOSED_EYEBLOSSOM,
  }};
  for (const Block *pot : kFlowerPots) {
    auto beh = detail::existingOrEmpty(table, *pot, mode);
    beh.updateShape = &flowerPotUpdateShapeT<W>;
    table.registerBlock(*pot, beh, mode);
  }

  // 4. 陆生植物、双格植物、菌类、垂悬植物、多面地衣
  for (const Block *dry :
       {&Blocks::DEAD_BUSH, &Blocks::SHORT_DRY_GRASS, &Blocks::TALL_DRY_GRASS}) {
    auto beh = detail::existingOrEmpty(table, *dry, mode);
    beh.updateShape = &taggedSupportUpdateShapeT<W, kTagFloraDryVegetation>;
    table.registerBlock(*dry, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::WITHER_ROSE, mode);
    beh.updateShape = &taggedSupportUpdateShapeT<W, kTagFloraWitherRose>;
    table.registerBlock(Blocks::WITHER_ROSE, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::LILY_PAD, mode);
    beh.updateShape = &lilyPadUpdateShapeT<W>;
    table.registerBlock(Blocks::LILY_PAD, beh, mode);
  }
  for (const Block *veg :
       {&Blocks::SHORT_GRASS, &Blocks::FERN, &Blocks::BUSH,
        &Blocks::FIREFLY_BUSH, &Blocks::PINK_PETALS, &Blocks::WILDFLOWERS}) {
    auto beh = detail::existingOrEmpty(table, *veg, mode);
    beh.updateShape = &taggedSupportUpdateShapeT<W, kTagFloraVegetation>;
    table.registerBlock(*veg, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::LEAF_LITTER, mode);
    beh.updateShape = &leafLitterUpdateShapeT<W>;
    table.registerBlock(Blocks::LEAF_LITTER, beh, mode);
  }
  for (const Block *az : {&Blocks::AZALEA, &Blocks::FLOWERING_AZALEA}) {
    auto beh = detail::existingOrEmpty(table, *az, mode);
    beh.updateShape = &taggedSupportUpdateShapeT<W, kTagFloraAzalea>;
    table.registerBlock(*az, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::CRIMSON_ROOTS, mode);
    beh.updateShape = &taggedSupportUpdateShapeT<W, kTagFloraCrimsonRoots>;
    table.registerBlock(Blocks::CRIMSON_ROOTS, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::WARPED_ROOTS, mode);
    beh.updateShape = &taggedSupportUpdateShapeT<W, kTagFloraWarpedRoots>;
    table.registerBlock(Blocks::WARPED_ROOTS, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::NETHER_SPROUTS, mode);
    beh.updateShape = &taggedSupportUpdateShapeT<W, kTagFloraNetherSprouts>;
    table.registerBlock(Blocks::NETHER_SPROUTS, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::CACTUS_FLOWER, mode);
    beh.updateShape = &cactusFlowerUpdateShapeT<W>;
    table.registerBlock(Blocks::CACTUS_FLOWER, beh, mode);
  }
  for (const Block *dbl :
       {&Blocks::TALL_GRASS, &Blocks::LARGE_FERN, &Blocks::PITCHER_PLANT,
        &Blocks::SUNFLOWER, &Blocks::LILAC, &Blocks::ROSE_BUSH,
        &Blocks::PEONY}) {
    auto beh = detail::existingOrEmpty(table, *dbl, mode);
    beh.updateShape = &doublePlantUpdateShapeT<W>;
    table.registerBlock(*dbl, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::MANGROVE_PROPAGULE, mode);
    beh.updateShape = &mangrovePropaguleUpdateShapeT<W>;
    table.registerBlock(Blocks::MANGROVE_PROPAGULE, beh, mode);
  }
  for (const Block *mush : {&Blocks::BROWN_MUSHROOM, &Blocks::RED_MUSHROOM}) {
    auto beh = detail::existingOrEmpty(table, *mush, mode);
    beh.updateShape = &mushroomUpdateShapeT<W>;
    table.registerBlock(*mush, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::CRIMSON_FUNGUS, mode);
    beh.updateShape = &taggedSupportUpdateShapeT<W, kTagFloraCrimsonFungus>;
    table.registerBlock(Blocks::CRIMSON_FUNGUS, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::WARPED_FUNGUS, mode);
    beh.updateShape = &taggedSupportUpdateShapeT<W, kTagFloraWarpedFungus>;
    table.registerBlock(Blocks::WARPED_FUNGUS, beh, mode);
  }
  for (const Block *huge :
       {&Blocks::BROWN_MUSHROOM_BLOCK, &Blocks::RED_MUSHROOM_BLOCK,
        &Blocks::MUSHROOM_STEM}) {
    auto beh = detail::existingOrEmpty(table, *huge, mode);
    beh.updateShape = &hugeMushroomUpdateShapeT<W>;
    table.registerBlock(*huge, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::HANGING_ROOTS, mode);
    beh.updateShape = &hangingRootsUpdateShapeT<W>;
    table.registerBlock(Blocks::HANGING_ROOTS, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::PALE_HANGING_MOSS, mode);
    beh.updateShape = &hangingMossUpdateShapeT<W>;
    beh.tick = &hangingMossTickT<W>;
    table.registerBlock(Blocks::PALE_HANGING_MOSS, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::SPORE_BLOSSOM, mode);
    beh.updateShape = &sporeBlossomUpdateShapeT<W>;
    table.registerBlock(Blocks::SPORE_BLOSSOM, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::PALE_MOSS_CARPET, mode);
    beh.updateShape = &mossyCarpetUpdateShapeT<W>;
    table.registerBlock(Blocks::PALE_MOSS_CARPET, beh, mode);
  }
  for (const Block *mf : {&Blocks::GLOW_LICHEN, &Blocks::RESIN_CLUMP}) {
    auto beh = detail::existingOrEmpty(table, *mf, mode);
    beh.updateShape = &multifaceUpdateShapeT<W>;
    table.registerBlock(*mf, beh, mode);
  }

  // 5. 树叶、眼花、通用花/树苗与覆雪地表
  forEachRegisteredBlock([&](const Block &block) {
    if (block.isLeaves()) {
      auto beh = detail::existingOrEmpty(table, block, mode);
      beh.updateShape = &leavesUpdateShapeT<W>;
      beh.tick = &leavesTickT<W>;
      table.registerBlock(block, beh, mode);
      return;
    }
    if (&block == &Blocks::OPEN_EYEBLOSSOM ||
        &block == &Blocks::CLOSED_EYEBLOSSOM) {
      auto beh = detail::existingOrEmpty(table, block, mode);
      beh.updateShape = &taggedSupportUpdateShapeT<W, kTagFloraVegetation>;
      beh.tick = &eyeblossomTickT<W>;
      table.registerBlock(block, beh, mode);
      return;
    }
    if (detail::isExplicitFloraBlock(block)) {
      return;
    }
    if (block.isFlower() || block.isSapling()) {
      auto beh = detail::existingOrEmpty(table, block, mode);
      beh.updateShape = &taggedSupportUpdateShapeT<W, kTagFloraVegetation>;
      table.registerBlock(block, beh, mode);
    } else if (block.isSnowy()) {
      auto beh = detail::existingOrEmpty(table, block, mode);
      beh.updateShape = &snowyUpdateShapeT<W>;
      table.registerBlock(block, beh, mode);
    }
  });

  // 6. 常见土壤 / 支撑宿主与静态环境方块（仅在 Unavailable 时登记为 NoOverride）
  for (const Block *host :
       {&Blocks::DIRT, &Blocks::COARSE_DIRT, &Blocks::ROOTED_DIRT,
        &Blocks::GRASS_BLOCK, &Blocks::PODZOL, &Blocks::MYCELIUM, &Blocks::MUD,
        &Blocks::MUDDY_MANGROVE_ROOTS, &Blocks::MOSS_BLOCK,
        &Blocks::PALE_MOSS_BLOCK, &Blocks::SOUL_SAND, &Blocks::SOUL_SOIL,
        &Blocks::END_STONE, &Blocks::PUMPKIN, &Blocks::MELON,
        &Blocks::JUNGLE_LOG, &Blocks::JUNGLE_WOOD, &Blocks::STRIPPED_JUNGLE_LOG,
        &Blocks::STRIPPED_JUNGLE_WOOD, &Blocks::OAK_LOG, &Blocks::OAK_WOOD,
        &Blocks::STRIPPED_OAK_LOG, &Blocks::SNOW, &Blocks::SNOW_BLOCK,
        &Blocks::POWDER_SNOW, &Blocks::SAND, &Blocks::RED_SAND,
        &Blocks::SUSPICIOUS_SAND, &Blocks::GRAVEL, &Blocks::SUSPICIOUS_GRAVEL,
        &Blocks::CLAY, &Blocks::STONE, &Blocks::SMOOTH_STONE,
        &Blocks::NETHERRACK, &Blocks::CRIMSON_NYLIUM, &Blocks::WARPED_NYLIUM,
        &Blocks::TERRACOTTA, &Blocks::WATER, &Blocks::ICE,
        &Blocks::FROSTED_ICE, &Blocks::GLASS, &Blocks::OAK_PLANKS,
        &Blocks::BAMBOO_BLOCK}) {
    detail::registerStaticIfUnavailable(table, *host);
  }
}

} // namespace tuff::plant_sim
