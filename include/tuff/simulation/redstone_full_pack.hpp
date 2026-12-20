#pragma once
// 全量 B1 红石元件与模拟输出行为注册包（零 World / Entity / tuff_core 依赖）：
// 复用 `redstone_core_pack` 与 `redstone/{wire,torch,diode,controls,consumers}_core.hpp`，
// 将原版 26.1 全部红石元件与纯属性模拟量输出方块注册到 `BlockBehaviourTable<W>`。
#include "tuff/simulation/block_behaviour_table.hpp"
#include "tuff/simulation/redstone/consumers_core.hpp"
#include "tuff/simulation/redstone/controls_core.hpp"
#include "tuff/simulation/redstone/diode_core.hpp"
#include "tuff/simulation/redstone/torch_core.hpp"
#include "tuff/simulation/redstone/wire_core.hpp"
#include "tuff/simulation/redstone_core_pack.hpp"
#include "tuff/world/block/block.hpp"

#include <array>
#include <cstdint>

namespace tuff::redstone_sim {

namespace detail {

template <class W>
inline void lightningRodOnPlaceT(W &world, Pos pos, const BlockState &state,
                                 const BlockState &oldState, bool) {
  if (!state.sameBlock(oldState) && poweredOf(state) &&
      !world.hasScheduledTick(pos, state.block())) {
    world.scheduleTick(pos, state.block(), 8);
  }
}

template <class W>
inline void lightningRodAffectRemovalT(W &world, Pos pos,
                                       const BlockState &state, bool) {
  if (poweredOf(state)) {
    const Direction front =
        opposite(redstone_sim::directionOf(state, Direction::Up));
    world.updateNeighborsAt(pos.relative(front), state.block());
  }
}

template <class W>
inline BlockState lightningRodUpdateShapeT(W &world, Pos pos,
                                           const BlockState &state, Direction,
                                           Pos, const BlockState &) {
  if (waterloggedOf(state))
    RedstoneWorldTraits<W>::scheduleWaterTick(world, pos);
  return state;
}

template <class W>
inline void lightningRodTickT(W &world, Pos pos, const BlockState &state) {
  world.setBlock(pos, state.with(PropertyKind::Powered, std::uint8_t{0}), 3);
  const Direction front = opposite(redstone_sim::directionOf(state));
  world.updateNeighborsAt(pos.relative(front), state.block());
}

template <class W>
inline int lightningRodGetDirectSignalT(const W &, Pos, const BlockState &st,
                                        Direction d) {
  return (poweredOf(st) &&
          redstone_sim::directionOf(st, Direction::Up) == d)
             ? 15
             : 0;
}

template <class W>
inline BlockState trapdoorUpdateShapeT(W &world, Pos pos,
                                       const BlockState &state, Direction, Pos,
                                       const BlockState &) {
  if (waterloggedOf(state))
    RedstoneWorldTraits<W>::scheduleWaterTick(world, pos);
  return state;
}

template <class W, PropertyKind Kind, std::uint8_t Fallback = 0>
inline int propAnalogOutputT(W &, Pos, const BlockState &state, Direction) {
  return static_cast<int>(propertyValue(state, Kind, Fallback));
}

template <class W, int Value>
inline int constAnalogOutputT(W &, Pos, const BlockState &, Direction) {
  return Value;
}

} // namespace detail

template <class W>
inline void registerRedstoneFullExtrasPack(
    BlockBehaviourTable<W> &table,
    BehaviourRegistrationMode mode = BehaviourRegistrationMode::AllowOverride) {

  // 红石粉
  {
    BlockSimulationBehaviours<W> beh{};
    beh.onPlace = &redstoneWireOnPlaceT<W>;
    beh.affectNeighborsAfterRemoval = &redstoneWireAffectRemovalT<W>;
    beh.neighborChanged = &redstoneWireNeighborChangedT<W>;
    beh.updateShape = &redstoneWireUpdateShapeT<W>;
    beh.updateIndirectNeighbourShapes = &redstoneUpdateIndirectNeighbourShapesT<W>;
    beh.isSignalSource = &redstoneWireIsSignalSourceT<W>;
    beh.getSignal = &redstoneWireGetSignalT<W>;
    beh.getDirectSignal = &redstoneWireGetSignalT<W>;
    table.registerBlock(Blocks::REDSTONE_WIRE, beh, mode);
  }

  // 红石火把与墙上红石火把
  {
    BlockSimulationBehaviours<W> beh{};
    beh.onPlace = &redstoneTorchOnPlaceT<W>;
    beh.affectNeighborsAfterRemoval = &redstoneTorchAffectRemovalT<W>;
    beh.neighborChanged = &redstoneTorchNeighborChangedT<W>;
    beh.updateShape = &redstoneTorchUpdateShapeT<W>;
    beh.tick = &redstoneTorchTickT<W>;
    beh.isSignalSource = &redstoneTorchIsSignalSourceT<W>;
    beh.getSignal = &redstoneTorchGetSignalT<W>;
    beh.getDirectSignal = &redstoneTorchGetDirectSignalT<W>;
    table.registerBlock(Blocks::REDSTONE_TORCH, beh, mode);
  }
  {
    BlockSimulationBehaviours<W> beh{};
    beh.onPlace = &redstoneTorchOnPlaceT<W>;
    beh.affectNeighborsAfterRemoval = &redstoneTorchAffectRemovalT<W>;
    beh.neighborChanged = &redstoneTorchNeighborChangedT<W>;
    beh.updateShape = &redstoneWallTorchUpdateShapeT<W>;
    beh.tick = &redstoneTorchTickT<W>;
    beh.isSignalSource = &redstoneTorchIsSignalSourceT<W>;
    beh.getSignal = &redstoneWallTorchGetSignalT<W>;
    beh.getDirectSignal = &redstoneWallTorchGetDirectSignalT<W>;
    table.registerBlock(Blocks::REDSTONE_WALL_TORCH, beh, mode);
  }

  // 中继器与比较器
  {
    BlockSimulationBehaviours<W> beh{};
    beh.onPlace = &repeaterOnPlaceT<W>;
    beh.affectNeighborsAfterRemoval = &repeaterAffectRemovalT<W>;
    beh.neighborChanged = &repeaterNeighborChangedT<W>;
    beh.updateShape = &repeaterUpdateShapeT<W>;
    beh.tick = &repeaterTickT<W>;
    beh.isSignalSource = &diodeIsSignalSourceT<W>;
    beh.getSignal = &repeaterGetSignalT<W>;
    beh.getDirectSignal = &repeaterGetSignalT<W>;
    table.registerBlock(Blocks::REPEATER, beh, mode);
  }
  {
    BlockSimulationBehaviours<W> beh{};
    beh.onPlace = &comparatorOnPlaceT<W>;
    beh.affectNeighborsAfterRemoval = &comparatorAffectRemovalT<W>;
    beh.neighborChanged = &comparatorNeighborChangedT<W>;
    beh.updateShape = &comparatorUpdateShapeT<W>;
    beh.tick = &comparatorTickT<W>;
    beh.isSignalSource = &diodeIsSignalSourceT<W>;
    beh.getSignal = &comparatorGetSignalT<W>;
    beh.getDirectSignal = &comparatorGetSignalT<W>;
    table.registerBlock(Blocks::COMPARATOR, beh, mode);
  }

  // 拉杆
  {
    BlockSimulationBehaviours<W> beh{};
    beh.affectNeighborsAfterRemoval = &leverAffectRemovalT<W>;
    beh.updateShape = &leverUpdateShapeT<W>;
    beh.isSignalSource = &alwaysSignalSourceT<W>;
    beh.getSignal = &poweredFullSignalT<W>;
    beh.getDirectSignal = &faceAttachedGetDirectSignalT<W>;
    table.registerBlock(Blocks::LEVER, beh, mode);
  }

  // 标靶、阳光探测器、绊线、绊线钩、红石矿石
  {
    BlockSimulationBehaviours<W> beh{};
    beh.onPlace = &targetOnPlaceT<W>;
    beh.tick = &targetTickT<W>;
    beh.isSignalSource = &alwaysSignalSourceT<W>;
    beh.getSignal = &powerPropertyGetSignalT<W>;
    table.registerBlock(Blocks::TARGET, beh, mode);
  }
  {
    BlockSimulationBehaviours<W> beh{};
    beh.isSignalSource = &alwaysSignalSourceT<W>;
    beh.getSignal = &powerPropertyGetSignalT<W>;
    table.registerBlock(Blocks::DAYLIGHT_DETECTOR, beh, mode);
  }
  {
    BlockSimulationBehaviours<W> beh{};
    beh.onPlace = &tripWireOnPlaceT<W>;
    beh.affectNeighborsAfterRemoval = &tripWireAffectRemovalT<W>;
    beh.updateShape = &tripWireUpdateShapeT<W>;
    beh.tick = &tripWireTickT<W>;
    table.registerBlock(Blocks::TRIPWIRE, beh, mode);
  }
  {
    BlockSimulationBehaviours<W> beh{};
    beh.affectNeighborsAfterRemoval = &tripWireHookAffectRemovalT<W>;
    beh.updateShape = &tripWireHookUpdateShapeT<W>;
    beh.tick = &tripWireHookTickT<W>;
    beh.isSignalSource = &alwaysSignalSourceT<W>;
    beh.getSignal = &poweredFullSignalT<W>;
    beh.getDirectSignal = &tripWireHookGetDirectSignalT<W>;
    table.registerBlock(Blocks::TRIPWIRE_HOOK, beh, mode);
  }
  {
    BlockSimulationBehaviours<W> beh{};
    beh.tick = &redstoneOreTickT<W>;
    table.registerBlock(Blocks::REDSTONE_ORE, beh, mode);
    table.registerBlock(Blocks::DEEPSLATE_REDSTONE_ORE, beh, mode);
  }

  // 纯属性模拟量输出方块
  {
    BlockSimulationBehaviours<W> beh{};
    beh.getAnalogOutputSignal = &detail::propAnalogOutputT<W, PropertyKind::Level>;
    table.registerBlock(Blocks::COMPOSTER, beh, mode);
  }
  {
    BlockSimulationBehaviours<W> beh{};
    beh.getAnalogOutputSignal = &detail::constAnalogOutputT<W, 0>;
    table.registerBlock(Blocks::CAULDRON, beh, mode);
  }
  {
    BlockSimulationBehaviours<W> beh{};
    beh.getAnalogOutputSignal =
        &detail::propAnalogOutputT<W, PropertyKind::Level, 1>;
    table.registerBlock(Blocks::WATER_CAULDRON, beh, mode);
    table.registerBlock(Blocks::POWDER_SNOW_CAULDRON, beh, mode);
  }
  {
    BlockSimulationBehaviours<W> beh{};
    beh.getAnalogOutputSignal = &detail::constAnalogOutputT<W, 3>;
    table.registerBlock(Blocks::LAVA_CAULDRON, beh, mode);
  }
  {
    BlockSimulationBehaviours<W> beh{};
    beh.getAnalogOutputSignal = +[](W &, Pos, const BlockState &st, Direction) {
      return (7 - static_cast<int>(propertyValue(st, PropertyKind::Bites))) * 2;
    };
    table.registerBlock(Blocks::CAKE, beh, mode);
  }
  {
    BlockSimulationBehaviours<W> beh{};
    beh.getAnalogOutputSignal = +[](W &, Pos, const BlockState &st, Direction) {
      const int charges =
          static_cast<int>(propertyValue(st, PropertyKind::Charges));
      return charges == 0 ? 0 : charges * 4 - 1;
    };
    table.registerBlock(Blocks::RESPAWN_ANCHOR, beh, mode);
  }
  {
    BlockSimulationBehaviours<W> beh{};
    beh.getAnalogOutputSignal =
        &detail::propAnalogOutputT<W, PropertyKind::HoneyLevel>;
    table.registerBlock(Blocks::BEEHIVE, beh, mode);
    table.registerBlock(Blocks::BEE_NEST, beh, mode);
  }
  {
    BlockSimulationBehaviours<W> beh{};
    beh.getAnalogOutputSignal = +[](W &, Pos, const BlockState &st, Direction) {
      return propertyValue(st, PropertyKind::Eye) != 0 ? 15 : 0;
    };
    table.registerBlock(Blocks::END_PORTAL_FRAME, beh, mode);
  }

  // 避雷针家族（8 变体）
  {
    BlockSimulationBehaviours<W> rodBeh{};
    rodBeh.onPlace = &detail::lightningRodOnPlaceT<W>;
    rodBeh.affectNeighborsAfterRemoval = &detail::lightningRodAffectRemovalT<W>;
    rodBeh.updateShape = &detail::lightningRodUpdateShapeT<W>;
    rodBeh.tick = &detail::lightningRodTickT<W>;
    rodBeh.isSignalSource = &alwaysSignalSourceT<W>;
    rodBeh.getSignal = &poweredFullSignalT<W>;
    rodBeh.getDirectSignal = &detail::lightningRodGetDirectSignalT<W>;
    const std::array<const Block *, 8> rods{
        &Blocks::LIGHTNING_ROD,
        &Blocks::EXPOSED_LIGHTNING_ROD,
        &Blocks::WEATHERED_LIGHTNING_ROD,
        &Blocks::OXIDIZED_LIGHTNING_ROD,
        &Blocks::WAXED_LIGHTNING_ROD,
        &Blocks::WAXED_EXPOSED_LIGHTNING_ROD,
        &Blocks::WAXED_WEATHERED_LIGHTNING_ROD,
        &Blocks::WAXED_OXIDIZED_LIGHTNING_ROD,
    };
    for (const Block *b : rods)
      table.registerBlock(*b, rodBeh, mode);
  }

  // 铜傀儡雕像家族（8 变体）
  {
    BlockSimulationBehaviours<W> statueBeh{};
    statueBeh.getAnalogOutputSignal =
        +[](W &, Pos, const BlockState &st, Direction) {
          return static_cast<int>(
                     propertyValue(st, PropertyKind::CopperGolemPose, 0)) +
                 1;
        };
    const std::array<const Block *, 8> statues{
        &Blocks::COPPER_GOLEM_STATUE,
        &Blocks::EXPOSED_COPPER_GOLEM_STATUE,
        &Blocks::WEATHERED_COPPER_GOLEM_STATUE,
        &Blocks::OXIDIZED_COPPER_GOLEM_STATUE,
        &Blocks::WAXED_COPPER_GOLEM_STATUE,
        &Blocks::WAXED_EXPOSED_COPPER_GOLEM_STATUE,
        &Blocks::WAXED_WEATHERED_COPPER_GOLEM_STATUE,
        &Blocks::WAXED_OXIDIZED_COPPER_GOLEM_STATUE,
    };
    for (const Block *b : statues)
      table.registerBlock(*b, statueBeh, mode);
  }

  // 遍历方块表以覆盖全部按钮、压力板、门、活板门、铜灯与蜡烛蛋糕变体
  BlockSimulationBehaviours<W> buttonBeh{};
  buttonBeh.affectNeighborsAfterRemoval = &buttonAffectRemovalT<W>;
  buttonBeh.updateShape = &buttonUpdateShapeT<W>;
  buttonBeh.tick = &buttonTickT<W>;
  buttonBeh.isSignalSource = &alwaysSignalSourceT<W>;
  buttonBeh.getSignal = &poweredFullSignalT<W>;
  buttonBeh.getDirectSignal = &faceAttachedGetDirectSignalT<W>;

  BlockSimulationBehaviours<W> plateBeh{};
  plateBeh.affectNeighborsAfterRemoval = &pressurePlateAffectRemovalT<W>;
  plateBeh.updateShape = &pressurePlateUpdateShapeT<W>;
  plateBeh.tick = &pressurePlateTickT<W>;
  plateBeh.isSignalSource = &alwaysSignalSourceT<W>;
  plateBeh.getSignal = &pressurePlateGetSignalT<W>;
  plateBeh.getDirectSignal = &pressurePlateGetDirectSignalT<W>;

  BlockSimulationBehaviours<W> doorBeh{};
  doorBeh.neighborChanged = &doorNeighborChangedT<W>;
  doorBeh.updateShape = &doorUpdateShapeT<W>;

  BlockSimulationBehaviours<W> trapdoorBeh{};
  trapdoorBeh.neighborChanged = &trapdoorNeighborChangedT<W>;
  trapdoorBeh.updateShape = &detail::trapdoorUpdateShapeT<W>;

  BlockSimulationBehaviours<W> bulbBeh{};
  bulbBeh.onPlace = &copperBulbOnPlaceT<W>;
  bulbBeh.neighborChanged = &copperBulbNeighborChangedT<W>;
  bulbBeh.getAnalogOutputSignal =
      +[](W &, Pos, const BlockState &st, Direction) {
        return litOf(st) ? 15 : 0;
      };

  BlockSimulationBehaviours<W> candleCakeBeh{};
  candleCakeBeh.getAnalogOutputSignal = &detail::constAnalogOutputT<W, 14>;

  forEachRegisteredBlock([&](const Block &block) {
    if (block.isButton()) {
      table.registerBlock(block, buttonBeh, mode);
    } else if (block.isPressurePlate()) {
      table.registerBlock(block, plateBeh, mode);
    } else if (block.isDoor()) {
      table.registerBlock(block, doorBeh, mode);
    } else if (block.isTrapdoor()) {
      table.registerBlock(block, trapdoorBeh, mode);
    } else if (block.isCopperBulb()) {
      table.registerBlock(block, bulbBeh, mode);
    } else if (block.isCandleCake()) {
      table.registerBlock(block, candleCakeBeh, mode);
    }
  });
}

template <class W>
inline void registerRedstoneFullPack(
    BlockBehaviourTable<W> &table,
    BehaviourRegistrationMode mode = BehaviourRegistrationMode::AllowOverride) {
  redstone_core::registerRedstoneCorePack(table, mode);
  registerRedstoneFullExtrasPack(table, mode);
}

} // namespace tuff::redstone_sim
