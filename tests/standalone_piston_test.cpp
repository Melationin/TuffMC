#include "tuff/simulation/blocks/piston_callbacks.hpp"
#include "tuff/simulation/blocks/rail_callbacks.hpp"
#include "tuff/simulation/redstone/circuit_callbacks.hpp"

#include <cassert>
#include <cmath>
#include <stdexcept>
#include <unordered_map>
#include <vector>

using namespace tuff;

namespace {
using Motion = piston_core::MovingPiston;
constexpr Pos base{0, 4, 0}, arm{1, 4, 0}, target{2, 4, 0};
constexpr Direction east = Direction::East;

struct Body {
  Vec3 point, speed;
  bool grounded = false;
  bool isRemoved() const { return false; }
  bool isMinecart() const { return true; }
};

// No chunk, entity base, ticker manager, grid, RNG or trace log.
struct Host {
  std::unordered_map<Pos, BlockState, PosHash> cells;
  std::unordered_map<Pos, Motion, PosHash> motions;
  std::optional<Direction> pistonNoClip;
  std::vector<Pos> notices;
  std::vector<Body *> bodies;
  bool power = false, failMove = false, loaded = true;
  int now = 0, event = -1, delay = -1, synced = 0;
  int minY() const { return 0; }
  int maxY() const { return 16; }
  bool isLoaded(Pos) const { return loaded; }
  int gameTime() const { return now; }
  bool isHandlingTick() const { return false; }
  int getSignal(Pos p, Direction) const {
    return power && p == base.relative(Direction::West) ? 15 : 0;
  }
  BlockState getBlock(Pos p) const {
    auto it = cells.find(p);
    return it == cells.end() ? airState() : it->second;
  }
  bool setBlock(Pos p, BlockState s, int) {
    cells.insert_or_assign(p, s);
    return true;
  }
  void blockEvent(Pos p, const Block &, int type, int data) {
    assert(p == base && data == static_cast<int>(east));
    event = type;
  }
  void emplacePistonEntity(Pos p, BlockState s, Direction d, bool out, bool src) {
    motions.insert_or_assign(p, Motion{p, s, d, out, src});
  }
  Motion *pistonEntityAt(Pos p) {
    auto it = motions.find(p);
    return it == motions.end() ? nullptr : &it->second;
  }
  void removePistonEntity(Pos p) { motions.erase(p); }
  BlockState updateFromNeighbourShapes(Pos, BlockState s) { return s; }
  void updateOrDestroy(Pos p, BlockState, BlockState s, int f, int) {
    setBlock(p, s, f);
  }
  void updateNeighbourShapes(Pos, BlockState, int, int) {}
  void updateIndirectNeighbourShapes(Pos, BlockState, int, int) {}
  void affectNeighborsAfterRemoval(Pos, BlockState, bool) {}
  void updateNeighborsAt(Pos p, const Block &) { notices.push_back(p); }
  void neighborChanged(Pos p, const BlockRef &) { notices.push_back(p); }
  void neighborChanged(BlockState, Pos p, const BlockRef &, bool) {
    notices.push_back(p);
  }
  const auto &entitiesIn(const Aabb &) const { return bodies; }
  bool hasTag(const BlockState &s, BlockTag t) const {
    return t == BlockTag::Rails && s.block().isRail();
  }
  bool isSignalSource(BlockState s) const { return s.is(Blocks::REDSTONE_BLOCK); }
  bool hasScheduledTick(Pos, const Block &) const { return delay >= 0; }
  bool hasNeighborSignal(Pos) const { return power; }
  void removeBlock(Pos p, bool) { cells.erase(p); }
  void scheduleTick(Pos, const Block &, int ticks) { delay = ticks; }
};
} // namespace

template <> struct tuff::piston_core::PistonBodyTraits<Body> {
  static Vec3 position(const Body &b) { return b.point; }
  static Vec3 velocity(const Body &b) { return b.speed; }
  static void setVelocity(Body &b, Vec3 v) { b.speed = v; }
  static bool onGround(const Body &b) { return b.grounded; }
  static bool supportedBy(const Body &, Pos) { return false; }
  static Aabb bounds(const Body &b) {
    auto p = b.point;
    return {p.x - .1, p.y, p.z - .1, p.x + .1, p.y + .2, p.z + .1};
  }
  static void move(Host &w, Body &b, Vec3 delta) {
    assert(w.pistonNoClip == east);
    assert(movingPistonCollisionShapeT(w, target).empty());
    if (w.failMove)
      throw std::runtime_error("move failed");
    b.point.x += delta.x;
  }
  static void afterMove(Host &w, Body &b, Vec3 previous) {
    assert(!w.pistonNoClip && previous.x < b.point.x);
    ++w.synced;
  }
};

namespace {
void testPushRules() {
  Host w;
  forEachRegisteredBlock([](const Block &block) {
    assert(!block.stateDefinition().find("hardness"));
    assert(!block.stateDefinition().find("has_block_entity"));
  });
  const auto pushable = [&](const BlockState &s) {
    return piston_core::pistonIsPushableT(w, arm, s, east, false, east);
  };
  assert(pushable(Blocks::STONE.defaultState()));
  assert(!pushable(Blocks::OBSIDIAN.defaultState()));
  const BlockState hard("minecraft:stone", {{"hardness", "-1"}});
  const BlockState container("minecraft:stone", {{"has_block_entity", "true"}});
  const BlockState ordinary("minecraft:stone", {{"future_state", "kept"}});
  assert(!hard.isSchemaState() && !container.isSchemaState());
  assert(!pushable(hard) && !pushable(container) && pushable(ordinary));

  for (int x = 1; x <= 12; ++x)
    w.setBlock({x, 4, 0}, Blocks::STONE.defaultState(), 3);
  piston_core::PistonStructureResolverT<Host> resolver(w, base, east, true);
  assert(resolver.resolve() && resolver.toPush().size() == 12);
  w.setBlock({13, 4, 0}, Blocks::STONE.defaultState(), 3);
  assert(!resolver.resolve());
}

void testExtensionAndPull() {
  Host w;
  BlockBehaviourTable<Host> table;
  piston_core::registerPistonPack(table);
  table.finalize();
  const auto sticky = Blocks::STICKY_PISTON.defaultState().with("facing", "east");
  w.setBlock(base, sticky, 3);
  w.setBlock(arm, Blocks::STONE.defaultState(), 3);
  w.power = true;
  table.onPlace(w, base, sticky, airState(), false);
  assert(w.event == 0);
  assert(table.triggerEvent(w, base, sticky, w.event, static_cast<int>(east)));
  assert(extendedOf(w.getBlock(base)) && w.motions.size() == 2);
  assert(w.getBlock(arm).is(Blocks::MOVING_PISTON));
  assert(w.motions.at(target).movedState.is(Blocks::STONE));
  w.loaded = false;
  piston_core::tickMovingPistonT(w, w.motions.at(target));
  assert(w.motions.at(target).progress == 0);
  w.loaded = true;
  for (int i = 0; i < 3; ++i) {
    ++w.now;
    piston_core::tickMovingPistonT(w, w.motions.at(target));
    piston_core::tickMovingPistonT(w, w.motions.at(arm));
    if (i == 0) {
      auto shape = movingPistonCollisionShapeT(w, target);
      assert(shape.size() == 1 && shape[0].x0 == -8 && shape[0].x1 == 8);
    }
  }
  assert(w.motions.empty() && w.getBlock(target).is(Blocks::STONE));
  auto head = w.getBlock(arm);
  assert(head.is(Blocks::PISTON_HEAD));
  table.neighborChanged(w, arm, head, Blocks::STONE, false);
  assert(w.notices.back() == base);
  w.power = false;
  table.neighborChanged(w, base, w.getBlock(base), Blocks::STONE, false);
  assert(w.event == 1);
  assert(table.triggerEvent(w, base, w.getBlock(base), w.event,
                            static_cast<int>(east)));
  assert(w.getBlock(target).isAir() && w.motions.size() == 2);
  for (int i = 0; i < 3; ++i) {
    ++w.now;
    piston_core::tickMovingPistonT(w, w.motions.at(base));
    piston_core::tickMovingPistonT(w, w.motions.at(arm));
  }
  assert(w.getBlock(base) == sticky && w.motions.empty());
  assert(w.getBlock(arm).is(Blocks::STONE));
  assert(table.updateShape(w, arm, head, Direction::West, base, sticky).isAir());

  w.setBlock(target, Blocks::MOVING_PISTON.defaultState(), 3);
  w.emplacePistonEntity(target, Blocks::STONE.defaultState(), east, true, false);
  piston_core::pistonPreRemoveSideEffectsT(w, target);
  assert(w.getBlock(target).is(Blocks::STONE) && w.motions.empty());
}

void testBodies() {
  Host w;
  Body body{{2.1, 4.2, .5}, {0, .3, 0}};
  w.bodies.push_back(&body);
  w.emplacePistonEntity(target, Blocks::SLIME_BLOCK.defaultState(), east, true, false);
  auto &motion = w.motions.at(target);
  w.pistonNoClip = Direction::Up;
  w.failMove = true;
  try {
    piston_core::tickMovingPistonT(w, motion);
    assert(false);
  } catch (const std::runtime_error &) {
    assert(w.pistonNoClip == Direction::Up && w.synced == 0);
  }
  w.pistonNoClip.reset();
  w.failMove = false;
  piston_core::tickMovingPistonT(w, motion);
  assert(w.synced == 1 && std::abs(body.point.x - 2.61) < 1.e-8);
  assert(body.speed.x == 1 && body.speed.y == .3);
  body = Body{{1.5, 5, .5}, {}, true};
  motion = Motion{target, Blocks::HONEY_BLOCK.defaultState(), east, true, false};
  piston_core::tickMovingPistonT(w, motion);
  assert(w.synced == 2 && body.point.x == 2.0);
}

void testRegistration() {
  Host w;
  BlockBehaviourTable<Host> table;
  BlockSimulationBehaviours<Host> custom;
  custom.getAnalogOutputSignal = [](Host &, Pos, const BlockState &, Direction) {
    return 9;
  };
  for (auto *block : {&Blocks::PISTON, &Blocks::MOVING_PISTON, &Blocks::DETECTOR_RAIL})
    table.registerBlock(*block, custom);
  piston_core::registerPistonPack(table, BehaviourRegistrationMode::AllowOverride);
  rail_core::registerRailPack(table, BehaviourRegistrationMode::AllowOverride);
  for (auto *block : {&Blocks::PISTON, &Blocks::MOVING_PISTON, &Blocks::DETECTOR_RAIL})
    assert(table.entryFor(*block).getAnalogOutputSignal == custom.getAnalogOutputSignal);
  try {
    rail_core::registerRailPack(table);
    assert(false);
  } catch (const std::logic_error &) {
    assert(table.entryFor(Blocks::RAIL).tick);
  }
  redstone_sim::registerControlPack(table);
  table.finalize();
  assert(table.supportOf(Blocks::REDSTONE_WIRE) == BehaviourSupport::Unavailable);
  auto pressed = Blocks::STONE_BUTTON.defaultState()
                     .with("face", "floor")
                     .with("powered", "true");
  assert(table.getSignal(w, base, pressed, east) == 15);
  assert(table.getDirectSignal(w, base, pressed, Direction::Up) == 15);
  assert(table.getDirectSignal(w, base, pressed, east) == 0);
  w.setBlock(base, pressed, 3);
  table.tick(w, base, pressed);
  assert(!poweredOf(w.getBlock(base)) && w.notices.size() == 2);
  const auto detector = Blocks::DETECTOR_RAIL.defaultState().with("powered", "true");
  assert(table.getSignal(w, base, detector, east) == 15);
  assert(table.getDirectSignal(w, base, detector, east) == 0);
  assert(table.getDirectSignal(w, base, detector, Direction::Up) == 15);
  w.setBlock(base, detector, 3);
  Body cart{};
  w.bodies.push_back(&cart);
  table.tick(w, base, detector);
  assert(w.delay == -1); // Unsupported detector.
  w.setBlock(base.relative(Direction::Down), Blocks::STONE.defaultState(), 3);
  table.tick(w, base, detector);
  assert(w.delay == 20);
  w.bodies.clear();
  table.tick(w, base, detector);
  assert(!poweredOf(w.getBlock(base)));
}
} // namespace

int main() {
  testPushRules();
  testExtensionAndPull();
  testBodies();
  testRegistration();
}
