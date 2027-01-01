#include "tuff/core/allocator.hpp"
#include "tuff/core/geometry.hpp"
#include "tuff/simulation/collision_kernel.hpp"
#include "tuff/world/block/block.hpp"

#include <cassert>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <span>
#include <type_traits>
#include <unordered_map>
#include <vector>

using namespace tuff;

namespace {

bool approx(double a, double b, double tol = 1.0e-9) {
  return std::abs(a - b) <= tol;
}

// ---------------------------------------------------------------------------
// 3. BlockCollisionReader concept positive & negative static_assert checks.
// ---------------------------------------------------------------------------
struct ValidCollisionReader {
  int minY() const { return -64; }
  int maxY() const { return 320; }
  BlockState::Id blockStateIdAt(Pos) const { return 0; }
  VoxelShape collisionShapeAt(Pos, BlockState::Id, VoxelShape &) const {
    return {};
  }
};
static_assert(BlockCollisionReader<ValidCollisionReader>);

struct BadNonConstMethodReader {
  int minY() const { return 0; }
  int maxY() const { return 256; }
  BlockState::Id blockStateIdAt(Pos) { return 0; }
  VoxelShape collisionShapeAt(Pos, BlockState::Id, VoxelShape &) const {
    return {};
  }
};
static_assert(!BlockCollisionReader<BadNonConstMethodReader>);

struct BadMutablePosReader {
  int minY() const { return 0; }
  int maxY() const { return 256; }
  BlockState::Id blockStateIdAt(Pos &) const { return 0; }
  VoxelShape collisionShapeAt(Pos, BlockState::Id, VoxelShape &) const {
    return {};
  }
};
static_assert(!BlockCollisionReader<BadMutablePosReader>);

struct BadMutableStateIdReader {
  int minY() const { return 0; }
  int maxY() const { return 256; }
  BlockState::Id blockStateIdAt(Pos) const { return 0; }
  VoxelShape collisionShapeAt(Pos, BlockState::Id &, VoxelShape &) const {
    return {};
  }
};
static_assert(!BlockCollisionReader<BadMutableStateIdReader>);

struct BadConstScratchReader {
  int minY() const { return 0; }
  int maxY() const { return 256; }
  BlockState::Id blockStateIdAt(Pos) const { return 0; }
  VoxelShape collisionShapeAt(Pos, BlockState::Id, const VoxelShape &) const {
    return {};
  }
};
// `VoxelShape &` binds to `const VoxelShape &`, so test wrong return type instead.
struct BadReturnTypeReader {
  int minY() const { return 0; }
  int maxY() const { return 256; }
  BlockState::Id blockStateIdAt(Pos) const { return 0; }
  int collisionShapeAt(Pos, BlockState::Id, VoxelShape &) const { return 0; }
};
static_assert(!BlockCollisionReader<BadReturnTypeReader>);

// ---------------------------------------------------------------------------
// Minimal storage-agnostic world for collision kernel testing.
// ---------------------------------------------------------------------------
class MiniCollisionWorld {
public:
  int minYValue = -64;
  int maxYValue = 320;
  std::unordered_map<Pos, BlockState::Id, PosHash> blocks;
  std::unordered_map<Pos, VoxelShape, PosHash> customShapes;
  mutable int shapeLookupCount = 0;

  void setBlock(Pos pos, const BlockState &state) {
    if (state.id() == 0)
      blocks.erase(pos);
    else
      blocks[pos] = state.id();
  }

  void setCustomShape(Pos pos, const BlockState &state, VoxelShape shape) {
    setBlock(pos, state);
    customShapes[pos] = std::move(shape);
  }

  int minY() const noexcept { return minYValue; }
  int maxY() const noexcept { return maxYValue; }

  BlockState::Id blockStateIdAt(Pos pos) const noexcept {
    auto it = blocks.find(pos);
    return it == blocks.end() ? 0u : it->second;
  }

  VoxelShape collisionShapeAt(Pos pos, BlockState::Id stateId,
                              VoxelShape &scratch) const {
    ++shapeLookupCount;
    if (auto it = customShapes.find(pos); it != customShapes.end()) {
      scratch = it->second;
      return scratch;
    }
    const BlockState state = BlockState::fromId(stateId);
    if (state.is(Blocks::OAK_FENCE)) {
      scratch = VoxelShape{{6.0, 0.0, 6.0, 10.0, 24.0, 10.0}};
      return scratch;
    }
    if (state.is(Blocks::STONE_SLAB)) {
      scratch = VoxelShape{{0.0, 0.0, 0.0, 16.0, 8.0, 16.0}};
      return scratch;
    }
    return {};
  }
};
static_assert(BlockCollisionReader<MiniCollisionWorld>);

void testGeometryPrimitives() {
  // Vec3 operations
  const Vec3 a{3.0, 4.0, 0.0};
  const Vec3 b{1.0, -2.0, 5.0};
  const Vec3 sum = a + b;
  assert(approx(sum.x, 4.0) && approx(sum.y, 2.0) && approx(sum.z, 5.0));
  const Vec3 diff = a - b;
  assert(approx(diff.x, 2.0) && approx(diff.y, 6.0) && approx(diff.z, -5.0));
  const Vec3 scaled = a * 2.5;
  assert(approx(scaled.x, 7.5) && approx(scaled.y, 10.0) && approx(scaled.z, 0.0));
  Vec3 accum = a;
  accum += b;
  assert(approx(accum.x, 4.0) && approx(accum.y, 2.0) && approx(accum.z, 5.0));
  assert(approx(a.lengthSqr(), 25.0));
  assert(approx(a.length(), 5.0));
  assert(approx(b.horizontalDistanceSqr(), 26.0));
  assert(approx(b.horizontalDistance(), std::sqrt(26.0)));
  const Vec3 normA = a.normalize();
  assert(approx(normA.x, 0.6) && approx(normA.y, 0.8) && approx(normA.z, 0.0));
  const Vec3 tinyNorm = Vec3{1.0e-6, 0.0, 0.0}.normalize();
  assert(tinyNorm.x == 0.0 && tinyNorm.y == 0.0 && tinyNorm.z == 0.0);
  const Vec3 mul = b.multiply(2.0, 3.0, -1.0);
  assert(approx(mul.x, 2.0) && approx(mul.y, -6.0) && approx(mul.z, -5.0));
  const Vec3 w = a.with(9.0, 8.0, 7.0);
  assert(approx(w.x, 9.0) && approx(w.y, 8.0) && approx(w.z, 7.0));
  assert(a.isFinite());
  assert(!(Vec3{std::numeric_limits<double>::quiet_NaN(), 0.0, 0.0}.isFinite()));

  // VoxelShape: 0 / 1 / 2 inline and >= 3 heap overflow, copy / move / equality
  VoxelShape emptyShape;
  assert(emptyShape.empty() && emptyShape.size() == 0 && !emptyShape.usesHeap());

  VoxelShape oneShape{{0.0, 0.0, 0.0, 16.0, 8.0, 16.0}};
  assert(!oneShape.empty() && oneShape.size() == 1 && !oneShape.usesHeap());
  assert(oneShape.front() == (ShapeBox{0.0, 0.0, 0.0, 16.0, 8.0, 16.0}));

  VoxelShape twoShape{
      {0.0, 0.0, 0.0, 16.0, 8.0, 16.0},
      {0.0, 8.0, 0.0, 8.0, 16.0, 16.0},
  };
  assert(twoShape.size() == 2 && !twoShape.usesHeap());
  VoxelShape twoCopy = twoShape;
  assert(twoCopy == twoShape && !twoCopy.usesHeap());

  VoxelShape threeShape = twoShape;
  threeShape.emplace_back(8.0, 8.0, 8.0, 16.0, 16.0, 16.0);
  assert(threeShape.size() == 3 && threeShape.usesHeap());
  assert(!(threeShape == twoShape));
  assert(threeShape.back() == (ShapeBox{8.0, 8.0, 8.0, 16.0, 16.0, 16.0}));

  VoxelShape threeCopy(threeShape);
  assert(threeCopy == threeShape && threeCopy.usesHeap());
  VoxelShape threeMoved(std::move(threeCopy));
  assert(threeMoved == threeShape && threeMoved.usesHeap());
  assert(threeCopy.empty());

  twoCopy = threeShape;
  assert(twoCopy == threeShape && twoCopy.usesHeap());
  twoCopy = twoShape;
  assert(twoCopy == twoShape && !twoCopy.usesHeap());
  twoCopy.clear();
  assert(twoCopy.empty() && !twoCopy.usesHeap());

  // Aabb operations
  const Aabb feetBox = Aabb::ofSize({1.0, 64.0, 2.0}, 0.6, 1.8);
  assert(approx(feetBox.minX, 0.7) && approx(feetBox.maxX, 1.3));
  assert(approx(feetBox.minY, 64.0) && approx(feetBox.maxY, 65.8));
  assert(approx(feetBox.minZ, 1.7) && approx(feetBox.maxZ, 2.3));
  assert(approx(feetBox.getXsize(), 0.6));
  assert(approx(feetBox.getYsize(), 1.8));
  assert(approx(feetBox.getZsize(), 0.6));

  const Aabb centeredBox = Aabb::ofSize({1.0, 2.0, 3.0}, 2.0, 4.0, 6.0);
  assert(approx(centeredBox.minX, 0.0) && approx(centeredBox.maxX, 2.0));
  assert(approx(centeredBox.minY, 0.0) && approx(centeredBox.maxY, 4.0));
  assert(approx(centeredBox.minZ, 0.0) && approx(centeredBox.maxZ, 6.0));
  const Vec3 center = centeredBox.getCenter();
  assert(approx(center.x, 1.0) && approx(center.y, 2.0) && approx(center.z, 3.0));

  const Aabb moved = centeredBox.move({1.0, -1.0, 2.0});
  assert(approx(moved.minX, 1.0) && approx(moved.maxY, 3.0) && approx(moved.maxZ, 8.0));

  const Aabb expanded = Aabb{0.0, 0.0, 0.0, 1.0, 1.0, 1.0}.expandTowards({-2.0, 3.0, 0.5});
  assert(approx(expanded.minX, -2.0) && approx(expanded.maxX, 1.0));
  assert(approx(expanded.minY, 0.0) && approx(expanded.maxY, 4.0));
  assert(approx(expanded.minZ, 0.0) && approx(expanded.maxZ, 1.5));

  const Aabb inflated = Aabb{1.0, 1.0, 1.0, 2.0, 2.0, 2.0}.inflate(0.5);
  assert(approx(inflated.minX, 0.5) && approx(inflated.maxX, 2.5));
  const Aabb deflated = inflated.deflate(0.5);
  assert(approx(deflated.minX, 1.0) && approx(deflated.maxZ, 2.0));

  assert((Aabb{0.0, 0.0, 0.0, 1.0, 1.0, 1.0}.intersects(Aabb{0.5, 0.5, 0.5, 1.5, 1.5, 1.5})));
  assert(!(Aabb{0.0, 0.0, 0.0, 1.0, 1.0, 1.0}.intersects(Aabb{1.0, 0.0, 0.0, 2.0, 1.0, 1.0})));
  assert((Aabb{0.2, 0.2, 0.2, 0.8, 0.8, 0.8}.intersects(Pos{0, 0, 0})));
  assert(!(Aabb{1.0, 0.2, 0.2, 1.8, 0.8, 0.8}.intersects(Pos{0, 0, 0})));
  assert((Aabb{0.0, 0.0, 0.0, 1.0, 1.0, 1.0}.contains({0.0, 0.5, 0.5})));
  assert(!(Aabb{0.0, 0.0, 0.0, 1.0, 1.0, 1.0}.contains({1.0, 0.5, 0.5})));
}

void testPureCollisionMath() {
  // collideAxis
  const Aabb unit{0.0, 0.0, 0.0, 1.0, 1.0, 1.0};
  const std::vector<ShapeBox> wall{{2.5, 0.0, 0.0, 3.5, 2.0, 1.0}};
  assert(approx(collideAxis(0, unit, wall, 3.0), 1.5));
  assert(approx(collideAxis(0, unit, wall, 1.0), 1.0));
  assert(approx(collideAxis(0, unit, wall, -1.0), -1.0));

  // collideWithShapes: Y first, then larger horizontal component (|dx| vs |dz|).
  // Corner obstacle: block at [1.0, 2.0] x [0, 2] x [1.0, 2.0].
  // Entity box at [0.0, 1.0] x [0, 1] x [0.0, 1.0] (just touching corner at x=1, z=1).
  // When |dx| > |dz|, X moves first to [0.5, 1.5] (clear of z=1 because z is still [0,1]),
  // then Z is blocked at z=1.0 -> resolved.x == 0.5, resolved.z == 0.0.
  // When |dz| > |dx|, Z moves first to [0.5, 1.5], then X is blocked at x=1.0 ->
  // resolved.x == 0.0, resolved.z == 0.5.
  const std::vector<ShapeBox> corner{{1.0, 0.0, 1.0, 2.0, 2.0, 2.0}};
  const Vec3 xDominant = collideWithShapes({0.5, 0.0, 0.4}, unit, corner);
  assert(approx(xDominant.x, 0.5) && approx(xDominant.z, 0.0));
  const Vec3 zDominant = collideWithShapes({0.4, 0.0, 0.5}, unit, corner);
  assert(approx(zDominant.x, 0.0) && approx(zDominant.z, 0.5));

  // Y axis resolves before horizontal axes: moving down clears an upper X obstacle.
  const std::vector<ShapeBox> platformAndWall{
      {0.0, -1.0, 0.0, 2.0, 0.0, 1.0},
      {1.0, 1.0, 0.0, 2.0, 2.0, 1.0},
  };
  const Vec3 yFirst = collideWithShapes({0.5, -0.5, 0.0}, unit.move(0.0, 0.5, 0.0),
                                        platformAndWall);
  assert(approx(yFirst.y, -0.5));
  assert(approx(yFirst.x, 0.5));

  // rayBox
  const ShapeBox target{1.0, 1.0, 1.0, 2.0, 2.0, 2.0};
  assert(rayBox({0.0, 1.5, 1.5}, {3.0, 1.5, 1.5}, target));
  assert(!rayBox({0.0, 0.5, 1.5}, {3.0, 0.5, 1.5}, target));
  assert(rayBox({1.5, 1.5, 1.5}, {1.5, 1.5, 1.5}, target));
  assert(!rayBox({0.5, 1.5, 1.5}, {0.5, 2.5, 1.5}, target));

  // collectCandidateStepUpHeights: sorted, deduplicated, skips stepHeightToSkip
  const std::vector<ShapeBox> stepBoxes{
      {1.0, 0.0, 0.0, 2.0, 0.5, 1.0},
      {1.0, 0.0, 1.0, 2.0, 0.5, 2.0},
      {1.0, 0.0, 2.0, 2.0, 0.25, 3.0},
      {1.0, 0.0, 3.0, 2.0, 1.0, 4.0},
  };
  const auto heights = collectCandidateStepUpHeights(unit, stepBoxes, 0.6f, 0.0f);
  assert(heights.size() == 2);
  assert(approx(heights[0], 0.25) && approx(heights[1], 0.5));
}

void testMiniWorldCollisionAndStepUp() {
  MiniCollisionWorld world;
  const BlockState stone = Blocks::STONE.defaultState();
  const BlockState slab = Blocks::STONE_SLAB.defaultState();
  const BlockState fence = Blocks::OAK_FENCE.defaultState();
  const BlockState movingPiston = Blocks::MOVING_PISTON.defaultState();

  assert(stateCollisionKindId(stone.id()) == BlockCollisionKind::FullCube);
  assert(stateCollisionKindId(fence.id()) == BlockCollisionKind::Oversized);

  // Build floor at y = 63, wall at x = 2, y = 64..65
  for (int x = -2; x <= 4; ++x) {
    for (int z = -2; z <= 2; ++z) {
      world.setBlock({x, 63, z}, stone);
    }
  }
  world.setBlock({2, 64, 0}, stone);
  world.setBlock({2, 65, 0}, stone);

  // 1. Landing on FullCube & hitting FullCube wall, verifying FullCube/Empty fast paths
  //    never invoke collisionShapeAt.
  world.shapeLookupCount = 0;
  const Aabb playerAtFloor = Aabb::ofSize({0.5, 64.5, 0.5}, 0.6, 1.8);
  const Vec3 landRes =
      resolveEntityCollision(world, playerAtFloor, {0.0, -1.0, 0.0}, 0.6f, false);
  assert(approx(landRes.y, -0.5));
  assert(world.shapeLookupCount == 0);

  const Aabb nearWall = Aabb::ofSize({1.5, 64.0, 0.5}, 0.6, 1.8);
  const Vec3 wallRes =
      resolveEntityCollision(world, nearWall, {1.0, 0.0, 0.0}, 0.6f, true);
  assert(approx(wallRes.x, 0.2));
  assert(world.shapeLookupCount == 0);

  // 2. Sub-EPS (5e-8) movement: preserved without colliders, zeroed when blocked.
  const Aabb openAir = Aabb::ofSize({0.5, 70.0, 0.5}, 0.6, 1.8);
  const Vec3 subEpsFree =
      resolveEntityCollision(world, openAir, {5.0e-8, 0.0, 0.0}, 0.6f, false);
  assert(subEpsFree.x == 5.0e-8);

  const Aabb flushAgainstWall = Aabb::ofSize({1.7, 64.0, 0.5}, 0.6, 1.8);
  const Vec3 subEpsBlocked = resolveEntityCollision(
      world, flushAgainstWall, {5.0e-8, 0.0, 0.0}, 0.6f, true);
  assert(subEpsBlocked.x == 0.0);

  // 3. 0.5 height slab step-up tests.
  world.setBlock({2, 64, 0}, Blocks::AIR.defaultState());
  world.setBlock({2, 65, 0}, Blocks::AIR.defaultState());
  world.setBlock({2, 64, 0}, slab);

  const Aabb beforeSlab = Aabb::ofSize({1.5, 64.0, 0.5}, 0.6, 1.8);
  // maxUpStep = 0.6f while on ground -> steps up 0.5 onto slab and moves full X = 0.6
  const Vec3 stepOk =
      resolveEntityCollision(world, beforeSlab, {0.6, 0.0, 0.0}, 0.6f, true);
  assert(approx(stepOk.x, 0.6) && approx(stepOk.y, 0.5));

  // maxUpStep = 0.0f -> cannot step up, stops at x = 2.0 (dx = 0.2)
  const Vec3 noStepZero =
      resolveEntityCollision(world, beforeSlab, {0.6, 0.0, 0.0}, 0.0f, true);
  assert(approx(noStepZero.x, 0.2) && approx(noStepZero.y, 0.0));

  // Airborne (onGround = false, movement.y == 0) -> cannot step up
  const Vec3 noStepAir =
      resolveEntityCollision(world, beforeSlab, {0.6, 0.0, 0.0}, 0.6f, false);
  assert(approx(noStepAir.x, 0.2) && approx(noStepAir.y, 0.0));

  // Ceiling at y = 66 over {1, 66, 0} and {2, 66, 0} leaves only 0.2 headroom (< 0.5),
  // blocking step-up.
  world.setBlock({1, 66, 0}, stone);
  world.setBlock({2, 66, 0}, stone);
  const Vec3 blockedCeiling =
      resolveEntityCollision(world, beforeSlab, {0.6, 0.0, 0.0}, 0.6f, true);
  assert(approx(blockedCeiling.x, 0.2) && approx(blockedCeiling.y, 0.0));
  world.setBlock({1, 66, 0}, Blocks::AIR.defaultState());
  world.setBlock({2, 66, 0}, Blocks::AIR.defaultState());
  world.setBlock({2, 64, 0}, Blocks::AIR.defaultState());

  // 4. 1.5 height fence at {0, 63, 0} (y0 - 1 shell) blocks entity at y = 64.0..65.8.
  world.setBlock({0, 63, 0}, fence);
  const Aabb aboveFenceCheck = Aabb::ofSize({0.5, 64.2, 0.5}, 0.6, 1.8);
  assert(hasBlockCollision(world, aboveFenceCheck));
  const Vec3 fenceBlockDown = resolveEntityCollision(
      world, Aabb::ofSize({0.5, 65.0, 0.5}, 0.6, 1.8), {0.0, -1.0, 0.0}, 0.6f,
      false);
  assert(approx(fenceBlockDown.y, -0.5)); // Stops at y = 63 + 1.5 = 64.5
  world.setBlock({0, 63, 0}, stone);

  // 5. expandHorizontalShell = true hits dynamic moving piston extending from {3, 64, 0}
  //    into {2, 64, 0} (local x in [-8, 8] -> world x in [2.5, 3.5]).
  world.setCustomShape({3, 64, 0}, movingPiston,
                       VoxelShape{{-8.0, 0.0, 0.0, 8.0, 16.0, 16.0}});
  const Aabb probeNearPiston{2.1, 64.0, 0.2, 2.7, 65.8, 0.8};
  // Without expandHorizontalShell, {3, 64, 0} is outside [2, 2] X range.
  assert(!hasBlockCollision(world, probeNearPiston, false));
  // With expandHorizontalShell = true, {3, 64, 0} is in the +1 shell and hits!
  assert(hasBlockCollision(world, probeNearPiston, true));
  const Vec3 pistonStop = resolveEntityCollision(
      world, Aabb{1.8, 64.0, 0.2, 2.4, 65.8, 0.8}, {0.5, 0.0, 0.0}, 0.0f, true,
      {}, true);
  assert(approx(pistonStop.x, 0.1));
  world.setBlock({3, 64, 0}, Blocks::AIR.defaultState());
  world.customShapes.clear();

  // 6. Joint entity colliders + block colliders resolution (with step-up).
  world.setBlock({2, 64, 0}, slab);
  const std::vector<ShapeBox> entityObstaclesLow{
      {1.9, 64.0, 0.0, 2.2, 64.4, 1.0},
  };
  // First step-up candidate 0.4 clears the 0.4 entity obstacle and stops at the 0.5 slab (dx = 0.2 > 0.1).
  const Vec3 jointLowRes = resolveEntityCollision(
      world, beforeSlab, {0.6, 0.0, 0.0}, 0.6f, true, entityObstaclesLow, false);
  assert(approx(jointLowRes.x, 0.2) &&
         approx(jointLowRes.y, static_cast<double>(0.4f)));

  const std::vector<ShapeBox> entityObstaclesFlush{
      {1.9, 64.0, 0.0, 2.2, 64.5, 1.0},
  };
  const Vec3 jointRes = resolveEntityCollision(
      world, beforeSlab, {0.6, 0.0, 0.0}, 0.6f, true, entityObstaclesFlush, false);
  assert(approx(jointRes.x, 0.6) && approx(jointRes.y, 0.5));

  // Joint collision without step-up stops on the closer entity collider (1.9 - 1.8 = 0.1).
  const Vec3 jointStop = resolveEntityCollision(
      world, beforeSlab, {0.6, 0.0, 0.0}, 0.0f, true, entityObstaclesFlush, false);
  assert(approx(jointStop.x, 0.1) && approx(jointStop.y, 0.0));
}

void testSweptShapeTolerance() {
  MiniCollisionWorld reader;
  const Pos at{1, 64, 0};
  reader.setBlock(at, Blocks::STONE_SLAB.defaultState());
  const Aabb fromWest{0.1, 64.1, 0.1, 0.75, 64.4, 0.9};
  const Aabb fromEast{2.25, 64.1, 0.1, 2.9, 64.4, 0.9};
  const double tiny = 0.25 + 2.0e-8;
  const double real = 0.25 + 2.0e-7;
  assert(!hasBlockCollision(reader, fromWest.expandTowards({tiny, 0, 0})));
  assert(collideBlocksOnAxis(reader, 0, fromWest, tiny) == tiny);
  assert(collideBlocksOnAxis(reader, 0, fromEast, -tiny) == -tiny);
  assert(collideBlocksOnAxis(reader, 0, fromWest, real) == 0.25);
  assert(collideBlocksOnAxis(reader, 0, fromEast, -real) == -0.25);
  assert(!hasBlockCollision(reader, {1.1, 64.5 - 2e-8, 0.2, 1.9, 65, 0.7}));
  assert(!hasBlockCollision(reader, {1.1, 64.2, 1 - 2e-8, 1.9, 65, 1.7}));
  assert(reader.shapeLookupCount == 7);
  reader.setBlock(at, Blocks::STONE.defaultState());
  assert(collideBlocksOnAxis(reader, 0, fromWest, tiny) == 0.25);
  assert(collideBlocksOnAxis(reader, 0, fromEast, -tiny) == -0.25);
  assert(reader.shapeLookupCount == 7); // full cubes skip shape lookup
}

void testReviewRegressionCollisionParityAndZeroCopy() {
  // P2-1 & P2-2: Reader returning const VoxelShape& (zero copy) + deleting Pos&&
  // must satisfy BlockCollisionReader AND compile inside visitBlockCollisionBoxes.
  struct ConstRefStrictReader {
    VoxelShape cachedShape{{0.0, 0.0, 0.0, 16.0, 8.0, 16.0}};
    int minY() const { return -64; }
    int maxY() const { return 320; }
    BlockState::Id blockStateIdAt(const Pos &p) const {
      if (p == Pos{1, 64, 0})
        return Blocks::SMOOTH_STONE_SLAB.defaultState().id();
      return 0;
    }
    BlockState::Id blockStateIdAt(Pos &&) const = delete;
    const VoxelShape &collisionShapeAt(const Pos &, const BlockState::Id,
                                       VoxelShape &) const {
      return cachedShape;
    }
    const VoxelShape &collisionShapeAt(Pos &&, const BlockState::Id,
                                       VoxelShape &) const = delete;
  };
  static_assert(BlockCollisionReader<ConstRefStrictReader>);
  ConstRefStrictReader strictReader{};
  assert(hasBlockCollision(strictReader, {1.1, 64.1, 0.1, 1.5, 64.4, 0.5}));

  // P1-4: sub-EPS 5e-8 horizontal move with entity collider at distance 1e-7
  // (within swept.inflate(EPS)) must clip to 0.0, matching World::collide.
  {
    const Aabb entityBox{0.0, 65.0, 0.0, 0.6, 66.0, 0.6};
    const std::vector<ShapeBox> nearEntity{
        {0.6 + 1.0e-7, 65.0, 0.0, 1.2, 66.0, 0.6}};
    const Vec3 res = resolveEntityCollision(
        strictReader, entityBox, {5.0e-8, 0.0, 0.0}, 0.0f, true, nearEntity);
    assert(res.x == 0.0);
  }

  // P2-2: reusable stepUpScratch vector works without losing step-up behaviour.
  {
    std::vector<ShapeBox> scratch;
    scratch.reserve(16);
    const Aabb box{0.2, 64.0, 0.2, 0.8, 65.0, 0.8};
    const Vec3 stepped = resolveEntityCollision(
        strictReader, box, {0.5, 0.0, 0.0}, 0.6f, true, {}, false, &scratch);
    assert(approx(stepped.y, 0.5));
    assert(stepped.x > 0.2);
  }
}

} // namespace

int main() {
  testGeometryPrimitives();
  testPureCollisionMath();
  testMiniWorldCollisionAndStepUp();
  testSweptShapeTolerance();
  testReviewRegressionCollisionParityAndZeroCopy();
  std::cout << "standalone_collision_test passed\n";
  return 0;
}
