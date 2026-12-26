#include "tuff/world/entity/ai/pathfinder/binary_heap.hpp"
#include "tuff/world/entity/ai/pathfinder/node.hpp"
#include "tuff/world/entity/ai/pathfinder/node_evaluator.hpp"
#include "tuff/world/entity/ai/pathfinder/path.hpp"
#include "tuff/world/entity/ai/pathfinder/path_finder.hpp"
#include "tuff/world/entity/ai/pathfinder/path_type.hpp"
#include "tuff/world/entity/ai/pathfinder/walk_node_evaluator.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/entity/entity_section_manager.hpp"
#include "tuff/world/entity/ai/navigation/ground_path_navigation.hpp"
#include "tuff/world/entity/ai/navigation/navigation_collision.hpp"
#include "tuff/world/entity/ai/goal/goal_selector.hpp"

#include <cassert>
#include <cmath>
#include <functional>
#include <iostream>
#include <memory>
#include <vector>

namespace {
using namespace tuff;

void loadArea(World &world, int minX, int maxX, int minZ, int maxZ) {
  for (int cx = (minX >> 4) - 1; cx <= (maxX >> 4) + 1; ++cx) {
    for (int cz = (minZ >> 4) - 1; cz <= (maxZ >> 4) + 1; ++cz) {
      world.loadChunk(cx, cz);
    }
  }
}

void fillFloor(World &world, const BlockState &state, int minX, int maxX, int y,
               int minZ, int maxZ) {
  loadArea(world, minX, maxX, minZ, maxZ);
  for (int x = minX; x <= maxX; ++x) {
    for (int z = minZ; z <= maxZ; ++z) {
      world.setBlock(Pos{x, y, z}, state, 18);
    }
  }
}

std::shared_ptr<Mob> spawnTestZombie(World &world, double x, double y,
                                     double z) {
  auto mob = createMob(world, "minecraft:zombie");
  assert(mob != nullptr);
  mob->setPos({x, y, z});
  mob->onGround = true;
  world.addEntity(mob);
  return mob;
}

void testBinaryHeap() {
  BinaryHeap heap;
  assert(heap.isEmpty());
  assert(heap.size() == 0);

  Node n1(1, 0, 0), n2(2, 0, 0), n3(3, 0, 0), n4(4, 0, 0), n5(5, 0, 0);
  n1.f = 10.0f;
  n2.f = 4.0f;
  n3.f = 7.0f;
  n4.f = 1.0f;
  n5.f = 15.0f;

  heap.insert(&n1);
  heap.insert(&n2);
  heap.insert(&n3);
  heap.insert(&n4);
  heap.insert(&n5);

  assert(heap.size() == 5);
  assert(heap.peek() == &n4);
  assert(n1.inOpenSet() && n4.inOpenSet());

  // 降低代价应上浮到堆顶。
  heap.changeCost(&n5, 0.5f);
  assert(heap.peek() == &n5);

  // 提高代价应下沉。
  heap.changeCost(&n5, 20.0f);
  assert(heap.peek() == &n4);

  // 删除中间元素。
  heap.remove(&n2);
  assert(!n2.inOpenSet());
  assert(heap.size() == 4);

  std::vector<Node *> popped;
  while (!heap.isEmpty()) {
    Node *p = heap.pop();
    assert(!p->inOpenSet());
    popped.push_back(p);
  }
  assert(popped.size() == 4);
  assert(popped[0] == &n4);
  assert(popped[1] == &n3);
  assert(popped[2] == &n1);
  assert(popped[3] == &n5);
}

void testPathTypeClassification() {
  World world;
  fillFloor(world, Blocks::STONE.defaultState(), -16, 16, 63, -16, 16);

  // 实心地面上方的空气 -> WALKABLE
  assert(WalkNodeEvaluator::getPathTypeStatic(world, Pos{0, 64, 0}) ==
         PathType::WALKABLE);

  // 半空中 -> OPEN
  assert(WalkNodeEvaluator::getPathTypeStatic(world, Pos{0, 66, 0}) ==
         PathType::OPEN);

  // 水与水边
  world.setBlock(Pos{4, 63, 0}, Blocks::WATER.defaultState(), 18);
  assert(WalkNodeEvaluator::getPathTypeStatic(world, Pos{4, 63, 0}) ==
         PathType::WATER);
  assert(WalkNodeEvaluator::getPathTypeStatic(world, Pos{4, 64, 0}) ==
         PathType::OPEN);
  assert(WalkNodeEvaluator::getPathTypeStatic(world, Pos{3, 64, 0}) ==
         PathType::WATER_BORDER);

  // 熔岩
  world.setBlock(Pos{8, 63, 0}, Blocks::LAVA.defaultState(), 18);
  assert(WalkNodeEvaluator::getPathTypeStatic(world, Pos{8, 63, 0}) ==
         PathType::LAVA);
  assert(WalkNodeEvaluator::getPathTypeStatic(world, Pos{7, 64, 0}) ==
         PathType::FIRE_IN_NEIGHBOR);

  // 火与邻近火
  world.setBlock(Pos{-5, 64, 0}, Blocks::FIRE.defaultState(), 18);
  assert(WalkNodeEvaluator::getPathTypeStatic(world, Pos{-5, 64, 0}) ==
         PathType::FIRE);
  assert(WalkNodeEvaluator::getPathTypeStatic(world, Pos{-4, 64, 0}) ==
         PathType::FIRE_IN_NEIGHBOR);

  // 栅栏 / 墙 / 栅栏门
  world.setBlock(Pos{0, 64, 5}, Blocks::OAK_FENCE.defaultState(), 18);
  assert(WalkNodeEvaluator::getPathTypeStatic(world, Pos{0, 64, 5}) ==
         PathType::FENCE);
  world.setBlock(Pos{1, 64, 5},
                 Blocks::OAK_FENCE_GATE.defaultState().with("open", "true"),
                 18);
  assert(WalkNodeEvaluator::getPathTypeFromState(world, Pos{1, 64, 5}) ==
         PathType::OPEN);
  assert(WalkNodeEvaluator::getPathTypeStatic(world, Pos{1, 64, 5}) ==
         PathType::WALKABLE);
  world.setBlock(Pos{2, 64, 5},
                 Blocks::OAK_FENCE_GATE.defaultState().with("open", "false"),
                 18);
  assert(WalkNodeEvaluator::getPathTypeStatic(world, Pos{2, 64, 5}) ==
         PathType::FENCE);

  // 仙人掌与甜浆果丛 -> DAMAGING
  world.setBlock(Pos{-5, 64, 6}, Blocks::CACTUS.defaultState(), 18);
  assert(WalkNodeEvaluator::getPathTypeStatic(world, Pos{-5, 64, 6}) ==
         PathType::DAMAGING);
  assert(WalkNodeEvaluator::getPathTypeStatic(world, Pos{-4, 64, 6}) ==
         PathType::DAMAGING_IN_NEIGHBOR);
  world.setBlock(Pos{-8, 64, 6}, Blocks::SWEET_BERRY_BUSH.defaultState(), 18);
  assert(WalkNodeEvaluator::getPathTypeStatic(world, Pos{-8, 64, 6}) ==
         PathType::DAMAGING);

  // 门：开启 vs 木门关闭 vs 铁门关闭
  world.setBlock(Pos{0, 64, -6},
                 Blocks::OAK_DOOR.defaultState().with("open", "false"), 18);
  assert(WalkNodeEvaluator::getPathTypeStatic(world, Pos{0, 64, -6}) ==
         PathType::DOOR_WOOD_CLOSED);
  world.setBlock(Pos{1, 64, -6},
                 Blocks::OAK_DOOR.defaultState().with("open", "true"), 18);
  assert(WalkNodeEvaluator::getPathTypeStatic(world, Pos{1, 64, -6}) ==
         PathType::DOOR_OPEN);
  world.setBlock(Pos{2, 64, -6},
                 Blocks::IRON_DOOR.defaultState().with("open", "false"), 18);
  assert(WalkNodeEvaluator::getPathTypeStatic(world, Pos{2, 64, -6}) ==
         PathType::DOOR_IRON_CLOSED);

  // 活板门（26.1 刷怪塔关键不变量）：开启与关闭均归类为 TRAPDOOR，其上方空气均归类为 ON_TOP_OF_TRAPDOOR
  world.setBlock(Pos{5, 63, -6},
                 Blocks::OAK_TRAPDOOR.defaultState().with("open", "false"), 18);
  assert(WalkNodeEvaluator::getPathTypeStatic(world, Pos{5, 63, -6}) ==
         PathType::TRAPDOOR);
  assert(WalkNodeEvaluator::getPathTypeStatic(world, Pos{5, 64, -6}) ==
         PathType::ON_TOP_OF_TRAPDOOR);

  world.setBlock(Pos{6, 63, -6},
                 Blocks::OAK_TRAPDOOR.defaultState().with("open", "true"), 18);
  assert(WalkNodeEvaluator::getPathTypeStatic(world, Pos{6, 63, -6}) ==
         PathType::TRAPDOOR);
  assert(WalkNodeEvaluator::getPathTypeStatic(world, Pos{6, 64, -6}) ==
         PathType::ON_TOP_OF_TRAPDOOR);

  // 细雪、蜂蜜、树叶、铁轨、凋灵玫瑰
  world.setBlock(Pos{8, 63, -6}, Blocks::POWDER_SNOW.defaultState(), 18);
  assert(WalkNodeEvaluator::getPathTypeStatic(world, Pos{8, 63, -6}) ==
         PathType::POWDER_SNOW);
  assert(WalkNodeEvaluator::getPathTypeStatic(world, Pos{8, 64, -6}) ==
         PathType::ON_TOP_OF_POWDER_SNOW);
  world.setBlock(Pos{9, 63, -6}, Blocks::HONEY_BLOCK.defaultState(), 18);
  assert(WalkNodeEvaluator::getPathTypeStatic(world, Pos{9, 63, -6}) ==
         PathType::STICKY_HONEY);
  world.setBlock(Pos{10, 64, -6}, Blocks::OAK_LEAVES.defaultState(), 18);
  assert(WalkNodeEvaluator::getPathTypeStatic(world, Pos{10, 64, -6}) ==
         PathType::LEAVES);
  world.setBlock(Pos{11, 64, -6}, Blocks::RAIL.defaultState(), 18);
  assert(WalkNodeEvaluator::getPathTypeStatic(world, Pos{11, 64, -6}) ==
         PathType::RAIL);
  world.setBlock(Pos{12, 64, -6}, Blocks::WITHER_ROSE.defaultState(), 18);
  assert(WalkNodeEvaluator::getPathTypeStatic(world, Pos{12, 64, -6}) ==
         PathType::DAMAGE_CAUTIOUS);
}

void testFlatPathAndPathApi() {
  World world;
  fillFloor(world, Blocks::STONE.defaultState(), -8, 16, 63, -8, 8);
  auto mob = spawnTestZombie(world, 0.5, 64.0, 0.5);

  PathFinder finder(std::make_unique<WalkNodeEvaluator>(), 200);
  auto path = finder.findPath(world, *mob, {Pos{5, 64, 0}}, 32.0f, 0, 1.0f);
  assert(path != nullptr);
  assert(path->canReach());
  assert(path->getTarget() == (Pos{5, 64, 0}));
  assert(path->getEndNode() != nullptr);
  assert(path->getEndNode()->asBlockPos() == (Pos{5, 64, 0}));
  assert(path->getNodeCount() == 6);
  assert(path->notStarted());
  assert(!path->isDone());

  const Vec3 firstCenter = path->getEntityPosAtNode(*mob, 0);
  assert(std::abs(firstCenter.x - 0.5) < 1e-6);
  assert(std::abs(firstCenter.y - 64.0) < 1e-6);
  assert(std::abs(firstCenter.z - 0.5) < 1e-6);

  Path copy = path->copy();
  assert(path->sameAs(&copy));

  while (!path->isDone()) {
    path->advance();
  }
  assert(path->isDone());
}

void testWallDetour() {
  World world;
  fillFloor(world, Blocks::STONE.defaultState(), -8, 16, 63, -8, 8);
  // 在 x=3 处筑起高墙（z=-2..2, y=64..65），迫使绕路。
  for (int z = -2; z <= 2; ++z) {
    world.setBlock(Pos{3, 64, z}, Blocks::STONE.defaultState(), 18);
    world.setBlock(Pos{3, 65, z}, Blocks::STONE.defaultState(), 18);
  }
  auto mob = spawnTestZombie(world, 0.5, 64.0, 0.5);

  PathFinder finder(std::make_unique<WalkNodeEvaluator>(), 400);
  auto path = finder.findPath(world, *mob, {Pos{6, 64, 0}}, 32.0f, 0, 1.0f);
  assert(path != nullptr);
  assert(path->canReach());
  assert(path->getEndNode()->asBlockPos() == (Pos{6, 64, 0}));
  for (const Node &n : path->nodes()) {
    assert(!(n.x == 3 && n.z >= -2 && n.z <= 2));
  }
}

void testOneBlockStepUp() {
  World world;
  fillFloor(world, Blocks::STONE.defaultState(), -4, 4, 63, -4, 4);
  // x >= 3 抬高 1 格到 y=64 地面（可站在 y=65）。
  fillFloor(world, Blocks::STONE.defaultState(), 3, 8, 64, -4, 4);
  auto mob = spawnTestZombie(world, 0.5, 64.0, 0.5);

  PathFinder finder(std::make_unique<WalkNodeEvaluator>(), 200);
  auto path = finder.findPath(world, *mob, {Pos{5, 65, 0}}, 32.0f, 0, 1.0f);
  assert(path != nullptr);
  assert(path->canReach());
  assert(path->getEndNode()->asBlockPos() == (Pos{5, 65, 0}));

  // 2 格高台阶不可直接踏上。
  fillFloor(world, Blocks::STONE.defaultState(), 3, 8, 65, -4, 4);
  auto blocked =
      finder.findPath(world, *mob, {Pos{5, 66, 0}}, 32.0f, 0, 1.0f);
  assert(blocked != nullptr);
  assert(!blocked->canReach());
}

void testLavaAndFireAvoidance() {
  World world;
  fillFloor(world, Blocks::STONE.defaultState(), -4, 12, 63, -6, 6);
  // 直线上放置熔岩坑（malus -1），必须完全绕开。
  for (int z = -1; z <= 1; ++z) {
    world.setBlock(Pos{3, 63, z}, Blocks::LAVA.defaultState(), 18);
  }
  auto mob = spawnTestZombie(world, 0.5, 64.0, 0.5);

  PathFinder finder(std::make_unique<WalkNodeEvaluator>(), 400);
  auto lavaPath =
      finder.findPath(world, *mob, {Pos{6, 64, 0}}, 32.0f, 0, 1.0f);
  assert(lavaPath != nullptr);
  assert(lavaPath->canReach());
  for (const Node &n : lavaPath->nodes()) {
    assert(!(n.x == 3 && n.z >= -1 && n.z <= 1));
  }

  // 把熔岩改回石头，并在 (3, 64, 0) 放火（malus 16）测试惩罚绕行。
  for (int z = -1; z <= 1; ++z) {
    world.setBlock(Pos{3, 63, z}, Blocks::STONE.defaultState(), 18);
  }
  world.setBlock(Pos{3, 64, 0}, Blocks::FIRE.defaultState(), 18);

  auto firePath =
      finder.findPath(world, *mob, {Pos{6, 64, 0}}, 32.0f, 0, 1.0f);
  assert(firePath != nullptr);
  assert(firePath->canReach());
  for (const Node &n : firePath->nodes()) {
    assert(!(n.x == 3 && n.z == 0));
  }
}

void testFenceBlocking() {
  World world;
  fillFloor(world, Blocks::STONE.defaultState(), -4, 8, 63, -4, 4);
  // 在 x=2 全线封死栅栏。
  for (int z = -4; z <= 4; ++z) {
    world.setBlock(Pos{2, 64, z}, Blocks::OAK_FENCE.defaultState(), 18);
  }
  auto mob = spawnTestZombie(world, 0.5, 64.0, 0.5);

  PathFinder finder(std::make_unique<WalkNodeEvaluator>(), 200);
  auto path = finder.findPath(world, *mob, {Pos{5, 64, 0}}, 32.0f, 0, 1.0f);
  assert(path != nullptr);
  assert(!path->canReach());
  assert(path->getEndNode()->x < 2);
}

void testOpenTrapdoorMobFarmPath() {
  World world;
  loadArea(world, -4, 10, -4, 4);
  // 左侧平台 x=-2..2，右侧目标平台 x=5..8；中间 x=3..4 是深 10 格的刷怪塔竖井（y=53..63 全空）。
  fillFloor(world, Blocks::STONE.defaultState(), -4, 10, 52, -4, 4);
  fillFloor(world, Blocks::STONE.defaultState(), -2, 2, 63, -2, 2);
  fillFloor(world, Blocks::STONE.defaultState(), 5, 8, 63, -2, 2);

  auto mob = spawnTestZombie(world, 0.5, 64.0, 0.5);
  PathFinder finder(std::make_unique<WalkNodeEvaluator>(), 300);

  // 无活板门时，竖井深度 11 > maxFallDistance(3)，无法到达。
  auto noBridge =
      finder.findPath(world, *mob, {Pos{6, 64, 0}}, 32.0f, 0, 1.0f);
  assert(noBridge != nullptr);
  assert(!noBridge->canReach());

  // 在竖井顶部 x=3..4, y=63, z=0 放置【开启】的活板门（open=true）。
  const BlockState openTrapdoor =
      Blocks::OAK_TRAPDOOR.defaultState().with("open", "true");
  world.setBlock(Pos{3, 63, 0}, openTrapdoor, 18);
  world.setBlock(Pos{4, 63, 0}, openTrapdoor, 18);

  // 僵尸必须把开启的活板门当作可通行桥面（ON_TOP_OF_TRAPDOOR），走出通往 x=6 的完整路径！
  auto trapdoorBridge =
      finder.findPath(world, *mob, {Pos{6, 64, 0}}, 32.0f, 0, 1.0f);
  assert(trapdoorBridge != nullptr);
  assert(trapdoorBridge->canReach());
  assert(trapdoorBridge->getEndNode()->asBlockPos() == (Pos{6, 64, 0}));

  bool steppedOverTrapdoor = false;
  for (const Node &n : trapdoorBridge->nodes()) {
    if (n.x == 3 && n.y == 64 && n.z == 0) {
      assert(n.type == PathType::ON_TOP_OF_TRAPDOOR);
      steppedOverTrapdoor = true;
    }
  }
  assert(steppedOverTrapdoor);
}

void testSurroundedTermination() {
  World world;
  fillFloor(world, Blocks::STONE.defaultState(), -4, 4, 63, -4, 4);
  // 在 (0, 64, 0) 四周与头顶砌死石墙。
  for (int y = 64; y <= 65; ++y) {
    world.setBlock(Pos{1, y, 0}, Blocks::STONE.defaultState(), 18);
    world.setBlock(Pos{-1, y, 0}, Blocks::STONE.defaultState(), 18);
    world.setBlock(Pos{0, y, 1}, Blocks::STONE.defaultState(), 18);
    world.setBlock(Pos{0, y, -1}, Blocks::STONE.defaultState(), 18);
  }
  auto mob = spawnTestZombie(world, 0.5, 64.0, 0.5);

  PathFinder finder(std::make_unique<WalkNodeEvaluator>(), 500);
  auto path = finder.findPath(world, *mob, {Pos{10, 64, 10}}, 32.0f, 0, 1.0f);
  assert(path != nullptr);
  assert(!path->canReach());
  assert(path->getNodeCount() == 1);
  assert(path->getEndNode()->asBlockPos() == (Pos{0, 64, 0}));
}

class ObstacleTestNavigation final : public GroundPathNavigation {
public:
  explicit ObstacleTestNavigation(Mob &mob) : GroundPathNavigation(mob) {}
  int replans = 0;
  std::function<void()> onReplan;
  std::unique_ptr<Path> createPath(World &world, Pos pos, int accuracy) override {
    ++replans;
    if (onReplan) {
      auto callback = std::move(onReplan);
      onReplan = {};
      callback();
    }
    return GroundPathNavigation::createPath(world, pos, accuracy);
  }
};

class ObstacleTestMob final : public Mob {
public:
  ObstacleTestMob() : Mob("minecraft:zombie") {}
protected:
  std::unique_ptr<PathNavigation> createNavigation() override {
    return std::make_unique<ObstacleTestNavigation>(*this);
  }
};

// 26.1 ServerLevel: one moveTo, two same-tick writes. Verify actual travel,
// including tie-breaking between the two equally short routes.
void testPigDetourTrace() {
  World w;
  fillFloor(w, Blocks::STONE.defaultState(), -8, 24, 63, -8, 24);
  w.setGameTime(32);
  auto pig = createMob(w, "minecraft:pig");
  pig->setPos({2.5, 64, 8.5});
  pig->onGround = true;
  w.addEntity(pig);
  pig->ensureAiInitialized();
  pig->goalSelector().clear(w);
  pig->targetSelector().clear(w);
  auto &nav = pig->navigation();
  assert(nav.moveTo(w, 12.5, 64, 8.5, 1.0));
  for (int gt = 33; gt <= 109; ++gt) {
    w.tick();
    if (gt == 34) {
      w.setBlock({7, 64, 8}, Blocks::STONE.defaultState(), 3);
      w.setBlock({7, 65, 8}, Blocks::STONE.defaultState(), 3);
    }
    if (gt == 34 || gt == 54 || gt == 55) {
      const Pos expected = gt < 55 ? Pos{7, 65, 8} : Pos{7, 64, 9};
      const auto &nodes = nav.getPath()->nodes();
      assert(std::any_of(nodes.begin(), nodes.end(), [&](const Node &node) {
        return Pos{node.x, node.y, node.z} == expected;
      }));
    }
    if (gt == 84) {
      assert(std::abs(pig->position.x - 8.035889) < 0.001);
      assert(std::abs(pig->position.z - 9.491974) < 0.001);
    }
    assert(nav.isDone() == (gt == 109));
  }
}

void testDynamicNavigationObstacles() {
  World world;
  fillFloor(world, Blocks::STONE.defaultState(), -5, 24, 63, -5, 5);
  auto mob = std::make_shared<ObstacleTestMob>();
  mob->setPos({0.5, 64, 0.5});
  mob->onGround = true;
  world.addEntity(mob);
  auto &nav = static_cast<ObstacleTestNavigation &>(mob->navigation());
  assert(nav.moveTo(world, 10, 64, 0, 0, 1));
  assert(nav.getPath()->canReach());
  world.setGameTime(100);
  int count = nav.replans;
  // A newly closed passage must trigger a real new path, before AI next ticks.
  world.setBlock({3, 64, 0}, Blocks::STONE.defaultState(), 18);
  assert(nav.replans == ++count);
  world.setGameTime(121);
  world.setBlock({3, 65, 0}, Blocks::STONE.defaultState(), 18);
  assert(nav.replans == ++count);
  assert(nav.getPath() && nav.getPath()->canReach());
  for (const Node &node : nav.getPath()->nodes())
    assert(!(node.x == 3 && node.y == 64 && node.z == 0));

  world.setGameTime(142);
  world.setBlock({3, 64, 0}, Blocks::DIRT.defaultState(), 18);
  assert(nav.replans == count); // different block, identical collision volume
  world.setBlock({23, 64, 0}, Blocks::STONE.defaultState(), 18);
  assert(nav.replans == count); // outside Java's remaining-path sphere
  world.setBlock({3, 64, 0}, Blocks::AIR.defaultState(), 16);
  assert(nav.replans == count); // UPDATE_CLIENTS is required
  world.setBlock({3, 65, 0}, Blocks::AIR.defaultState(), 18);
  assert(nav.replans == ++count);
  // Same-tick changes coalesce through vanilla's delayed recomputation flag.
  world.setBlock({3, 64, 0}, Blocks::STONE.defaultState(), 18);
  world.setBlock({3, 65, 0}, Blocks::STONE.defaultState(), 18);
  assert(nav.replans == count);
  world.setGameTime(163);
  nav.tick(world);
  assert(nav.replans == ++count);

  auto &manager = world.entitySectionManager();
  manager.updateChunkVisibility(0, 0, EntitySectionVisibility::Hidden);
  world.setGameTime(184);
  world.setBlock({3, 65, 0}, Blocks::AIR.defaultState(), 18);
  assert(nav.replans == count);
  manager.updateChunkVisibility(0, 0, EntitySectionVisibility::Tracked);
  world.setBlock({3, 65, 0}, Blocks::STONE.defaultState(), 18);
  assert(nav.replans == ++count); // tracked but non-ticking also participates

  world.setGameTime(205);
  nav.onReplan = [&] {
    // A recursive write must not invalidate registry/snapshot iteration.
    world.setBlock({4, 65, 0}, Blocks::STONE.defaultState(), 18);
  };
  world.setBlock({3, 65, 0}, Blocks::AIR.defaultState(), 18);
  assert(nav.replans >= count + 1);
  count = nav.replans;
  manager.detachEntity(*mob); // unload/transfer removes the registration
  world.setGameTime(226);
  world.setBlock({3, 65, 0}, Blocks::STONE.defaultState(), 18);
  assert(nav.replans == count);
  assert(manager.registerEntity(*mob));

  World moved(std::move(world)); // registry follows entity-manager ownership
  moved.setBlock({3, 65, 0}, Blocks::AIR.defaultState(), 18);
  assert(nav.replans == ++count);
  moved.removeEntity(mob);
  moved.setGameTime(247);
  moved.setBlock({3, 65, 0}, Blocks::STONE.defaultState(), 18);
  assert(nav.replans == count);
}

void testNavigationCollisionVolumes() {
  using navigation_detail::collisionShapesDiffer;
  const VoxelShape cube{{0, 0, 0, 16, 16, 16}};
  const VoxelShape split{{8, 0, 0, 16, 16, 16}, {0, 0, 0, 8, 16, 16}};
  assert(!collisionShapesDiffer(cube, split));
  assert(!collisionShapesDiffer(split, cube));
  assert(collisionShapesDiffer(cube, {}));
  assert(collisionShapesDiffer({}, cube));
  assert(!collisionShapesDiffer({}, {}));
  assert(collisionShapesDiffer(cube, VoxelShape{{0, 0, 0, 16, 8, 16}}));
  assert(!collisionShapesDiffer(cube,
      VoxelShape{{0, 0, 0, 16 - 8.0e-7, 16, 16}}));
  assert(collisionShapesDiffer(cube,
      VoxelShape{{0, 0, 0, 16 - 32.0e-7, 16, 16}}));
}

void testNavigationPropertiesAndSectionBoundaries() {
  World world;
  fillFloor(world, Blocks::STONE.defaultState(), -20, 20, 63, -5, 5);
  auto mob = std::make_shared<ObstacleTestMob>();
  mob->setPos({-0.5, 64, 0.5}); // negative chunk boundary
  mob->onGround = true;
  world.addEntity(mob);
  const auto closed = Blocks::OAK_FENCE_GATE.defaultState().with("open", "false");
  world.setBlock({3, 64, 0}, closed, 16);
  auto &nav = static_cast<ObstacleTestNavigation &>(mob->navigation());
  assert(nav.moveTo(world, 10, 64, 0, 0, 1));
  int count = nav.replans;
  world.setGameTime(100);
  const auto open = closed.with("open", "true");
  world.setBlock({3, 64, 0}, open, 18);
  assert(nav.replans == ++count); // same block, changed collision shape
  world.setGameTime(121);
  world.setBlock({3, 64, 0}, open.with("powered", "true"), 18);
  assert(nav.replans == count); // same block, unchanged collision shape

  auto &manager = world.entitySectionManager();
  manager.updateChunkVisibility(0, 0, EntitySectionVisibility::Hidden);
  mob->setPos({0.5, 64, 0.5});
  world.setBlock({3, 64, 0}, closed, 18);
  assert(nav.replans == count);
  mob->setPos({-0.5, 64, 0.5});
  world.setBlock({3, 64, 0}, open, 18);
  assert(nav.replans == ++count);

  world.setGameTime(142);
  nav.getPath()->setNextNodeIndex(nav.getPath()->getNodeCount());
  world.setBlock({3, 64, 0}, closed, 18);
  assert(nav.replans == count); // completed path
  nav.stop();
  world.setBlock({3, 64, 0}, open, 18);
  assert(nav.replans == count); // stopped navigation

  auto idle = std::make_shared<ObstacleTestMob>();
  idle->setPos({-1.5, 64, 0.5});
  world.addEntity(idle);
  assert(!idle->isAiInitialized());
  world.setBlock({3, 64, 0}, closed, 18);
  assert(!idle->isAiInitialized());
}

void testNavigationReentrantRemoval() {
  World world;
  fillFloor(world, Blocks::STONE.defaultState(), -5, 16, 63, -5, 5);
  auto first = std::make_shared<ObstacleTestMob>();
  auto second = std::make_shared<ObstacleTestMob>();
  for (const auto &mob : {first, second}) {
    mob->setPos({0.5, 64, 0.5});
    mob->onGround = true;
    world.addEntity(mob);
    assert(mob->navigation().moveTo(world, 10, 64, 0, 0, 1));
  }
  auto &a = static_cast<ObstacleTestNavigation &>(first->navigation());
  auto &b = static_cast<ObstacleTestNavigation &>(second->navigation());
  const int before = a.replans + b.replans;
  // Whichever pointer sorts first removes the other candidate. Selection must
  // finish before callbacks, and the removed candidate must not be called.
  a.onReplan = [&] { world.removeEntity(second); };
  b.onReplan = [&] { world.removeEntity(first); };
  world.setGameTime(100);
  world.setBlock({3, 64, 0}, Blocks::STONE.defaultState(), 18);
  assert(a.replans + b.replans == before + 1);
  assert(first->isRemoved() != second->isRemoved());
}

} // namespace

int main() {
  testBinaryHeap();
  testPathTypeClassification();
  testFlatPathAndPathApi();
  testWallDetour();
  testOneBlockStepUp();
  testLavaAndFireAvoidance();
  testFenceBlocking();
  testOpenTrapdoorMobFarmPath();
  testSurroundedTermination();
  testNavigationCollisionVolumes();
  testDynamicNavigationObstacles();
  testPigDetourTrace();
  testNavigationPropertiesAndSectionBoundaries();
  testNavigationReentrantRemoval();
  std::cout << "All pathfinder_tests passed!\n";
  return 0;
}
