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

  static void frostedIceTick(World &world, Pos p, const BlockState &state) {
    if (world.random.nextInt(3) == 0 ||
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
                               20 + world.random.nextInt(21));
          }
        }
        return;
      }
    }
    world.scheduleTick(p, state.block(), 20 + world.random.nextInt(21));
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

  static void fireTick(World &world, Pos pos, const BlockState &initialState) {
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

  static void chorusPlantTick(World &world, Pos pos, const BlockState &) {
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
  static void observerTick(World &world, Pos pos, const BlockState &s) {
    const bool on = poweredOf(s);
    world.setBlock(
        pos, s.with(PropertyKind::Powered, on ? std::uint8_t{0} : std::uint8_t{1}),
        2);
    if (!on)
      world.scheduleTick(pos, s.block(), 2);
    world.observerNotify(pos, s);
  }

  static void redstoneLampTick(World &world, Pos pos, const BlockState &s) {
    if (litOf(s) && !world.hasNeighborSignal(pos))
      world.setBlock(pos, s.with("lit", "false"), 2);
  }

  static bool fallingBlockIsFree(const World &world, const BlockState &state) {
    return state.isAir() ||
           world.hasBlockTag(state, "minecraft:fire").value_or(false) ||
           isLiquidBlock(state) || state.block().metadata().replaceable ||
           isReplaceable(state);
  }

  static void fallingBlockTick(World &world, Pos pos, const BlockState &s) {
    if (pos.y >= world.minY_ &&
        fallingBlockIsFree(world, world.getBlock(pos.relative(Direction::Down))))
      FallingBlockEntity::fall(world, pos, s);
  }

  // ---- block event ----
  static bool noteBlockTriggerEvent(World &world, Pos pos, const BlockState &s,
                                    int, int) {
    world.log.push_back(
        {"note", pos, s.get("instrument", "harp") + ":" + s.get("note", "0")});
    return true;
  }
};

void bindBlockBehaviours(Block &block) {
  auto &b = block.behaviours_;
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
  if (block.isFalling()) {
    b.onPlace = &WorldBehaviours::fallingBlockOnPlace;
    b.updateShape = &WorldBehaviours::fallingBlockUpdateShape;
    b.tick = &WorldBehaviours::fallingBlockTick;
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

void Block::tick(World &world, Pos pos, const BlockState &state) const {
  if (behaviours_.tick)
    behaviours_.tick(world, pos, state);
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
