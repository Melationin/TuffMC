// 红石机关 / 容器 / 杂项家族：`Observer`、`Tnt`、`PistonHead`、`PistonBase` 挂钩、
// `RedstoneLamp`、`NoteBlock`、`DaylightDetector`、`Composter`、`LightningRod`、
// `TripWireHook`、`NetherPortal`、`CarvedPumpkin`、`DriedGhast`、`RedstoneOre`、
// 容器与红石/铁轨接线。

#include "world/level/internal.hpp"
#include "world/block/blocks/block_families_internal.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/block/rail.hpp"
#include "tuff/world/block/redstone.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/item/item_stack.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/portal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <string>

namespace tuff {
namespace detail {

// `World` declares `friend struct detail::WorldBehaviours;` so observer
// callbacks can invoke `World::observerNotify` without widening `World`'s API.
struct WorldBehaviours {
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

  static void observerAffectRemoval(World &world, Pos p,
                                    const BlockState &state, bool) {
    if (poweredOf(state) && world.hasScheduledTick(p, state.block()))
      world.observerNotify(
          p, state.with(PropertyKind::Powered, std::uint8_t{0}));
  }

  static void observerTick(World &world, Pos pos, const BlockState &s,
                           Random &) {
    const bool on = poweredOf(s);
    world.setBlock(pos,
                   s.with(PropertyKind::Powered,
                          on ? std::uint8_t{0} : std::uint8_t{1}),
                   2);
    if (!on)
      world.scheduleTick(pos, s.block(), 2);
    world.observerNotify(pos, s);
  }
};

} // namespace detail

namespace {

template <bool (*Fn)(World &, Pos, const BlockState &), bool ForceTrue = true>
bool useWithoutItemWrap(World &world, Pos pos, const BlockState &state,
                        const BlockUseContext &) {
  const bool ok = Fn(world, pos, state);
  return ForceTrue ? true : ok;
}

template <bool (*Fn)(World &, Pos, const BlockState &, Entity *),
          bool ForceTrue = true>
bool useWithoutItemSourceWrap(World &world, Pos pos, const BlockState &state,
                              const BlockUseContext &ctx) {
  const bool ok = Fn(world, pos, state, ctx.sourceEntity);
  return ForceTrue ? true : ok;
}

template <bool (*Fn)(World &, Pos)>
bool canSurvivePos(World &world, Pos pos, const BlockState &) {
  return Fn(world, pos);
}

// ---- onPlace ----
void tntOnPlace(World &world, Pos p, const BlockState &state,
                const BlockState &oldState, bool) {
  if (!oldState.sameBlock(state) && world.hasNeighborSignal(p) &&
      world.primeTntBlock(p)) {
    // primeTntBlock performs TntBlock.prime; onPlace then removes the block.
  }
}

void pistonOnPlaceHook(World &world, Pos p, const BlockState &state,
                       const BlockState &oldState, bool) {
  pistonOnPlace(world, p, state, oldState);
}

void carvedPumpkinOnPlace(World &world, Pos p, const BlockState &state,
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

bool isWitherSkullState(const BlockState &state) noexcept {
  return state.is(Blocks::WITHER_SKELETON_SKULL) ||
         state.is(Blocks::WITHER_SKELETON_WALL_SKULL);
}

bool isWitherBaseState(const World &world, const BlockState &state) {
  return world.hasBlockTag(state, "minecraft:wither_summon_base_blocks")
      .value_or(false);
}

void witherSkullOnPlace(World &world, Pos p, const BlockState &state,
                        const BlockState &oldState, bool) {
  if (oldState.sameBlock(state))
    return;
  if (!isWitherSkullState(state) || p.y < world.minY() ||
      world.difficulty == Difficulty::Peaceful) {
    return;
  }

  // Match WitherSkullBlock.java 3x3 T-shape pattern along X or Z axis:
  // row 0 (top):    ^ ^ ^  (centerPos + {-1, 0, +1} * axis)
  // row 1 (middle): # # #  (at y - 1)
  // row 2 (bottom): ~ # ~  (at y - 2)
  constexpr std::array<Direction, 2> kAxes{Direction::East, Direction::South};
  for (Direction axis : kAxes) {
    const int dx = axis == Direction::East ? 1 : 0;
    const int dz = axis == Direction::South ? 1 : 0;
    for (int centerOffset : {-1, 0, 1}) {
      const Pos topCenter{p.x + dx * centerOffset, p.y,
                          p.z + dz * centerOffset};
      const Pos topLeft{topCenter.x - dx, topCenter.y, topCenter.z - dz};
      const Pos topRight{topCenter.x + dx, topCenter.y, topCenter.z + dz};
      const Pos midCenter = topCenter.relative(Direction::Down);
      const Pos midLeft{midCenter.x - dx, midCenter.y, midCenter.z - dz};
      const Pos midRight{midCenter.x + dx, midCenter.y, midCenter.z + dz};
      const Pos botCenter = midCenter.relative(Direction::Down);
      const Pos botLeft{botCenter.x - dx, botCenter.y, botCenter.z - dz};
      const Pos botRight{botCenter.x + dx, botCenter.y, botCenter.z + dz};

      const std::array<Pos, 9> allPos{topLeft, topCenter, topRight,
                                      midLeft, midCenter, midRight,
                                      botLeft, botCenter, botRight};
      bool allLoaded = true;
      for (const Pos &cp : allPos) {
        if (!world.isLoaded(cp)) {
          allLoaded = false;
          break;
        }
      }
      if (!allLoaded)
        continue;

      if (!isWitherSkullState(world.getBlock(topLeft)) ||
          !isWitherSkullState(world.getBlock(topCenter)) ||
          !isWitherSkullState(world.getBlock(topRight)) ||
          !isWitherBaseState(world, world.getBlock(midLeft)) ||
          !isWitherBaseState(world, world.getBlock(midCenter)) ||
          !isWitherBaseState(world, world.getBlock(midRight)) ||
          !isAirState(world.getBlock(botLeft)) ||
          !isWitherBaseState(world, world.getBlock(botCenter)) ||
          !isAirState(world.getBlock(botRight))) {
        continue;
      }

      auto entity = createEntityById(
          world, "minecraft:wither",
          {static_cast<double>(botCenter.x) + 0.5,
           static_cast<double>(botCenter.y) + 0.55,
           static_cast<double>(botCenter.z) + 0.5});
      auto wither = std::dynamic_pointer_cast<WitherBoss>(entity);
      if (!wither)
        return;

      for (const Pos &clearPos : {topLeft, topCenter, topRight, midLeft,
                                  midCenter, midRight, botCenter}) {
        world.setBlock(clearPos, airState(), 2);
      }

      const float spawnYaw = (axis == Direction::East) ? 0.0f : 90.0f;
      wither->yaw = spawnYaw;
      wither->oldYaw = spawnYaw;
      wither->yBodyRot = spawnYaw;
      wither->yBodyRotO = spawnYaw;
      wither->setYHeadRot(spawnYaw);
      wither->yHeadRotO = spawnYaw;
      wither->makeInvulnerable();
      wither->finalizeSpawn(world, SpawnGroupData{},
                            EntitySpawnReason::Triggered);
      world.addEntity(std::move(wither));
      for (const Pos &updatePos : allPos) {
        world.updateNeighborsAt(updatePos, airState().block());
      }
      return;
    }
  }
}

// ---- affectNeighborsAfterRemoval ----
void pistonHeadAffectRemoval(World &world, Pos p, const BlockState &state,
                             bool) {
  const Pos q = p.relative(opposite(directionOf(state)));
  if (fittingBase(state, world.getBlock(q))) {
    world.dropBlockLoot(q, world.getBlock(q));
    world.setBlock(q, airState(), 3);
  }
}

// ---- neighborChanged ----
void pistonHeadNeighborChanged(World &world, Pos p, const BlockState &state,
                               const BlockRef &source, bool) {
  const Direction d = directionOf(state);
  const Pos basePos = p.relative(opposite(d));
  const BlockState base = world.getBlock(basePos);
  if (fittingBase(state, base) ||
      (base.is(Blocks::MOVING_PISTON) && facingOf(base) == facingOf(state)))
    world.neighborChanged(basePos, source.str());
}

void tntNeighborChanged(World &world, Pos p, const BlockState &,
                        const BlockRef &, bool) {
  if (world.hasNeighborSignal(p) && world.rules.tntExplodes)
    world.primeTntBlock(p);
}

void redstoneLampNeighborChanged(World &world, Pos p, const BlockState &state,
                                 const BlockRef &, bool) {
  const bool lit = litOf(state);
  if (lit != world.hasNeighborSignal(p)) {
    if (lit)
      world.scheduleTick(p, state.block(), 4);
    else
      world.setBlock(p, state.with(PropertyKind::Lit, std::uint8_t{1}), 2);
  }
}

void noteBlockNeighborChanged(World &world, Pos p, const BlockState &state,
                              const BlockRef &, bool) {
  const bool signal = world.hasNeighborSignal(p);
  const bool powered = poweredOf(state);
  if (signal != powered) {
    if (signal && world.getBlock(p.relative(Direction::Up)).isAir()) {
      world.blockEvent(p, state.block(), 0, 0);
      world.gameEvent(GameEventId::NoteBlockPlay, p);
    }
    world.setBlock(
        p,
        state.with(PropertyKind::Powered,
                   signal ? std::uint8_t{1} : std::uint8_t{0}),
        3);
  }
}

void pistonNeighborChangedHook(World &world, Pos p, const BlockState &state,
                               const BlockRef &, bool) {
  pistonNeighborChanged(world, p, state);
}

void bellNeighborChanged(World &world, Pos pos, const BlockState &state,
                         const BlockRef &, bool) {
  const bool signal = world.hasNeighborSignal(pos);
  if (signal != poweredOf(state)) {
    if (signal)
      bellAttemptToRing(world, pos, state, std::nullopt);
    world.setBlock(
        pos,
        state.with(PropertyKind::Powered,
                   signal ? std::uint8_t{1} : std::uint8_t{0}),
        3);
  }
}

// ---- updateShape ----
BlockState pistonHeadUpdateShape(World &world, Pos, const BlockState &state,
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

BlockState observerUpdateShape(World &world, Pos p, const BlockState &state,
                               Direction direction, Pos, const BlockState &) {
  if (directionOf(state, Direction::South) == direction && !poweredOf(state) &&
      !world.hasScheduledTick(p, state.block()))
    world.scheduleTick(p, state.block(), 2);
  return state;
}

BlockState netherPortalUpdateShape(World &world, Pos p, const BlockState &state,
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

BlockState noteBlockUpdateShape(World &world, Pos p, const BlockState &state,
                                Direction direction, Pos, const BlockState &) {
  if (direction == Direction::Up || direction == Direction::Down) {
    const Instrument aboveInst =
        world.getBlock(p.relative(Direction::Up)).block().metadata().instrument;
    Instrument chosen = Instrument::Harp;
    if (static_cast<std::uint8_t>(aboveInst) >=
        static_cast<std::uint8_t>(Instrument::Zombie)) {
      chosen = aboveInst;
    } else {
      const Instrument belowInst = world.getBlock(p.relative(Direction::Down))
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

// ---- scheduled tick & triggerEvent ----
void redstoneLampTick(World &world, Pos pos, const BlockState &s, Random &) {
  if (litOf(s) && !world.hasNeighborSignal(pos))
    world.setBlock(pos, s.with("lit", "false"), 2);
}

bool isLightningRodBlock(const Block &block) {
  return block.shortName().ends_with("lightning_rod");
}

void lightningRodTick(World &world, Pos pos, const BlockState &state,
                      Random &) {
  world.setBlock(pos, state.with(PropertyKind::Powered, std::uint8_t{0}), 3);
  const Direction front = opposite(directionOf(state));
  world.updateNeighborsAt(pos.relative(front), state.block());
}

float tripwireDetachPitchUnit(Pos pos, std::int64_t gameTime) noexcept {
  std::uint64_t x = static_cast<std::uint64_t>(static_cast<std::uint32_t>(pos.x)) |
                    (static_cast<std::uint64_t>(static_cast<std::uint32_t>(pos.y)) << 21) |
                    (static_cast<std::uint64_t>(static_cast<std::uint32_t>(pos.z)) << 42);
  x ^= static_cast<std::uint64_t>(gameTime) * 0x9E3779B97F4A7C15ULL;
  x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
  x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
  x ^= (x >> 31);
  return static_cast<float>((x >> 40) & 0xFFFFFFu) / static_cast<float>(1u << 24);
}

void emitTripwireHookState(World &world, Pos pos, bool attached, bool powered,
                           bool wasAttached, bool wasPowered) {
  if (powered && !wasPowered) {
    world.playSound("minecraft:block.tripwire.click_on", SoundSource::Blocks,
                    pos, 0.4f, 0.6f);
    world.gameEvent(GameEventId::BlockActivate, pos);
  } else if (!powered && wasPowered) {
    world.playSound("minecraft:block.tripwire.click_off", SoundSource::Blocks,
                    pos, 0.4f, 0.5f);
    world.gameEvent(GameEventId::BlockDeactivate, pos);
  } else if (attached && !wasAttached) {
    world.playSound("minecraft:block.tripwire.attach", SoundSource::Blocks, pos,
                    0.4f, 0.7f);
    world.gameEvent(GameEventId::BlockAttach, pos);
  } else if (!attached && wasAttached) {
    const float pitch =
        1.2f / (tripwireDetachPitchUnit(pos, world.gameTime()) * 0.2f + 0.9f);
    world.playSound("minecraft:block.tripwire.detach", SoundSource::Blocks, pos,
                    0.4f, pitch);
    world.gameEvent(GameEventId::BlockDetach, pos);
  }
}

void tripWireHookNotifyNeighbors(World &world, const Block &block, Pos pos,
                                 Direction dir) {
  const Direction front = opposite(dir);
  world.updateNeighborsAt(pos, block);
  world.updateNeighborsAt(pos.relative(front), block);
}

void tripWireHookOnRemoved(const BlockState &state, World &world, Pos pos) {
  const bool attached = propertyValue(state, PropertyKind::Attached, 0) != 0;
  const bool powered = propertyValue(state, PropertyKind::Powered, 0) != 0;
  if (attached || powered) {
    tripWireHookCalculateState(world, pos, state, /*isBeingDestroyed=*/true,
                               /*canUpdate=*/false, -1, std::nullopt);
  }
  if (powered) {
    tripWireHookNotifyNeighbors(world, state.block(), pos, directionOf(state));
  }
}

void tripWireHookCalculateStateImpl(
    World &world, Pos pos, const BlockState &state, bool isBeingDestroyed,
    bool canUpdate, int wireSource,
    const std::optional<BlockState> &wireSourceState) {
  if (!state.hasProperty("facing"))
    return;
  const Direction direction = directionOf(state);
  if (!isHorizontalDirection(direction))
    return;
  const bool wasAttached = propertyValue(state, PropertyKind::Attached, 0) != 0;
  const bool wasPowered = propertyValue(state, PropertyKind::Powered, 0) != 0;
  const Block &block = state.block();
  bool attached = !isBeingDestroyed;
  bool powered = false;
  int receiverPos = 0;
  std::array<std::optional<BlockState>, 42> wireStates{};
  const auto step = [&pos, direction](int n) {
    Pos p = pos;
    for (int k = 0; k < n; ++k)
      p = p.relative(direction);
    return p;
  };

  for (int i = 1; i < 42; ++i) {
    const Pos testPos = step(i);
    BlockState wireState = world.getBlock(testPos);
    if (wireState.is(Blocks::TRIPWIRE_HOOK)) {
      if (directionOf(wireState) == opposite(direction))
        receiverPos = i;
      break;
    }
    if (!wireState.is(Blocks::TRIPWIRE) && i != wireSource) {
      wireStates[static_cast<std::size_t>(i)].reset();
      attached = false;
    } else {
      if (i == wireSource && wireSourceState.has_value())
        wireState = *wireSourceState;
      const bool wireArmed =
          propertyValue(wireState, PropertyKind::Disarmed, 0) == 0;
      const bool wirePowered =
          propertyValue(wireState, PropertyKind::Powered, 0) != 0;
      powered |= wireArmed && wirePowered;
      wireStates[static_cast<std::size_t>(i)] = wireState;
      if (i == wireSource) {
        world.scheduleTick(pos, block, 10);
        attached &= wireArmed;
      }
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
  if (receiverPos > 0) {
    const Pos testPos = step(receiverPos);
    const Direction oppositeDir = opposite(direction);
    world.setBlock(
        testPos,
        newState.with(PropertyKind::Facing,
                      static_cast<std::uint8_t>(oppositeDir)),
        3);
    tripWireHookNotifyNeighbors(world, block, testPos, oppositeDir);
    if (!world.getBlock(pos).is(Blocks::TRIPWIRE_HOOK)) {
      tripWireHookOnRemoved(newState, world, pos);
      return;
    }
    emitTripwireHookState(world, testPos, attached, powered, wasAttached,
                          wasPowered);
  }
  emitTripwireHookState(world, pos, attached, powered, wasAttached, wasPowered);
  if (!isBeingDestroyed) {
    world.setBlock(pos,
                   newState.with(PropertyKind::Facing,
                                 static_cast<std::uint8_t>(direction)),
                   3);
    if (canUpdate)
      tripWireHookNotifyNeighbors(world, block, pos, direction);
  }
  if (wasAttached != attached) {
    for (int i = 1; i < receiverPos; ++i) {
      const auto &wireData = wireStates[static_cast<std::size_t>(i)];
      if (!wireData.has_value())
        continue;
      const Pos testPos = step(i);
      const BlockState testPosState = world.getBlock(testPos);
      if (testPosState.is(Blocks::TRIPWIRE) ||
          testPosState.is(Blocks::TRIPWIRE_HOOK)) {
        world.setBlock(testPos,
                       wireData->with(PropertyKind::Attached,
                                      attached ? std::uint8_t{1}
                                               : std::uint8_t{0}),
                       3);
      }
    }
  }
}

bool tripWireHookCanSurvive(World &world, Pos pos, const BlockState &state) {
  const Direction dir = directionOf(state);
  if (!isHorizontalDirection(dir))
    return false;
  const Pos rel = pos.relative(opposite(dir));
  return faceSturdy(world, rel, world.getBlock(rel), dir, SupportType::Full);
}

BlockState tripWireHookUpdateShape(World &world, Pos pos, const BlockState &state,
                                   Direction direction, Pos,
                                   const BlockState &) {
  if (opposite(direction) == directionOf(state) &&
      !tripWireHookCanSurvive(world, pos, state)) {
    return airState();
  }
  return state;
}

std::optional<BlockState>
tripWireHookGetStateForPlacement(World &world, const Block &block,
                                 const BlockPlaceContext &ctx) {
  BlockState state = block.defaultState()
                         .with(PropertyKind::Powered, std::uint8_t{0})
                         .with(PropertyKind::Attached, std::uint8_t{0});
  for (Direction dir : detail::orderedPlacementDirections(ctx)) {
    if (isHorizontalDirection(dir)) {
      const Direction facing = opposite(dir);
      state = state.with(PropertyKind::Facing, static_cast<std::uint8_t>(facing));
      if (tripWireHookCanSurvive(world, ctx.targetPos, state))
        return state;
    }
  }
  return std::nullopt;
}

void tripWireHookSetPlacedBy(World &world, Pos pos, const BlockState &state) {
  tripWireHookCalculateState(world, pos, state, /*isBeingDestroyed=*/false,
                             /*canUpdate=*/false, -1, std::nullopt);
}

void tripWireHookAffectRemoval(World &world, Pos pos, const BlockState &state,
                               bool movedByPiston) {
  if (!movedByPiston)
    tripWireHookOnRemoved(state, world, pos);
}

void tripWireHookTick(World &world, Pos pos, const BlockState &state,
                      Random &) {
  tripWireHookCalculateState(world, pos, state, /*isBeingDestroyed=*/false,
                             /*canUpdate=*/true, -1, std::nullopt);
}

std::optional<std::string_view> noteBlockInstrumentSound(Instrument inst,
                                                        bool &tunable) noexcept {
  tunable = true;
  switch (inst) {
  case Instrument::Harp:
    return "minecraft:block.note_block.harp";
  case Instrument::Basedrum:
    return "minecraft:block.note_block.basedrum";
  case Instrument::Snare:
    return "minecraft:block.note_block.snare";
  case Instrument::Hat:
    return "minecraft:block.note_block.hat";
  case Instrument::Bass:
    return "minecraft:block.note_block.bass";
  case Instrument::Flute:
    return "minecraft:block.note_block.flute";
  case Instrument::Bell:
    return "minecraft:block.note_block.bell";
  case Instrument::Guitar:
    return "minecraft:block.note_block.guitar";
  case Instrument::Chime:
    return "minecraft:block.note_block.chime";
  case Instrument::Xylophone:
    return "minecraft:block.note_block.xylophone";
  case Instrument::IronXylophone:
    return "minecraft:block.note_block.iron_xylophone";
  case Instrument::CowBell:
    return "minecraft:block.note_block.cow_bell";
  case Instrument::Didgeridoo:
    return "minecraft:block.note_block.didgeridoo";
  case Instrument::Bit:
    return "minecraft:block.note_block.bit";
  case Instrument::Banjo:
    return "minecraft:block.note_block.banjo";
  case Instrument::Pling:
    return "minecraft:block.note_block.pling";
  case Instrument::Trumpet:
    return "minecraft:block.note_block.trumpet";
  case Instrument::TrumpetExposed:
    return "minecraft:block.note_block.trumpet_exposed";
  case Instrument::TrumpetOxidized:
    return "minecraft:block.note_block.trumpet_oxidized";
  case Instrument::TrumpetWeathered:
    return "minecraft:block.note_block.trumpet_weathered";
  case Instrument::Zombie:
    tunable = false;
    return "minecraft:block.note_block.imitate.zombie";
  case Instrument::Skeleton:
    tunable = false;
    return "minecraft:block.note_block.imitate.skeleton";
  case Instrument::Creeper:
    tunable = false;
    return "minecraft:block.note_block.imitate.creeper";
  case Instrument::Dragon:
    tunable = false;
    return "minecraft:block.note_block.imitate.ender_dragon";
  case Instrument::WitherSkeleton:
    tunable = false;
    return "minecraft:block.note_block.imitate.wither_skeleton";
  case Instrument::Piglin:
    tunable = false;
    return "minecraft:block.note_block.imitate.piglin";
  case Instrument::CustomHead:
    tunable = false;
    return std::nullopt;
  }
  return "minecraft:block.note_block.harp";
}

bool noteBlockTriggerEvent(World &world, Pos pos, const BlockState &s, int,
                           int) {
  const auto inst = static_cast<Instrument>(
      propertyValue(s, PropertyKind::Instrument, 0));
  bool tunable = true;
  const auto baseSound = noteBlockInstrumentSound(inst, tunable);
  float pitch = 1.0f;
  if (tunable) {
    const int note = static_cast<int>(propertyValue(s, PropertyKind::Note, 0));
    pitch = static_cast<float>(std::pow(2.0, (note - 12) / 12.0));
    world.sendParticles(
        "minecraft:note",
        Vec3{pos.x + 0.5, pos.y + 1.2, pos.z + 0.5}, 0,
        Vec3{static_cast<double>(note) / 24.0, 0.0, 0.0}, 1.0f);
  }
  std::string_view soundId;
  if (inst == Instrument::CustomHead) {
    const auto skull = skullEntityAt(world, pos.relative(Direction::Up));
    if (!skull || !skull->noteBlockSound || skull->noteBlockSound->empty())
      return false;
    soundId = *skull->noteBlockSound;
  } else if (baseSound) {
    soundId = *baseSound;
  } else {
    return false;
  }
  world.log.push_back(
      {"note", pos, s.get("instrument", "harp") + ":" + s.get("note", "0")});
  world.playSound(soundId, SoundSource::Records, pos, 3.0f, pitch);
  return true;
}

// ---- Interactions / Placement / Survival ----
bool composterUseItemOn(World &world, Pos pos, const BlockState &state,
                        const BlockUseContext &ctx) {
  const int level =
      static_cast<int>(propertyValue(state, PropertyKind::Level, 0));
  if (level < 7 && ctx.heldItem && !ctx.heldItem->empty() &&
      isCompostableItem(ctx.heldItem->id())) {
    const float chance = composterChance(ctx.heldItem->id());
    if ((level == 0 && chance > 0.0f) || world.random.nextDouble() < chance) {
      const int nextLevel = level + 1;
      const BlockState newState = state.with(
          PropertyKind::Level, static_cast<std::uint8_t>(nextLevel));
      world.setBlock(pos, newState, 3);
      world.gameEvent(GameEventId::BlockChange, pos,
                      GameEventContext::of(ctx.sourceEntity, newState));
      if (nextLevel == 7)
        world.scheduleTick(pos, Blocks::COMPOSTER, 20);
    }
    return true;
  }
  return false;
}

bool daylightDetectorUseWithoutItem(World &world, Pos pos,
                                    const BlockState &state,
                                    const BlockUseContext &) {
  const std::uint8_t nextInv =
      propertyValue(state, PropertyKind::Inverted) != 0 ? 0 : 1;
  const BlockState toggled = state.with(PropertyKind::Inverted, nextInv);
  world.setBlock(pos, toggled, 2);

  if (world.dimension().hasSkyLight) {
    const int sky = world.skyBrightness(pos).value_or(
        (world.canSeeSky(pos) ||
         (lightPropertiesOf(toggled).dampening == 0 &&
          world.canSeeSky(pos.relative(Direction::Up))))
            ? 15
            : 0);
    int target = std::max(0, sky - world.skyDarken);
    if (nextInv != 0) {
      target = 15 - target;
    } else if (target > 0) {
      const std::int64_t dayTicks = ((world.dayTime() % 24000) + 24000) % 24000;
      double sunAngle = (static_cast<double>(dayTicks) / 24000.0 - 0.25);
      sunAngle -= std::floor(sunAngle);
      double sunAngleRad = sunAngle * 2.0 * std::numbers::pi;
      const double offset =
          sunAngleRad < std::numbers::pi ? 0.0 : 2.0 * std::numbers::pi;
      sunAngleRad += (offset - sunAngleRad) * 0.2;
      target = static_cast<int>(
          std::lround(static_cast<double>(target) * std::cos(sunAngleRad)));
    }
    target = std::clamp(target, 0, 15);
    if (static_cast<int>(propertyValue(toggled, PropertyKind::Power)) !=
        target) {
      world.setBlock(
          pos,
          toggled.with(PropertyKind::Power, static_cast<std::uint8_t>(target)),
          3);
    }
  }
  return true;
}

bool noteBlockUseWithoutItem(World &world, Pos pos, const BlockState &state,
                             const BlockUseContext &ctx) {
  const std::uint8_t nextNote = static_cast<std::uint8_t>(
      (propertyValue(state, PropertyKind::Note, 0) + 1) % 25);
  world.setBlock(pos, state.with(PropertyKind::Note, nextNote), 3);
  if (world.getBlock(pos.relative(Direction::Up)).isAir()) {
    world.blockEvent(pos, state.name(), 0, 0);
    world.gameEvent(GameEventId::NoteBlockPlay, pos,
                    GameEventContext::of(ctx.sourceEntity));
  }
  return true;
}

bool composterUseWithoutItem(World &world, Pos pos, const BlockState &state,
                             const BlockUseContext &ctx) {
  if (propertyValue(state, PropertyKind::Level, 0) == 8) {
    const BlockState newState =
        state.with(PropertyKind::Level, std::uint8_t{0});
    world.setBlock(pos, newState, 3);
    world.gameEvent(GameEventId::BlockChange, pos,
                    GameEventContext::of(ctx.sourceEntity, newState));
    world.spawnItemAt({pos.x + 0.5, pos.y + 1.01, pos.z + 0.5},
                      "minecraft:bone_meal", 1);
    return true;
  }
  return false;
}

bool openContainerUseWithoutItem(World &, Pos p, const BlockState &s,
                                 const BlockUseContext &ctx) {
  if (ctx.openContainer)
    ctx.openContainer(ctx.userData, p, s);
  return true;
}

std::optional<BlockState>
anvilGetStateForPlacement(World &, const Block &block,
                          const BlockPlaceContext &ctx) {
  return block.defaultState().with(
      "facing", directionName(detail::clockwise(ctx.horizontalFacing)));
}

std::optional<BlockState>
grindstoneGetStateForPlacement(World &, const Block &block,
                               const BlockPlaceContext &ctx) {
  const BlockState base = block.defaultState();
  for (Direction d : detail::orderedPlacementDirections(ctx)) {
    if (d == Direction::Up || d == Direction::Down) {
      return base.with("face", d == Direction::Up ? "ceiling" : "floor")
          .with("facing", directionName(ctx.horizontalFacing));
    }
    return base.with("face", "wall")
        .with("facing", directionName(opposite(d)));
  }
  return base;
}

std::optional<BlockState>
redstoneTorchGetStateForPlacement(World &world, const Block &,
                                  const BlockPlaceContext &ctx) {
  for (Direction d : detail::orderedPlacementDirections(ctx)) {
    if (d == Direction::Up)
      continue;
    if (d == Direction::Down) {
      if (redstoneTorchCanSurvive(world, ctx.targetPos))
        return Blocks::REDSTONE_TORCH.defaultState();
    } else {
      const Direction facing = opposite(d);
      if (redstoneWallTorchCanSurvive(world, ctx.targetPos, facing))
        return Blocks::REDSTONE_WALL_TORCH.defaultState().with(
            "facing", directionName(facing));
    }
  }
  return std::nullopt;
}

std::optional<BlockState>
faceAttachedGetStateForPlacement(World &world, const Block &block,
                                 const BlockPlaceContext &ctx) {
  const BlockState base = block.defaultState();
  for (Direction d : detail::orderedPlacementDirections(ctx)) {
    BlockState candidate;
    if (d == Direction::Up || d == Direction::Down) {
      candidate = base.with("face", d == Direction::Up ? "ceiling" : "floor")
                      .with("facing", directionName(ctx.horizontalFacing));
    } else {
      candidate =
          base.with("face", "wall").with("facing", directionName(opposite(d)));
    }
    if (leverCanAttach(world, ctx.targetPos, candidate))
      return candidate;
  }
  return std::nullopt;
}

std::optional<BlockState>
chestGetStateForPlacement(World &world, const Block &block,
                          const BlockPlaceContext &ctx) {
  BlockState state = chestPlacementState(world, ctx.targetPos,
                                         block.defaultState(),
                                         ctx.horizontalFacing, ctx.clickedFace,
                                         ctx.sneaking);
  return detail::applyStandardWaterlogging(world, ctx.targetPos, state);
}

std::optional<BlockState>
railGetStateForPlacement(World &world, const Block &block,
                         const BlockPlaceContext &ctx) {
  const BlockState state = block.defaultState().with(
      "shape", (ctx.horizontalFacing == Direction::East ||
                ctx.horizontalFacing == Direction::West)
                   ? "east_west"
                   : "north_south");
  return detail::applyStandardWaterlogging(world, ctx.targetPos, state);
}

bool pistonHeadBlockCanSurvive(World &world, Pos pos, const BlockState &state) {
  const Direction d = directionOf(state);
  const BlockState base = world.getBlock(pos.relative(opposite(d)));
  return base.is(Blocks::PISTON) || base.is(Blocks::STICKY_PISTON) ||
         (base.is(Blocks::MOVING_PISTON) && facingOf(base) == facingOf(state));
}

void pistonHeadPlayerWillDestroy(World &world, Pos pos, const BlockState &state,
                                 bool creative) {
  if (!creative)
    return;
  const Pos basePos = pos.relative(opposite(directionOf(state)));
  const BlockState base = world.getBlock(basePos);
  if ((pistonTypeOf(state) == PistonType::Sticky
           ? base.is(Blocks::STICKY_PISTON)
           : base.is(Blocks::PISTON)) &&
      extendedOf(base) && facingOf(base) == facingOf(state)) {
    world.setBlock(basePos, airState());
  }
}

// ---- RandomTicks ----
RandomTickResult redstoneOreRandomTick(RandomTickAccess &level, Pos pos,
                                       const BlockState &state, Random &) {
  if (state.getView("lit") == "true")
    level.setBlock(pos, state.with("lit", "false"), 3);
  return RandomTickResult::Applied;
}

RandomTickResult driedGhastRandomTick(RandomTickAccess &level, Pos pos,
                                      const BlockState &state, Random &) {
  const bool wet = state.getView("waterlogged") == "true" ||
                   detail::parseIntView(state.getView("hydration"), 0) > 0;
  if (wet && !level.hasScheduledTick(pos, Blocks::DRIED_GHAST.name()))
    level.scheduleTick(pos, Blocks::DRIED_GHAST.name(), 5000);
  return RandomTickResult::Applied;
}

RandomTickResult netherPortalRandomTick(RandomTickAccess &level, Pos pos,
                                        const BlockState &, Random &random) {
  const auto spawned = level.trySpawnNetherPortalPiglin(pos, random);
  return spawned ? RandomTickResult::Applied : RandomTickResult::Unsupported;
}

// ---- SnifferEggBlock ----
float wrapDegreesMiscF(float deg) noexcept {
  float v = std::fmod(deg, 360.0f);
  if (v >= 180.0f)
    v -= 360.0f;
  if (v < -180.0f)
    v += 360.0f;
  return v;
}

bool snifferEggHatchBoost(const World &world, Pos pos) {
  return world
      .hasBlockTag(world.getBlock(pos.relative(Direction::Down)),
                   "minecraft:sniffer_egg_hatch_boost")
      .value_or(false);
}

void snifferEggOnPlace(World &world, Pos pos, const BlockState &state,
                       const BlockState &, bool) {
  const bool boosted = snifferEggHatchBoost(world, pos);
  if (boosted) {
    world.levelEvent(LevelEvents::PARTICLES_EGG_CRACK, pos, 0);
  }
  const int hatchTime = boosted ? 12000 : 24000;
  const int progressionTickDelay = hatchTime / 3;
  world.gameEvent(GameEventId::BlockPlace, pos, GameEventContext::of(state));
  world.scheduleTick(pos, state.block(),
                     progressionTickDelay + world.random.nextInt(300));
}

void snifferEggTick(World &world, Pos pos, const BlockState &state,
                    Random &random) {
  const int hatch = detail::parseIntProp(state, "hatch", 0);
  if (hatch < 2) {
    world.playSound("minecraft:block.sniffer_egg.crack", SoundSource::Blocks,
                    pos, 0.7f, 0.9f + random.nextFloat() * 0.2f);
    world.setBlock(pos, state.with("hatch", std::to_string(hatch + 1)), 2);
  } else {
    world.playSound("minecraft:block.sniffer_egg.hatch", SoundSource::Blocks,
                    pos, 0.7f, 0.9f + random.nextFloat() * 0.2f);
    detail::destroyBlockWithFluidFallback(world, pos, false);
    if (auto sniffer = createMob(world, "minecraft:sniffer")) {
      const float yaw = wrapDegreesMiscF(world.random.nextFloat() * 360.0f);
      sniffer->setAge(Sniffer::kBabyStartAge);
      sniffer->setSpawnReason(EntitySpawnReason::Breeding);
      sniffer->setPos(pos.x + 0.5, pos.y + 0.5, pos.z + 0.5);
      sniffer->oldPosition = sniffer->position;
      sniffer->yaw = yaw;
      sniffer->oldYaw = yaw;
      sniffer->pitch = 0.0f;
      sniffer->oldPitch = 0.0f;
      sniffer->setYHeadRot(yaw);
      sniffer->yHeadRotO = yaw;
      sniffer->yBodyRot = yaw;
      sniffer->yBodyRotO = yaw;
      world.addEntity(std::move(sniffer));
    }
  }
}

// ---- DriedGhastBlock ----
float driedGhastDirectionYRot(Direction dir) noexcept {
  switch (dir) {
  case Direction::North:
    return 180.0f;
  case Direction::South:
    return 0.0f;
  case Direction::West:
    return 90.0f;
  case Direction::East:
    return -90.0f;
  default:
    return 0.0f;
  }
}

void driedGhastTick(World &world, Pos pos, const BlockState &state, Random &) {
  const int hydration = detail::parseIntProp(state, "hydration", 0);
  if (waterloggedOf(state)) {
    if (hydration < 3) {
      world.playSound("minecraft:block.dried_ghast.transition",
                      SoundSource::Blocks, pos, 1.0f, 1.0f);
      world.setBlock(pos, state.with("hydration", std::to_string(hydration + 1)),
                     2);
      world.gameEvent(GameEventId::BlockChange, pos,
                      GameEventContext::of(state));
    } else {
      world.removeBlock(pos, false);
      if (auto ghastling = createMob(world, "minecraft:happy_ghast")) {
        const float rot =
            driedGhastDirectionYRot(directionOf(state, Direction::North));
        ghastling->setBaby(true);
        ghastling->setSpawnReason(EntitySpawnReason::Breeding);
        ghastling->setPos(pos.x + 0.5, static_cast<double>(pos.y), pos.z + 0.5);
        ghastling->oldPosition = ghastling->position;
        ghastling->yaw = rot;
        ghastling->oldYaw = rot;
        ghastling->pitch = 0.0f;
        ghastling->oldPitch = 0.0f;
        ghastling->setYHeadRot(rot);
        ghastling->yHeadRotO = rot;
        ghastling->yBodyRot = rot;
        ghastling->yBodyRotO = rot;
        world.addEntity(ghastling);
        world.playEntitySound("minecraft:entity.ghastling.spawn",
                              SoundSource::Blocks, *ghastling, 1.0f, 1.0f);
      }
    }
  } else if (hydration > 0) {
    world.setBlock(pos, state.with("hydration", std::to_string(hydration - 1)),
                   2);
    world.gameEvent(GameEventId::BlockChange, pos, GameEventContext::of(state));
  }
}

std::optional<BlockState>
driedGhastGetStateForPlacement(World &world, const Block &block,
                               const BlockPlaceContext &ctx) {
  const FluidState replaced = fluidStateOf(world.getBlock(ctx.targetPos));
  const bool isWaterSource = replaced.isSourceOfType(Fluids::water());
  return block.defaultState()
      .with("waterlogged", isWaterSource ? "true" : "false")
      .with("facing", directionName(opposite(ctx.horizontalFacing)));
}

void driedGhastSetPlacedBy(World &world, Pos pos, const BlockState &state) {
  world.playSound(waterloggedOf(state)
                      ? "minecraft:block.dried_ghast.place_in_water"
                      : "minecraft:block.dried_ghast.place",
                  SoundSource::Blocks, pos, 1.0f, 1.0f);
}

} // namespace

void tripWireHookCalculateState(
    World &world, Pos pos, const BlockState &state, bool isBeingDestroyed,
    bool canUpdate, int wireSource,
    const std::optional<BlockState> &wireSourceState) {
  tripWireHookCalculateStateImpl(world, pos, state, isBeingDestroyed, canUpdate,
                                 wireSource, wireSourceState);
}

std::optional<BlockState> damageAnvilState(const BlockState &state) {
  const std::string facing = state.get("facing", "north");
  if (state.is(Blocks::ANVIL))
    return Blocks::CHIPPED_ANVIL.defaultState().with("facing", facing);
  if (state.is(Blocks::CHIPPED_ANVIL))
    return Blocks::DAMAGED_ANVIL.defaultState().with("facing", facing);
  return std::nullopt;
}

namespace detail {

void bindMechanismAndMiscBehaviours(Block &block, BlockBehaviours &b) {
  static constexpr BlockBehavioursBinderFn kBindFurnace =
      [](Block &, BlockBehaviours &beh) {
        beh.onPlace = &furnaceOnPlace;
        beh.affectNeighborsAfterRemoval = &furnaceAffectRemoval;
      };
  static constexpr BlockBehavioursBinderFn kBindOre =
      [](Block &, BlockBehaviours &beh) {
        beh.tick = &redstoneOreTick;
      };
  static constexpr BlockBehavioursBinderFn kBindPumpkin =
      [](Block &, BlockBehaviours &beh) {
        beh.onPlace = &carvedPumpkinOnPlace;
      };
  static constexpr BlockBehavioursBinderFn kBindWitherSkull =
      [](Block &, BlockBehaviours &beh) {
        beh.onPlace = &witherSkullOnPlace;
      };

  static constexpr auto kEntries = std::to_array<BlockBehavioursEntry>({
      {&Blocks::OBSERVER,
       [](Block &, BlockBehaviours &beh) {
         beh.onPlace = &WorldBehaviours::observerOnPlace;
         beh.affectNeighborsAfterRemoval =
             &WorldBehaviours::observerAffectRemoval;
         beh.updateShape = &observerUpdateShape;
         beh.tick = &WorldBehaviours::observerTick;
       }},
      {&Blocks::TNT,
       [](Block &, BlockBehaviours &beh) {
         beh.onPlace = &tntOnPlace;
         beh.neighborChanged = &tntNeighborChanged;
       }},
      {&Blocks::PISTON_HEAD,
       [](Block &, BlockBehaviours &beh) {
         beh.affectNeighborsAfterRemoval = &pistonHeadAffectRemoval;
         beh.neighborChanged = &pistonHeadNeighborChanged;
         beh.updateShape = &pistonHeadUpdateShape;
       }},
      {&Blocks::REDSTONE_WIRE,
       [](Block &, BlockBehaviours &beh) {
         beh.onPlace = &redstoneWireOnPlace;
         beh.affectNeighborsAfterRemoval = &redstoneWireAffectRemoval;
         beh.neighborChanged = &redstoneWireNeighborChanged;
         beh.updateShape = &redstoneWireUpdateShape;
         beh.updateIndirectNeighbourShapes =
             &redstoneUpdateIndirectNeighbourShapes;
       }},
      {&Blocks::REDSTONE_TORCH,
       [](Block &, BlockBehaviours &beh) {
         beh.onPlace = &redstoneTorchOnPlace;
         beh.affectNeighborsAfterRemoval = &redstoneTorchAffectRemoval;
         beh.neighborChanged = &redstoneTorchNeighborChanged;
         beh.updateShape = &redstoneTorchUpdateShape;
         beh.tick = &redstoneTorchTick;
       }},
      {&Blocks::REDSTONE_WALL_TORCH,
       [](Block &, BlockBehaviours &beh) {
         beh.onPlace = &redstoneTorchOnPlace;
         beh.affectNeighborsAfterRemoval = &redstoneTorchAffectRemoval;
         beh.neighborChanged = &redstoneTorchNeighborChanged;
         beh.updateShape = &redstoneWallTorchUpdateShape;
         beh.tick = &redstoneTorchTick;
       }},
      {&Blocks::REPEATER,
       [](Block &, BlockBehaviours &beh) {
         beh.onPlace = &repeaterOnPlace;
         beh.affectNeighborsAfterRemoval = &repeaterAffectRemoval;
         beh.neighborChanged = &repeaterNeighborChanged;
         beh.updateShape = &repeaterUpdateShape;
         beh.tick = &repeaterTick;
       }},
      {&Blocks::COMPARATOR,
       [](Block &, BlockBehaviours &beh) {
         beh.onPlace = &comparatorOnPlace;
         beh.affectNeighborsAfterRemoval = &comparatorAffectRemoval;
         beh.neighborChanged = &comparatorNeighborChanged;
         beh.tick = &comparatorTick;
       }},
      {&Blocks::LEVER,
       [](Block &, BlockBehaviours &beh) {
         beh.affectNeighborsAfterRemoval = &leverAffectRemoval;
         beh.updateShape = &leverUpdateShape;
       }},
      {&Blocks::TARGET,
       [](Block &, BlockBehaviours &beh) {
         beh.onPlace = &targetOnPlace;
         beh.tick = &targetTick;
       }},
      {&Blocks::TRIPWIRE,
       [](Block &, BlockBehaviours &beh) {
         beh.onPlace = &tripWireOnPlace;
         beh.affectNeighborsAfterRemoval = &tripWireAffectRemoval;
         beh.updateShape = &tripWireUpdateShape;
         beh.tick = &tripWireTick;
       }},
      {&Blocks::REDSTONE_ORE, kBindOre},
      {&Blocks::DEEPSLATE_REDSTONE_ORE, kBindOre},
      {&Blocks::REDSTONE_LAMP,
       [](Block &, BlockBehaviours &beh) {
         beh.neighborChanged = &redstoneLampNeighborChanged;
         beh.tick = &redstoneLampTick;
       }},
      {&Blocks::BARREL,
       [](Block &, BlockBehaviours &beh) {
         beh.onPlace = &barrelOnPlace;
         beh.affectNeighborsAfterRemoval = &barrelAffectRemoval;
         beh.tick = &barrelTick;
       }},
      {&Blocks::DISPENSER,
       [](Block &, BlockBehaviours &beh) {
         beh.onPlace = &dispenserOnPlace;
         beh.affectNeighborsAfterRemoval = &dispenserAffectRemoval;
         beh.neighborChanged = &dispenserNeighborChanged;
         beh.tick = &dispenserTick;
       }},
      {&Blocks::DROPPER,
       [](Block &, BlockBehaviours &beh) {
         beh.onPlace = &dispenserOnPlace;
         beh.affectNeighborsAfterRemoval = &dispenserAffectRemoval;
         beh.neighborChanged = &dispenserNeighborChanged;
         beh.tick = &dropperTick;
       }},
      {&Blocks::CRAFTER,
       [](Block &, BlockBehaviours &beh) {
         beh.onPlace = &crafterOnPlace;
         beh.affectNeighborsAfterRemoval = &crafterAffectRemoval;
         beh.neighborChanged = &crafterNeighborChanged;
         beh.tick = &crafterTick;
       }},
      {&Blocks::HOPPER,
       [](Block &, BlockBehaviours &beh) {
         beh.onPlace = &hopperOnPlace;
         beh.affectNeighborsAfterRemoval = &hopperAffectRemoval;
         beh.neighborChanged = &hopperNeighborChanged;
       }},
      {&Blocks::BREWING_STAND,
       [](Block &, BlockBehaviours &beh) {
         beh.onPlace = &brewingStandOnPlace;
         beh.affectNeighborsAfterRemoval = &brewingStandAffectRemoval;
       }},
      {&Blocks::FURNACE, kBindFurnace},
      {&Blocks::BLAST_FURNACE, kBindFurnace},
      {&Blocks::SMOKER, kBindFurnace},
      {&Blocks::COMPOSTER,
       [](Block &, BlockBehaviours &beh) {
         beh.onPlace = &composterOnPlace;
         beh.tick = &composterTick;
       }},
      {&Blocks::NOTE_BLOCK,
       [](Block &, BlockBehaviours &beh) {
         beh.neighborChanged = &noteBlockNeighborChanged;
         beh.updateShape = &noteBlockUpdateShape;
         beh.triggerEvent = &noteBlockTriggerEvent;
       }},
      {&Blocks::NETHER_PORTAL,
       [](Block &, BlockBehaviours &beh) {
         beh.updateShape = &netherPortalUpdateShape;
       }},
      {&Blocks::CARVED_PUMPKIN, kBindPumpkin},
      {&Blocks::JACK_O_LANTERN, kBindPumpkin},
      {&Blocks::WITHER_SKELETON_SKULL, kBindWitherSkull},
      {&Blocks::WITHER_SKELETON_WALL_SKULL, kBindWitherSkull},
      {&Blocks::TRIPWIRE_HOOK,
       [](Block &, BlockBehaviours &beh) {
         beh.affectNeighborsAfterRemoval = &tripWireHookAffectRemoval;
         beh.updateShape = &tripWireHookUpdateShape;
         beh.tick = &tripWireHookTick;
       }},
      {&Blocks::BELL,
       [](Block &, BlockBehaviours &beh) {
         beh.neighborChanged = &bellNeighborChanged;
       }},
      {&Blocks::SNIFFER_EGG,
       [](Block &, BlockBehaviours &beh) {
         beh.onPlace = &snifferEggOnPlace;
         beh.tick = &snifferEggTick;
       }},
      {&Blocks::DRIED_GHAST,
       [](Block &, BlockBehaviours &beh) {
         beh.tick = &driedGhastTick;
       }},
  });
  static const auto kMap =
      buildBinderMap(std::span<const BlockBehavioursEntry>(kEntries));
  if (!bindFromMap(kMap, block, b)) {
    if (block.isButton()) {
      b.affectNeighborsAfterRemoval = &buttonAffectRemoval;
      b.updateShape = &buttonUpdateShape;
      b.tick = &buttonTick;
    } else if (block.isPressurePlate()) {
      b.affectNeighborsAfterRemoval = &pressurePlateAffectRemoval;
      b.updateShape = &pressurePlateUpdateShape;
      b.tick = &pressurePlateTick;
    } else if (block.isCopperBulb()) {
      b.onPlace = &copperBulbOnPlace;
      b.neighborChanged = &copperBulbNeighborChanged;
    } else if (block.isChest()) {
      b.onPlace = &chestOnPlace;
      b.affectNeighborsAfterRemoval = &chestAffectRemoval;
      b.updateShape = &chestUpdateShape;
    } else if (block.isShulkerBox()) {
      b.onPlace = &shulkerBoxOnPlace;
      b.affectNeighborsAfterRemoval = &shulkerBoxAffectRemoval;
    } else if (block.isRail()) {
      b.onPlace = &railOnPlace;
      b.affectNeighborsAfterRemoval = &railAffectNeighborsAfterRemoval;
      b.neighborChanged = &railNeighborChanged;
      b.tick = &railScheduledTick;
    } else if (block.isPiston()) {
      b.onPlace = &pistonOnPlaceHook;
      b.neighborChanged = &pistonNeighborChangedHook;
      b.triggerEvent = &pistonBlockEvent;
    }
  }

  if (isLightningRodBlock(block)) {
    b.tick = &lightningRodTick;
  } else if (block.is(Blocks::COPPER_GOLEM_STATUE) ||
             block.is(Blocks::EXPOSED_COPPER_GOLEM_STATUE) ||
             block.is(Blocks::WEATHERED_COPPER_GOLEM_STATUE) ||
             block.is(Blocks::OXIDIZED_COPPER_GOLEM_STATUE) ||
             block.is(Blocks::WAXED_COPPER_GOLEM_STATUE) ||
             block.is(Blocks::WAXED_EXPOSED_COPPER_GOLEM_STATUE) ||
             block.is(Blocks::WAXED_WEATHERED_COPPER_GOLEM_STATUE) ||
             block.is(Blocks::WAXED_OXIDIZED_COPPER_GOLEM_STATUE)) {
    b.affectNeighborsAfterRemoval = [](World &world, Pos pos,
                                        const BlockState &state, bool) {
      world.updateNeighbourForOutputSignal(pos, state.block());
    };
  }
}

void bindMechanismAndMiscRandomTick(Block &block, BlockBehaviours &b) {
  static constexpr BlockBehavioursBinderFn kBindOre =
      [](Block &, BlockBehaviours &beh) {
        beh.randomTick = &redstoneOreRandomTick;
      };
  static constexpr auto kEntries = std::to_array<BlockBehavioursEntry>({
      {&Blocks::REDSTONE_ORE, kBindOre},
      {&Blocks::DEEPSLATE_REDSTONE_ORE, kBindOre},
      {&Blocks::DRIED_GHAST,
       [](Block &, BlockBehaviours &beh) {
         beh.randomTick = &driedGhastRandomTick;
       }},
      {&Blocks::NETHER_PORTAL,
       [](Block &, BlockBehaviours &beh) {
         beh.randomTick = &netherPortalRandomTick;
       }},
  });
  static const auto kMap =
      buildBinderMap(std::span<const BlockBehavioursEntry>(kEntries));
  bindFromMap(kMap, block, b);
}

void bindMechanismAndMiscInteractions(Block &block,
                                      BlockInteractionBehaviours &i) {
  static constexpr BlockInteractionBinderFn kBindOpen =
      [](Block &, BlockInteractionBehaviours &ib) {
        ib.useWithoutItem = &openContainerUseWithoutItem;
      };
  static constexpr BlockInteractionBinderFn kBindBarrelLike =
      [](Block &, BlockInteractionBehaviours &ib) {
        ib.useWithoutItem = &openContainerUseWithoutItem;
        ib.getStateForPlacement = [](World &, const Block &b,
                                     const BlockPlaceContext &ctx)
            -> std::optional<BlockState> {
          return barrelPlacementState(
              b.defaultState(),
              lookingDirections(ctx.playerYaw, ctx.playerPitch)[0]);
        };
      };

  static constexpr auto kEntries = std::to_array<BlockInteractionEntry>({
      {&Blocks::DAYLIGHT_DETECTOR,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.useWithoutItem = &daylightDetectorUseWithoutItem;
       }},
      {&Blocks::NOTE_BLOCK,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.useWithoutItem = &noteBlockUseWithoutItem;
         ib.getStateForPlacement = &neighborShapeInitGetStateForPlacement;
       }},
      {&Blocks::REDSTONE_WIRE,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.useWithoutItem = &useWithoutItemWrap<redstoneWireUse, false>;
         ib.getStateForPlacement = [](World &w, const Block &,
                                      const BlockPlaceContext &ctx)
             -> std::optional<BlockState> {
           return redstoneWirePlacementState(w, ctx.targetPos);
         };
         ib.canSurvive = &canSurvivePos<redstoneWireCanSurvive>;
       }},
      {&Blocks::REPEATER,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.useWithoutItem = &useWithoutItemWrap<repeaterUse>;
         ib.getStateForPlacement = [](World &w, const Block &,
                                      const BlockPlaceContext &ctx)
             -> std::optional<BlockState> {
           return repeaterPlacementState(w, ctx.targetPos,
                                         ctx.horizontalFacing);
         };
         ib.canSurvive = &canSurvivePos<diodeCanSurvive>;
         ib.setPlacedBy = &diodeSetPlacedBy;
       }},
      {&Blocks::COMPARATOR,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.useWithoutItem = &useWithoutItemWrap<comparatorUse>;
         ib.getStateForPlacement = [](World &, const Block &,
                                      const BlockPlaceContext &ctx)
             -> std::optional<BlockState> {
           return comparatorPlacementState(ctx.horizontalFacing);
         };
         ib.canSurvive = &canSurvivePos<diodeCanSurvive>;
         ib.setPlacedBy = &diodeSetPlacedBy;
       }},
      {&Blocks::LEVER,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.useWithoutItem = &useWithoutItemSourceWrap<leverUse>;
         ib.getStateForPlacement = &faceAttachedGetStateForPlacement;
         ib.canSurvive = &leverCanAttach;
       }},
      {&Blocks::COMPOSTER,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.useItemOn = &composterUseItemOn;
         ib.useWithoutItem = &composterUseWithoutItem;
       }},
      {&Blocks::BARREL, kBindBarrelLike},
      {&Blocks::DISPENSER, kBindBarrelLike},
      {&Blocks::DROPPER, kBindBarrelLike},
      {&Blocks::HOPPER,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.useWithoutItem = &openContainerUseWithoutItem;
         ib.getStateForPlacement = [](World &w, const Block &b,
                                      const BlockPlaceContext &ctx)
             -> std::optional<BlockState> {
           return hopperPlacementState(w, ctx.targetPos, b.defaultState(),
                                       ctx.clickedFace);
         };
       }},
      {&Blocks::BREWING_STAND, kBindOpen},
      {&Blocks::FURNACE, kBindOpen},
      {&Blocks::BLAST_FURNACE, kBindOpen},
      {&Blocks::SMOKER, kBindOpen},
      {&Blocks::ENCHANTING_TABLE, kBindOpen},
      {&Blocks::CRAFTING_TABLE, kBindOpen},
      {&Blocks::ANVIL,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.useWithoutItem = &openContainerUseWithoutItem;
         ib.getStateForPlacement = &anvilGetStateForPlacement;
       }},
      {&Blocks::CHIPPED_ANVIL,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.useWithoutItem = &openContainerUseWithoutItem;
         ib.getStateForPlacement = &anvilGetStateForPlacement;
       }},
      {&Blocks::DAMAGED_ANVIL,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.useWithoutItem = &openContainerUseWithoutItem;
         ib.getStateForPlacement = &anvilGetStateForPlacement;
       }},
      {&Blocks::GRINDSTONE,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.useWithoutItem = &openContainerUseWithoutItem;
         ib.getStateForPlacement = &grindstoneGetStateForPlacement;
       }},
      {&Blocks::STONECUTTER, kBindOpen},
      {&Blocks::SMITHING_TABLE, kBindOpen},
      {&Blocks::LOOM,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.useWithoutItem = &openContainerUseWithoutItem;
         ib.getStateForPlacement = [](World &, const Block &b,
                                      const BlockPlaceContext &ctx)
             -> std::optional<BlockState> {
           return b.defaultState().with(
               "facing", directionName(opposite(ctx.horizontalFacing)));
         };
       }},
      {&Blocks::CARTOGRAPHY_TABLE, kBindOpen},
      {&Blocks::CRAFTER,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.useWithoutItem = &openContainerUseWithoutItem;
         ib.getStateForPlacement = [](World &w, const Block &b,
                                      const BlockPlaceContext &ctx)
             -> std::optional<BlockState> {
           return crafterPlacementState(
               w, ctx.targetPos, b.defaultState(),
               lookingDirections(ctx.playerYaw, ctx.playerPitch)[0],
               ctx.horizontalFacing);
         };
         ib.setPlacedBy = &crafterSetPlacedBy;
       }},
      {&Blocks::REDSTONE_TORCH,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.getStateForPlacement = &redstoneTorchGetStateForPlacement;
         ib.canSurvive = &canSurvivePos<redstoneTorchCanSurvive>;
       }},
      {&Blocks::REDSTONE_WALL_TORCH,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.canSurvive = [](World &w, Pos p, const BlockState &s) {
           return redstoneWallTorchCanSurvive(w, p, directionOf(s));
         };
       }},
      {&Blocks::OBSERVER,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.getStateForPlacement = [](World &, const Block &b,
                                      const BlockPlaceContext &ctx)
             -> std::optional<BlockState> {
           return b.defaultState().with(
               "facing",
               directionName(
                   lookingDirections(ctx.playerYaw, ctx.playerPitch)[0]));
         };
       }},
      {&Blocks::REDSTONE_LAMP,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.getStateForPlacement = [](World &w, const Block &b,
                                      const BlockPlaceContext &ctx)
             -> std::optional<BlockState> {
           return b.defaultState().with(
               PropertyKind::Lit, w.hasNeighborSignal(ctx.targetPos)
                                      ? std::uint8_t{1}
                                      : std::uint8_t{0});
         };
       }},
      {&Blocks::PISTON_HEAD,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.canSurvive = &pistonHeadBlockCanSurvive;
         ib.playerWillDestroy = &pistonHeadPlayerWillDestroy;
       }},
      {&Blocks::TRIPWIRE,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.getStateForPlacement = [](World &w, const Block &,
                                      const BlockPlaceContext &ctx)
             -> std::optional<BlockState> {
           return tripWirePlacementState(w, ctx.targetPos);
         };
       }},
      {&Blocks::TRIPWIRE_HOOK,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.getStateForPlacement = &tripWireHookGetStateForPlacement;
         ib.canSurvive = &tripWireHookCanSurvive;
         ib.setPlacedBy = &tripWireHookSetPlacedBy;
       }},
      {&Blocks::DRIED_GHAST,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.getStateForPlacement = &driedGhastGetStateForPlacement;
         ib.setPlacedBy = &driedGhastSetPlacedBy;
       }},
  });
  static const auto kMap =
      buildBinderMap(std::span<const BlockInteractionEntry>(kEntries));
  if (!bindFromMap(kMap, block, i)) {
    if (block.isButton()) {
      i.useWithoutItem = &useWithoutItemSourceWrap<buttonUse>;
      i.getStateForPlacement = &faceAttachedGetStateForPlacement;
      i.canSurvive = &leverCanAttach;
    } else if (block.isPressurePlate()) {
      i.canSurvive = &canSurvivePos<pressurePlateCanSurvive>;
    } else if (block.isChest()) {
      i.useWithoutItem = &openContainerUseWithoutItem;
      i.getStateForPlacement = &chestGetStateForPlacement;
    } else if (block.isShulkerBox()) {
      i.useWithoutItem = [](World &w, Pos p, const BlockState &s,
                            const BlockUseContext &ctx) {
        if (shulkerBoxCanOpen(w, p, s) && ctx.openContainer)
          ctx.openContainer(ctx.userData, p, s);
        return true;
      };
    } else if (block.isRail()) {
      i.getStateForPlacement = &railGetStateForPlacement;
      i.canSurvive = &railCanSurvive;
    }
  }
}

} // namespace detail
} // namespace tuff
