#pragma once
// 全量 B2 建筑结构、几何连接、装饰与铜家族行为注册包（零 World / Entity /
// tuff_core 依赖）：
// 将 26.1 全部建筑方块、连接方块、装饰附着方块、告示牌/铜傀儡雕像/避雷针及
// `copperFamilyEntries()` 静态方块注册到 `BlockBehaviourTable<W>`。
#include "tuff/simulation/block_behaviour_table.hpp"
#include "tuff/simulation/blocks/building_core.hpp"
#include "tuff/simulation/blocks/common.hpp"
#include "tuff/simulation/blocks/decor_core.hpp"
#include "tuff/simulation/blocks/sign_and_copper_core.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/copper_family.hpp"

namespace tuff::building_sim {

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
inline void fallingBlockTickAdapter(W &world, Pos pos, const BlockState &s) {
  fallingBlockTickT(world, pos, s);
}

template <class W>
inline void scaffoldingTickAdapter(W &world, Pos pos, const BlockState &s) {
  scaffoldingTickT(world, pos, s);
}

} // namespace detail

template <class W>
inline void registerBuildingDecorPack(
    BlockBehaviourTable<W> &table,
    BehaviourRegistrationMode mode = BehaviourRegistrationMode::AllowOverride) {
  if (table.supportOf(Blocks::AIR) == BehaviourSupport::Unavailable) {
    table.registerNoOverride(Blocks::AIR);
  }

  forEachRegisteredBlock([&](const Block &block) {
    // 1. 建筑结构家族（对应 `bindBuildingBlockBehaviours` + `Scaffolding`）
    if (block.isDoor()) {
      auto beh = detail::existingOrEmpty(table, block, mode);
      beh.neighborChanged = &doorNeighborChangedImplT<W>;
      beh.updateShape = &doorUpdateShapeImplT<W>;
      table.registerBlock(block, beh, mode);
    } else if (block.isTrapdoor()) {
      auto beh = detail::existingOrEmpty(table, block, mode);
      beh.neighborChanged = &trapdoorNeighborChangedImplT<W>;
      beh.updateShape = &trapdoorUpdateShapeImplT<W>;
      table.registerBlock(block, beh, mode);
    } else if (block.isBed()) {
      auto beh = detail::existingOrEmpty(table, block, mode);
      beh.updateShape = &bedUpdateShapeImplT<W>;
      table.registerBlock(block, beh, mode);
    } else if (block.isFenceGate()) {
      auto beh = detail::existingOrEmpty(table, block, mode);
      beh.neighborChanged = &fenceGateNeighborChangedT<W>;
      beh.updateShape = &fenceGateUpdateShapeT<W>;
      table.registerBlock(block, beh, mode);
    } else if (block.isWall()) {
      auto beh = detail::existingOrEmpty(table, block, mode);
      beh.updateShape = &wallBlockUpdateShapeT<W>;
      table.registerBlock(block, beh, mode);
    } else if (block.isStairs()) {
      auto beh = detail::existingOrEmpty(table, block, mode);
      beh.updateShape = &stairBlockUpdateShapeT<W>;
      table.registerBlock(block, beh, mode);
    } else if (block.isFence()) {
      auto beh = detail::existingOrEmpty(table, block, mode);
      beh.updateShape = &fenceBlockUpdateShapeT<W>;
      table.registerBlock(block, beh, mode);
    } else if (block.isIronBars()) {
      auto beh = detail::existingOrEmpty(table, block, mode);
      beh.updateShape = &ironBarsBlockUpdateShapeT<W>;
      table.registerBlock(block, beh, mode);
    } else if (block.isCarpet()) {
      auto beh = detail::existingOrEmpty(table, block, mode);
      beh.updateShape = &carpetUpdateShapeT<W>;
      table.registerBlock(block, beh, mode);
    } else if (block.is(Blocks::SCAFFOLDING)) {
      auto beh = detail::existingOrEmpty(table, block, mode);
      beh.onPlace = &scaffoldingOnPlaceT<W>;
      beh.updateShape = &scaffoldingUpdateShapeT<W>;
      beh.tick = &detail::scaffoldingTickAdapter<W>;
      table.registerBlock(block, beh, mode);
    }

    // 2. 下落方块与混凝土粉末（`ConcretePowder` 同时具有 `isFalling()`，
    //    需保留 `onPlace`/`tick` 并以 `concretePowderUpdateShapeT` 覆写 `updateShape`）
    if (block.isFalling()) {
      auto beh = detail::existingOrEmpty(table, block, mode);
      beh.onPlace = &fallingBlockOnPlaceT<W>;
      beh.tick = &detail::fallingBlockTickAdapter<W>;
      beh.updateShape = findConcreteForPowder(block) != nullptr
                            ? &concretePowderUpdateShapeT<W>
                            : &fallingBlockUpdateShapeT<W>;
      table.registerBlock(block, beh, mode);
      return;
    }

    // 3. 装饰与家居家族（对应 `bindDecorAndFurnitureBehaviours`）
    if (block.isCandleCake()) {
      auto beh = detail::existingOrEmpty(table, block, mode);
      beh.updateShape = &candleCakeUpdateShapeT<W>;
      table.registerBlock(block, beh, mode);
    } else if (block.isCandle()) {
      auto beh = detail::existingOrEmpty(table, block, mode);
      beh.updateShape = &candleUpdateShapeT<W>;
      table.registerBlock(block, beh, mode);
    } else if (&block == &Blocks::CAKE) {
      auto beh = detail::existingOrEmpty(table, block, mode);
      beh.updateShape = &cakeUpdateShapeT<W>;
      table.registerBlock(block, beh, mode);
    } else if (block.isBanner()) {
      auto beh = detail::existingOrEmpty(table, block, mode);
      beh.updateShape = isStandingBannerBlock(block)
                            ? &bannerUpdateShapeT<W>
                            : &wallBannerUpdateShapeT<W>;
      table.registerBlock(block, beh, mode);
    } else if (block.isSkull()) {
      auto beh = detail::existingOrEmpty(table, block, mode);
      beh.neighborChanged = &skullNeighborChangedT<W>;
      table.registerBlock(block, beh, mode);
    } else if (isLanternBlock(block)) {
      auto beh = detail::existingOrEmpty(table, block, mode);
      beh.updateShape = &lanternUpdateShapeT<W>;
      table.registerBlock(block, beh, mode);
    } else if (isStandingTorchBlock(block)) {
      auto beh = detail::existingOrEmpty(table, block, mode);
      beh.updateShape = &torchUpdateShapeT<W>;
      table.registerBlock(block, beh, mode);
    } else if (isWallTorchBlock(block)) {
      auto beh = detail::existingOrEmpty(table, block, mode);
      beh.updateShape = &wallTorchUpdateShapeT<W>;
      table.registerBlock(block, beh, mode);
    } else if (&block == &Blocks::LADDER) {
      auto beh = detail::existingOrEmpty(table, block, mode);
      beh.updateShape = &ladderUpdateShapeT<W>;
      table.registerBlock(block, beh, mode);
    } else if (block.isSign()) {
      // 4. 告示牌 / 悬挂告示牌（对应 `bindSignAndCopperBehaviours`）
      auto beh = detail::existingOrEmpty(table, block, mode);
      if (isWallHangingSignBlock(block)) {
        beh.updateShape = &wallHangingSignUpdateShapeT<W>;
      } else if (isCeilingHangingSignBlock(block)) {
        beh.updateShape = &ceilingHangingSignUpdateShapeT<W>;
      } else if (isWallSignBlock(block)) {
        beh.updateShape = &wallSignUpdateShapeT<W>;
      } else if (isStandingSignBlock(block)) {
        beh.updateShape = &standingSignUpdateShapeT<W>;
      }
      if (beh.updateShape != nullptr) {
        table.registerBlock(block, beh, mode);
      }
    } else if (isCopperGolemStatueBlock(block)) {
      auto beh = detail::existingOrEmpty(table, block, mode);
      beh.updateShape = &copperGolemStatueUpdateShapeT<W>;
      table.registerBlock(block, beh, mode);
    } else if (isLightningRodBlock(block)) {
      auto beh = detail::existingOrEmpty(table, block, mode);
      beh.onPlace = &lightningRodOnPlaceT<W>;
      beh.affectNeighborsAfterRemoval = &lightningRodAffectRemovalT<W>;
      beh.updateShape = &lightningRodUpdateShapeT<W>;
      table.registerBlock(block, beh, mode);
    } else if (block.isSlab() || block.isRotatedPillar() || block.isWool()) {
      if (table.supportOf(block) == BehaviourSupport::Unavailable) {
        table.registerNoOverride(block);
      }
    }
  });

  // 5. 混凝土（粉末固化目标）与铜家族静态方块
  for (const ConcretePowderPair &pair : kConcretePowderPairs) {
    if (pair.concrete &&
        table.supportOf(*pair.concrete) == BehaviourSupport::Unavailable) {
      table.registerNoOverride(*pair.concrete);
    }
  }
  for (const CopperFamilyEntry &entry : copperFamilyEntries()) {
    for (const Block *b : {entry.unwaxed, entry.waxed}) {
      if (b && !b->isCopperBulb() &&
          table.supportOf(*b) == BehaviourSupport::Unavailable) {
        table.registerNoOverride(*b);
      }
    }
  }
}

} // namespace tuff::building_sim
