#pragma once
// 全量 B3 流体与环境方块行为注册包（零 World / Entity / tuff_core 依赖）：
// 将水/熔岩流动、火焰/灵魂火、海绵/气泡柱/珊瑚/海草/海带/海泡菜/海龟蛋/霜冰/
// 滴水叶/蛙卵、滴水石锥与紫水晶簇等 B3 方块及其相关环境方块注册到
// `BlockBehaviourTable<W>`。
#include "tuff/simulation/block_behaviour_table.hpp"
#include "tuff/simulation/blocks/aquatic_core.hpp"
#include "tuff/simulation/blocks/dripstone_core.hpp"
#include "tuff/simulation/blocks/fire_core.hpp"
#include "tuff/world/block/block.hpp"

namespace tuff::fluid_env_sim {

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

} // namespace detail

// Water and lava hosts do not have to implement the fire, plant or
// entity APIs used by the full environment pack.
template <class W>
inline void registerLiquidBlocks(
    BlockBehaviourTable<W> &table,
    BehaviourRegistrationMode mode = BehaviourRegistrationMode::AllowOverride) {
  detail::registerStaticIfUnavailable(table, Blocks::AIR);

  // 1. 流体方块（WATER 含气泡柱调度，LAVA 为通用流体逻辑）
  {
    auto beh = detail::existingOrEmpty(table, Blocks::WATER, mode);
    beh.onPlace = &aquatic_sim::waterOnPlaceWithBubbleT<W>;
    beh.neighborChanged = &aquatic_sim::waterNeighborChangedWithBubbleT<W>;
    beh.updateShape = &aquatic_sim::waterUpdateShapeWithBubbleT<W>;
    beh.tick = &aquatic_sim::waterTickWithBubbleT<W>;
    table.registerBlock(Blocks::WATER, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::LAVA, mode);
    beh.onPlace = &aquatic_sim::liquidOnPlaceHookT<W>;
    beh.neighborChanged = &aquatic_sim::liquidNeighborChangedHookT<W>;
    beh.updateShape = &aquatic_sim::liquidUpdateShapeHookT<W>;
    table.registerBlock(Blocks::LAVA, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::BUBBLE_COLUMN, mode);
    beh.updateShape = &aquatic_sim::bubbleColumnUpdateShapeT<W>;
    beh.tick = &aquatic_sim::bubbleColumnTickT<W>;
    table.registerBlock(Blocks::BUBBLE_COLUMN, beh, mode);
  }
}

template <class W>
inline void registerFluidEnvPack(
    BlockBehaviourTable<W> &table,
    BehaviourRegistrationMode mode = BehaviourRegistrationMode::AllowOverride) {
  registerLiquidBlocks(table, mode);

  // 2. 火焰与灵魂火
  {
    auto beh = detail::existingOrEmpty(table, Blocks::FIRE, mode);
    beh.onPlace = &fire_sim::fireOnPlaceT<W>;
    beh.updateShape = &fire_sim::fireUpdateShapeT<W>;
    beh.tick = &fire_sim::fireTickT<W>;
    table.registerBlock(Blocks::FIRE, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::SOUL_FIRE, mode);
    beh.onPlace = &fire_sim::fireOnPlaceT<W>;
    beh.updateShape = &fire_sim::soulFireUpdateShapeT<W>;
    table.registerBlock(Blocks::SOUL_FIRE, beh, mode);
  }

  // 3. 海绵、气泡柱、霜冰、水生植物、海龟蛋、滴水叶、蛙卵
  {
    auto beh = detail::existingOrEmpty(table, Blocks::SPONGE, mode);
    beh.onPlace = &aquatic_sim::spongeOnPlaceT<W>;
    beh.neighborChanged = &aquatic_sim::spongeNeighborChangedT<W>;
    table.registerBlock(Blocks::SPONGE, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::WET_SPONGE, mode);
    beh.onPlace = &aquatic_sim::wetSpongeOnPlaceT<W>;
    table.registerBlock(Blocks::WET_SPONGE, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::FROSTED_ICE, mode);
    beh.onPlace = &aquatic_sim::frostedIceOnPlaceT<W>;
    beh.neighborChanged = &aquatic_sim::frostedIceNeighborChangedT<W>;
    beh.tick = &aquatic_sim::frostedIceTickT<W>;
    table.registerBlock(Blocks::FROSTED_ICE, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::SEAGRASS, mode);
    beh.updateShape = &aquatic_sim::seagrassUpdateShapeT<W>;
    table.registerBlock(Blocks::SEAGRASS, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::TALL_SEAGRASS, mode);
    beh.updateShape = &aquatic_sim::tallSeagrassUpdateShapeT<W>;
    table.registerBlock(Blocks::TALL_SEAGRASS, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::KELP, mode);
    beh.updateShape = &aquatic_sim::kelpHeadUpdateShapeT<W>;
    beh.tick = &aquatic_sim::kelpTickT<W>;
    table.registerBlock(Blocks::KELP, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::KELP_PLANT, mode);
    beh.updateShape = &aquatic_sim::kelpBodyUpdateShapeT<W>;
    beh.tick = &aquatic_sim::kelpTickT<W>;
    table.registerBlock(Blocks::KELP_PLANT, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::SEA_PICKLE, mode);
    beh.updateShape = &aquatic_sim::seaPickleUpdateShapeT<W>;
    table.registerBlock(Blocks::SEA_PICKLE, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::TURTLE_EGG, mode);
    beh.onPlace = &aquatic_sim::turtleEggOnPlaceT<W>;
    table.registerBlock(Blocks::TURTLE_EGG, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::BIG_DRIPLEAF, mode);
    beh.neighborChanged = &aquatic_sim::bigDripleafNeighborChangedT<W>;
    beh.updateShape = &aquatic_sim::bigDripleafUpdateShapeT<W>;
    beh.tick = &aquatic_sim::bigDripleafTickT<W>;
    table.registerBlock(Blocks::BIG_DRIPLEAF, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::BIG_DRIPLEAF_STEM, mode);
    beh.updateShape = &aquatic_sim::bigDripleafStemUpdateShapeT<W>;
    beh.tick = &aquatic_sim::bigDripleafStemTickT<W>;
    table.registerBlock(Blocks::BIG_DRIPLEAF_STEM, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::FROGSPAWN, mode);
    beh.onPlace = &aquatic_sim::frogspawnOnPlaceT<W>;
    beh.updateShape = &aquatic_sim::frogspawnUpdateShapeT<W>;
    beh.tick = &aquatic_sim::frogspawnTickT<W>;
    table.registerBlock(Blocks::FROGSPAWN, beh, mode);
  }

  // 4. 全部活/死珊瑚家族（40 个方块）
  forEachRegisteredBlock([&](const Block &block) {
    if (aquatic_sim::isCoralBlockBlock(block)) {
      auto beh = detail::existingOrEmpty(table, block, mode);
      beh.updateShape = &aquatic_sim::coralBlockUpdateShapeT<W>;
      beh.tick = &aquatic_sim::coralBlockTickT<W>;
      table.registerBlock(block, beh, mode);
    } else if (aquatic_sim::isLiveCoralWallFan(block)) {
      auto beh = detail::existingOrEmpty(table, block, mode);
      beh.onPlace = &aquatic_sim::liveCoralPlantTypeOnPlaceT<W>;
      beh.updateShape = &aquatic_sim::coralPlantTypeUpdateShapeT<W>;
      beh.tick = &aquatic_sim::coralWallFanTickT<W>;
      table.registerBlock(block, beh, mode);
    } else if (aquatic_sim::isLiveCoralFan(block)) {
      auto beh = detail::existingOrEmpty(table, block, mode);
      beh.onPlace = &aquatic_sim::liveCoralPlantTypeOnPlaceT<W>;
      beh.updateShape = &aquatic_sim::coralPlantTypeUpdateShapeT<W>;
      beh.tick = &aquatic_sim::coralFanTickT<W>;
      table.registerBlock(block, beh, mode);
    } else if (aquatic_sim::isCoralPlantBlock(block)) {
      auto beh = detail::existingOrEmpty(table, block, mode);
      beh.onPlace = &aquatic_sim::liveCoralPlantTypeOnPlaceT<W>;
      beh.updateShape = &aquatic_sim::coralPlantTypeUpdateShapeT<W>;
      beh.tick = &aquatic_sim::coralPlantTickT<W>;
      table.registerBlock(block, beh, mode);
    } else if (aquatic_sim::isDeadCoralPlantBlock(block) ||
               block.isCoralFan() || block.isCoralWallFan()) {
      auto beh = detail::existingOrEmpty(table, block, mode);
      beh.updateShape = &aquatic_sim::coralPlantTypeUpdateShapeT<W>;
      table.registerBlock(block, beh, mode);
    } else if (aquatic_sim::isDeadCoralBlockBlock(block)) {
      detail::registerStaticIfUnavailable(table, block);
    }
  });

  // 5. 滴水石锥与紫水晶簇/芽
  {
    auto beh = detail::existingOrEmpty(table, Blocks::POINTED_DRIPSTONE, mode);
    beh.updateShape = &dripstone_sim::pointedDripstoneUpdateShapeT<W>;
    beh.tick = &dripstone_sim::pointedDripstoneTickT<W>;
    table.registerBlock(Blocks::POINTED_DRIPSTONE, beh, mode);
  }
  for (const Block *crystal :
       {&Blocks::AMETHYST_CLUSTER, &Blocks::LARGE_AMETHYST_BUD,
        &Blocks::MEDIUM_AMETHYST_BUD, &Blocks::SMALL_AMETHYST_BUD}) {
    auto beh = detail::existingOrEmpty(table, *crystal, mode);
    beh.updateShape = &dripstone_sim::amethystClusterUpdateShapeT<W>;
    table.registerBlock(*crystal, beh, mode);
  }

  // 6. 相关静态基底与可燃方块（仅在当前未注册时登记为 NoOverride）
  for (const Block *b :
       {&Blocks::MAGMA_BLOCK, &Blocks::SOUL_SAND, &Blocks::ICE,
        &Blocks::PACKED_ICE, &Blocks::BLUE_ICE, &Blocks::SOUL_SOIL,
        &Blocks::BASALT, &Blocks::SMOOTH_BASALT, &Blocks::COBBLESTONE,
        &Blocks::STONE, &Blocks::SMOOTH_STONE, &Blocks::OBSIDIAN,
        &Blocks::CRYING_OBSIDIAN, &Blocks::BUDDING_AMETHYST,
        &Blocks::AMETHYST_BLOCK, &Blocks::DRIPSTONE_BLOCK, &Blocks::NETHERRACK,
        &Blocks::SAND, &Blocks::RED_SAND, &Blocks::SUSPICIOUS_SAND,
        &Blocks::GRAVEL, &Blocks::CLAY, &Blocks::MUD, &Blocks::DIRT,
        &Blocks::GRASS_BLOCK, &Blocks::GLASS, &Blocks::BARRIER, &Blocks::TNT,
        &Blocks::COBWEB, &Blocks::CAULDRON, &Blocks::WATER_CAULDRON,
        &Blocks::LAVA_CAULDRON, &Blocks::OAK_PLANKS, &Blocks::OAK_LOG}) {
    detail::registerStaticIfUnavailable(table, *b);
  }
  for (const Block *flammable : fire_sim::allFlammableBlocks()) {
    if (flammable)
      detail::registerStaticIfUnavailable(table, *flammable);
  }
}

} // namespace tuff::fluid_env_sim
