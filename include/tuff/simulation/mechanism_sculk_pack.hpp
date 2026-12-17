#pragma once
// 全量 B5 剩余机关、杂项与幽匿家族行为注册包（零 World / Entity /
// BlockEntity / tuff_core 依赖）：
// 将幽匿传感/校准传感/尖啸体/催发体/脉络与堆肥桶、下界传送门、顶层雪、
// 大小垂滴叶、脚手架、龙蛋、钟、嗅探兽蛋、干瘪恶魂、炼药锅、避雷针、箱子、
// 漏斗、发射器/投掷器/合成器及铜傀儡雕像注册到 `BlockBehaviourTable<W>`。
#include "tuff/simulation/block_behaviour_table.hpp"
#include "tuff/simulation/blocks/common.hpp"
#include "tuff/simulation/blocks/mechanism_misc_core.hpp"
#include "tuff/simulation/blocks/sculk_core.hpp"
#include "tuff/world/block/block.hpp"

namespace tuff::mechanism_sculk_sim {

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

template <class W>
inline void composterTickAdapter(W &world, Pos pos, const BlockState &state) {
  mechanism_sim::composterTickT(world, pos, state);
}

template <class W>
inline void snifferEggTickAdapter(W &world, Pos pos, const BlockState &state) {
  mechanism_sim::snifferEggTickT(world, pos, state);
}

template <class W>
inline void driedGhastTickAdapter(W &world, Pos pos, const BlockState &state) {
  mechanism_sim::driedGhastTickT(world, pos, state);
}

template <class W>
inline void cauldronTickAdapter(W &world, Pos pos, const BlockState &state) {
  mechanism_sim::cauldronTickT(world, pos, state);
}

template <class W>
inline void lightningRodTickAdapter(W &world, Pos pos,
                                    const BlockState &state) {
  mechanism_sim::lightningRodTickT(world, pos, state);
}

template <class W>
inline void sculkSensorTickAdapter(W &world, Pos pos, const BlockState &state) {
  sculk_sim::sculkSensorTickT(world, pos, state);
}

template <class W>
inline void sculkShriekerTickAdapter(W &world, Pos pos,
                                     const BlockState &state) {
  sculk_sim::sculkShriekerTickT(world, pos, state);
}

template <class W>
inline void sculkCatalystTickAdapter(W &world, Pos pos,
                                     const BlockState &state) {
  sculk_sim::sculkCatalystTickT(world, pos, state);
}

} // namespace detail

template <class W>
inline void registerMechanismSculkPack(
    BlockBehaviourTable<W> &table,
    BehaviourRegistrationMode mode = BehaviourRegistrationMode::AllowOverride) {
  // 1. 静态支持方块（仅在 Unavailable 时登记为 NoOverride）
  for (const Block *host :
       {&Blocks::AIR, &Blocks::OBSIDIAN, &Blocks::POINTED_DRIPSTONE,
        &Blocks::MUD, &Blocks::CLAY, &Blocks::MOSS_BLOCK, &Blocks::STONE,
        &Blocks::DIRT, &Blocks::BARRIER, &Blocks::ICE, &Blocks::PACKED_ICE,
        &Blocks::HONEY_BLOCK, &Blocks::SOUL_SAND, &Blocks::GLASS,
        &Blocks::COMPARATOR, &Blocks::REDSTONE_BLOCK, &Blocks::REDSTONE_LAMP,
        &Blocks::LEVER, &Blocks::DRIPSTONE_BLOCK, &Blocks::SCULK,
        &Blocks::SNOW_BLOCK, &Blocks::LAVA_CAULDRON,
        &Blocks::POWDER_SNOW_CAULDRON}) {
    detail::registerStaticIfUnavailable(table, *host);
  }

  // 2. 幽匿家族
  {
    auto beh = detail::existingOrEmpty(table, Blocks::SCULK_SENSOR, mode);
    beh.onPlace = &sculk_sim::sculkSensorOnPlaceT<W>;
    beh.tick = &detail::sculkSensorTickAdapter<W>;
    beh.affectNeighborsAfterRemoval = &sculk_sim::sculkSensorAffectRemovalT<W>;
    beh.isSignalSource = &sculk_sim::sculkSensorIsSignalSourceT<W>;
    beh.getSignal = &sculk_sim::sculkSensorGetSignalT<W>;
    beh.getDirectSignal = &sculk_sim::sculkSensorGetDirectSignalT<W>;
    beh.getAnalogOutputSignal =
        &sculk_sim::sculkSensorGetAnalogOutputSignalT<W>;
    table.registerBlock(Blocks::SCULK_SENSOR, beh, mode);
  }
  {
    auto beh =
        detail::existingOrEmpty(table, Blocks::CALIBRATED_SCULK_SENSOR, mode);
    beh.onPlace = &sculk_sim::sculkSensorOnPlaceT<W>;
    beh.tick = &detail::sculkSensorTickAdapter<W>;
    beh.affectNeighborsAfterRemoval = &sculk_sim::sculkSensorAffectRemovalT<W>;
    beh.isSignalSource = &sculk_sim::sculkSensorIsSignalSourceT<W>;
    beh.getSignal = &sculk_sim::calibratedSculkSensorGetSignalT<W>;
    beh.getDirectSignal = &sculk_sim::calibratedSculkSensorGetDirectSignalT<W>;
    beh.getAnalogOutputSignal =
        &sculk_sim::sculkSensorGetAnalogOutputSignalT<W>;
    table.registerBlock(Blocks::CALIBRATED_SCULK_SENSOR, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::SCULK_SHRIEKER, mode);
    beh.tick = &detail::sculkShriekerTickAdapter<W>;
    table.registerBlock(Blocks::SCULK_SHRIEKER, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::SCULK_CATALYST, mode);
    beh.tick = &detail::sculkCatalystTickAdapter<W>;
    table.registerBlock(Blocks::SCULK_CATALYST, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::SCULK_VEIN, mode);
    beh.updateShape = &sculk_sim::sculkVeinUpdateShapeT<W>;
    table.registerBlock(Blocks::SCULK_VEIN, beh, mode);
  }

  // 3. 剩余机关与杂项方块
  {
    auto beh = detail::existingOrEmpty(table, Blocks::COMPOSTER, mode);
    beh.onPlace = &mechanism_sim::composterOnPlaceT<W>;
    beh.tick = &detail::composterTickAdapter<W>;
    if (!beh.getAnalogOutputSignal) {
      beh.getAnalogOutputSignal =
          +[](W &, Pos, const BlockState &st, Direction) {
            return mechanism_sim::composterLevelOf(st);
          };
    }
    table.registerBlock(Blocks::COMPOSTER, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::NETHER_PORTAL, mode);
    beh.updateShape = &mechanism_sim::netherPortalUpdateShapeT<W>;
    table.registerBlock(Blocks::NETHER_PORTAL, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::SNOW, mode);
    beh.updateShape = &mechanism_sim::snowUpdateShapeT<W>;
    table.registerBlock(Blocks::SNOW, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::BIG_DRIPLEAF, mode);
    beh.neighborChanged = &mechanism_sim::bigDripleafNeighborChangedT<W>;
    beh.updateShape = &mechanism_sim::bigDripleafUpdateShapeT<W>;
    table.registerBlock(Blocks::BIG_DRIPLEAF, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::BIG_DRIPLEAF_STEM, mode);
    beh.updateShape = &mechanism_sim::bigDripleafStemUpdateShapeT<W>;
    table.registerBlock(Blocks::BIG_DRIPLEAF_STEM, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::SMALL_DRIPLEAF, mode);
    beh.updateShape = &mechanism_sim::smallDripleafUpdateShapeT<W>;
    table.registerBlock(Blocks::SMALL_DRIPLEAF, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::SCAFFOLDING, mode);
    beh.onPlace = &mechanism_sim::scaffoldingOnPlaceT<W>;
    beh.updateShape = &mechanism_sim::scaffoldingUpdateShapeT<W>;
    table.registerBlock(Blocks::SCAFFOLDING, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::DRAGON_EGG, mode);
    beh.onPlace = &mechanism_sim::dragonEggOnPlaceT<W>;
    beh.updateShape = &mechanism_sim::dragonEggUpdateShapeT<W>;
    table.registerBlock(Blocks::DRAGON_EGG, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::BELL, mode);
    beh.neighborChanged = &mechanism_sim::bellNeighborChangedT<W>;
    table.registerBlock(Blocks::BELL, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::SNIFFER_EGG, mode);
    beh.onPlace = &mechanism_sim::snifferEggOnPlaceT<W>;
    beh.tick = &detail::snifferEggTickAdapter<W>;
    table.registerBlock(Blocks::SNIFFER_EGG, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::DRIED_GHAST, mode);
    beh.tick = &detail::driedGhastTickAdapter<W>;
    table.registerBlock(Blocks::DRIED_GHAST, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::CAULDRON, mode);
    beh.tick = &detail::cauldronTickAdapter<W>;
    table.registerBlock(Blocks::CAULDRON, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::WATER_CAULDRON, mode);
    beh.tick = &detail::cauldronTickAdapter<W>;
    table.registerBlock(Blocks::WATER_CAULDRON, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::HOPPER, mode);
    beh.onPlace = &mechanism_sim::hopperOnPlaceT<W>;
    beh.neighborChanged = &mechanism_sim::hopperNeighborChangedT<W>;
    table.registerBlock(Blocks::HOPPER, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::DISPENSER, mode);
    beh.neighborChanged = &mechanism_sim::dispenserNeighborChangedT<W>;
    table.registerBlock(Blocks::DISPENSER, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::DROPPER, mode);
    beh.neighborChanged = &mechanism_sim::dispenserNeighborChangedT<W>;
    table.registerBlock(Blocks::DROPPER, beh, mode);
  }
  {
    auto beh = detail::existingOrEmpty(table, Blocks::CRAFTER, mode);
    beh.neighborChanged = &mechanism_sim::crafterNeighborChangedT<W>;
    table.registerBlock(Blocks::CRAFTER, beh, mode);
  }

  forEachRegisteredBlock([&](const Block &block) {
    if (building_sim::isLightningRodBlock(block)) {
      auto beh = detail::existingOrEmpty(table, block, mode);
      beh.tick = &detail::lightningRodTickAdapter<W>;
      table.registerBlock(block, beh, mode);
    } else if (block.isChest()) {
      auto beh = detail::existingOrEmpty(table, block, mode);
      beh.updateShape = &mechanism_sim::chestUpdateShapeT<W>;
      table.registerBlock(block, beh, mode);
    } else if (building_sim::isCopperGolemStatueBlock(block)) {
      auto beh = detail::existingOrEmpty(table, block, mode);
      beh.affectNeighborsAfterRemoval =
          &mechanism_sim::copperGolemStatueAffectRemovalT<W>;
      table.registerBlock(block, beh, mode);
    }
  });
}

} // namespace tuff::mechanism_sculk_sim
