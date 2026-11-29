#include "world/level/internal.hpp"
#include "redstone/world/block/block_transform.hpp"
#include "redstone/world/block/random_tick.hpp"
#include "redstone/world/block/block_drops.hpp"
#include "world/block/block_transform_overrides.hpp"

#include <algorithm>

namespace redstone {
namespace detail {
struct WorldBehaviours {
  // ---- onPlace ----
  static void observerOnPlace(World &world, Pos p, const BlockState &state,
                              const BlockState &oldState, bool) {
    if (!oldState.sameBlock(state) && poweredOf(state) &&
        !world.hasScheduledTick(p, state.block())) {
      const BlockState next =
          state.with(PropertyKind::Powered, std::uint8_t{0});
      world.setBlock(p, next, 18);
      world.observerNotify(p, next);
    }
  }

  static void tntOnPlace(World &world, Pos p, const BlockState &state,
                         const BlockState &oldState, bool) {
    if (!oldState.sameBlock(state) && world.hasNeighborSignal(p) &&
        world.primeTntBlock(p)) {
      // primeTntBlock performs TntBlock.prime; onPlace then removes the block.
    }
  }

  static void liquidOnPlaceHook(World &world, Pos p, const BlockState &state,
                                const BlockState &, bool) {
    liquidOnPlace(world, p, state);
  }

  static bool frostedIceFewerNeighborsThan(World &world, Pos p, int limit) {
    int count = 0;
    for (Direction d : {Direction::Down, Direction::Up, Direction::North,
                        Direction::South, Direction::West, Direction::East}) {
      if (world.getBlock(p.relative(d)).is(Blocks::FROSTED_ICE)) {
        if (++count >= limit)
          return false;
      }
    }
    return true;
  }

  static void frostedIceMelt(World &world, Pos p) {
    world.setBlock(p, Blocks::WATER.defaultState(), 3);
  }

  static bool frostedIceSlightlyMelt(World &world, Pos p,
                                     const BlockState &state) {
    const int age = propertyValue(state, PropertyKind::Age, 0);
    if (age < 3) {
      world.setBlock(
          p, state.with(PropertyKind::Age, static_cast<std::uint8_t>(age + 1)),
          2);
      return false;
    }
    frostedIceMelt(world, p);
    return true;
  }

  static void frostedIceOnPlace(World &world, Pos p, const BlockState &state,
                                const BlockState &, bool) {
    world.scheduleTick(p, state.block(), 60 + world.random.nextInt(61));
  }

  // `FrostedIceBlock.tick` 是 26.1 里三个真正消费 `RandomSource` 的 `tick` 覆写
  // 之一（另两个是 `EyeblossomBlock` / `FrogspawnBlock`）。这里改用签名传入的
  // `random`——`World::tickBlockAt` 传的就是 `world.random` 本身，因此数值序列
  // 与改动前逐次调用完全一致（同一对象、同一顺序）。
  static void frostedIceTick(World &world, Pos p, const BlockState &state,
                             Random &random) {
    if (random.nextInt(3) == 0 ||
        frostedIceFewerNeighborsThan(world, p, 4)) {
      const int age = propertyValue(state, PropertyKind::Age, 0);
      int brightness = 0;
      if (!world.dimension().hasSkyLight) {
        brightness = world.blockBrightness(p).value_or(0);
      } else if (world.skyBrightness(p).has_value() ||
                 world.blockBrightness(p).has_value()) {
        brightness = world.maxLocalRawBrightness(p, world.skyDarken);
      } else if (world.canSeeSky(p.relative(Direction::Up))) {
        brightness = std::max(0, 15 - world.skyDarken);
      }
      if (brightness > 11 - age - lightPropertiesOf(state).dampening &&
          frostedIceSlightlyMelt(world, p, state)) {
        for (Direction d : {Direction::Down, Direction::Up, Direction::North,
                            Direction::South, Direction::West, Direction::East}) {
          const Pos np = p.relative(d);
          const BlockState neighbor = world.getBlock(np);
          if (neighbor.is(Blocks::FROSTED_ICE) &&
              !frostedIceSlightlyMelt(world, np, neighbor)) {
            world.scheduleTick(np, neighbor.block(),
                               20 + random.nextInt(21));
          }
        }
        return;
      }
    }
    world.scheduleTick(p, state.block(), 20 + random.nextInt(21));
  }

  static void frostedIceNeighborChanged(World &world, Pos p,
                                        const BlockState &state,
                                        const BlockRef &source, bool) {
    if (source.block() == &Blocks::FROSTED_ICE &&
        frostedIceFewerNeighborsThan(world, p, 2)) {
      (void)state;
      frostedIceMelt(world, p);
    }
  }

  static void pistonOnPlaceHook(World &world, Pos p, const BlockState &state,
                                const BlockState &oldState, bool) {
    pistonOnPlace(world, p, state, oldState);
  }

  static void fallingBlockOnPlace(World &world, Pos p, const BlockState &state,
                                  const BlockState &oldState, bool) {
    if (!oldState.sameBlock(state))
      world.scheduleTick(p, state.block(), 2);
  }

  static void carvedPumpkinOnPlace(World &world, Pos p, const BlockState &state,
                                   const BlockState &oldState, bool) {
    if (oldState.sameBlock(state))
      return;
    const Pos below1 = p.relative(Direction::Down);
    const Pos below2 = below1.relative(Direction::Down);
    if (!world.isLoaded(below1) || !world.isLoaded(below2))
      return;

    if (world.getBlock(below1).is(Blocks::SNOW_BLOCK) &&
        world.getBlock(below2).is(Blocks::SNOW_BLOCK)) {
      if (auto golem = createEntityById(
              world, "minecraft:snow_golem",
              {p.x + 0.5, static_cast<double>(below2.y) + 0.05, p.z + 0.5})) {
        world.setBlock(p, airState(), 3);
        world.setBlock(below1, airState(), 3);
        world.setBlock(below2, airState(), 3);
        if (auto *mob = dynamic_cast<Mob *>(golem.get())) {
          mob->finalizeSpawn(world, SpawnGroupData{},
                             EntitySpawnReason::Triggered);
        }
        world.addEntity(std::move(golem));
        return;
      }
    }

    if (world.getBlock(below1).is(Blocks::IRON_BLOCK) &&
        world.getBlock(below2).is(Blocks::IRON_BLOCK)) {
      for (const auto &[d1, d2] :
           {std::pair{Direction::East, Direction::West},
            std::pair{Direction::North, Direction::South}}) {
        const Pos arm1 = below1.relative(d1);
        const Pos arm2 = below1.relative(d2);
        const Pos top1 = p.relative(d1);
        const Pos top2 = p.relative(d2);
        const Pos bot1 = below2.relative(d1);
        const Pos bot2 = below2.relative(d2);
        if (!world.isLoaded(arm1) || !world.isLoaded(arm2) ||
            !world.isLoaded(top1) || !world.isLoaded(top2) ||
            !world.isLoaded(bot1) || !world.isLoaded(bot2)) {
          continue;
        }
        if (world.getBlock(arm1).is(Blocks::IRON_BLOCK) &&
            world.getBlock(arm2).is(Blocks::IRON_BLOCK) &&
            isAirState(world.getBlock(top1)) &&
            isAirState(world.getBlock(top2)) &&
            isAirState(world.getBlock(bot1)) &&
            isAirState(world.getBlock(bot2))) {
          if (auto golem = createEntityById(
                  world, "minecraft:iron_golem",
                  {p.x + 0.5, static_cast<double>(below2.y) + 0.05,
                   p.z + 0.5})) {
            world.setBlock(p, airState(), 3);
            world.setBlock(below1, airState(), 3);
            world.setBlock(below2, airState(), 3);
            world.setBlock(arm1, airState(), 3);
            world.setBlock(arm2, airState(), 3);
            if (auto *iron = dynamic_cast<IronGolem *>(golem.get()))
              iron->setPlayerCreated(true);
            if (auto *mob = dynamic_cast<Mob *>(golem.get())) {
              mob->finalizeSpawn(world, SpawnGroupData{},
                                 EntitySpawnReason::Triggered);
            }
            world.addEntity(std::move(golem));
            return;
          }
        }
      }
    }
    // TODO: CopperGolem pattern once CopperGolem entity is implemented.
  }

  // ---- affectNeighborsAfterRemoval ----
  static void pistonHeadAffectRemoval(World &world, Pos p,
                                      const BlockState &state, bool) {
    const Pos q = p.relative(opposite(directionOf(state)));
    if (fittingBase(state, world.getBlock(q))) {
      world.dropBlockLoot(q, world.getBlock(q));
      world.setBlock(q, airState(), 3);
    }
  }

  static void observerAffectRemoval(World &world, Pos p,
                                    const BlockState &state, bool) {
    if (poweredOf(state) && world.hasScheduledTick(p, state.block()))
      world.observerNotify(p,
                           state.with(PropertyKind::Powered, std::uint8_t{0}));
  }

  // ---- neighborChanged ----
  static void pistonHeadNeighborChanged(World &world, Pos p,
                                        const BlockState &state,
                                        const BlockRef &source, bool) {
    const Direction d = directionOf(state);
    const Pos basePos = p.relative(opposite(d));
    const BlockState base = world.getBlock(basePos);
    if (fittingBase(state, base) ||
        (base.is(Blocks::MOVING_PISTON) && facingOf(base) == facingOf(state)))
      world.neighborChanged(basePos, source.str());
  }

  static void tntNeighborChanged(World &world, Pos p, const BlockState &,
                                 const BlockRef &, bool) {
    if (world.hasNeighborSignal(p) && world.rules.tntExplodes)
      world.primeTntBlock(p);
  }

  static void redstoneLampNeighborChanged(World &world, Pos p,
                                          const BlockState &state,
                                          const BlockRef &, bool) {
    const bool lit = litOf(state);
    if (lit != world.hasNeighborSignal(p)) {
      if (lit)
        world.scheduleTick(p, state.block(), 4);
      else
        world.setBlock(p, state.with(PropertyKind::Lit, std::uint8_t{1}), 2);
    }
  }

  static void fenceGateNeighborChanged(World &world, Pos p,
                                       const BlockState &state,
                                       const BlockRef &, bool) {
    const bool signal = world.hasNeighborSignal(p);
    const bool powered = poweredOf(state);
    if (signal != powered) {
      world.setBlock(p,
                     state
                         .with(PropertyKind::Powered,
                               signal ? std::uint8_t{1} : std::uint8_t{0})
                         .with(PropertyKind::Open,
                               signal ? std::uint8_t{1} : std::uint8_t{0}),
                     2);
      if (openOf(state) != signal) {
        (void)world.random.nextFloat();
        // TODO: fence gate sound and BLOCK_OPEN/BLOCK_CLOSE game events.
      }
    }
  }

  static void noteBlockNeighborChanged(World &world, Pos p,
                                       const BlockState &state,
                                       const BlockRef &, bool) {
    const bool signal = world.hasNeighborSignal(p);
    const bool powered = poweredOf(state);
    if (signal != powered) {
      if (signal && world.getBlock(p.relative(Direction::Up)).isAir())
        world.blockEvent(p, state.block(), 0, 0);
      world.setBlock(
          p,
          state.with(PropertyKind::Powered,
                     signal ? std::uint8_t{1} : std::uint8_t{0}),
          3);
    }
  }

  static void liquidNeighborChangedHook(World &world, Pos p,
                                        const BlockState &state,
                                        const BlockRef &, bool) {
    liquidNeighborChanged(world, p, state);
  }

  static void pistonNeighborChangedHook(World &world, Pos p,
                                        const BlockState &state,
                                        const BlockRef &, bool) {
    pistonNeighborChanged(world, p, state);
  }

  // ---- updateShape ----
  static BlockState liquidUpdateShapeHook(World &world, Pos p,
                                          const BlockState &state, Direction,
                                          Pos, const BlockState &neighbor) {
    liquidUpdateShape(world, p, state, neighbor);
    return state;
  }

  static BlockState fallingBlockUpdateShape(World &world, Pos p,
                                            const BlockState &state, Direction,
                                            Pos, const BlockState &) {
    // FallingBlock.updateShape schedules on every direction, even if the block
    // currently has support. Scheduled-tick deduplication preserves the first due time.
    world.scheduleTick(p, state.block(), 2);
    return state;
  }
  static BlockState seagrassUpdateShape(World &world, Pos p,
                                        const BlockState &state, Direction, Pos,
                                        const BlockState &) {
    const Pos below = p.relative(Direction::Down);
    const BlockState support = world.getBlock(below);
    const bool survives =
        faceSturdy(world, below, support, Direction::Up) &&
        !world.hasBlockTag(support, "minecraft:cannot_support_seagrass")
             .value_or(false);
    if (!survives)
      return airState();
    world.scheduleFluidTick(p, FluidRef(Fluids::water()),
                            Fluids::water().tickDelay());
    return state;
  }

  static BlockState tallSeagrassUpdateShape(World &world, Pos p,
                                            const BlockState &state,
                                            Direction direction, Pos,
                                            const BlockState &neighbor) {
    const bool lower = state.getView("half") == "lower";
    if (((lower && direction == Direction::Up) ||
         (!lower && direction == Direction::Down)) &&
        (!neighbor.is(Blocks::TALL_SEAGRASS) ||
         neighbor.getView("half") == state.getView("half")))
      return airState();
    const Pos below = p.relative(Direction::Down);
    const BlockState support = world.getBlock(below);
    const bool survives =
        lower
            ? faceSturdy(world, below, support, Direction::Up) &&
                  !world.hasBlockTag(support, "minecraft:cannot_support_seagrass")
                       .value_or(false)
            : support.is(Blocks::TALL_SEAGRASS) &&
                  support.getView("half") == "lower";
    return survives ? state : airState();
  }

  static BlockState checkSupportTag(World &world, Pos p,
                                    const BlockState &state,
                                    std::string_view tag) {
    const BlockState support = world.getBlock(p.relative(Direction::Down));
    return world.hasBlockTag(support, tag).value_or(false) ? state : airState();
  }

  static BlockState dryVegetationUpdateShape(World &world, Pos p,
                                             const BlockState &state,
                                             Direction, Pos,
                                             const BlockState &) {
    return checkSupportTag(world, p, state,
                           "minecraft:supports_dry_vegetation");
  }

  static BlockState witherRoseUpdateShape(World &world, Pos p,
                                          const BlockState &state, Direction,
                                          Pos, const BlockState &) {
    return checkSupportTag(world, p, state, "minecraft:supports_wither_rose");
  }

  static BlockState vegetationUpdateShape(World &world, Pos p,
                                          const BlockState &state, Direction,
                                          Pos, const BlockState &) {
    return checkSupportTag(world, p, state, "minecraft:supports_vegetation");
  }

  static BlockState carpetUpdateShape(World &world, Pos p,
                                      const BlockState &state, Direction, Pos,
                                      const BlockState &) {
    return world.getBlock(p.relative(Direction::Down)).isAir() ? airState()
                                                               : state;
  }

  static BlockState coralFanUpdateShape(World &world, Pos p,
                                        const BlockState &state,
                                        Direction direction, Pos,
                                        const BlockState &) {
    const Direction supportDirection = isDeadCoralWallFan(state)
                                           ? opposite(directionOf(state))
                                           : Direction::Down;
    if (direction == supportDirection && !coralCanSurvive(world, p, state))
      return airState();
    return state;
  }

  static BlockState snowyUpdateShape(World &world, Pos,
                                     const BlockState &state,
                                     Direction direction, Pos,
                                     const BlockState &neighbor) {
    if (direction == Direction::Up) {
      const bool snowy =
          world.hasBlockTag(neighbor, "minecraft:snow").value_or(false);
      return state.with(PropertyKind::Snowy,
                        snowy ? std::uint8_t{1} : std::uint8_t{0});
    }
    return state;
  }

  static BlockState fenceGateUpdateShape(World &world, Pos p,
                                         const BlockState &state,
                                         Direction direction, Pos,
                                         const BlockState &neighbor) {
    const Direction facing = directionOf(state);
    const bool facingZ =
        facing == Direction::North || facing == Direction::South;
    const bool directionX =
        direction == Direction::East || direction == Direction::West;
    const bool directionZ =
        direction == Direction::North || direction == Direction::South;
    if ((facingZ && directionX) || (!facingZ && directionZ)) {
      const bool inWall =
          isWallBlock(neighbor) ||
          isWallBlock(world.getBlock(p.relative(opposite(direction))));
      return state.with("in_wall", inWall ? "true" : "false");
    }
    return state;
  }

  static BlockState wallBlockUpdateShape(World &world, Pos p,
                                         const BlockState &state,
                                         Direction direction, Pos,
                                         const BlockState &neighbor) {
    if (direction != Direction::Down)
      return wallUpdateShape(world, p, state, direction, neighbor);
    return state;
  }

  static BlockState stairBlockUpdateShape(World &world, Pos p,
                                          const BlockState &state,
                                          Direction direction, Pos,
                                          const BlockState &neighbor) {
    return stairUpdateShape(world, p, state, direction, neighbor);
  }

  static BlockState fenceBlockUpdateShape(World &world, Pos p,
                                          const BlockState &state,
                                          Direction direction, Pos,
                                          const BlockState &neighbor) {
    return fenceUpdateShape(world, p, state, direction, neighbor);
  }

  static BlockState ironBarsBlockUpdateShape(World &world, Pos p,
                                             const BlockState &state,
                                             Direction direction, Pos,
                                             const BlockState &neighbor) {
    return ironBarsUpdateShape(world, p, state, direction, neighbor);
  }

  static BlockState pistonHeadUpdateShape(World &world, Pos,
                                          const BlockState &state,
                                          Direction direction, Pos neighborPos,
                                          const BlockState &) {
    if (opposite(direction) == directionOf(state)) {
      const BlockState base = world.getBlock(neighborPos);
      if (!fittingBase(state, base) &&
          !(base.is(Blocks::MOVING_PISTON) && facingOf(base) == facingOf(state)))
        return airState();
    }
    return state;
  }

  static BlockState observerUpdateShape(World &world, Pos p,
                                        const BlockState &state,
                                        Direction direction, Pos,
                                        const BlockState &) {
    if (directionOf(state, Direction::South) == direction &&
        !poweredOf(state) && !world.hasScheduledTick(p, state.block()))
      world.scheduleTick(p, state.block(), 2);
    return state;
  }

  static int parseFireAge(const BlockState &state) {
    int age = 0;
    for (char c : state.getView("age")) {
      if (c < '0' || c > '9')
        return 0;
      age = age * 10 + (c - '0');
    }
    return std::clamp(age, 0, 15);
  }

  static bool fireIsValidLocation(World &world, Pos p) {
    for (Direction d : {Direction::Down, Direction::Up, Direction::North,
                        Direction::South, Direction::West, Direction::East}) {
      if (fireFlammability(world.getBlock(p.relative(d))).ignite > 0)
        return true;
    }
    return false;
  }

  static bool fireCanSurvive(World &world, Pos p) {
    const Pos below = p.relative(Direction::Down);
    const BlockState belowState = world.getBlock(below);
    if (faceSturdy(world, below, belowState, Direction::Up, SupportType::Full))
      return true;
    return fireIsValidLocation(world, p);
  }

  static bool fireIsNearRain(const World &world, Pos pos) {
    return world.isRainingAt(pos) ||
           world.isRainingAt(pos.relative(Direction::West)) ||
           world.isRainingAt(pos.relative(Direction::East)) ||
           world.isRainingAt(pos.relative(Direction::North)) ||
           world.isRainingAt(pos.relative(Direction::South));
  }

  static bool biomeHasIncreasedFireBurnout(std::string_view biomeId) {
    return biomeId == "minecraft:bamboo_jungle" ||
           biomeId == "minecraft:frozen_peaks" ||
           biomeId == "minecraft:jagged_peaks" ||
           biomeId == "minecraft:jungle" ||
           biomeId == "minecraft:mangrove_swamp" ||
           biomeId == "minecraft:mushroom_fields" ||
           biomeId == "minecraft:snowy_slopes" ||
           biomeId == "minecraft:swamp";
  }

  static int fireIgniteOddsAt(const World &world, Pos pos) {
    if (!world.getBlock(pos).isAir())
      return 0;
    int odds = 0;
    for (Direction d : {Direction::Down, Direction::Up, Direction::North,
                        Direction::South, Direction::West, Direction::East}) {
      odds = std::max(fireFlammability(world.getBlock(pos.relative(d))).ignite,
                      odds);
    }
    return odds;
  }

  static void fireCheckBurnOut(World &world, Pos pos, int chance, int age) {
    const int odds = fireFlammability(world.getBlock(pos)).burn;
    if (chance > 0 && world.random.nextInt(chance) < odds) {
      const BlockState oldState = world.getBlock(pos);
      if (world.random.nextInt(age + 10) < 5 && !world.isRainingAt(pos)) {
        const int newAge = std::min(age + world.random.nextInt(5) / 4, 15);
        world.setBlock(pos, fireStateWithAge(world, pos, newAge), 3);
      } else {
        world.removeBlock(pos, false);
      }
      if (oldState.is(Blocks::TNT) && world.rules.tntExplodes) {
        world.spawnPrimedTnt({pos.x + 0.5, double(pos.y), pos.z + 0.5}, 80);
      }
    }
  }

  static bool soulFireCanSurvive(World &world, Pos p) {
    const BlockState belowState = world.getBlock(p.relative(Direction::Down));
    return world.hasBlockTag(belowState, "minecraft:soul_fire_base_blocks")
        .value_or(false);
  }

  static void fireOnPlace(World &world, Pos p, const BlockState &state,
                          const BlockState &oldState, bool) {
    if (!oldState.sameBlock(state)) {
      if (isInPortalDimension(world)) {
        if (auto shape =
                PortalShape::findEmptyPortalShape(world, p, PortalAxis::X);
            shape.has_value()) {
          shape->createPortalBlocks(world);
          return;
        }
      }
      const bool survives = state.is(Blocks::SOUL_FIRE)
                                ? soulFireCanSurvive(world, p)
                                : fireCanSurvive(world, p);
      if (!survives)
        world.removeBlock(p, false);
    }
    if (state.is(Blocks::FIRE)) {
      world.scheduleTick(p, state.block(), 30 + world.random.nextInt(10));
    }
  }

  static BlockState fireUpdateShape(World &world, Pos p,
                                    const BlockState &state, Direction, Pos,
                                    const BlockState &) {
    return fireCanSurvive(world, p)
               ? fireStateWithAge(world, p, parseFireAge(state))
               : airState();
  }

  static void fireTick(World &world, Pos pos, const BlockState &initialState,
                      Random &) {
    world.scheduleTick(pos, initialState.block(),
                       30 + world.random.nextInt(10));
    if (!world.anyPlayerCloseEnoughForFireSpread(pos))
      return;
    if (!fireCanSurvive(world, pos))
      world.removeBlock(pos, false);

    const BlockState belowState = world.getBlock(pos.relative(Direction::Down));
    const bool infiniBurn =
        world.hasBlockTag(belowState, world.dimension().infiniburn)
            .value_or(false);
    const int age = parseFireAge(initialState);
    if (!infiniBurn && world.isRaining() && fireIsNearRain(world, pos) &&
        world.random.nextFloat() < 0.2f + static_cast<float>(age) * 0.03f) {
      world.removeBlock(pos, false);
      return;
    }

    const int newAge = std::min(15, age + world.random.nextInt(3) / 2);
    if (age != newAge) {
      world.setBlock(pos, initialState.with("age", std::to_string(newAge)), 260);
    }

    if (!infiniBurn) {
      if (!fireIsValidLocation(world, pos)) {
        const Pos below = pos.relative(Direction::Down);
        if (!faceSturdy(world, below, world.getBlock(below), Direction::Up,
                        SupportType::Full) ||
            age > 3) {
          world.removeBlock(pos, false);
        }
        return;
      }
      if (age == 15 && world.random.nextInt(4) == 0 &&
          fireFlammability(world.getBlock(pos.relative(Direction::Down)))
                  .ignite <= 0) {
        world.removeBlock(pos, false);
        return;
      }
    }

    const bool increasedBurnout =
        biomeHasIncreasedFireBurnout(world.getBiome(pos));
    const int extra = increasedBurnout ? -50 : 0;
    fireCheckBurnOut(world, pos.relative(Direction::East), 300 + extra, age);
    fireCheckBurnOut(world, pos.relative(Direction::West), 300 + extra, age);
    fireCheckBurnOut(world, pos.relative(Direction::Down), 250 + extra, age);
    fireCheckBurnOut(world, pos.relative(Direction::Up), 250 + extra, age);
    fireCheckBurnOut(world, pos.relative(Direction::North), 300 + extra, age);
    fireCheckBurnOut(world, pos.relative(Direction::South), 300 + extra, age);

    const int diffId = static_cast<int>(world.difficulty);
    const bool raining = world.isRaining();
    for (int xx = -1; xx <= 1; ++xx) {
      for (int zz = -1; zz <= 1; ++zz) {
        for (int yy = -1; yy <= 4; ++yy) {
          if (xx == 0 && yy == 0 && zz == 0)
            continue;
          int rate = 100;
          if (yy > 1)
            rate += (yy - 1) * 100;
          const Pos testPos{pos.x + xx, pos.y + yy, pos.z + zz};
          const int igniteOdds = fireIgniteOddsAt(world, testPos);
          if (igniteOdds > 0) {
            int odds = (igniteOdds + 40 + diffId * 7) / (age + 30);
            if (increasedBurnout)
              odds /= 2;
            if (odds > 0 && world.random.nextInt(rate) <= odds &&
                (!raining || !fireIsNearRain(world, testPos))) {
              const int spreadAge =
                  std::min(15, age + world.random.nextInt(5) / 4);
              world.setBlock(testPos, fireStateWithAge(world, testPos, spreadAge),
                             3);
            }
          }
        }
      }
    }
  }

  static BlockState soulFireUpdateShape(World &world, Pos p,
                                        const BlockState &state, Direction, Pos,
                                        const BlockState &) {
    return soulFireCanSurvive(world, p) ? state : airState();
  }

  static bool chorusPlantCanSurvive(World &world, Pos pos) {
    const BlockState belowState = world.getBlock(pos.relative(Direction::Down));
    const bool blockAboveOrBelow =
        !world.getBlock(pos.relative(Direction::Up)).isAir() &&
        !belowState.isAir();
    for (Direction d :
         {Direction::North, Direction::East, Direction::South, Direction::West}) {
      const Pos neighborPos = pos.relative(d);
      const BlockState neighborState = world.getBlock(neighborPos);
      if (neighborState.is(Blocks::CHORUS_PLANT)) {
        if (blockAboveOrBelow)
          return false;
        const BlockState below =
            world.getBlock(neighborPos.relative(Direction::Down));
        if (below.is(Blocks::CHORUS_PLANT) ||
            world.hasBlockTag(below, "minecraft:supports_chorus_plant")
                .value_or(false)) {
          return true;
        }
      }
    }
    return belowState.is(Blocks::CHORUS_PLANT) ||
           world.hasBlockTag(belowState, "minecraft:supports_chorus_plant")
               .value_or(false);
  }

  static BlockState chorusPlantUpdateShape(World &world, Pos p,
                                           const BlockState &state,
                                           Direction dirToNeighbor, Pos,
                                           const BlockState &neighborState) {
    if (!chorusPlantCanSurvive(world, p)) {
      world.scheduleTick(p, Blocks::CHORUS_PLANT.name(), 1);
      return state;
    }
    const bool connect =
        neighborState.is(Blocks::CHORUS_PLANT) ||
        neighborState.is(Blocks::CHORUS_FLOWER) ||
        (dirToNeighbor == Direction::Down &&
         world.hasBlockTag(neighborState, "minecraft:supports_chorus_plant")
             .value_or(false));
    const std::string propName = directionName(dirToNeighbor);
    return state.hasProperty(propName)
               ? state.with(propName, connect ? "true" : "false")
               : state;
  }

  static void chorusPlantTick(World &world, Pos pos, const BlockState &,
                             Random &) {
    if (!chorusPlantCanSurvive(world, pos)) {
      world.dropBlockLoot(pos, world.getBlock(pos));
      world.removeBlock(pos, false);
    }
  }

  static BlockState netherPortalUpdateShape(World &world, Pos p,
                                            const BlockState &state,
                                            Direction direction, Pos,
                                            const BlockState &neighbor) {
    const BlockAxis updateAxis = axisOfDirection(direction);
    const PortalAxis portalAxis = portalAxisOfState(state);
    const BlockAxis portalBlockAxis =
        portalAxis == PortalAxis::X ? BlockAxis::X : BlockAxis::Z;
    const bool wrongAxis =
        portalBlockAxis != updateAxis && isHorizontalDirection(direction);
    if (!wrongAxis && !neighbor.is(Blocks::NETHER_PORTAL) &&
        !PortalShape::findAnyShape(world, p, portalAxis).isComplete()) {
      return airState();
    }
    return state;
  }

  static BlockState noteBlockUpdateShape(World &world, Pos p,
                                         const BlockState &state,
                                         Direction direction, Pos,
                                         const BlockState &) {
    if (direction == Direction::Up || direction == Direction::Down) {
      const Instrument aboveInst =
          world.getBlock(p.relative(Direction::Up))
              .block()
              .metadata()
              .instrument;
      Instrument chosen = Instrument::Harp;
      if (static_cast<std::uint8_t>(aboveInst) >=
          static_cast<std::uint8_t>(Instrument::Zombie)) {
        chosen = aboveInst;
      } else {
        const Instrument belowInst =
            world.getBlock(p.relative(Direction::Down))
                .block()
                .metadata()
                .instrument;
        chosen = static_cast<std::uint8_t>(belowInst) >=
                         static_cast<std::uint8_t>(Instrument::Zombie)
                     ? Instrument::Harp
                     : belowInst;
      }
      return state.with(PropertyKind::Instrument,
                        static_cast<std::uint8_t>(chosen));
    }
    return state;
  }

  // ---- scheduled tick ----
  static void observerTick(World &world, Pos pos, const BlockState &s,
                          Random &) {
    const bool on = poweredOf(s);
    world.setBlock(
        pos, s.with(PropertyKind::Powered, on ? std::uint8_t{0} : std::uint8_t{1}),
        2);
    if (!on)
      world.scheduleTick(pos, s.block(), 2);
    world.observerNotify(pos, s);
  }

  static void redstoneLampTick(World &world, Pos pos, const BlockState &s,
                              Random &) {
    if (litOf(s) && !world.hasNeighborSignal(pos))
      world.setBlock(pos, s.with("lit", "false"), 2);
  }

  static bool fallingBlockIsFree(const World &world, const BlockState &state) {
    return state.isAir() ||
           world.hasBlockTag(state, "minecraft:fire").value_or(false) ||
           isLiquidBlock(state) || state.block().metadata().replaceable ||
           isReplaceable(state);
  }

  static void fallingBlockTick(World &world, Pos pos, const BlockState &s,
                              Random &) {
    if (pos.y >= world.minY_ &&
        fallingBlockIsFree(world, world.getBlock(pos.relative(Direction::Down))))
      FallingBlockEntity::fall(world, pos, s);
  }


  // =================== Batch 3：C2 补齐的方块 tick 绑定 ===================
  // 全部逐条对照 26.1 `net/minecraft/world/level/block/*.java`。
  // 依赖尚未建模的机制（BlockEntity / Entity / GameEvent / EnvironmentAttributes）
  // 的方块**不绑定** tick 槽位，只在 docs/batch3-tick-random-and-bindings.md 记录
  // 阻塞点——绝不以空实现冒充已完成。

  // 对应 `Level.destroyBlock(pos, drop)` 的方块侧子集：按 `drop` 决定是否走战利品
  // 表，然后写回该位置所属流体的遗留方块（`Level.java:276-300`）。
  static void batch3DestroyBlock(World &world, Pos pos, bool drop) {
    const BlockState current = world.getBlock(pos);
    if (current.isAir())
      return;
    if (drop)
      world.dropBlockLoot(pos, current);
    // TODO: `Level.destroyBlock` 的 `gameEvent(GameEvent.BLOCK_DESTROY)` 与破坏粒子/
    // 音效依赖 Batch 6（GameEvent）与 Batch 11（levelEvent）。掉落本身已按
    // `Block.dropResources` 走战利品表，与原版可观测的物品产出一致。
    const FluidState fluidState = fluidStateOf(current);
    world.setBlock(pos, fluidState.getType().createLegacyBlock(fluidState), 3);
  }

  // 珊瑚族与避雷针的注册表分类。26.1 的 `Blocks.java` 里这 40 个珊瑚方块与
  // 4 个避雷针变体在命名上完全规则，无需为它们扩大 `BlockClassFlag` 位域：
  //   - `CoralBlock`：`[dead_]<color>_coral_block`
  //   - `CoralPlantBlock`：`[dead_]<color>_coral`（无 `_block` / `_fan`）
  // 死珊瑚（`DeadCoralBlock` / `DeadCoralPlantBlock` / `DeadCoralFanBlock` /
  // `DeadCoralWallFanBlock`）在 26.1 里是纯 `Block`，**没有** `tick` 覆写；只有活
  // 的那四个类才有。因此两条判定都必须排除 `dead_` 前缀。
  static bool isLiveCoralName(std::string_view shortName) {
    return !shortName.starts_with("dead_");
  }

  static bool isCoralBlockBlock(const Block &block) {
    return isLiveCoralName(block.shortName()) &&
           block.shortName().ends_with("_coral_block");
  }

  static bool isCoralPlantBlock(const Block &block) {
    const std::string_view n = block.shortName();
    return isLiveCoralName(n) && n.ends_with("_coral") &&
           !n.ends_with("_coral_block") && !n.ends_with("_coral_fan") &&
           !n.ends_with("_coral_wall_fan");
  }

  static bool isLightningRodBlock(const Block &block) {
    return block.shortName().ends_with("lightning_rod");
  }
  // 珊瑚活/死变体映射。原版由 `new CoralBlock(deadBlock, ...)` 把死方块存进
  // `deadBlock` 字段；本引擎没有构造器注入通道，因此按 `Blocks` 的命名约定
  // （`<x>` <-> `dead_<x>`）解析，与 `Blocks.java` 的注册表逐项对应。
  static const Block *deadCoralVariant(const Block &alive) {
    const std::string_view shortName = alive.shortName();
    if (shortName.starts_with("dead_"))
      return nullptr;
    std::string deadName("minecraft:dead_");
    deadName.append(shortName);
    return findBlockByName(deadName);
  }

  // ---- BubbleColumnBlock.java:68 `tick` ----
  // `canOccupy`：`state.is(bubble_column)`，或该格是 `LiquidBlock`、流体属于
  // `#bubble_column_can_occupy`（26.1 只含 `minecraft:water`）、是源头且 amount>=8。
  static bool bubbleColumnCanOccupy(const BlockState &occupyState) {
    if (occupyState.is(Blocks::BUBBLE_COLUMN))
      return true;
    const FluidState fluid = fluidStateOf(occupyState);
    return fluidHasTag(fluid.getType(), FluidTag::Water) &&
           isLiquidBlock(occupyState) && fluid.isSource() &&
           fluid.getAmount() >= 8;
  }

  static void bubbleColumnUpdateColumn(World &world, Pos occupyAt) {
    const BlockState occupyState = world.getBlock(occupyAt);
    if (!bubbleColumnCanOccupy(occupyState))
      return;
    const Pos belowPos = occupyAt.relative(Direction::Down);
    const BlockState belowState = world.getBlock(belowPos);
    BlockState columnState;
    if (belowState.is(Blocks::BUBBLE_COLUMN)) {
      columnState = belowState;
    } else if (world
                   .hasBlockTag(belowState,
                                "minecraft:enables_bubble_column_push_up")
                   .value_or(false)) {
      columnState = Blocks::BUBBLE_COLUMN.defaultState().with(
          PropertyKind::Drag, std::uint8_t{0});
    } else if (world
                   .hasBlockTag(belowState,
                                "minecraft:enables_bubble_column_drag_down")
                   .value_or(false)) {
      columnState = Blocks::BUBBLE_COLUMN.defaultState().with(
          PropertyKind::Drag, std::uint8_t{1});
    } else {
      columnState = occupyState.is(Blocks::BUBBLE_COLUMN)
                        ? Blocks::WATER.defaultState()
                        : occupyState;
    }
    world.setBlock(occupyAt, columnState, 2);
    Pos pos = occupyAt.relative(Direction::Up);
    while (bubbleColumnCanOccupy(world.getBlock(pos))) {
      if (!world.setBlock(pos, columnState, 2))
        return;
      pos = pos.relative(Direction::Up);
    }
  }

  static void bubbleColumnTick(World &world, Pos pos, const BlockState &,
                               Random &) {
    bubbleColumnUpdateColumn(world, pos);
  }

  // ---- GrowingPlantBlock.java:59 `tick`（KELP 头 + KELP_PLANT 体共用）----
  // `if (!state.canSurvive(level, pos)) level.destroyBlock(pos, true);`
  // `canSurvive`：`attachedTo = pos.relative(growthDirection.getOpposite())`；海带的
  // growthDirection 是 UP，故取 `pos.below()`。`KelpBlock.canAttachTo` =
  // `!state.is(BlockTags.CANNOT_SUPPORT_KELP)`。
  static bool kelpCanSurvive(World &world, Pos pos) {
    const Pos attachedToPos = pos.relative(Direction::Down);
    const BlockState attachedToState = world.getBlock(attachedToPos);
    if (world.hasBlockTag(attachedToState, "minecraft:cannot_support_kelp")
            .value_or(false))
      return false;
    if (attachedToState.is(Blocks::KELP) ||
        attachedToState.is(Blocks::KELP_PLANT))
      return true;
    return faceSturdy(world, attachedToPos, attachedToState, Direction::Up);
  }

  static void kelpTick(World &world, Pos pos, const BlockState &, Random &) {
    if (!kelpCanSurvive(world, pos))
      batch3DestroyBlock(world, pos, true);
  }

  // ---- ScaffoldingBlock.java:121 `tick` ----
  // `getDistance`：`pos.mutable().move(Direction.DOWN)` 起算；下方是脚手架则取其
  // DISTANCE，下方 `isFaceSturdy(UP)` 则直接返回 0；再对四个水平方向取
  // `min(distance, neighbor.DISTANCE + 1)`，取到 1 立即跳出。
  static int scaffoldingDistance(World &world, Pos pos) {
    const Pos belowPos = pos.relative(Direction::Down);
    const BlockState belowState = world.getBlock(belowPos);
    int distance = 7;
    if (belowState.is(Blocks::SCAFFOLDING)) {
      distance = static_cast<int>(
          propertyValue(belowState, PropertyKind::Distance, 7));
    } else if (faceSturdy(world, belowPos, belowState, Direction::Up)) {
      return 0;
    }
    for (Direction d : {Direction::North, Direction::South, Direction::West,
                        Direction::East}) {
      const BlockState relativeState = world.getBlock(pos.relative(d));
      if (!relativeState.is(Blocks::SCAFFOLDING))
        continue;
      const int neighborDistance = static_cast<int>(
          propertyValue(relativeState, PropertyKind::Distance, 7));
      distance = std::min(distance, neighborDistance + 1);
      if (distance == 1)
        break;
    }
    return distance;
  }

  static bool scaffoldingIsBottom(World &world, Pos pos, int distance) {
    return distance > 0 &&
           !world.getBlock(pos.relative(Direction::Down)).is(Blocks::SCAFFOLDING);
  }

  static void scaffoldingTick(World &world, Pos pos, const BlockState &state,
                              Random &) {
    const int distance = scaffoldingDistance(world, pos);
    const BlockState newState =
        state.with(PropertyKind::Distance, static_cast<std::uint8_t>(distance))
            .with(PropertyKind::Bottom,
                  scaffoldingIsBottom(world, pos, distance) ? std::uint8_t{1}
                                                            : std::uint8_t{0});
    if (distance == 7) {
      if (static_cast<int>(propertyValue(state, PropertyKind::Distance, 7)) == 7)
        FallingBlockEntity::fall(world, pos, newState);
      else
        batch3DestroyBlock(world, pos, true);
    } else if (state != newState) {
      world.setBlock(pos, newState, 3);
    }
  }

  // ---- BigDripleafBlock.java:204 `tick` ----
  // `DELAY_UNTIL_NEXT_TILT_STATE`：UNSTABLE 10 / PARTIAL 10 / FULL 100，其余 -1。
  static int bigDripleafTiltDelay(int tilt) {
    if (tilt == 1 || tilt == 2) // Tilt.UNSTABLE / Tilt.PARTIAL
      return 10;
    if (tilt == 3) // Tilt.FULL
      return 100;
    return -1;
  }

  // `setTilt`：`level.setBlock(pos, state.setValue(TILT, tilt), 2)`。
  static void bigDripleafSetTilt(World &world, Pos pos, const BlockState &state,
                                 int tilt) {
    world.setBlock(
        pos, state.with(PropertyKind::Tilt, static_cast<std::uint8_t>(tilt)), 2);
    // TODO: `tilt.causesVibration() && tilt != previousTilt` 时的
    // `GameEvent.BLOCK_CHANGE`（Batch 6）；`playTiltSound` /
    // `playSound(BIG_DRIPLEAF_TILT_UP|DOWN)`（Batch 11）。
  }

  static void bigDripleafTick(World &world, Pos pos, const BlockState &state,
                              Random &) {
    if (world.hasNeighborSignal(pos)) {
      bigDripleafSetTilt(world, pos, state, 0 /* Tilt.NONE */);
      return;
    }
    const int tilt =
        static_cast<int>(propertyValue(state, PropertyKind::Tilt, 0));
    if (tilt == 1 /* UNSTABLE */ || tilt == 2 /* PARTIAL */) {
      const int next = tilt + 1;
      bigDripleafSetTilt(world, pos, state, next);
      const int delay = bigDripleafTiltDelay(next);
      if (delay != -1)
        world.scheduleTick(pos, state.block(), delay);
    } else if (tilt == 3 /* FULL */) {
      bigDripleafSetTilt(world, pos, state, 0 /* Tilt.NONE */);
    }
  }

  // ---- BigDripleafStemBlock.java:95 `tick` ----
  static bool bigDripleafStemCanSurvive(World &world, Pos pos) {
    const BlockState belowState = world.getBlock(pos.relative(Direction::Down));
    const BlockState aboveState = world.getBlock(pos.relative(Direction::Up));
    const bool belowOk =
        belowState.is(Blocks::BIG_DRIPLEAF_STEM) ||
        world.hasBlockTag(belowState, "minecraft:supports_big_dripleaf")
            .value_or(false);
    const bool aboveOk = aboveState.is(Blocks::BIG_DRIPLEAF_STEM) ||
                         aboveState.is(Blocks::BIG_DRIPLEAF);
    return belowOk && aboveOk;
  }

  static void bigDripleafStemTick(World &world, Pos pos, const BlockState &,
                                  Random &) {
    if (!bigDripleafStemCanSurvive(world, pos))
      batch3DestroyBlock(world, pos, true);
  }

  // ---- FrogspawnBlock.java:85 `tick` ----
  // `mayPlaceOn`：下方 `fluid.is(SUPPORTS_FROGSPAWN)` 或方块属于
  // `#supports_frogspawn`，且本格流体为 `Fluids.EMPTY`。
  static bool frogspawnMayPlaceOn(World &world, Pos pos) {
    const Pos belowPos = pos.relative(Direction::Down);
    const BlockState belowState = world.getBlock(belowPos);
    const FluidState belowFluid = fluidStateOf(belowState);
    const bool supported =
        fluidHasTag(belowFluid.getType(), FluidTag::Water) ||
        world.hasBlockTag(belowState, "minecraft:supports_frogspawn")
            .value_or(false);
    return supported && fluidStateOf(world.getBlock(pos)).isEmpty();
  }

  // TODO: `FrogspawnBlock.spawnTadpoles`（`FrogspawnBlock.java:130-150`）：
  //   `int n = random.nextInt(2, 6)`；每只 `Tadpole` 用
  //   `Mth.clamp(random.nextDouble(), 0.2F, 0.7999999970197678)` 分别偏移 x/z，
  //   `y = pos.getY() - 0.5`，`yRot = random.nextInt(1, 361)`，再
  //   `setPersistenceRequired()` + `addFreshEntity`。
  //
  // 阻塞点：`minecraft:tadpole` 在 `src/world/entity/mob.cpp:126` 的 `kMobTypeSpecs`
  // 里**没有** `MobSpecFlag::Supported`（只有 `kBaby16 | kWater`），
  // 因此 `createMob("minecraft:tadpole")` 会走到
  // `redstone: createMob rejected non-mob or unsupported type` 分支并返回 nullptr。
  // 也就是说本仓库把蝌蚪登记成「已知但未实现行为」的生物，不能生成。
  // 强行生成只会打印错误并返回空，属于用空实现冒充，因此这里保留 TODO，
  // **不做**部分实现、也不消耗 `random.nextInt(2, 6)` 等随机数（否则会改变随机流）。

  static void frogspawnTick(World &world, Pos pos, const BlockState &,
                            Random &random) {
    if (!frogspawnMayPlaceOn(world, pos)) {
      batch3DestroyBlock(world, pos, false);
      return;
    }
    // `hatchFrogspawn`：`destroyBlock(level, pos)`（不掉落）+ 音效 + 蝌蚪。
    batch3DestroyBlock(world, pos, false);
    // TODO: `SoundEvents.FROGSPAWN_HATCH`（Batch 11 的 playSound）；
    // `FrogspawnBlock.spawnTadpoles` 见上方 TODO——`minecraft:tadpole` 在 `mob.cpp` 里缺 `MobSpecFlag::Supported`，
    // `createMob` 会拒绝，无法生成实体。这里**不**消耗任何随机数。
    (void)random;
  }

  // ---- CactusBlock.java:48 `tick` ----
  // `canSurvive`：四个水平方向都不能 `isSolid` 或有岩浆；下方是本方块或
  // `#supports_cactus`；上方不能是液体。
  static bool cactusCanSurviveWorld(World &world, Pos pos) {
    for (Direction d : {Direction::North, Direction::South, Direction::West,
                        Direction::East}) {
      const BlockState neighbor = world.getBlock(pos.relative(d));
      if (blocksMotion(neighbor) ||
          fluidStateOf(neighbor).getType().is(Fluids::lava()))
        return false;
    }
    const BlockState belowState = world.getBlock(pos.relative(Direction::Down));
    const bool belowOk =
        belowState.is(Blocks::CACTUS) ||
        world.hasBlockTag(belowState, "minecraft:supports_cactus")
            .value_or(false);
    return belowOk &&
           !isLiquidBlock(world.getBlock(pos.relative(Direction::Up)));
  }

  static void cactusTick(World &world, Pos pos, const BlockState &, Random &) {
    if (!cactusCanSurviveWorld(world, pos))
      batch3DestroyBlock(world, pos, true);
  }

  // ---- SugarCaneBlock.java:44 `tick` ----
  // `canSurvive`：下方同方块直接为真；下方属于 `#supports_sugar_cane` 时，下方四邻
  // 需有 `FluidTags.SUPPORTS_SUGAR_CANE_ADJACENTLY` 流体或
  // `BlockTags.SUPPORTS_SUGAR_CANE_ADJACENTLY` 方块。
  static bool sugarCaneCanSurvive(World &world, Pos pos) {
    const Pos below = pos.relative(Direction::Down);
    const BlockState stateBelow = world.getBlock(below);
    if (stateBelow.is(Blocks::SUGAR_CANE))
      return true;
    if (!world.hasBlockTag(stateBelow, "minecraft:supports_sugar_cane")
             .value_or(false))
      return false;
    for (Direction d : {Direction::North, Direction::South, Direction::West,
                        Direction::East}) {
      const BlockState blockState = world.getBlock(below.relative(d));
      const FluidState fluidState = fluidStateOf(blockState);
      if (fluidHasTag(fluidState.getType(), FluidTag::Water) ||
          world.hasBlockTag(blockState,
                            "minecraft:supports_sugar_cane_adjacently")
              .value_or(false))
        return true;
    }
    return false;
  }

  static void sugarCaneTick(World &world, Pos pos, const BlockState &,
                            Random &) {
    if (!sugarCaneCanSurvive(world, pos))
      batch3DestroyBlock(world, pos, true);
  }

  // ---- FarmlandBlock.java:88 `tick` ----
  // 与 randomTick 的干涸路径**不同**：tick 只在上方变成实心且不维护耕地时触发。
  static void farmlandTick(World &world, Pos pos, const BlockState &, Random &) {
    const BlockState aboveState = world.getBlock(pos.relative(Direction::Up));
    const bool maintain =
        world.hasBlockTag(aboveState, "minecraft:maintains_farmland")
            .value_or(false);
    if (!blocksMotion(aboveState) || maintain)
      return;
    world.setBlock(pos, Blocks::DIRT.defaultState(), 3);
    // TODO: `GameEvent.BLOCK_CHANGE`（Batch 6）。
  }

  // ---- CoralBlock.java:38 `tick` ----
  static bool coralScanForWater(World &world, Pos pos) {
    for (Direction d : {Direction::Down, Direction::Up, Direction::North,
                        Direction::South, Direction::West, Direction::East}) {
      if (fluidHasTag(fluidStateOf(world.getBlock(pos.relative(d))).getType(),
                      FluidTag::Water))
        return true;
    }
    return false;
  }

  // `BaseCoralPlantTypeBlock.scanForWater`：`waterlogged` 为真时直接返回 true。
  static bool coralPlantScanForWater(World &world, Pos pos,
                                     const BlockState &state) {
    if (waterloggedOf(state))
      return true;
    return coralScanForWater(world, pos);
  }

  static void coralBlockTick(World &world, Pos pos, const BlockState &state,
                             Random &) {
    if (coralScanForWater(world, pos))
      return;
    if (const Block *dead = deadCoralVariant(state.block()))
      world.setBlock(pos, dead->defaultState(), 2);
  }

  // `CoralPlantBlock.tick` 与 `CoralFanBlock.tick` 的唯一区别是 `deadBlock` 的族
  // （`dead_<color>_coral` 与 `dead_<color>_coral_fan`）。`deadCoralVariant` 按名字
  // 解析出正确的死方块，因此两者共用同一条写入逻辑。
  static void coralPlantOrFanTickBody(World &world, Pos pos,
                                      const BlockState &state) {
    if (coralPlantScanForWater(world, pos, state))
      return;
    const Block *dead = deadCoralVariant(state.block());
    if (!dead)
      return;
    world.setBlock(
        pos,
        dead->defaultState().with(PropertyKind::Waterlogged, std::uint8_t{0}),
        2);
  }

  static void coralPlantTick(World &world, Pos pos, const BlockState &state,
                             Random &) {
    coralPlantOrFanTickBody(world, pos, state);
  }

  static void coralFanTick(World &world, Pos pos, const BlockState &state,
                           Random &) {
    coralPlantOrFanTickBody(world, pos, state);
  }

  // `CoralWallFanBlock.tick` 额外保留 FACING。
  static void coralWallFanTick(World &world, Pos pos, const BlockState &state,
                               Random &) {
    if (coralPlantScanForWater(world, pos, state))
      return;
    const Block *dead = deadCoralVariant(state.block());
    if (!dead)
      return;
    world.setBlock(
        pos,
        dead->defaultState()
            .with(PropertyKind::Waterlogged, std::uint8_t{0})
            .with(PropertyKind::Facing,
                  static_cast<std::uint8_t>(
                      propertyValue(state, PropertyKind::Facing, 0))),
        2);
  }

  // ---- DirtPathBlock.java:62 `tick` ----
  // `FarmlandBlock.turnToDirt(null, state, level, pos)`：转为 DIRT。
  static void dirtPathTick(World &world, Pos pos, const BlockState &, Random &) {
    world.setBlock(pos, Blocks::DIRT.defaultState(), 3);
    // TODO: `GameEvent.BLOCK_CHANGE`（Batch 6）。
  }

  // ---- HangingMossBlock.java:89 `tick`（pale_hanging_moss）----
  // `MultifaceBlock.canAttachTo(level, UP, neighbourPos, above)` 的判定就是
  // `above.isFaceSturdy(level, neighbourPos, UP)`；或上方仍是本方块。
  static bool hangingMossCanStayAtPosition(World &world, Pos pos) {
    const Pos neighbourPos = pos.relative(Direction::Up);
    const BlockState blockState = world.getBlock(neighbourPos);
    return faceSturdy(world, neighbourPos, blockState, Direction::Up) ||
           blockState.is(Blocks::PALE_HANGING_MOSS);
  }

  static void hangingMossTick(World &world, Pos pos, const BlockState &,
                              Random &) {
    if (!hangingMossCanStayAtPosition(world, pos))
      batch3DestroyBlock(world, pos, true);
  }

  // ---- LightningRodBlock.java:97 `tick` ----
  static void lightningRodTick(World &world, Pos pos, const BlockState &state,
                               Random &) {
    world.setBlock(pos, state.with(PropertyKind::Powered, std::uint8_t{0}), 3);
    // `updateNeighbours`：`front = facing.getOpposite()`，只通知
    // `pos.relative(front)`（原版 26.1 的定向 `updateNeighborsAt`）。
    const Direction front = opposite(directionOf(state));
    world.updateNeighborsAt(pos.relative(front), state.block());
  }

  // ---- TripWireHookBlock.java:198 `tick` ----
  // `calculateState(level, pos, state, false, true, -1, null)`。
  // 完整复刻 1..41 的前向扫描、`attached &= receiverPos > 1`、
  // `powered &= attached`、对端钩子的写入与双向邻居通知，
  // 以及 `wasAttached != attached` 时对沿途绊线的 ATTACHED 回写。
  static void tripWireHookCalculateState(World &world, Pos pos,
                                         const BlockState &state) {
    const Direction direction = directionOf(state);
    const bool wasAttached =
        propertyValue(state, PropertyKind::Attached, 0) != 0;
    const Block &block = state.block();
    bool attached = true;
    bool powered = false;
    int receiverPos = 0;
    std::array<BlockState, 42> wireStates{};
    // `Pos::relative(Direction, int)` 不在本引擎的 `Pos` API 里（原版 BlockPos
    // 有该重载）；这里用一个等价的步进 lambda 保持逐格语义不变。
    const auto step = [&pos, direction](int n) {
      Pos p = pos;
      for (int k = 0; k < n; ++k)
        p = p.relative(direction);
      return p;
    };

    for (int i = 1; i < 42; ++i) {
      const Pos testPos = step(i);
      const BlockState wireState = world.getBlock(testPos);
      if (wireState.is(Blocks::TRIPWIRE_HOOK)) {
        if (directionOf(wireState) == opposite(direction))
          receiverPos = i;
        break;
      }
      if (!wireState.is(Blocks::TRIPWIRE)) {
        attached = false;
      } else {
        const bool wireArmed =
            propertyValue(wireState, PropertyKind::Disarmed, 0) == 0;
        const bool wirePowered =
            propertyValue(wireState, PropertyKind::Powered, 0) != 0;
        powered |= wireArmed && wirePowered;
        wireStates[static_cast<std::size_t>(i)] = wireState;
      }
    }

    attached = attached && receiverPos > 1;
    powered = powered && attached;
    const BlockState newState =
        block.defaultState()
            .with(PropertyKind::Attached,
                  attached ? std::uint8_t{1} : std::uint8_t{0})
            .with(PropertyKind::Powered,
                  powered ? std::uint8_t{1} : std::uint8_t{0});
    const auto notifyNeighbors = [&world, &block](Pos p, Direction dir) {
      const Direction front = opposite(dir);
      world.updateNeighborsAt(p, block);
      world.updateNeighborsAt(p.relative(front), block);
    };
    if (receiverPos > 0) {
      const Pos testPos = step(receiverPos);
      const Direction oppositeDir = opposite(direction);
      world.setBlock(
          testPos,
          newState.with(PropertyKind::Facing,
                        static_cast<std::uint8_t>(oppositeDir)),
          3);
      notifyNeighbors(testPos, oppositeDir);
      if (!world.getBlock(pos).is(Blocks::TRIPWIRE_HOOK)) {
        // `onRemoved(newState, level, pos)`：当前格已被移除时只做邻居通知。
        if (powered)
          notifyNeighbors(pos, direction);
        return;
      }
      // TODO: `emitState` 的 `playSound` / `GameEvent`（Batch 6 / Batch 11）。
    }
    // TODO: `emitState` 的 `playSound` / `GameEvent`（Batch 6 / Batch 11）；
    // `TRIPWIRE_DETACH` 的 `level.getRandom().nextFloat()` 音高也不消耗随机数。
    world.setBlock(pos,
                   newState.with(PropertyKind::Facing,
                                 static_cast<std::uint8_t>(direction)),
                   3);
    notifyNeighbors(pos, direction);
    if (wasAttached != attached) {
      for (int i = 1; i < receiverPos; ++i) {
        if (!wireStates[static_cast<std::size_t>(i)].blockOrNull())
          continue;
        const Pos testPos = step(i);
        const BlockState testPosState = world.getBlock(testPos);
        if (testPosState.is(Blocks::TRIPWIRE) ||
            testPosState.is(Blocks::TRIPWIRE_HOOK)) {
          world.setBlock(testPos,
                         testPosState.with(
                             PropertyKind::Attached,
                             attached ? std::uint8_t{1} : std::uint8_t{0}),
                         3);
        }
      }
    }
  }

  static void tripWireHookTick(World &world, Pos pos, const BlockState &state,
                               Random &) {
    tripWireHookCalculateState(world, pos, state);
  }
  // ---- block event ----
  static bool noteBlockTriggerEvent(World &world, Pos pos, const BlockState &s,
                                    int, int) {
    world.log.push_back(
        {"note", pos, s.get("instrument", "harp") + ":" + s.get("note", "0")});
    return true;
  }

// `LeavesBlock.updateShape`（`LeavesBlock.java:95-104`）：只在“邻居距离 +1 需要更新”时
// 排 1 刻。原版条件是 `distanceFromNeighbor != 1 || state.DISTANCE != distanceFromNeighbor`，
// 即“邻接原木（0+1=1）且自己已经是 1”时不排刻，其余一律排刻。
static BlockState leavesUpdateShape(World &world, Pos pos,
                                 const BlockState &state, Direction, Pos,
                                 const BlockState &neighbor) {
  const int distanceFromNeighbor = leavesDistanceAtPublic(world, neighbor) + 1;
  if (distanceFromNeighbor != 1 ||
      leavesDistanceOf(state) !=
          distanceFromNeighbor)
    world.scheduleTick(pos, state.block(), 1);
  return state;
}

// `LeavesBlock.tick`（`LeavesBlock.java:81-84`）：`setBlock(pos, updateDistance(...), 3)`。
// 写回后若已经 `decaying`，这次 `setBlock` 会把该状态登记为随机刻候选；真正移除仍由
// `randomTick` 完成，与原版完全一致（`tick` 本身不 drop / 不 remove）。
static void leavesTick(World &world, Pos pos, const BlockState &state, Random &) {
  world.setBlock(pos, leavesUpdateDistancePublic(world, pos, state), 3);
}

// `LeavesBlock.getStateForPlacement`（`LeavesBlock.java:161-166`）：`persistent = true`
// + `WATERLOGGED = replacedFluidState.is(Fluids.WATER)`，随后 `updateDistance`。
static BlockState leavesPlacement(BlockState defaultState, World &world, Pos pos) {
  const bool waterlogged = fluidStateOf(world.getBlock(pos)).is(Fluids::water());
  BlockState state = defaultState.with("persistent", "true");
  if (state.hasProperty("waterlogged"))
    state = state.with("waterlogged", waterlogged ? "true" : "false");
  return leavesUpdateDistancePublic(world, pos, state);
}
};

void bindBlockBehaviours(Block &block) {
  auto &b = block.behaviours_;
  if (block.isLeaves()) {
    // `LeavesBlock.updateShape`（`LeavesBlock.java:95-104`）与 `LeavesBlock.tick`
    // （`:81-84`）：前者只在距离需要更新时排 1 刻，后者调用 `updateDistance` 并写回。
    // 移除只发生在 `randomTick`（`leavesDecayRandomTick`），`tick` 不 drop、不 remove。
    // `SimpleWaterloggedBlock` 的流体刻由 `World::updateShapeState` 统一调度，
    // 这里不再重复排刻。
    b.updateShape = &WorldBehaviours::leavesUpdateShape;
    b.tick = &WorldBehaviours::leavesTick;
  }
  if (&block == &Blocks::OBSERVER) {
    b.onPlace = &WorldBehaviours::observerOnPlace;
    b.affectNeighborsAfterRemoval = &WorldBehaviours::observerAffectRemoval;
    b.updateShape = &WorldBehaviours::observerUpdateShape;
    b.tick = &WorldBehaviours::observerTick;
  } else if (&block == &Blocks::TNT) {
    b.onPlace = &WorldBehaviours::tntOnPlace;
    b.neighborChanged = &WorldBehaviours::tntNeighborChanged;
  } else if (&block == &Blocks::PISTON_HEAD) {
    b.affectNeighborsAfterRemoval = &WorldBehaviours::pistonHeadAffectRemoval;
    b.neighborChanged = &WorldBehaviours::pistonHeadNeighborChanged;
    b.updateShape = &WorldBehaviours::pistonHeadUpdateShape;
  } else if (&block == &Blocks::REDSTONE_WIRE) {
    b.onPlace = &redstoneWireOnPlace;
    b.affectNeighborsAfterRemoval = &redstoneWireAffectRemoval;
    b.neighborChanged = &redstoneWireNeighborChanged;
    b.updateShape = &redstoneWireUpdateShape;
    b.updateIndirectNeighbourShapes = &redstoneUpdateIndirectNeighbourShapes;
  } else if (&block == &Blocks::REDSTONE_TORCH) {
    b.onPlace = &redstoneTorchOnPlace;
    b.affectNeighborsAfterRemoval = &redstoneTorchAffectRemoval;
    b.neighborChanged = &redstoneTorchNeighborChanged;
    b.updateShape = &redstoneTorchUpdateShape;
    b.tick = &redstoneTorchTick;
  } else if (&block == &Blocks::REDSTONE_WALL_TORCH) {
    b.onPlace = &redstoneTorchOnPlace;
    b.affectNeighborsAfterRemoval = &redstoneTorchAffectRemoval;
    b.neighborChanged = &redstoneTorchNeighborChanged;
    b.updateShape = &redstoneWallTorchUpdateShape;
    b.tick = &redstoneTorchTick;
  } else if (&block == &Blocks::REPEATER) {
    b.onPlace = &repeaterOnPlace;
    b.affectNeighborsAfterRemoval = &repeaterAffectRemoval;
    b.neighborChanged = &repeaterNeighborChanged;
    b.updateShape = &repeaterUpdateShape;
    b.tick = &repeaterTick;
  } else if (&block == &Blocks::COMPARATOR) {
    b.onPlace = &comparatorOnPlace;
    b.affectNeighborsAfterRemoval = &comparatorAffectRemoval;
    b.neighborChanged = &comparatorNeighborChanged;
    b.tick = &comparatorTick;
  } else if (&block == &Blocks::LEVER) {
    b.affectNeighborsAfterRemoval = &leverAffectRemoval;
    b.updateShape = &leverUpdateShape;
  } else if (block.isButton()) {
    b.affectNeighborsAfterRemoval = &buttonAffectRemoval;
    b.updateShape = &buttonUpdateShape;
    b.tick = &buttonTick;
  } else if (&block == &Blocks::TARGET) {
    b.onPlace = &targetOnPlace;
    b.tick = &targetTick;
  } else if (block.isPressurePlate()) {
    b.affectNeighborsAfterRemoval = &pressurePlateAffectRemoval;
    b.updateShape = &pressurePlateUpdateShape;
    b.tick = &pressurePlateTick;
  } else if (&block == &Blocks::TRIPWIRE) {
    b.tick = &tripWireTick;
  } else if (&block == &Blocks::REDSTONE_ORE ||
             &block == &Blocks::DEEPSLATE_REDSTONE_ORE) {
    b.tick = &redstoneOreTick;
  } else if (block.isDoor()) {
    b.neighborChanged = &doorNeighborChanged;
    b.updateShape = &doorUpdateShape;
  } else if (block.isTrapdoor()) {
    b.neighborChanged = &trapdoorNeighborChanged;
  } else if (block.isCopperBulb()) {
    b.onPlace = &copperBulbOnPlace;
    b.neighborChanged = &copperBulbNeighborChanged;
  } else if (&block == &Blocks::REDSTONE_LAMP) {
    b.neighborChanged = &WorldBehaviours::redstoneLampNeighborChanged;
    b.tick = &WorldBehaviours::redstoneLampTick;
  } else if (block.isChest()) {
    b.onPlace = &chestOnPlace;
    b.affectNeighborsAfterRemoval = &chestAffectRemoval;
    b.updateShape = &chestUpdateShape;
  } else if (&block == &Blocks::BARREL) {
    b.onPlace = &barrelOnPlace;
    b.affectNeighborsAfterRemoval = &barrelAffectRemoval;
    b.tick = &barrelTick;
  } else if (block.isShulkerBox()) {
    b.onPlace = &shulkerBoxOnPlace;
    b.affectNeighborsAfterRemoval = &shulkerBoxAffectRemoval;
  } else if (&block == &Blocks::DISPENSER) {
    b.onPlace = &dispenserOnPlace;
    b.affectNeighborsAfterRemoval = &dispenserAffectRemoval;
    b.neighborChanged = &dispenserNeighborChanged;
    b.tick = &dispenserTick;
  } else if (&block == &Blocks::DROPPER) {
    b.onPlace = &dispenserOnPlace;
    b.affectNeighborsAfterRemoval = &dispenserAffectRemoval;
    b.neighborChanged = &dispenserNeighborChanged;
    b.tick = &dropperTick;
  } else if (&block == &Blocks::HOPPER) {
    b.onPlace = &hopperOnPlace;
    b.affectNeighborsAfterRemoval = &hopperAffectRemoval;
    b.neighborChanged = &hopperNeighborChanged;
  } else if (&block == &Blocks::BREWING_STAND) {
    b.onPlace = &brewingStandOnPlace;
    b.affectNeighborsAfterRemoval = &brewingStandAffectRemoval;
  } else if (&block == &Blocks::FURNACE || &block == &Blocks::BLAST_FURNACE ||
             &block == &Blocks::SMOKER) {
    b.onPlace = &furnaceOnPlace;
    b.affectNeighborsAfterRemoval = &furnaceAffectRemoval;
  } else if (&block == &Blocks::COMPOSTER) {
    b.onPlace = &composterOnPlace;
    b.tick = &composterTick;
  } else if (&block == &Blocks::NOTE_BLOCK) {
    b.neighborChanged = &WorldBehaviours::noteBlockNeighborChanged;
    b.updateShape = &WorldBehaviours::noteBlockUpdateShape;
    b.triggerEvent = &WorldBehaviours::noteBlockTriggerEvent;
  } else if (&block == &Blocks::FIRE) {
    b.onPlace = &WorldBehaviours::fireOnPlace;
    b.updateShape = &WorldBehaviours::fireUpdateShape;
    b.tick = &WorldBehaviours::fireTick;
  } else if (&block == &Blocks::SOUL_FIRE) {
    b.onPlace = &WorldBehaviours::fireOnPlace;
    b.updateShape = &WorldBehaviours::soulFireUpdateShape;
  } else if (&block == &Blocks::NETHER_PORTAL) {
    b.updateShape = &WorldBehaviours::netherPortalUpdateShape;
  } else if (&block == &Blocks::CHORUS_PLANT) {
    b.updateShape = &WorldBehaviours::chorusPlantUpdateShape;
    b.tick = &WorldBehaviours::chorusPlantTick;
  } else if (block.isFenceGate()) {
    b.neighborChanged = &WorldBehaviours::fenceGateNeighborChanged;
    b.updateShape = &WorldBehaviours::fenceGateUpdateShape;
  } else if (block.isWall()) {
    b.updateShape = &WorldBehaviours::wallBlockUpdateShape;
  } else if (block.isStairs()) {
    b.updateShape = &WorldBehaviours::stairBlockUpdateShape;
  } else if (block.isFence()) {
    b.updateShape = &WorldBehaviours::fenceBlockUpdateShape;
  } else if (block.isIronBars()) {
    b.updateShape = &WorldBehaviours::ironBarsBlockUpdateShape;
  } else if (block.isCarpet()) {
    b.updateShape = &WorldBehaviours::carpetUpdateShape;
  } else if (block.isSnowy()) {
    b.updateShape = &WorldBehaviours::snowyUpdateShape;
  } else if ((block.isCoralFan() || block.isCoralWallFan()) &&
             block.supported()) {
    b.updateShape = &WorldBehaviours::coralFanUpdateShape;
  } else if (&block == &Blocks::SEAGRASS) {
    b.updateShape = &WorldBehaviours::seagrassUpdateShape;
  } else if (&block == &Blocks::TALL_SEAGRASS) {
    b.updateShape = &WorldBehaviours::tallSeagrassUpdateShape;
  } else if (&block == &Blocks::DEAD_BUSH ||
             &block == &Blocks::SHORT_DRY_GRASS ||
             &block == &Blocks::TALL_DRY_GRASS) {
    b.updateShape = &WorldBehaviours::dryVegetationUpdateShape;
  } else if (&block == &Blocks::WITHER_ROSE) {
    b.updateShape = &WorldBehaviours::witherRoseUpdateShape;
  } else if (&block == &Blocks::SHORT_GRASS || &block == &Blocks::FERN ||
             &block == &Blocks::BUSH || block.isFlower()) {
    b.updateShape = &WorldBehaviours::vegetationUpdateShape;
  } else if (block.isRail()) {
    b.onPlace = &railOnPlace;
    b.affectNeighborsAfterRemoval = &railAffectNeighborsAfterRemoval;
    b.neighborChanged = &railNeighborChanged;
    b.tick = &railScheduledTick;
  } else if (&block == &Blocks::CARVED_PUMPKIN ||
             &block == &Blocks::JACK_O_LANTERN) {
    b.onPlace = &WorldBehaviours::carvedPumpkinOnPlace;
  } else if (block.isPiston()) {
    b.onPlace = &WorldBehaviours::pistonOnPlaceHook;
    b.neighborChanged = &WorldBehaviours::pistonNeighborChangedHook;
    b.triggerEvent = &pistonBlockEvent;
  } else if (block.isLiquid()) {
    b.onPlace = &WorldBehaviours::liquidOnPlaceHook;
    b.neighborChanged = &WorldBehaviours::liquidNeighborChangedHook;
    b.updateShape = &WorldBehaviours::liquidUpdateShapeHook;
  } else if (&block == &Blocks::FROSTED_ICE) {
    b.onPlace = &WorldBehaviours::frostedIceOnPlace;
    b.tick = &WorldBehaviours::frostedIceTick;
    b.neighborChanged = &WorldBehaviours::frostedIceNeighborChanged;
  }
  // ---- Batch 3 C2：补齐的 tick 绑定（逐条对照 26.1 Java）----
  // 注意顺序：这里全部用 `else if` 串在既有的方块族链上，且放在 `isFalling()`
  // 之前不会改变任何既有方块的槽位（这些方块此前 tick 槽位都是 nullptr）。
  if (block.isFalling()) {
    b.onPlace = &WorldBehaviours::fallingBlockOnPlace;
    b.updateShape = &WorldBehaviours::fallingBlockUpdateShape;
    b.tick = &WorldBehaviours::fallingBlockTick;
  }
  // `BubbleColumnBlock.java:68`：drag/上浮由上方与下方状态共同决定。
  if (&block == &Blocks::BUBBLE_COLUMN) {
    b.tick = &WorldBehaviours::bubbleColumnTick;
  }
  // `GrowingPlantBlock.java:59`：KELP 头与 KELP_PLANT 体共用同一条 canSurvive。
  if (&block == &Blocks::KELP || &block == &Blocks::KELP_PLANT) {
    b.tick = &WorldBehaviours::kelpTick;
  }
  // `ScaffoldingBlock.java:121`：距离重算 / 坍塌。
  if (&block == &Blocks::SCAFFOLDING) {
    b.tick = &WorldBehaviours::scaffoldingTick;
  }
  // `BigDripleafBlock.java:204` / `BigDripleafStemBlock.java:95`。
  if (&block == &Blocks::BIG_DRIPLEAF) {
    b.tick = &WorldBehaviours::bigDripleafTick;
  } else if (&block == &Blocks::BIG_DRIPLEAF_STEM) {
    b.tick = &WorldBehaviours::bigDripleafStemTick;
  }
  // `FrogspawnBlock.java:85`：孵化（实体侧见 TODO）。
  if (&block == &Blocks::FROGSPAWN) {
    b.tick = &WorldBehaviours::frogspawnTick;
  }
  // `CactusBlock.java:48` / `SugarCaneBlock.java:44` / `FarmlandBlock.java:88`。
  if (&block == &Blocks::CACTUS) {
    b.tick = &WorldBehaviours::cactusTick;
  } else if (&block == &Blocks::SUGAR_CANE) {
    b.tick = &WorldBehaviours::sugarCaneTick;
  } else if (&block == &Blocks::FARMLAND) {
    b.tick = &WorldBehaviours::farmlandTick;
  }
  // `CoralBlock.java:38` / `CoralPlantBlock` / `CoralFanBlock` / `CoralWallFanBlock`。
  // 用名称名单而不是类标志：本引擎没有 `CoralBlock` / `CoralPlantBlock` 的
  // `instanceof` 位，`Blocks.java` 的 40 个珊瑚方块在命名上完全规则。
  if (WorldBehaviours::isCoralBlockBlock(block)) {
    b.tick = &WorldBehaviours::coralBlockTick;
  } else if (WorldBehaviours::isLiveCoralName(block.shortName()) &&
             block.isCoralWallFan()) {
    b.tick = &WorldBehaviours::coralWallFanTick;
  } else if (WorldBehaviours::isLiveCoralName(block.shortName()) &&
             block.isCoralFan()) {
    b.tick = &WorldBehaviours::coralFanTick;
  } else if (WorldBehaviours::isCoralPlantBlock(block)) {
    b.tick = &WorldBehaviours::coralPlantTick;
  }
  // `DirtPathBlock.java:62`：上方出现实心方块后变回泥土。
  if (&block == &Blocks::DIRT_PATH) {
    b.tick = &WorldBehaviours::dirtPathTick;
  }
  // `HangingMossBlock.java:89`（pale_hanging_moss）。
  if (&block == &Blocks::PALE_HANGING_MOSS) {
    b.tick = &WorldBehaviours::hangingMossTick;
  }
  // `LightningRodBlock.java:97`：放电结束复位 POWERED 并通知邻居。
  // 避雷针有 4 个氧化等级（`Blocks.java` 逐一注册 `LightningRodBlock`）。
  if (WorldBehaviours::isLightningRodBlock(block)) {
    b.tick = &WorldBehaviours::lightningRodTick;
  }
  // `TripWireHookBlock.java:198`：状态重算。
  if (&block == &Blocks::TRIPWIRE_HOOK) {
    b.tick = &WorldBehaviours::tripWireHookTick;
  }
  // 默认旋转/镜像：通用属性变换（facing/axis/orientation/rotation/四向连接/rail shape）。
  // 覆写这些槽位的方块族在 `bindBlockTransformBehaviours` 之外单独登记。
  if (!b.rotate)
    b.rotate = &blockTransformRotate;
  if (!b.mirror)
    b.mirror = &blockTransformMirror;
  // 族级覆写（楼梯 / 门 / 活板门 / 栅栏门 / 十字碰撞方块）在默认通用变换之后登记，
  // 因为它们的 mirror 在原版里有非对称的特例分支，不能靠通用推断。
  bindBlockTransformOverrides(block);
  bindBlockDropsBehaviours(block);
}
} // namespace detail

void Block::onPlace(World &world, Pos pos, const BlockState &state,
                    const BlockState &oldState, bool movedByPiston) const {
  if (behaviours_.onPlace)
    behaviours_.onPlace(world, pos, state, oldState, movedByPiston);
}

void Block::affectNeighborsAfterRemoval(World &world, Pos pos,
                                        const BlockState &state,
                                        bool movedByPiston) const {
  if (behaviours_.affectNeighborsAfterRemoval)
    behaviours_.affectNeighborsAfterRemoval(world, pos, state, movedByPiston);
}

void Block::neighborChanged(World &world, Pos pos, const BlockState &state,
                            const BlockRef &source, bool movedByPiston) const {
  if (behaviours_.neighborChanged)
    behaviours_.neighborChanged(world, pos, state, source, movedByPiston);
}

BlockState Block::updateShape(World &world, Pos pos, const BlockState &state,
                              Direction direction, Pos neighborPos,
                              const BlockState &neighbor) const {
  if (behaviours_.updateShape)
    return behaviours_.updateShape(world, pos, state, direction, neighborPos,
                                   neighbor);
  return state;
}

void Block::updateIndirectNeighbourShapes(World &world, Pos pos,
                                          const BlockState &state, int flags,
                                          int limit) const {
  if (behaviours_.updateIndirectNeighbourShapes)
    behaviours_.updateIndirectNeighbourShapes(world, pos, state, flags, limit);
}

void Block::tick(World &world, Pos pos, const BlockState &state,
                Random &random) const {
  if (behaviours_.tick)
    behaviours_.tick(world, pos, state, random);
}

bool Block::triggerEvent(World &world, Pos pos, const BlockState &state,
                         int type, int data) const {
  return behaviours_.triggerEvent &&
         behaviours_.triggerEvent(world, pos, state, type, data);
}

BlockState Block::rotate(const BlockState &state, Rotation rotation) const {
  return behaviours_.rotate ? behaviours_.rotate(state, rotation) : state;
}

BlockState Block::mirror(const BlockState &state, Mirror mirror) const {
  return behaviours_.mirror ? behaviours_.mirror(state, mirror) : state;
}

std::optional<std::vector<ItemStack>>
Block::getDrops(World &world, Pos pos, const BlockState &state,
                const BlockDropsContext &ctx) const {
  if (!behaviours_.getDrops)
    return std::nullopt;
  return behaviours_.getDrops(world, pos, state, ctx);
}

void Block::spawnAfterBreak(World &world, Pos pos, const BlockState &state,
                            const ItemStack &tool, bool dropExperience) const {
  if (behaviours_.spawnAfterBreak)
    behaviours_.spawnAfterBreak(world, pos, state, tool, dropExperience);
}

} // namespace redstone
