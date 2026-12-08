// 红石机关 / 容器 / 杂项家族：`Observer`、`Tnt`、`PistonHead`、`PistonBase` 挂钩、
// `RedstoneLamp`、`NoteBlock`、`DaylightDetector`、`Composter`、`LightningRod`、
// `TripWireHook`、`NetherPortal`、`CarvedPumpkin`、`DriedGhast`、`RedstoneOre`、
// 容器与红石/铁轨接线。

#include "world/level/internal.hpp"
#include "world/block/blocks/block_families_internal.hpp"
#include "tuff/core/shapes.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/block/rail.hpp"
#include "tuff/world/block/random_tick.hpp"
#include "tuff/world/block/redstone.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/fluid/fluid_flow.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/enchantment.hpp"
#include "tuff/world/item/item_stack.hpp"
#include "tuff/world/item/item_tags.hpp"
#include "tuff/world/item/potion.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "tuff/world/level/portal.hpp"
#include "tuff/world/level/world_border.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <string>

namespace tuff {
namespace detail {

void cauldronReceiveDrip(World &world, Pos pos, const Fluid &fluid) {
  const BlockState state = world.getBlock(pos);
  if (state.is(Blocks::CAULDRON)) {
    if (fluid.is(Fluids::water())) {
      const BlockState next =
          Blocks::WATER_CAULDRON.defaultState().with("level", "1");
      world.setBlock(pos, next, 3);
      world.gameEvent(GameEventId::BlockChange, pos,
                      GameEventContext::of(next));
      world.levelEvent(LevelEvents::SOUND_DRIP_WATER_INTO_CAULDRON, pos, 0);
    } else if (fluid.is(Fluids::lava())) {
      const BlockState next = Blocks::LAVA_CAULDRON.defaultState();
      world.setBlock(pos, next, 3);
      world.gameEvent(GameEventId::BlockChange, pos,
                      GameEventContext::of(next));
      world.levelEvent(LevelEvents::SOUND_DRIP_LAVA_INTO_CAULDRON, pos, 0);
    }
    return;
  }
  if (state.is(Blocks::WATER_CAULDRON) && fluid.is(Fluids::water())) {
    const int level =
        static_cast<int>(propertyValue(state, PropertyKind::Level, 1));
    if (level < 3) {
      const BlockState next =
          state.with("level", detail::intDigitView(level + 1));
      world.setBlock(pos, next, 3);
      world.gameEvent(GameEventId::BlockChange, pos,
                      GameEventContext::of(next));
      world.levelEvent(LevelEvents::SOUND_DRIP_WATER_INTO_CAULDRON, pos, 0);
    }
  }
}

void bigDripleafOnProjectileHit(World &world, Pos pos, const BlockState &state) {
  const int prevTilt =
      static_cast<int>(propertyValue(state, PropertyKind::Tilt, 0));
  world.setBlock(pos, state.with(PropertyKind::Tilt, std::uint8_t{3}), 2);
  if (prevTilt != 3)
    world.gameEvent(GameEventId::BlockChange, pos);
  const float pitch = 0.8f + world.random.nextFloat() * 0.4f;
  world.playSound("minecraft:block.big_dripleaf.tilt_down", SoundSource::Blocks,
                  pos, 1.0f, pitch);
  world.scheduleTick(pos, state.block(), 100);
}

void bigDripleafEntityInside(World &world, Pos pos, const BlockState &state,
                             Entity &entity) {
  if (propertyValue(state, PropertyKind::Tilt, 0) == 0 && entity.onGround &&
      entity.position.y > static_cast<double>(pos.y) + 0.6875 &&
      !world.hasNeighborSignal(pos)) {
    world.setBlock(pos, state.with(PropertyKind::Tilt, std::uint8_t{1}), 2);
    world.scheduleTick(pos, state.block(), 10);
  }
}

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
                        const BlockUseContext &ctx) {
  // Matches RedStoneWireBlock / RepeaterBlock / ComparatorBlock useWithoutItem:
  // Adventure players without `mayBuild` pass through without mutating state.
  if (const auto *player = dynamic_cast<const ServerPlayer *>(ctx.sourceEntity);
      player && !player->mayBuild) {
    return false;
  }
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
  if (!world.isLoaded(below1))
    return;

  if (world.isLoaded(below2) && world.getBlock(below1).is(Blocks::SNOW_BLOCK) &&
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

  if (world.isLoaded(below2) && world.getBlock(below1).is(Blocks::IRON_BLOCK) &&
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

  const BlockState copperState = world.getBlock(below1);
  if (world.hasTag(copperState, BlockTag::Copper)) {
    if (const auto weatherState =
            copperWeatherStateFromCopperBlock(copperState.block())) {
      if (auto golemEntity = createEntityById(
              world, "minecraft:copper_golem",
              {p.x + 0.5, static_cast<double>(p.y) + 0.05, p.z + 0.5})) {
        const Direction facing =
            directionFromString(state.getView("facing", "north"));
        world.setBlock(p, airState(), 3);
        world.setBlock(below1, airState(), 3);
        const Block &chestBlock = copperChestBlockForWeatherState(*weatherState);
        const BlockState chestState = chestPlacementState(
            world, below1, chestBlock.defaultState(), opposite(facing),
            Direction::Up, false);
        world.setBlock(below1, chestState, 3);
        if (auto *mob = dynamic_cast<Mob *>(golemEntity.get())) {
          mob->setSpawnReason(EntitySpawnReason::Triggered);
        }
        if (auto *copper = dynamic_cast<CopperGolem *>(golemEntity.get())) {
          copper->spawn(world, *weatherState);
        }
        world.addEntity(std::move(golemEntity));
        return;
      }
    }
  }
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

bool noteBlockWorksAbove(const BlockState &state) noexcept {
  const auto inst = static_cast<Instrument>(
      propertyValue(state, PropertyKind::Instrument, 0));
  return static_cast<std::uint8_t>(inst) >=
         static_cast<std::uint8_t>(Instrument::Zombie);
}

void noteBlockPlayNote(World &world, Pos p, const BlockState &state,
                       Entity *source) {
  if (noteBlockWorksAbove(state) ||
      world.getBlock(p.relative(Direction::Up)).isAir()) {
    world.blockEvent(p, state.block(), 0, 0);
    world.gameEvent(GameEventId::NoteBlockPlay, p,
                    GameEventContext::of(source));
  }
}

void noteBlockNeighborChanged(World &world, Pos p, const BlockState &state,
                              const BlockRef &, bool) {
  const bool signal = world.hasNeighborSignal(p);
  const bool powered = poweredOf(state);
  if (signal != powered) {
    if (signal)
      noteBlockPlayNote(world, p, state, nullptr);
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
  return vanillaBlockTagContainsName(BlockTag::LightningRods, block.name());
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
  // Matches ComposterBlock.useItemOn (ComposterBlock.java:254-266):
  // level < 8 with a compostable item returns SUCCESS (preventing placement
  // fall-through); only level < 7 mutates state and consumes 1 item.
  if (level < 8 && ctx.heldItem && !ctx.heldItem->empty() &&
      isCompostableItem(ctx.heldItem->id())) {
    if (level < 7) {
      const float chance = composterChance(ctx.heldItem->id());
      const bool increased =
          (level == 0 && chance > 0.0f) || world.random.nextDouble() < chance;
      if (increased) {
        const int nextLevel = level + 1;
        const BlockState newState = state.with(
            PropertyKind::Level, static_cast<std::uint8_t>(nextLevel));
        world.setBlock(pos, newState, 3);
        world.gameEvent(GameEventId::BlockChange, pos,
                        GameEventContext::of(ctx.sourceEntity, newState));
        if (nextLevel == 7)
          world.scheduleTick(pos, Blocks::COMPOSTER, 20);
      }
      world.levelEvent(1500, pos, increased ? 1 : 0);
      if (ctx.consumeHeldItem)
        *ctx.consumeHeldItem = true;
    }
    return true;
  }
  return false;
}

bool daylightDetectorUseWithoutItem(World &world, Pos pos,
                                    const BlockState &state,
                                    const BlockUseContext &ctx) {
  // `DaylightDetectorBlock.useWithoutItem`：
  //   if (!player.mayBuild()) return super.useWithoutItem(...);
  //   if (!level.isClientSide()) {
  //     BlockState newState = state.cycle(INVERTED);
  //     level.setBlock(pos, newState, 2);
  //     level.gameEvent(GameEvent.BLOCK_CHANGE, pos, Context.of(player, newState));
  //     updateSignalStrength(newState, level, pos);
  //   }
  //   return InteractionResult.SUCCESS;
  const std::uint8_t nextInv =
      propertyValue(state, PropertyKind::Inverted, 0) != 0 ? 0 : 1;
  const BlockState toggled = state.with(PropertyKind::Inverted, nextInv);
  world.setBlock(pos, toggled, 2);
  world.gameEvent(GameEventId::BlockChange, pos,
                  GameEventContext::of(ctx.sourceEntity, toggled));
  daylightDetectorUpdateSignalStrength(world, pos, toggled);
  return true;
}

bool noteBlockIsTopInstrumentUse(const BlockUseContext &ctx) {
  return ctx.clickedFace == Direction::Up && ctx.heldItem &&
         !ctx.heldItem->empty() && ctx.heldItem->item() &&
         itemHasTag(*ctx.heldItem->item(), "minecraft:noteblock_top_instruments")
             .value_or(false);
}

bool noteBlockUseItemOn(World &, Pos, const BlockState &,
                        const BlockUseContext &) {
  return false;
}

bool noteBlockUseWithoutItem(World &world, Pos pos, const BlockState &state,
                             const BlockUseContext &ctx) {
  if (noteBlockIsTopInstrumentUse(ctx))
    return false;
  const std::uint8_t nextNote = static_cast<std::uint8_t>(
      (propertyValue(state, PropertyKind::Note, 0) + 1) % 25);
  const BlockState nextState = state.with(PropertyKind::Note, nextNote);
  world.setBlock(pos, nextState, 3);
  noteBlockPlayNote(world, pos, nextState, ctx.sourceEntity);
  return true;
}

void noteBlockAttack(World &world, Pos pos, const BlockState &state,
                     const BlockUseContext &ctx) {
  noteBlockPlayNote(world, pos, state, ctx.sourceEntity);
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

bool canOpenContainerAt(World &world, Pos p, const BlockState &s,
                        const BlockUseContext &ctx) {
  if (const auto *player = dynamic_cast<const ServerPlayer *>(ctx.sourceEntity);
      player && player->isSpectator()) {
    return true;
  }
  const ItemStack emptyHeld{};
  const ItemStack &held = ctx.heldItem ? *ctx.heldItem : emptyHeld;
  if (s.is(Blocks::BEACON)) {
    if (auto beacon = beaconEntityAt(world, p);
        beacon && !beacon->canUnlock(held)) {
      world.playSound("minecraft:block.chest.locked", SoundSource::Blocks, p,
                      1.0f, 1.0f);
      return false;
    }
    return true;
  }
  if (isAnyChestBlock(s) && s.getView("type", "single") != "single") {
    const ResolvedContainerView view =
        resolveContainerView(world, p, true, false);
    if ((view.first && !view.first->canUnlock(held)) ||
        (view.second && !view.second->canUnlock(held))) {
      world.playSound("minecraft:block.chest.locked", SoundSource::Blocks, p,
                      1.0f, 1.0f);
      return false;
    }
    return true;
  }
  if (auto container = world.containerEntity(p);
      container && !container->canUnlock(held)) {
    world.playSound("minecraft:block.chest.locked", SoundSource::Blocks, p,
                    1.0f, 1.0f);
    return false;
  }
  return true;
}

bool openContainerUseWithoutItem(World &world, Pos p, const BlockState &s,
                                 const BlockUseContext &ctx) {
  if (!canOpenContainerAt(world, p, s, ctx))
    return true;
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

// ---- Wave 4: Cauldrons & Dripstone Drip ----
bool isWaterAbove(const World &world, Pos pos) {
  return fluidHasTag(
      fluidStateOf(world.getBlock(pos.relative(Direction::Up))).getType(),
      FluidTag::Water);
}

bool playerHasMatchingItem(const BlockUseContext &ctx,
                           const ItemStack &needle) {
  if (const auto *player =
          dynamic_cast<const ServerPlayer *>(ctx.sourceEntity)) {
    for (const auto &slot : player->inventory) {
      if (!slot.empty() && slot.isSameItemSameComponents(needle))
        return true;
    }
    return false;
  }
  if (ctx.getHotbarSlot) {
    for (int slot = 0; slot < 9; ++slot) {
      const ItemStack existing = ctx.getHotbarSlot(slot);
      if (!existing.empty() && existing.isSameItemSameComponents(needle))
        return true;
    }
  }
  return false;
}

bool cauldronReplaceActiveHand(const BlockUseContext &ctx, bool isOffHand,
                               const ItemStack &replacement) {
  const int activeSlot = isOffHand ? 40 : ctx.selectedHotbarSlot;
  const bool validSlot =
      (activeSlot >= 0 && activeSlot <= 8) || activeSlot == 40;
  if (!validSlot || !ctx.heldItem)
    return false;
  if (ctx.setHotbarSlot && ctx.getHotbarSlot &&
      ctx.getHotbarSlot(activeSlot) == *ctx.heldItem) {
    ctx.setHotbarSlot(activeSlot, replacement);
    if (ctx.consumeHeldItem)
      *ctx.consumeHeldItem = false;
    return true;
  }
  if (!ctx.setHotbarSlot) {
    if (auto *player = dynamic_cast<ServerPlayer *>(ctx.sourceEntity);
        player && player->getInventoryItem(activeSlot) == *ctx.heldItem) {
      player->setInventoryItem(activeSlot, replacement);
      if (ctx.consumeHeldItem)
        *ctx.consumeHeldItem = false;
      return true;
    }
  }
  return false;
}

void cauldronCreateFilledResult(World &world, Pos pos, const BlockUseContext &ctx,
                                bool isOffHand, const ItemStack &newItem,
                                bool limitCreativeStackSize) {
  if (limitCreativeStackSize && ctx.creative) {
    if (!playerHasMatchingItem(ctx, newItem) && ctx.giveItem)
      (void)ctx.giveItem(newItem);
    return;
  }
  if (!ctx.creative && (!ctx.heldItem || ctx.heldItem->count <= 1) &&
      cauldronReplaceActiveHand(ctx, isOffHand, newItem)) {
    return;
  }
  if (!ctx.creative && ctx.consumeHeldItem)
    *ctx.consumeHeldItem = true;
  if (!newItem.empty()) {
    if (!ctx.giveItem || !ctx.giveItem(newItem))
      world.spawnItem(pos, newItem);
  }
}

bool cauldronFillFromBucket(World &world, Pos pos, const BlockUseContext &ctx,
                            bool isOffHand, const BlockState &targetState,
                            std::string_view soundId, bool rejectUnderwater) {
  if (rejectUnderwater && isWaterAbove(world, pos))
    return true;
  cauldronCreateFilledResult(world, pos, ctx, isOffHand,
                             itemStack("minecraft:bucket", 1), true);
  world.setBlock(pos, targetState, 3);
  world.playSound(soundId, SoundSource::Blocks, pos, 1.0f, 1.0f);
  world.gameEvent(GameEventId::FluidPlace, pos,
                  GameEventContext::of(ctx.sourceEntity));
  return true;
}

bool cauldronEmptyIntoBucket(World &world, Pos pos, const BlockUseContext &ctx,
                             bool isOffHand, std::string_view filledBucketId,
                             std::string_view soundId) {
  cauldronCreateFilledResult(world, pos, ctx, isOffHand,
                             itemStack(filledBucketId, 1), true);
  world.setBlock(pos, Blocks::CAULDRON.defaultState(), 3);
  world.playSound(soundId, SoundSource::Blocks, pos, 1.0f, 1.0f);
  world.gameEvent(GameEventId::FluidPickup, pos,
                  GameEventContext::of(ctx.sourceEntity));
  return true;
}

void cauldronLowerFillLevel(World &world, Pos pos, const BlockState &state) {
  const int newLevel = static_cast<int>(propertyValue(state, PropertyKind::Level, 1)) - 1;
  const BlockState next =
      newLevel <= 0
          ? Blocks::CAULDRON.defaultState()
          : state.with(PropertyKind::Level, static_cast<std::uint8_t>(newLevel));
  world.setBlock(pos, next, 3);
  world.gameEvent(GameEventId::BlockChange, pos, GameEventContext::of(next));
}

bool cauldronUseDefaultBucket(World &world, Pos pos, const BlockUseContext &ctx,
                              bool isOffHand, std::string_view itemId) {
  if (itemId == "minecraft:water_bucket") {
    return cauldronFillFromBucket(
        world, pos, ctx, isOffHand,
        Blocks::WATER_CAULDRON.defaultState().with("level", "3"),
        "minecraft:item.bucket.empty", false);
  }
  if (itemId == "minecraft:lava_bucket") {
    return cauldronFillFromBucket(world, pos, ctx, isOffHand,
                                  Blocks::LAVA_CAULDRON.defaultState(),
                                  "minecraft:item.bucket.empty_lava", true);
  }
  if (itemId == "minecraft:powder_snow_bucket") {
    return cauldronFillFromBucket(
        world, pos, ctx, isOffHand,
        Blocks::POWDER_SNOW_CAULDRON.defaultState().with("level", "3"),
        "minecraft:item.bucket.empty_powder_snow", true);
  }
  return false;
}

bool cauldronUseItemOnImpl(World &world, Pos pos, const BlockState &state,
                           const BlockUseContext &ctx, bool isOffHand) {
  if (!ctx.heldItem || ctx.heldItem->empty())
    return false;
  const ItemStack &held = *ctx.heldItem;
  const std::string_view itemId = held.id();

  if (cauldronUseDefaultBucket(world, pos, ctx, isOffHand, itemId))
    return true;

  if (state.is(Blocks::CAULDRON)) {
    if (itemId == "minecraft:potion" && potionIsWaterOnly(held)) {
      cauldronCreateFilledResult(world, pos, ctx, isOffHand,
                                 itemStack("minecraft:glass_bottle", 1), true);
      world.setBlock(pos,
                     Blocks::WATER_CAULDRON.defaultState().with("level", "1"),
                     3);
      world.playSound("minecraft:item.bottle.empty", SoundSource::Blocks, pos,
                      1.0f, 1.0f);
      world.gameEvent(GameEventId::FluidPlace, pos,
                      GameEventContext::of(ctx.sourceEntity));
      return true;
    }
    return false;
  }

  if (state.is(Blocks::LAVA_CAULDRON)) {
    if (itemId == "minecraft:bucket") {
      return cauldronEmptyIntoBucket(world, pos, ctx, isOffHand,
                                     "minecraft:lava_bucket",
                                     "minecraft:item.bucket.fill_lava");
    }
    return false;
  }

  if (state.is(Blocks::POWDER_SNOW_CAULDRON)) {
    if (itemId == "minecraft:bucket" &&
        propertyValue(state, PropertyKind::Level, 1) == 3) {
      return cauldronEmptyIntoBucket(world, pos, ctx, isOffHand,
                                     "minecraft:powder_snow_bucket",
                                     "minecraft:item.bucket.fill_powder_snow");
    }
    return false;
  }

  if (state.is(Blocks::WATER_CAULDRON)) {
    const int level = static_cast<int>(propertyValue(state, PropertyKind::Level, 1));
    if (itemId == "minecraft:bucket" && level == 3) {
      return cauldronEmptyIntoBucket(world, pos, ctx, isOffHand,
                                     "minecraft:water_bucket",
                                     "minecraft:item.bucket.fill");
    }
    if (itemId == "minecraft:glass_bottle") {
      cauldronCreateFilledResult(
          world, pos, ctx, isOffHand,
          makePotionStack("minecraft:potion", "minecraft:water", 1), true);
      cauldronLowerFillLevel(world, pos, state);
      world.playSound("minecraft:item.bottle.fill", SoundSource::Blocks, pos,
                      1.0f, 1.0f);
      world.gameEvent(GameEventId::FluidPickup, pos,
                      GameEventContext::of(ctx.sourceEntity));
      return true;
    }
    if (itemId == "minecraft:potion" && potionIsWaterOnly(held) && level < 3) {
      cauldronCreateFilledResult(world, pos, ctx, isOffHand,
                                 itemStack("minecraft:glass_bottle", 1), true);
      world.setBlock(
          pos, state.with("level", detail::intDigitView(level + 1)), 3);
      world.playSound("minecraft:item.bottle.empty", SoundSource::Blocks, pos,
                      1.0f, 1.0f);
      world.gameEvent(GameEventId::FluidPlace, pos,
                      GameEventContext::of(ctx.sourceEntity));
      return true;
    }
    if (itemHasTag(itemId, "minecraft:cauldron_can_remove_dye").value_or(false)) {
      if (!held.components || !held.components->dyedColor.has_value())
        return false;
      ItemStack washed = held;
      auto comp = std::make_shared<ItemComponentData>(*held.components);
      comp->dyedColor.reset();
      washed.components = comp->empty() ? nullptr : std::move(comp);
      if (!cauldronReplaceActiveHand(ctx, isOffHand, washed)) {
        if (!ctx.creative && ctx.consumeHeldItem)
          *ctx.consumeHeldItem = true;
        if (!ctx.giveItem || !ctx.giveItem(washed))
          world.spawnItem(pos, washed);
      }
      cauldronLowerFillLevel(world, pos, state);
      return true;
    }
    if (itemHasTag(itemId, "minecraft:banners").value_or(false)) {
      if (!held.components)
        return false;
      const auto it =
          held.components->extraComponents.find("minecraft:banner_patterns");
      if (it == held.components->extraComponents.end() || !it->second.isList() ||
          it->second.asList().empty()) {
        return false;
      }
      ItemStack cleaned = held;
      cleaned.count = 1;
      auto comp = std::make_shared<ItemComponentData>(*held.components);
      auto &layers =
          comp->extraComponents["minecraft:banner_patterns"].asList();
      layers.pop_back();
      if (layers.empty())
        comp->extraComponents.erase("minecraft:banner_patterns");
      cleaned.components = comp->empty() ? nullptr : std::move(comp);
      cauldronCreateFilledResult(world, pos, ctx, isOffHand, cleaned, false);
      cauldronLowerFillLevel(world, pos, state);
      return true;
    }
    if (itemId != "minecraft:shulker_box" &&
        itemHasTag(itemId, "minecraft:shulker_boxes").value_or(false)) {
      ItemStack cleaned = itemStack("minecraft:shulker_box", 1);
      cleaned.components = held.components;
      cauldronCreateFilledResult(world, pos, ctx, isOffHand, cleaned, false);
      cauldronLowerFillLevel(world, pos, state);
      return true;
    }
  }
  return false;
}

bool cauldronUseItemOn(World &world, Pos pos, const BlockState &state,
                       const BlockUseContext &ctx) {
  return cauldronUseItemOnImpl(world, pos, state, ctx, false);
}

bool dripCanDripThroughWorld(World &world, Pos pos, const BlockState &s) {
  if (s.isAir())
    return true;
  if (isSolidRenderState(s))
    return false;
  if (!fluidStateOf(s).isEmpty())
    return false;
  const VoxelShape shape = collisionShape(world, pos, s);
  for (const ShapeBox &b : shape) {
    if (b.x1 > 6.0 && b.x0 < 10.0 && b.y1 > 0.0 && b.y0 < 16.0 &&
        b.z1 > 6.0 && b.z0 < 10.0) {
      return false;
    }
  }
  return true;
}

bool dripCanDripState(const BlockState &s) {
  return s.is(Blocks::POINTED_DRIPSTONE) &&
         s.getView("vertical_direction") == "down" &&
         s.getView("thickness") == "tip" && s.getView("waterlogged") != "true";
}

void cauldronTick(World &world, Pos pos, const BlockState &state, Random &) {
  // Find stalactite tip within 1..10 blocks above cauldron.
  std::optional<Pos> tipPos;
  Pos cur = pos;
  for (int i = 1; i < 11; ++i) {
    cur = cur.relative(Direction::Up);
    if (!detail::isInsideWorldY(world, cur.y))
      return;
    const BlockState s = world.getBlock(cur);
    if (dripCanDripState(s)) {
      tipPos = cur;
      break;
    }
    if (!dripCanDripThroughWorld(world, cur, s))
      return;
  }
  if (!tipPos)
    return;

  // Walk up from tip along downward pointed_dripstone to find root block.
  std::optional<Pos> rootPos;
  Pos r = *tipPos;
  for (int i = 1; i < 11; ++i) {
    r = r.relative(Direction::Up);
    if (!detail::isInsideWorldY(world, r.y))
      return;
    const BlockState rs = world.getBlock(r);
    if (!rs.is(Blocks::POINTED_DRIPSTONE) ||
        rs.getView("vertical_direction") != "down") {
      rootPos = r;
      break;
    }
  }
  if (!rootPos)
    return;

  const Pos abovePos = rootPos->relative(Direction::Up);
  const BlockState aboveState = world.getBlock(abovePos);
  const FluidState aboveFs = fluidStateOf(aboveState);
  const Fluid &fluid =
      (aboveState.is(Blocks::MUD) && !world.dimension().waterEvaporates)
          ? Fluids::water()
          : aboveFs.getType();
  const bool canFill = fluid.is(Fluids::water()) ||
                       (fluid.is(Fluids::lava()) && state.is(Blocks::CAULDRON));
  if (canFill)
    detail::cauldronReceiveDrip(world, pos, fluid);
}

// ---- Wave 4: BubbleColumn, Water (26.1 LiquidBlock bubble check), Ice, Snow ----
bool bubbleColumnCanOccupyLocal(const BlockState &occupyState) {
  if (occupyState.is(Blocks::BUBBLE_COLUMN))
    return true;
  const FluidState fluid = fluidStateOf(occupyState);
  return fluidHasTag(fluid.getType(), FluidTag::Water) &&
         isLiquidBlock(occupyState) && fluid.isSource() &&
         fluid.getAmount() >= 8;
}

void bubbleColumnUpdateColumnLocal(World &world, Pos occupyAt) {
  const BlockState occupyState = world.getBlock(occupyAt);
  if (!bubbleColumnCanOccupyLocal(occupyState))
    return;
  const BlockState belowState = world.getBlock(occupyAt.relative(Direction::Down));
  BlockState columnState;
  if (belowState.is(Blocks::BUBBLE_COLUMN)) {
    columnState = belowState;
  } else if (world
                 .hasBlockTag(belowState,
                              "minecraft:enables_bubble_column_push_up")
                 .value_or(false)) {
    columnState = Blocks::BUBBLE_COLUMN.defaultState().with(PropertyKind::Drag,
                                                            std::uint8_t{0});
  } else if (world
                 .hasBlockTag(belowState,
                              "minecraft:enables_bubble_column_drag_down")
                 .value_or(false)) {
    columnState = Blocks::BUBBLE_COLUMN.defaultState().with(PropertyKind::Drag,
                                                            std::uint8_t{1});
  } else {
    columnState = occupyState.is(Blocks::BUBBLE_COLUMN)
                      ? Blocks::WATER.defaultState()
                      : occupyState;
  }
  world.setBlock(occupyAt, columnState, 2);
  Pos pos = occupyAt.relative(Direction::Up);
  while (bubbleColumnCanOccupyLocal(world.getBlock(pos))) {
    if (!world.setBlock(pos, columnState, 2))
      return;
    pos = pos.relative(Direction::Up);
  }
}

bool bubbleColumnCanSurvive(World &world, Pos pos, const BlockState &) {
  const BlockState below = world.getBlock(pos.relative(Direction::Down));
  return below.is(Blocks::BUBBLE_COLUMN) ||
         world.hasBlockTag(below, "minecraft:enables_bubble_column_push_up")
             .value_or(false) ||
         world.hasBlockTag(below, "minecraft:enables_bubble_column_drag_down")
             .value_or(false);
}

BlockState bubbleColumnUpdateShape(World &world, Pos pos, const BlockState &state,
                                   Direction direction, Pos,
                                   const BlockState &neighbor) {
  world.scheduleFluidTick(pos, FluidRef(Fluids::water()),
                          Fluids::water().tickDelay());
  if (!bubbleColumnCanSurvive(world, pos, state) ||
      direction == Direction::Down ||
      (direction == Direction::Up && !neighbor.is(Blocks::BUBBLE_COLUMN) &&
       bubbleColumnCanOccupyLocal(neighbor))) {
    world.scheduleTick(pos, Blocks::BUBBLE_COLUMN, 5);
  }
  return state;
}

bool waterShouldBubbleColumnOccupy(const BlockState &state) {
  const FluidState fs = fluidStateOf(state);
  return fluidHasTag(fs.getType(), FluidTag::Water) && fs.isSource() &&
         fs.isFull();
}

void waterTryScheduleBubbleColumn(World &world, Pos pos,
                                  const BlockState &stateBelow) {
  if (world.hasBlockTag(stateBelow, "minecraft:enables_bubble_column_drag_down")
          .value_or(false) ||
      world.hasBlockTag(stateBelow, "minecraft:enables_bubble_column_push_up")
          .value_or(false)) {
    world.scheduleTick(pos, Blocks::WATER, 20);
  }
}

void waterOnPlaceWithBubble(World &world, Pos pos, const BlockState &state,
                            const BlockState &, bool) {
  liquidOnPlace(world, pos, state);
  if (waterShouldBubbleColumnOccupy(state))
    waterTryScheduleBubbleColumn(world, pos,
                                 world.getBlock(pos.relative(Direction::Down)));
}

void waterNeighborChangedWithBubble(World &world, Pos pos,
                                    const BlockState &state, const BlockRef &,
                                    bool) {
  liquidNeighborChanged(world, pos, state);
  if (waterShouldBubbleColumnOccupy(state))
    waterTryScheduleBubbleColumn(world, pos,
                                 world.getBlock(pos.relative(Direction::Down)));
}

BlockState waterUpdateShapeWithBubble(World &world, Pos pos,
                                      const BlockState &state,
                                      Direction direction, Pos,
                                      const BlockState &neighbor) {
  liquidUpdateShape(world, pos, state, neighbor);
  if (direction == Direction::Down && waterShouldBubbleColumnOccupy(state))
    waterTryScheduleBubbleColumn(world, pos, neighbor);
  return state;
}

void waterTickWithBubble(World &world, Pos pos, const BlockState &state,
                         Random &) {
  if (waterShouldBubbleColumnOccupy(state))
    bubbleColumnUpdateColumnLocal(world, pos);
}

bool toolHasEnchantmentTag(const ItemStack &tool, std::string_view tag) {
  if (tool.empty() || !tool.components)
    return false;
  for (const auto &[id, lvl] : tool.components->enchantments) {
    if (lvl <= 0)
      continue;
    if (const auto *spec = findEnchantmentSpec(id);
        spec && enchantmentInTag(*spec, tag)) {
      return true;
    }
  }
  return false;
}

void icePlayerDestroy(World &world, Pos pos, const BlockState &,
                      const ItemStack &tool) {
  if (toolHasEnchantmentTag(tool, "#minecraft:prevents_ice_melting"))
    return;
  if (world.dimension().waterEvaporates) {
    world.removeBlock(pos, false);
    return;
  }
  const BlockState below = world.getBlock(pos.relative(Direction::Down));
  if (blocksMotion(below) || below.block().isLiquid())
    world.setBlock(pos, Blocks::WATER.defaultState(), 3);
}

bool collisionTopFaceIsFull(World &world, Pos pos, const BlockState &state) {
  // Matches Block.isFaceFull(state.getCollisionShape(level, pos), Direction.UP)
  // (SnowLayerBlock.java:84): tests the collision shape directly so leaves
  // (empty support shape, full-cube collision shape) support snow layers.
  const VoxelShape shape = collisionShape(world, pos, state);
  if (shape.empty())
    return false;
  if (shape.size() == 1) {
    const ShapeBox &b = shape.front();
    return b.y0 < 16.0 && b.y1 >= 16.0 && b.x0 <= 0.0 && b.z0 <= 0.0 &&
           b.x1 >= 16.0 && b.z1 >= 16.0;
  }
  struct FaceRect {
    double a, b, c, d;
  };
  std::vector<FaceRect> rects;
  rects.reserve(shape.size());
  for (const ShapeBox &b : shape) {
    if (b.y0 < 16.0 && b.y1 >= 16.0)
      rects.push_back({b.x0, b.z0, b.x1, b.z1});
  }
  if (rects.empty())
    return false;
  if (rects.size() == 1) {
    const FaceRect &r = rects.front();
    return r.a <= 0.0 && r.b <= 0.0 && r.c >= 16.0 && r.d >= 16.0;
  }
  std::vector<double> xs{0.0, 16.0};
  std::vector<double> zs{0.0, 16.0};
  for (const FaceRect &r : rects) {
    xs.push_back(std::clamp(r.a, 0.0, 16.0));
    xs.push_back(std::clamp(r.c, 0.0, 16.0));
    zs.push_back(std::clamp(r.b, 0.0, 16.0));
    zs.push_back(std::clamp(r.d, 0.0, 16.0));
  }
  std::sort(xs.begin(), xs.end());
  std::sort(zs.begin(), zs.end());
  for (std::size_t i = 1; i < xs.size(); ++i) {
    for (std::size_t j = 1; j < zs.size(); ++j) {
      if (xs[i] == xs[i - 1] || zs[j] == zs[j - 1])
        continue;
      const double x = (xs[i] + xs[i - 1]) * 0.5;
      const double z = (zs[j] + zs[j - 1]) * 0.5;
      bool hit = false;
      for (const FaceRect &r : rects) {
        if (x >= r.a && x <= r.c && z >= r.b && z <= r.d) {
          hit = true;
          break;
        }
      }
      if (!hit)
        return false;
    }
  }
  return true;
}

bool snowCanSurvive(World &world, Pos pos, const BlockState &) {
  const Pos belowPos = pos.relative(Direction::Down);
  const BlockState below = world.getBlock(belowPos);
  if (world.hasBlockTag(below, "minecraft:cannot_support_snow_layer")
          .value_or(false)) {
    return false;
  }
  if (world.hasBlockTag(below, "minecraft:support_override_snow_layer")
          .value_or(false)) {
    return true;
  }
  if (below.is(Blocks::SNOW) &&
      propertyValue(below, PropertyKind::Layers, 1) == 8) {
    return true;
  }
  return collisionTopFaceIsFull(world, belowPos, below);
}

BlockState snowUpdateShape(World &world, Pos pos, const BlockState &state,
                           Direction, Pos, const BlockState &) {
  return snowCanSurvive(world, pos, state) ? state : airState();
}

bool snowCanBeReplaced(const BlockState &state, const BlockPlaceContext &ctx) {
  const int layers = static_cast<int>(propertyValue(state, PropertyKind::Layers, 1));
  if (!ctx.heldItem || ctx.heldItem->id() != "minecraft:snow" || layers >= 8)
    return layers == 1;
  return ctx.replacingClickedOnBlock ? (ctx.clickedFace == Direction::Up) : true;
}

std::optional<BlockState>
snowGetStateForPlacement(World &world, const Block &block,
                         const BlockPlaceContext &ctx) {
  const BlockState existing = world.getBlock(ctx.targetPos);
  if (existing.is(Blocks::SNOW)) {
    const int layers =
        static_cast<int>(propertyValue(existing, PropertyKind::Layers, 1));
    return existing.with("layers",
                         detail::intDigitView(std::min(8, layers + 1)));
  }
  return block.defaultState();
}

// ---- Wave 4: Dripleaves & PointedDripstone ----
void bigDripleafResetTilt(World &world, Pos pos, const BlockState &state) {
  const int previousTilt =
      static_cast<int>(propertyValue(state, PropertyKind::Tilt, 0));
  world.setBlock(pos, state.with(PropertyKind::Tilt, std::uint8_t{0}), 2);
  if (previousTilt != 0) {
    world.gameEvent(GameEventId::BlockChange, pos);
    const float pitch = 0.8f + world.random.nextFloat() * 0.4f;
    world.playSound("minecraft:block.big_dripleaf.tilt_up", SoundSource::Blocks,
                    pos, 1.0f, pitch);
  }
}

bool bigDripleafCanSurvive(World &world, Pos pos, const BlockState &) {
  const BlockState below = world.getBlock(pos.relative(Direction::Down));
  return below.is(Blocks::BIG_DRIPLEAF) ||
         below.is(Blocks::BIG_DRIPLEAF_STEM) ||
         world.hasBlockTag(below, "minecraft:supports_big_dripleaf")
             .value_or(false);
}

std::optional<BlockState>
bigDripleafGetStateForPlacement(World &world, const Block &block,
                                const BlockPlaceContext &ctx) {
  const BlockState below = world.getBlock(ctx.targetPos.relative(Direction::Down));
  const FluidState fs = fluidStateOf(world.getBlock(ctx.targetPos));
  const bool belowDripleaf =
      below.is(Blocks::BIG_DRIPLEAF) || below.is(Blocks::BIG_DRIPLEAF_STEM);
  const Direction facing =
      belowDripleaf ? directionOf(below) : opposite(ctx.horizontalFacing);
  return block.defaultState()
      .with("waterlogged", fs.isSourceOfType(Fluids::water()) ? "true" : "false")
      .with("facing", directionName(facing));
}

BlockState bigDripleafUpdateShape(World &world, Pos pos, const BlockState &state,
                                  Direction direction, Pos,
                                  const BlockState &neighbor) {
  if (direction == Direction::Down && !bigDripleafCanSurvive(world, pos, state))
    return airState();
  if (waterloggedOf(state))
    world.scheduleFluidTick(pos, FluidRef(Fluids::water()),
                            Fluids::water().tickDelay());
  if (direction == Direction::Up && neighbor.is(Blocks::BIG_DRIPLEAF)) {
    return Blocks::BIG_DRIPLEAF_STEM.defaultState()
        .with("waterlogged", waterloggedOf(state) ? "true" : "false")
        .with("facing", state.getView("facing"));
  }
  return state;
}

void bigDripleafNeighborChanged(World &world, Pos pos, const BlockState &state,
                                const BlockRef &, bool) {
  if (world.hasNeighborSignal(pos))
    bigDripleafResetTilt(world, pos, state);
}

bool bigDripleafStemCanSurviveLocal(World &world, Pos pos, const BlockState &) {
  const BlockState below = world.getBlock(pos.relative(Direction::Down));
  const BlockState above = world.getBlock(pos.relative(Direction::Up));
  const bool belowOk =
      below.is(Blocks::BIG_DRIPLEAF_STEM) ||
      world.hasBlockTag(below, "minecraft:supports_big_dripleaf")
          .value_or(false);
  const bool aboveOk =
      above.is(Blocks::BIG_DRIPLEAF_STEM) || above.is(Blocks::BIG_DRIPLEAF);
  return belowOk && aboveOk;
}

BlockState bigDripleafStemUpdateShape(World &world, Pos pos,
                                      const BlockState &state,
                                      Direction direction, Pos,
                                      const BlockState &) {
  if ((direction == Direction::Down || direction == Direction::Up) &&
      !bigDripleafStemCanSurviveLocal(world, pos, state)) {
    world.scheduleTick(pos, state.block(), 1);
  }
  if (waterloggedOf(state))
    world.scheduleFluidTick(pos, FluidRef(Fluids::water()),
                            Fluids::water().tickDelay());
  return state;
}

bool smallDripleafCanSurvive(World &world, Pos pos, const BlockState &state) {
  if (state.getView("half") == "upper") {
    const BlockState below = world.getBlock(pos.relative(Direction::Down));
    return below.is(Blocks::SMALL_DRIPLEAF) &&
           below.getView("half") == "lower";
  }
  const BlockState below = world.getBlock(pos.relative(Direction::Down));
  if (world.hasBlockTag(below, "minecraft:supports_small_dripleaf")
          .value_or(false)) {
    return true;
  }
  const FluidState atPos = fluidStateOf(world.getBlock(pos));
  return atPos.isSourceOfType(Fluids::water()) &&
         world.hasTag(below, BlockTag::SupportsVegetation);
}

std::optional<BlockState>
smallDripleafGetStateForPlacement(World &world, const Block &block,
                                  const BlockPlaceContext &ctx) {
  if (ctx.targetPos.y >= world.maxY() - 1)
    return std::nullopt;
  const Pos abovePos = ctx.targetPos.relative(Direction::Up);
  const BlockState aboveState = world.getBlock(abovePos);
  BlockPlaceContext aboveCtx = ctx;
  aboveCtx.clickedPos = abovePos;
  aboveCtx.targetPos = abovePos;
  aboveCtx.replacingClickedOnBlock = false;
  if (!aboveState.isAir() &&
      !aboveState.block().canBeReplaced(aboveState, aboveCtx)) {
    return std::nullopt;
  }
  const FluidState fs = fluidStateOf(world.getBlock(ctx.targetPos));
  const bool isWater = fluidHasTag(fs.getType(), FluidTag::Water);
  return block.defaultState()
      .with("half", "lower")
      .with("waterlogged", isWater ? "true" : "false")
      .with("facing", directionName(opposite(ctx.horizontalFacing)));
}

void smallDripleafSetPlacedBy(World &world, Pos pos, const BlockState &state) {
  const Pos abovePos = pos.relative(Direction::Up);
  const FluidState aboveFluid = fluidStateOf(world.getBlock(abovePos));
  const bool aboveIsWater = fluidHasTag(aboveFluid.getType(), FluidTag::Water);
  world.setBlock(
      abovePos,
      Blocks::SMALL_DRIPLEAF.defaultState()
          .with("half", "upper")
          .with("waterlogged", aboveIsWater ? "true" : "false")
          .with("facing", state.getView("facing")),
      3);
}

BlockState smallDripleafUpdateShape(World &world, Pos pos,
                                    const BlockState &state, Direction direction,
                                    Pos, const BlockState &neighbor) {
  if (waterloggedOf(state))
    world.scheduleFluidTick(pos, FluidRef(Fluids::water()),
                            Fluids::water().tickDelay());
  const bool isLower = state.getView("half") == "lower";
  if ((direction == Direction::Up && isLower) ||
      (direction == Direction::Down && !isLower)) {
    if (!neighbor.is(Blocks::SMALL_DRIPLEAF) ||
        neighbor.getView("half") == state.getView("half")) {
      return airState();
    }
  }
  if (isLower && direction == Direction::Down &&
      !smallDripleafCanSurvive(world, pos, state)) {
    return airState();
  }
  return state;
}

void smallDripleafPlayerWillDestroy(World &world, Pos pos,
                                    const BlockState &state, bool creative,
                                    const ItemStack &tool) {
  if (!creative) {
    BlockLootOptions opts;
    opts.tool = &tool;
    world.dropBlockLoot(pos, state, opts);
    return;
  }
  if (state.getView("half") != "upper")
    return;
  const Pos bottomPos = pos.relative(Direction::Down);
  const BlockState bottomState = world.getBlock(bottomPos);
  if (bottomState.is(Blocks::SMALL_DRIPLEAF) &&
      bottomState.getView("half") == "lower") {
    const BlockState replacement =
        fluidStateOf(bottomState).isSourceOfType(Fluids::water())
            ? Blocks::WATER.defaultState()
            : airState();
    world.setBlock(bottomPos, replacement, 35);
    world.levelEventBlockState(LevelEvents::PARTICLES_DESTROY_BLOCK, bottomPos,
                               bottomState);
  }
}

bool isPointedDripstoneWithDir(const BlockState &state, Direction dir) {
  return state.is(Blocks::POINTED_DRIPSTONE) &&
         state.getView("vertical_direction") == directionName(dir);
}

bool isValidPointedDripstonePlacement(World &world, Pos pos,
                                      Direction tipDirection) {
  const Pos behindPos = pos.relative(opposite(tipDirection));
  const BlockState behindState = world.getBlock(behindPos);
  return faceSturdy(world, behindPos, behindState, tipDirection) ||
         isPointedDripstoneWithDir(behindState, tipDirection);
}

std::optional<Direction> calculateDripstoneTipDirection(World &world, Pos pos,
                                                        Direction defaultDir) {
  if (isValidPointedDripstonePlacement(world, pos, defaultDir))
    return defaultDir;
  if (isValidPointedDripstonePlacement(world, pos, opposite(defaultDir)))
    return opposite(defaultDir);
  return std::nullopt;
}

std::string_view calculateDripstoneThickness(World &world, Pos pos,
                                             Direction tipDir,
                                             bool mergeOpposingTips) {
  const Direction baseDir = opposite(tipDir);
  const BlockState inFront = world.getBlock(pos.relative(tipDir));
  if (isPointedDripstoneWithDir(inFront, baseDir)) {
    return (!mergeOpposingTips && inFront.getView("thickness") != "tip_merge")
               ? "tip"
               : "tip_merge";
  }
  if (!isPointedDripstoneWithDir(inFront, tipDir))
    return "tip";
  const std::string_view frontThick = inFront.getView("thickness");
  if (frontThick == "tip" || frontThick == "tip_merge")
    return "frustum";
  const BlockState behind = world.getBlock(pos.relative(baseDir));
  return !isPointedDripstoneWithDir(behind, tipDir) ? "base" : "middle";
}

bool pointedDripstoneCanSurvive(World &world, Pos pos, const BlockState &state) {
  const Direction tipDir = state.getView("vertical_direction") == "down"
                               ? Direction::Down
                               : Direction::Up;
  return isValidPointedDripstonePlacement(world, pos, tipDir);
}

std::optional<BlockState>
pointedDripstoneGetStateForPlacement(World &world, const Block &block,
                                      const BlockPlaceContext &ctx) {
  Direction nearestVertical = Direction::Down;
  for (Direction d : lookingDirections(ctx.playerYaw, ctx.playerPitch)) {
    if (d == Direction::Up || d == Direction::Down) {
      nearestVertical = d;
      break;
    }
  }
  const auto tipDir = calculateDripstoneTipDirection(
      world, ctx.targetPos, opposite(nearestVertical));
  if (!tipDir)
    return std::nullopt;
  const bool mergeOpposingTips = !ctx.sneaking;
  const std::string_view thickness = calculateDripstoneThickness(
      world, ctx.targetPos, *tipDir, mergeOpposingTips);
  const bool wl =
      fluidStateOf(world.getBlock(ctx.targetPos)).isSourceOfType(Fluids::water());
  return block.defaultState()
      .with("vertical_direction", directionName(*tipDir))
      .with("thickness", thickness)
      .with("waterlogged", wl ? "true" : "false");
}

BlockState pointedDripstoneUpdateShape(World &world, Pos pos,
                                       const BlockState &state,
                                       Direction direction, Pos,
                                       const BlockState &) {
  if (waterloggedOf(state))
    world.scheduleFluidTick(pos, FluidRef(Fluids::water()),
                            Fluids::water().tickDelay());
  if (direction != Direction::Up && direction != Direction::Down)
    return state;
  const Direction tipDir = state.getView("vertical_direction") == "down"
                               ? Direction::Down
                               : Direction::Up;
  if (tipDir == Direction::Down && world.hasScheduledTick(pos, state.block()))
    return state;
  if (direction == opposite(tipDir) &&
      !isValidPointedDripstonePlacement(world, pos, tipDir)) {
    world.scheduleTick(pos, state.block(), tipDir == Direction::Down ? 2 : 1);
    return state;
  }
  const bool mergeOpposing = state.getView("thickness") == "tip_merge";
  const std::string_view nextThick =
      calculateDripstoneThickness(world, pos, tipDir, mergeOpposing);
  return state.with("thickness", nextThick);
}

void pointedDripstoneTick(World &world, Pos pos, const BlockState &state,
                          Random &) {
  if (state.getView("vertical_direction") == "up" &&
      !isValidPointedDripstonePlacement(world, pos, Direction::Up)) {
    detail::destroyBlockWithFluidFallback(world, pos, true);
    return;
  }
  Pos fallPos = pos;
  BlockState fallState = state;
  while (isPointedDripstoneWithDir(fallState, Direction::Down)) {
    auto *falling = FallingBlockEntity::fall(world, fallPos, fallState);
    const std::string_view thick = fallState.getView("thickness");
    if (thick == "tip" || thick == "tip_merge") {
      const int size = std::max(1 + pos.y - fallPos.y, 6);
      if (falling)
        falling->setHurtsEntities(1.0f * static_cast<float>(size), 40);
      break;
    }
    fallPos = fallPos.relative(Direction::Down);
    fallState = world.getBlock(fallPos);
  }
}

// ---- Wave 4: EndPortalFrame, RespawnAnchor, DragonEgg, Misc Special ----
Pos dirStep(Direction d) noexcept {
  switch (d) {
  case Direction::Down:
    return {0, -1, 0};
  case Direction::Up:
    return {0, 1, 0};
  case Direction::North:
    return {0, 0, -1};
  case Direction::South:
    return {0, 0, 1};
  case Direction::West:
    return {-1, 0, 0};
  case Direction::East:
    return {1, 0, 0};
  }
  return {0, 0, 0};
}

Pos crossVec(Pos a, Pos b) noexcept {
  return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z,
          a.x * b.y - a.y * b.x};
}

bool endPortalPatternMatchesAt(const World &world, Pos origin,
                               Direction forwards, Direction up) {
  static constexpr std::array<std::string_view, 5> kAisle = {
      "?vvv?", ">\?\?\?<", ">\?\?\?<", ">\?\?\?<", "?^^^?"};
  const Pos upVec = dirStep(up);
  const Pos rightVec = crossVec(dirStep(forwards), upVec);
  for (int down = 0; down < 5; ++down) {
    for (int right = 0; right < 5; ++right) {
      const char ch = kAisle[static_cast<std::size_t>(down)]
                            [static_cast<std::size_t>(right)];
      if (ch == '?')
        continue;
      const Pos p{
          origin.x + upVec.x * (-down) + rightVec.x * right,
          origin.y + upVec.y * (-down) + rightVec.y * right,
          origin.z + upVec.z * (-down) + rightVec.z * right,
      };
      const BlockState s = world.getBlock(p);
      if (!s.is(Blocks::END_PORTAL_FRAME) || s.getView("eye") != "true")
        return false;
      std::string_view expectedFacing = "north";
      if (ch == '^')
        expectedFacing = "south";
      else if (ch == '>')
        expectedFacing = "west";
      else if (ch == '<')
        expectedFacing = "east";
      if (s.getView("facing") != expectedFacing)
        return false;
    }
  }
  return true;
}

std::optional<Pos> findEndPortalFrontTopLeft(const World &world, Pos origin) {
  for (int dx = 0; dx < 5; ++dx) {
    for (int dy = 0; dy < 5; ++dy) {
      for (int dz = 0; dz < 5; ++dz) {
        const Pos testPos{origin.x + dx, origin.y + dy, origin.z + dz};
        for (Direction forwards : detail::kAllDirections) {
          for (Direction up : detail::kAllDirections) {
            if (up == forwards || up == opposite(forwards))
              continue;
            if (endPortalPatternMatchesAt(world, testPos, forwards, up))
              return testPos;
          }
        }
      }
    }
  }
  return std::nullopt;
}

void subtractShapeBox(std::vector<ShapeBox> &boxes, const ShapeBox &cut) {
  constexpr double kEps = 1.0e-7;
  std::vector<ShapeBox> next;
  next.reserve(boxes.size());
  for (ShapeBox a : boxes) {
    if (a.x1 <= cut.x0 + kEps || a.x0 >= cut.x1 - kEps ||
        a.y1 <= cut.y0 + kEps || a.y0 >= cut.y1 - kEps ||
        a.z1 <= cut.z0 + kEps || a.z0 >= cut.z1 - kEps) {
      next.push_back(a);
      continue;
    }
    if (a.x0 < cut.x0 - kEps) {
      next.push_back({a.x0, a.y0, a.z0, cut.x0, a.y1, a.z1});
      a.x0 = cut.x0;
    }
    if (a.x1 > cut.x1 + kEps) {
      next.push_back({cut.x1, a.y0, a.z0, a.x1, a.y1, a.z1});
      a.x1 = cut.x1;
    }
    if (a.y0 < cut.y0 - kEps) {
      next.push_back({a.x0, a.y0, a.z0, a.x1, cut.y0, a.z1});
      a.y0 = cut.y0;
    }
    if (a.y1 > cut.y1 + kEps) {
      next.push_back({a.x0, cut.y1, a.z0, a.x1, a.y1, a.z1});
      a.y1 = cut.y1;
    }
    if (a.z0 < cut.z0 - kEps) {
      next.push_back({a.x0, a.y0, a.z0, a.x1, a.y1, cut.z0});
      a.z0 = cut.z0;
    }
    if (a.z1 > cut.z1 + kEps) {
      next.push_back({a.x0, a.y0, cut.z1, a.x1, a.y1, a.z1});
    }
  }
  boxes = std::move(next);
}

// Matches Block.pushEntitiesUp (Block.java:153-165):
// computes offsetShape = (newShape \ oldShape) moved to pos, then displaces
// colliding non-spectator entities upward by 1.0 + collideY(bb.move(0,1,0), -1.0).
void pushEntitiesUp(const BlockState &oldState, const BlockState &newState,
                    World &world, Pos pos) {
  const VoxelShape oldShape = collisionShape(world, pos, oldState);
  const VoxelShape newShape = collisionShape(world, pos, newState);
  if (newShape.empty())
    return;

  std::vector<ShapeBox> diff(newShape.begin(), newShape.end());
  for (const ShapeBox &cut : oldShape)
    subtractShapeBox(diff, cut);
  if (diff.empty())
    return;

  std::vector<Aabb> offsetBoxes;
  offsetBoxes.reserve(diff.size());
  Aabb bounds{};
  bool first = true;
  for (const ShapeBox &b : diff) {
    const Aabb wb{static_cast<double>(pos.x) + b.x0 / 16.0,
                  static_cast<double>(pos.y) + b.y0 / 16.0,
                  static_cast<double>(pos.z) + b.z0 / 16.0,
                  static_cast<double>(pos.x) + b.x1 / 16.0,
                  static_cast<double>(pos.y) + b.y1 / 16.0,
                  static_cast<double>(pos.z) + b.z1 / 16.0};
    offsetBoxes.push_back(wb);
    if (first) {
      bounds = wb;
      first = false;
    } else {
      bounds.minX = std::min(bounds.minX, wb.minX);
      bounds.minY = std::min(bounds.minY, wb.minY);
      bounds.minZ = std::min(bounds.minZ, wb.minZ);
      bounds.maxX = std::max(bounds.maxX, wb.maxX);
      bounds.maxY = std::max(bounds.maxY, wb.maxY);
      bounds.maxZ = std::max(bounds.maxZ, wb.maxZ);
    }
  }

  constexpr double kEps = 1.0e-7;
  for (Entity *entity : world.entitiesIn(bounds)) {
    if (!entity || entity->isRemoved() || entity->isSpectator())
      continue;
    const Aabb entityBox = entity->boundingBox();
    if (!entityBox.intersects(bounds))
      continue;
    const Aabb moving = entityBox.move(0.0, 1.0, 0.0);
    double offset = -1.0;
    for (const Aabb &box : offsetBoxes) {
      if (moving.maxX - kEps > box.minX && moving.minX + kEps < box.maxX &&
          moving.maxZ - kEps > box.minZ && moving.minZ + kEps < box.maxZ &&
          box.maxY <= moving.minY + kEps) {
        const double newDist = box.maxY - moving.minY;
        if (newDist <= kEps)
          offset = std::max(offset, newDist);
      }
    }
    const double dy = 1.0 + offset;
    if (dy != 0.0) {
      const Vec3 prev = entity->position;
      entity->setPos(prev.x, prev.y + dy, prev.z);
      world.synchronizeEntityAfterMove(*entity, prev);
      // TODO(S3B-P1-6): Dispatch a relative teleport packet for ServerPlayer
      // (`ServerPlayer.teleportRelative`) once a player-teleport observer is
      // wired in `tuff_core` (`Block.pushEntitiesUp` / `ServerPlayer.java:1666`).
    }
  }
}

bool endPortalFrameUseItemOn(World &world, Pos pos, const BlockState &state,
                             const BlockUseContext &ctx) {
  if (!ctx.heldItem || ctx.heldItem->id() != "minecraft:ender_eye")
    return false;
  if (state.getView("eye") == "true")
    return false;
  const BlockState newState = state.with("eye", "true");
  pushEntitiesUp(state, newState, world, pos);
  world.setBlock(pos, newState, 2);
  world.updateNeighbourForOutputSignal(pos, Blocks::END_PORTAL_FRAME);
  if (ctx.consumeHeldItem)
    *ctx.consumeHeldItem = true;
  world.levelEvent(LevelEvents::END_PORTAL_FRAME_FILL, pos, 0);
  if (const auto frontTopLeft = findEndPortalFrontTopLeft(world, pos)) {
    const Pos base{frontTopLeft->x - 3, frontTopLeft->y, frontTopLeft->z - 3};
    for (int x = 0; x < 3; ++x) {
      for (int z = 0; z < 3; ++z) {
        const Pos portalPos{base.x + x, base.y, base.z + z};
        detail::destroyBlockWithFluidFallback(world, portalPos, true);
        world.setBlock(portalPos, Blocks::END_PORTAL.defaultState(), 2);
      }
    }
    world.levelEvent(LevelEvents::SOUND_END_PORTAL_SPAWN,
                     {base.x + 1, base.y, base.z + 1}, 0);
  }
  return true;
}

bool respawnAnchorUseItemOn(World &world, Pos pos, const BlockState &state,
                            const BlockUseContext &ctx) {
  if (!ctx.heldItem || ctx.heldItem->id() != "minecraft:glowstone")
    return false;
  const int charges =
      static_cast<int>(propertyValue(state, PropertyKind::Charges, 0));
  if (charges >= 4)
    return false;
  const BlockState next = state.with("charges", detail::intDigitView(charges + 1));
  world.setBlock(pos, next, 3);
  world.gameEvent(GameEventId::BlockChange, pos,
                  GameEventContext::of(ctx.sourceEntity, next));
  world.playSound("minecraft:block.respawn_anchor.charge", SoundSource::Blocks,
                  pos, 1.0f, 1.0f);
  if (ctx.consumeHeldItem)
    *ctx.consumeHeldItem = true;
  return true;
}

bool respawnAnchorCanSetSpawn(const World &world) noexcept {
  // TODO(S3B-P1-14): Sample position-dependent biome/timeline overrides of
  // `EnvironmentAttributes.RESPAWN_ANCHOR_WORKS` at the anchor position once
  // `EnvironmentAttributeSystem` is implemented, using the dimension boolean
  // as the base layer (`RespawnAnchorBlock.java:100-119,173-175`).
  return world.dimension().respawnAnchorWorks;
}

bool isWaterThatWouldFlow(const World &world, Pos pos) {
  const FluidState fluid = fluidStateOf(world.getBlock(pos));
  if (!fluidHasTag(fluid.getType(), FluidTag::Water))
    return false;
  if (fluid.isSource())
    return true;
  if (fluid.getAmount() < 2)
    return false;
  const FluidState below =
      fluidStateOf(world.getBlock(pos.relative(Direction::Down)));
  return !fluidHasTag(below.getType(), FluidTag::Water);
}

bool respawnAnchorUseWithoutItem(World &world, Pos pos, const BlockState &state,
                                 const BlockUseContext &ctx) {
  const int charges =
      static_cast<int>(propertyValue(state, PropertyKind::Charges, 0));
  if (charges == 0)
    return false;
  if (!respawnAnchorCanSetSpawn(world)) {
    world.removeBlock(pos, false);
    bool anyWaterNeighbors = false;
    for (Direction dir : detail::kHorizontalDirections) {
      if (isWaterThatWouldFlow(world, pos.relative(dir))) {
        anyWaterNeighbors = true;
        break;
      }
    }
    const bool inWater =
        anyWaterNeighbors ||
        fluidHasTag(fluidStateOf(world.getBlock(pos.relative(Direction::Up)))
                        .getType(),
                    FluidTag::Water);
    struct AnchorExplosionContext {
      Pos anchorPos;
      bool inWater = false;
    } calcCtx{pos, inWater};
    ExplosionDamageCalculator damageCalculator{};
    damageCalculator.userData = &calcCtx;
    damageCalculator.getBlockExplosionResistance =
        [](void *userData, const World &, Pos testPos, const BlockState &,
           const FluidState &,
           std::optional<float> defaultResistance) -> std::optional<float> {
      const auto *c = static_cast<const AnchorExplosionContext *>(userData);
      if (c->inWater && testPos == c->anchorPos)
        return static_cast<float>(Blocks::WATER.metadata().explosionResistance);
      return defaultResistance;
    };
    const Vec3 boomPos{pos.x + 0.5, pos.y + 0.5, pos.z + 0.5};
    const DamageSource src =
        DamageSource::fromKind(DamageKind::Explosion, nullptr, nullptr, boomPos);
    world.explode(nullptr, boomPos, 5.0f, true, &src,
                  ExplosionInteraction::Block, &damageCalculator);
    return true;
  }
  if (auto *player = dynamic_cast<ServerPlayer *>(ctx.sourceEntity)) {
    const std::string &dimId = world.dimensionId();
    if (!player->respawnPos || *player->respawnPos != pos ||
        player->respawnDimensionId != dimId) {
      // Matches 26.1 RespawnAnchorBlock.useWithoutItem (RespawnAnchorBlock.java:111):
      // sets yaw = 0.0f, pitch = 0.0f, forced = false (never retains prior pitch).
      player->respawnPos = pos;
      player->respawnDimensionId = dimId;
      player->respawnYaw = 0.0f;
      player->respawnPitch = 0.0f;
      player->respawnForced = false;
      world.playSound("minecraft:block.respawn_anchor.set_spawn",
                      SoundSource::Blocks, pos, 1.0f, 1.0f);
      return true;
    }
  }
  return true;
}

void dragonEggOnPlace(World &world, Pos pos, const BlockState &state,
                      const BlockState &oldState, bool) {
  if (!oldState.sameBlock(state))
    world.scheduleTick(pos, state.block(), 5);
}

BlockState dragonEggUpdateShape(World &world, Pos pos, const BlockState &state,
                                Direction, Pos, const BlockState &) {
  world.scheduleTick(pos, state.block(), 5);
  return state;
}

bool dragonEggUseWithoutItem(World &world, Pos pos, const BlockState &state,
                             const BlockUseContext &) {
  const WorldBorder &border = world.worldBorder();
  for (int i = 0; i < 1000; ++i) {
    const int dx = world.random.nextInt(16) - world.random.nextInt(16);
    const int dy = world.random.nextInt(8) - world.random.nextInt(8);
    const int dz = world.random.nextInt(16) - world.random.nextInt(16);
    const Pos testPos{pos.x + dx, pos.y + dy, pos.z + dz};
    if (detail::isInsideWorldY(world, testPos.y) &&
        detail::isInsideWorldY(world, testPos.y - 1) &&
        world.getBlock(testPos).isAir() &&
        !world.getBlock(testPos.relative(Direction::Down)).isAir() &&
        border.isWithinBounds(testPos)) {
      world.setBlock(testPos, state, 2);
      world.removeBlock(pos, false);
      return true;
    }
  }
  return true;
}

void dragonEggAttack(World &world, Pos pos, const BlockState &state,
                     const BlockUseContext &ctx) {
  static_cast<void>(dragonEggUseWithoutItem(world, pos, state, ctx));
}

bool redstoneOreUseItemOn(World &world, Pos pos, const BlockState &state,
                          const BlockUseContext &ctx) {
  if (state.getView("lit") != "true")
    world.setBlock(pos, state.with("lit", "true"), 3);

  if (ctx.heldItem && !ctx.heldItem->empty()) {
    const Item *item = ctx.heldItem->item();
    if (item && item->behavior() == ItemBehaviorKind::Block &&
        !item->primaryBlockName().empty()) {
      if (const Block *placeBlock = findBlockByName(item->primaryBlockName())) {
        const Pos targetPos = pos.relative(ctx.clickedFace);
        if (world.isLoaded(targetPos)) {
          const BlockState existing = world.getBlock(targetPos);
          BlockPlaceContext placeCtx;
          placeCtx.clickedPos = pos;
          placeCtx.targetPos = targetPos;
          placeCtx.clickedFace = ctx.clickedFace;
          placeCtx.horizontalFacing = ctx.playerHorizontalFacing;
          placeCtx.playerYaw = ctx.playerYaw;
          placeCtx.playerPitch = ctx.playerPitch;
          placeCtx.hitX = ctx.hitX;
          placeCtx.hitY = ctx.hitY;
          placeCtx.hitZ = ctx.hitZ;
          placeCtx.sneaking = ctx.sneaking;
          placeCtx.replacingClickedOnBlock = false;
          placeCtx.heldItem = ctx.heldItem;
          placeCtx.sourceEntity = ctx.sourceEntity;
          if (existing.isAir() ||
              existing.block().canBeReplaced(existing, placeCtx)) {
            if (auto placed = placeBlock->getStateForPlacement(world, placeCtx);
                placed && placeBlock->canSurvive(world, targetPos, *placed)) {
              return false;
            }
          }
        }
      }
    }
  }
  return true;
}

void redstoneOreAttack(World &world, Pos pos, const BlockState &state,
                       const BlockUseContext &) {
  static_cast<void>(
      redstoneOreUseItemOn(world, pos, state, BlockUseContext{}));
}

void tripWirePlayerWillDestroy(World &world, Pos pos, const BlockState &state,
                                 bool, const ItemStack &tool) {
  if (!tool.empty() && tool.is("minecraft:shears")) {
    world.setBlock(pos, state.with(PropertyKind::Disarmed, std::uint8_t{1}),
                   260);
    world.gameEvent(GameEventId::Shear, pos);
  }
}

int scaffoldingComputeDistance(World &world, Pos pos) {
  const Pos belowPos = pos.relative(Direction::Down);
  const BlockState belowState = world.getBlock(belowPos);
  int distance = 7;
  if (belowState.is(Blocks::SCAFFOLDING)) {
    distance =
        static_cast<int>(propertyValue(belowState, PropertyKind::Distance, 7));
  } else if (faceSturdy(world, belowPos, belowState, Direction::Up)) {
    return 0;
  }
  for (Direction d : detail::kHorizontalDirections) {
    const BlockState relativeState = world.getBlock(pos.relative(d));
    if (!relativeState.is(Blocks::SCAFFOLDING))
      continue;
    const int neighborDist = static_cast<int>(
        propertyValue(relativeState, PropertyKind::Distance, 7));
    distance = std::min(distance, neighborDist + 1);
    if (distance == 1)
      break;
  }
  return distance;
}

bool scaffoldingCanBeReplaced(const BlockState &, const BlockPlaceContext &ctx) {
  return ctx.heldItem && ctx.heldItem->id() == "minecraft:scaffolding";
}

std::optional<BlockState>
scaffoldingGetStateForPlacement(World &world, const Block &block,
                                const BlockPlaceContext &ctx) {
  const int distance = scaffoldingComputeDistance(world, ctx.targetPos);
  const bool wl =
      fluidStateOf(world.getBlock(ctx.targetPos)).isSourceOfType(Fluids::water());
  const bool bottom =
      distance > 0 &&
      !world.getBlock(ctx.targetPos.relative(Direction::Down))
           .is(Blocks::SCAFFOLDING);
  return block.defaultState()
      .with("waterlogged", wl ? "true" : "false")
      .with("distance", detail::intDigitView(distance))
      .with("bottom", bottom ? "true" : "false");
}

void scaffoldingOnPlace(World &world, Pos pos, const BlockState &state,
                        const BlockState &, bool) {
  world.scheduleTick(pos, state.block(), 1);
}

BlockState scaffoldingUpdateShape(World &world, Pos pos, const BlockState &state,
                                  Direction, Pos, const BlockState &) {
  if (waterloggedOf(state))
    world.scheduleFluidTick(pos, FluidRef(Fluids::water()),
                            Fluids::water().tickDelay());
  world.scheduleTick(pos, state.block(), 1);
  return state;
}

bool scaffoldingCanSurvive(World &world, Pos pos, const BlockState &) {
  return scaffoldingComputeDistance(world, pos) < 7;
}

bool lightUseWithoutItem(World &world, Pos pos, const BlockState &state,
                         const BlockUseContext &ctx) {
  if (ctx.creative && ctx.permissionLevel >= 2) {
    const int level =
        static_cast<int>(propertyValue(state, PropertyKind::Level, 15));
    const int nextLevel = (level + 1) % 16;
    world.setBlock(pos, state.with("level", detail::intDigitView(nextLevel)), 2);
    return true;
  }
  return true;
}

std::optional<BlockState>
endRodGetStateForPlacement(World &world, const Block &block,
                           const BlockPlaceContext &ctx) {
  const Direction face = ctx.clickedFace;
  const BlockState behind =
      world.getBlock(ctx.targetPos.relative(opposite(face)));
  const Direction placedFacing =
      (behind.is(Blocks::END_ROD) && directionOf(behind) == face)
          ? opposite(face)
          : face;
  return block.defaultState().with("facing", directionName(placedFacing));
}

std::optional<BlockState>
infestedDeepslateGetStateForPlacement(World &, const Block &block,
                                      const BlockPlaceContext &ctx) {
  const char *axis =
      (ctx.clickedFace == Direction::Up || ctx.clickedFace == Direction::Down)
          ? "y"
          : (ctx.clickedFace == Direction::East ||
             ctx.clickedFace == Direction::West)
                ? "x"
                : "z";
  return block.defaultState().with("axis", axis);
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
         beh.updateShape = &comparatorUpdateShape;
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
      {&Blocks::CAULDRON,
       [](Block &, BlockBehaviours &beh) {
         beh.tick = &cauldronTick;
       }},
      {&Blocks::WATER_CAULDRON,
       [](Block &, BlockBehaviours &beh) {
         beh.tick = &cauldronTick;
       }},
      {&Blocks::BUBBLE_COLUMN,
       [](Block &, BlockBehaviours &beh) {
         beh.updateShape = &bubbleColumnUpdateShape;
       }},
      {&Blocks::WATER,
       [](Block &, BlockBehaviours &beh) {
         beh.onPlace = &waterOnPlaceWithBubble;
         beh.neighborChanged = &waterNeighborChangedWithBubble;
         beh.updateShape = &waterUpdateShapeWithBubble;
         beh.tick = &waterTickWithBubble;
       }},
      {&Blocks::SNOW,
       [](Block &, BlockBehaviours &beh) {
         beh.updateShape = &snowUpdateShape;
       }},
      {&Blocks::BIG_DRIPLEAF,
       [](Block &, BlockBehaviours &beh) {
         beh.neighborChanged = &bigDripleafNeighborChanged;
         beh.updateShape = &bigDripleafUpdateShape;
       }},
      {&Blocks::BIG_DRIPLEAF_STEM,
       [](Block &, BlockBehaviours &beh) {
         beh.updateShape = &bigDripleafStemUpdateShape;
       }},
      {&Blocks::SMALL_DRIPLEAF,
       [](Block &, BlockBehaviours &beh) {
         beh.updateShape = &smallDripleafUpdateShape;
       }},
      {&Blocks::POINTED_DRIPSTONE,
       [](Block &, BlockBehaviours &beh) {
         beh.updateShape = &pointedDripstoneUpdateShape;
         beh.tick = &pointedDripstoneTick;
       }},
      {&Blocks::DRAGON_EGG,
       [](Block &, BlockBehaviours &beh) {
         beh.onPlace = &dragonEggOnPlace;
         beh.updateShape = &dragonEggUpdateShape;
       }},
      {&Blocks::SCAFFOLDING,
       [](Block &, BlockBehaviours &beh) {
         beh.onPlace = &scaffoldingOnPlace;
         beh.updateShape = &scaffoldingUpdateShape;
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
  } else if (vanillaBlockTagContainsName(BlockTag::CopperGolemStatues,
                                         block.name())) {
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
         ib.attack = &noteBlockAttack;
         ib.useItemOn = &noteBlockUseItemOn;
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
      {&Blocks::BEACON, kBindOpen},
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
         ib.playerWillDestroy = &tripWirePlayerWillDestroy;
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
      {&Blocks::CAULDRON,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.useItemOn = &cauldronUseItemOn;
       }},
      {&Blocks::WATER_CAULDRON,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.useItemOn = &cauldronUseItemOn;
       }},
      {&Blocks::LAVA_CAULDRON,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.useItemOn = &cauldronUseItemOn;
       }},
      {&Blocks::POWDER_SNOW_CAULDRON,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.useItemOn = &cauldronUseItemOn;
       }},
      {&Blocks::BUBBLE_COLUMN,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.canSurvive = &bubbleColumnCanSurvive;
       }},
      {&Blocks::ICE,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.playerDestroy = &icePlayerDestroy;
       }},
      {&Blocks::SNOW,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.canBeReplaced = &snowCanBeReplaced;
         ib.getStateForPlacement = &snowGetStateForPlacement;
         ib.canSurvive = &snowCanSurvive;
       }},
      {&Blocks::BIG_DRIPLEAF,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.getStateForPlacement = &bigDripleafGetStateForPlacement;
         ib.canSurvive = &bigDripleafCanSurvive;
       }},
      {&Blocks::BIG_DRIPLEAF_STEM,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.canSurvive = &bigDripleafStemCanSurviveLocal;
       }},
      {&Blocks::SMALL_DRIPLEAF,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.getStateForPlacement = &smallDripleafGetStateForPlacement;
         ib.canSurvive = &smallDripleafCanSurvive;
         ib.setPlacedBy = &smallDripleafSetPlacedBy;
         ib.playerWillDestroy = &smallDripleafPlayerWillDestroy;
       }},
      {&Blocks::POINTED_DRIPSTONE,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.getStateForPlacement = &pointedDripstoneGetStateForPlacement;
         ib.canSurvive = &pointedDripstoneCanSurvive;
       }},
      {&Blocks::END_PORTAL_FRAME,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.useItemOn = &endPortalFrameUseItemOn;
       }},
      {&Blocks::RESPAWN_ANCHOR,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.useItemOn = &respawnAnchorUseItemOn;
         ib.useWithoutItem = &respawnAnchorUseWithoutItem;
       }},
      {&Blocks::DRAGON_EGG,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.useWithoutItem = &dragonEggUseWithoutItem;
         ib.attack = &dragonEggAttack;
       }},
      {&Blocks::REDSTONE_ORE,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.useItemOn = &redstoneOreUseItemOn;
         ib.attack = &redstoneOreAttack;
       }},
      {&Blocks::DEEPSLATE_REDSTONE_ORE,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.useItemOn = &redstoneOreUseItemOn;
         ib.attack = &redstoneOreAttack;
       }},
      {&Blocks::SCAFFOLDING,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.canBeReplaced = &scaffoldingCanBeReplaced;
         ib.getStateForPlacement = &scaffoldingGetStateForPlacement;
         ib.canSurvive = &scaffoldingCanSurvive;
       }},
      {&Blocks::LIGHT,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.useWithoutItem = &lightUseWithoutItem;
       }},
      {&Blocks::END_ROD,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.getStateForPlacement = &endRodGetStateForPlacement;
       }},
      {&Blocks::INFESTED_DEEPSLATE,
       [](Block &, BlockInteractionBehaviours &ib) {
         ib.getStateForPlacement = &infestedDeepslateGetStateForPlacement;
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
        if (shulkerBoxCanOpen(w, p, s) && canOpenContainerAt(w, p, s, ctx) &&
            ctx.openContainer) {
          ctx.openContainer(ctx.userData, p, s);
        }
        return true;
      };
    } else if (block.isRail()) {
      i.getStateForPlacement = &railGetStateForPlacement;
      i.canSurvive = &railCanSurvive;
    }
  }
}

} // namespace detail

bool cauldronUseItemOnHand(World &world, Pos pos, const BlockState &state,
                           const BlockUseContext &ctx, bool isOffHand) {
  return cauldronUseItemOnImpl(world, pos, state, ctx, isOffHand);
}

} // namespace tuff
