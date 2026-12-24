#include "tuff/simulation/collision_kernel.hpp"
#include "tuff/world/chunk/local_section_cache.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/fluid/fluid.hpp"
#include "tuff/world/fluid/fluid_flow.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_diagnostics.hpp"
#include "tuff/world/levelgen/proto_chunk.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/living_entity.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace tuff;

[[noreturn]] void fail(const std::string &message) {
  throw std::runtime_error(message);
}

std::string cellName(int x, int y, int z) {
  return "(" + std::to_string(x) + "," + std::to_string(y) + "," +
         std::to_string(z) + ")";
}

void loadChunks(World &world, int from, int to) {
  for (int cx = from; cx <= to; ++cx)
    for (int cz = from; cz <= to; ++cz)
      world.loadChunk(cx, cz);
}

int floorInt(double value) { return static_cast<int>(std::floor(value)); }

// 局部区段缓存必须与 World 的权威读取逐格一致：跨区块边界、负坐标、世界上下边界，
// 以及未加载区块（World 同样视为空气）。窗口外必须回退到 World 而不是读到窗口
// 边界的陈旧值。
void readParityAcrossChunkBoundaries() {
  World world;
  loadChunks(world, -1, 1);
  world.setBlock({-1, -64, -1}, Blocks::STONE.defaultState(), 0);
  world.setBlock({0, -64, 0}, Blocks::WATER.defaultState(), 0);
  world.setBlock({15, -40, 15}, Blocks::GLASS.defaultState(), 0);
  world.setBlock({16, -40, 0}, Blocks::STONE_SLAB.defaultState(), 0);
  world.setBlock({-16, -34, 16}, Blocks::STONE.defaultState(), 0);
  world.setBlock({0, 40, 0}, Blocks::STONE.defaultState(), 0);
  world.setBlock({0, 319, 0}, Blocks::STONE.defaultState(), 0);

  // 窗口锚在 (-1, minY, -1) 所在区段：2x2x2 个区段 = x/z [-16,16)、y [-64,-33)。
  const LocalSectionCache<2, 2, 2> cache(world, -1, world.minY(), -1);
  for (int x = -16; x < 16; ++x) {
    for (int z = -16; z < 16; ++z) {
      for (int y = world.minY(); y < -32; ++y) {
        if (!cache.contains(x, y, z))
          fail("window must contain " + cellName(x, y, z));
        const BlockState::Id expected = world.getBlock({x, y, z}).id();
        if (cache.getStateId(x, y, z) != expected)
          fail("cached state differs at " + cellName(x, y, z));
        if (cache.getBlock(x, y, z).id() != expected)
          fail("cached block differs at " + cellName(x, y, z));
        const bool worldLoaded = world.loadedSectionAt({x, y, z}) != nullptr;
        if (cache.isLoaded(x, y, z) != worldLoaded)
          fail("cached loaded flag differs at " + cellName(x, y, z));
      }
    }
  }

  // 窗口外（含世界外与未加载区块）一律回退到 World。
  const int outside[][3] = {{16, -40, 0},    // 相邻区段：石板
                            {-17, -40, 0},   // 相邻区段：越界 X
                            {0, -40, 16},    // 相邻区段：越界 Z
                            {0, -33, 0},     // 相邻区段：越界 Y
                            {-16, -34, 16},  // 越界 Z 的实心方块
                            {0, 40, 0},      // 世界中部实心方块
                            {0, 319, 0},     // 世界顶部实心方块
                            {0, -65, 0},     // 世界底部之下
                            {0, 320, 0},     // 世界顶部之上
                            {200, 0, 200}};  // 未加载区块
  for (const auto &cell : outside) {
    const int x = cell[0], y = cell[1], z = cell[2];
    const BlockState::Id expected = world.getBlock({x, y, z}).id();
    if (cache.getStateId(x, y, z) != expected)
      fail("fallback state differs at " + cellName(x, y, z));
  }
  if (cache.getStateId(16, -40, 0) == 0)
    fail("fallback must read the slab outside the window");
  if (cache.getStateId(0, 40, 0) == 0)
    fail("fallback must read the stone outside the window");
}

// isAllAirInBox 以区段为粒度，只保证保守：返回 true 时必须确实全空气；
// 对整区段对齐的盒子则与逐格暴力判定完全一致。窗口外必须保守返回 false
// （宁可走慢路径，也绝不能把实心方块当成空气而让实体穿透或让爆炸射线穿过）。
void allAirInBoxIsSoundAndSectionExact() {
  World world;
  loadChunks(world, -1, 1);
  world.setBlock({15, -40, 15}, Blocks::STONE.defaultState(), 0);
  world.setBlock({-16, -34, -16}, Blocks::STONE.defaultState(), 0);
  world.setBlock({0, 40, 0}, Blocks::STONE.defaultState(), 0);

  const LocalSectionCache<2, 2, 2> cache(world, -1, world.minY(), -1);
  if (cache.isAllAir())
    fail("window with non-air sections must not report all air");

  auto bruteAllAir = [&](int x0, int y0, int z0, int x1, int y1, int z1) {
    for (int x = x0; x <= x1; ++x)
      for (int y = y0; y <= y1; ++y)
        for (int z = z0; z <= z1; ++z)
          if (!world.getBlock({x, y, z}).isAir())
            return false;
    return true;
  };
  auto checkSound = [&](int x0, int y0, int z0, int x1, int y1, int z1) {
    if (cache.isAllAirInBox(x0, y0, z0, x1, y1, z1) &&
        !bruteAllAir(x0, y0, z0, x1, y1, z1))
      fail("all-air answer must never hide a non-air block");
  };
  auto checkExact = [&](int x0, int y0, int z0, int x1, int y1, int z1) {
    const bool cached = cache.isAllAirInBox(x0, y0, z0, x1, y1, z1);
    if (cached != bruteAllAir(x0, y0, z0, x1, y1, z1))
      fail("section-aligned all-air answer disagrees with the world");
  };

  // 任意子盒：只要求单侧可靠。
  checkSound(-16, -64, -16, -1, -49, 15);
  checkSound(0, -64, 0, 15, -33, 15);
  checkSound(-16, -34, -16, -1, -34, -1);
  checkSound(-16, -64, -16, 15, -33, 15);
  // 整区段对齐的盒子：逐格一致。
  checkExact(-16, -64, -16, -1, -49, -1);
  checkExact(0, -64, 0, 15, -64, 15);
  checkExact(0, -48, 0, 15, -33, 15);
  checkExact(-16, -48, -16, -1, -33, -1);
  // 窗口外：保守 false。
  if (cache.isAllAirInBox(-16, -64, -16, 16, -40, 16))
    fail("out-of-window box must conservatively report non-air");
  if (cache.isAllAirInBox(-16, -64, -16, 15, -32, 15))
    fail("out-of-window box must conservatively report non-air");
  if (cache.isAllAirInBox(-16, -64, 0, 15, -40, 30))
    fail("out-of-window box must conservatively report non-air");
  // 反向区间视为空盒。
  if (!cache.isAllAirInBox(0, -64, 0, -1, -64, 0))
    fail("inverted box must be all air");

  // 完全未加载的区域：整窗口视为空气，与 World 一致。
  const LocalSectionCache<2, 2, 2> unloaded(world, 400, 0, 400);
  if (!unloaded.isAllAir())
    fail("unloaded window must be all air");
  if (!unloaded.isAllAirInBox(400, 0, 400, 431, 31, 431))
    fail("unloaded window box must be all air");
  if (unloaded.getStateId(400, 0, 400) != 0)
    fail("unloaded window cell must read air");
}

// 爆炸的 2-bit 网格（center ± kSide/2）必须整体落在 4x4x4 区段窗口内：否则网格
// 边缘几列会静默回退到 loadedSectionAt 的哈希查找（此前的窗口起点取自 cacheReach
// = 10，导致 center-12..center-11 两列落在窗口外）。
void explosionGridStaysInsideSectionCacheWindow() {
  World world;
  loadChunks(world, -3, 4);

  constexpr int kSide = 24;        // Explosion2BitCache::kSide
  constexpr double kRadius = 4.0;  // 允许构建 2-bit 网格的最大半径
  const double blockReach =
      (std::floor((kRadius * 1.300001) / 0.22500001) + 2.0) * 0.3;
  const double cacheReach =
      std::max({blockReach, kRadius * 2.0 + 2.0, kSide / 2.0});

  const Vec3 centers[] = {{26.5, 60.5, 8.5},
                          {-3.2, -20.5, -17.9},
                          {8.5, 100.5, 8.5},
                          {47.5, 60.5, -33.5}};
  for (const Vec3 &center : centers) {
    const Aabb window{center.x - cacheReach, center.y - cacheReach,
                      center.z - cacheReach, center.x + cacheReach,
                      center.y + cacheReach, center.z + cacheReach};
    const LocalSectionCache<4, 4, 4> cache =
        LocalSectionCache<4, 4, 4>::fromBox(world, window);
    const int x0 = floorInt(center.x) - kSide / 2;
    const int y0 = floorInt(center.y) - kSide / 2;
    const int z0 = floorInt(center.z) - kSide / 2;
    for (int x = x0; x < x0 + kSide; ++x)
      for (int y = y0; y < y0 + kSide; ++y)
        for (int z = z0; z < z0 + kSide; ++z)
          if (!cache.contains(x, y, z))
            fail("2-bit grid cell " + cellName(x, y, z) +
                 " falls outside the section cache window");
    if (!cache.isAllAirInBox(x0, y0, z0, x0 + kSide - 1, y0 + kSide - 1,
                             z0 + kSide - 1))
      fail("2-bit grid box must be evaluated inside the section cache window");
  }

  // 负向对照：修复前的公式只看射线/实体可达范围（radius=4 时为 10），必须漏掉
  // 2-bit 网格的最小两列；否则说明本用例不具区分力。
  const double staleReach = std::max(blockReach, kRadius * 2.0 + 2.0);
  if (staleReach >= kSide / 2.0)
    fail("negative control: stale reach unexpectedly covers the grid");
  const Vec3 staleCenter{26.5, 60.5, 8.5};
  const Aabb staleWindow{staleCenter.x - staleReach, staleCenter.y - staleReach,
                         staleCenter.z - staleReach, staleCenter.x + staleReach,
                         staleCenter.y + staleReach, staleCenter.z + staleReach};
  const LocalSectionCache<4, 4, 4> staleCache =
      LocalSectionCache<4, 4, 4>::fromBox(world, staleWindow);
  const int staleX0 = floorInt(staleCenter.x) - kSide / 2;
  if (staleCache.contains(staleX0, floorInt(staleCenter.y),
                          floorInt(staleCenter.z)) ||
      staleCache.contains(staleX0 + 1, floorInt(staleCenter.y),
                          floorInt(staleCenter.z)))
    fail("negative control: the pre-fix window unexpectedly covers the grid edge");
}

void collisionShellTracksMutations() {
  const auto stone = Blocks::STONE.defaultState().id();
  const auto fence = Blocks::OAK_FENCE.defaultState().id();
  const auto piston = Blocks::MOVING_PISTON.defaultState().id();
  BlockSection section;
  section.setSingleValue(fence);
  section.nonEmpty = kLightVolume;
  section.initSingleRandomTick(fence);
  section.set(1, piston);
  auto copy = section.share();
  section.set(1, stone);
  if (copy.movingPistonCount != 1 || section.movingPistonCount != 0 ||
      section.oversizedCount != kLightVolume - 1)
    fail("uniform section and shared copy must track shell changes independently");

  World world;
  loadChunks(world, -1, 0);
  BlockSection promoted;
  for (int i = 0; i < 300; ++i) {
    promoted.set(i, static_cast<BlockState::Id>(i + 1));
    promoted.set(500, fence);
    promoted.set(501, piston);
    if (promoted.oversizedCount == 0 || promoted.movingPistonCount != 1)
      fail("palette growth must retain both shell counters");
    promoted.set(500, stone);
    promoted.set(501, stone);
  }
  for (int i = 0; i < 300; ++i)
    promoted.set(i, stone);
  promoted.compact();
  if (promoted.needsCollisionShell())
    fail("direct storage must clear the final special cell before compaction");

  std::array<BlockState::Id, 3> palette{Blocks::AIR.defaultState().id(), fence, piston};
  std::array<std::uint16_t, kLightVolume> indices{};
  indices[15 * 256 + 15] = 1;
  indices[2] = 2;
  world.importSectionBlocks(-1, 0, 3, palette, indices);
  const Pos pos{-1, 63, 0};
  const auto *sec = world.loadedSectionAt(pos);
  const Aabb above{-0.6, 64.2, 0.4, -0.4, 64.45, 0.6};
  if (!sec || sec->movingPistonCount != 1 || !sec->oversizedCount ||
      !world.hasBlockCollision(above))
    fail("a fence in the section below must protrude into the query");
  indices.fill(0);
  world.importSectionBlocks(-1, 0, 3, palette, indices);
  sec = world.loadedSectionAt(pos);
  if ((sec && sec->needsCollisionShell()) || world.hasBlockCollision(above))
    fail("replacing a section must clear shell counts");
}

class ProbeEntity final : public Entity {
public:
  using Entity::collide;
  ProbeEntity() : Entity("minecraft:player") {}
  float maxUpStep() const override { return 0.0f; }
  bool canBeCollidedWith() const override { return false; }
  EntityDimensions getDimensions(Pose p) const override {
    return Entity::getDimensions(p);
  }
  void tick(World &world) override { (void)world; }
};

void sharedSweepMatchesDirectionalClipping() {
  World world;
  loadChunks(world, -1, 0);
  ProbeEntity probe;
  world.rawSetBlock({-1, 63, 0}, Blocks::OAK_FENCE.defaultState());
  world.rawSetBlock({0, 64, -1}, Blocks::STONE.defaultState());
  world.rawSetBlock({0, 64, 0}, Blocks::OAK_SLAB.defaultState());
  for (double x : {-1.25, -0.5, 0.25, 0.75}) {
    for (double y : {63.9, 64.5, 64.50000005, 65.0, 65.125}) {
      for (double z : {-0.75, 0.25, 1.125}) {
        probe.setPos(x, y, z);
        for (double dx : {-0.8, 0.35, 0.9}) {
          for (double dz : {-0.9, 0.35, 0.8}) {
            for (double dy : {-0.75, 0.3}) {
              const Vec3 delta{dx, dy, dz};
              auto axis = [&](int a, const Aabb &box, double d) {
                return world.collideBlocksOnAxis(a, box, d, &probe);
              };
              auto noSteps = [](const Aabb &, const Aabb &, Vec3) {
                return std::span<const ShapeBox>{};
              };
              const auto ref = resolveCollisionAxes(probe.boundingBox(), delta,
                  dy, 0.0f, false, {}, axis, noSteps);
              const auto got = probe.collide(world, delta);
              if (ref.x != got.x || ref.y != got.y || ref.z != got.z)
                fail("shared swept shapes must preserve directional clipping");
            }
          }
        }
      }
    }
  }
}

// 实体碰撞的“全空气直接返回”依赖跨区块的区段窗口：如果窗口只填了起点所在区块，
// 实体就会直接穿过区块边界另一侧的实心方块。
void collideSeesAcrossChunkBoundaries() {
  World world;
  loadChunks(world, 0, 1);
  auto probe = std::make_shared<ProbeEntity>();
  world.addEntity(probe);

  // 实体横跨 x=16 的区块边界，实心方块位于区块 1。
  probe->setPos(15.8, 64.0, 0.5);
  if (!(probe->boundingBox().maxX > 16.0))
    fail("probe must straddle the chunk border");
  probe->move(world, MoverType::Self, {0.0, -1.0, 0.0});
  if (std::abs(probe->position.y - 63.0) > 1.0e-6)
    fail("all-air fall must keep the full movement");

  world.setBlock({16, 63, 0}, Blocks::STONE.defaultState(), 0);
  probe->setPos(15.8, 64.0, 0.5);
  probe->move(world, MoverType::Self, {0.0, -1.0, 0.0});
  if (std::abs(probe->position.y - 64.0) > 1.0e-6)
    fail("block across the chunk border must stop the fall");

  // 反过来：实体主体在区块 1（碰撞盒 15.75..16.35），方块在区块 0。
  probe->setPos(16.05, 64.0, 0.5);
  world.setBlock({16, 63, 0}, Blocks::AIR.defaultState(), 0);
  world.setBlock({15, 63, 0}, Blocks::STONE.defaultState(), 0);
  probe->move(world, MoverType::Self, {0.0, -1.0, 0.0});
  if (std::abs(probe->position.y - 64.0) > 1.0e-6)
    fail("block on the near chunk side must stop the fall");

  // 水平方向同样不能穿透边界另一侧的方块。
  probe->setPos(15.5, 64.0, 0.5);
  world.setBlock({15, 63, 0}, Blocks::AIR.defaultState(), 0);
  world.setBlock({16, 64, 0}, Blocks::STONE.defaultState(), 0);
  probe->move(world, MoverType::Self, {1.0, 0.0, 0.0});
  if (probe->position.x > 15.8 + 1.0e-6 || !probe->horizontalCollision)
    fail("horizontal movement across the chunk border must be blocked");

  world.setBlock({16, 64, 0}, Blocks::AIR.defaultState(), 0);
  const double blockedX = probe->position.x;
  probe->move(world, MoverType::Self, {1.0, 0.0, 0.0});
  if (std::abs(probe->position.x - blockedX - 1.0) > 1.0e-6)
    fail("all-air horizontal movement must keep the full movement");
}

// 开/关 2-bit 网格必须得到完全相同的爆炸结果：方块状态、破坏计数与实体伤害。
// 网格只把逐格读取换成栈上分类，不能改变射线消耗的随机数、命中判定或视野比例。
void explosionGridMatchesSlowPath() {
  struct Result {
    std::vector<BlockState::Id> blocks;
    std::uint64_t destroyed = 0;
    std::uint64_t probes = 0;
    float health = 0.0f;
  };
  auto run = [](bool disableGrid) {
    Result result;
    World world;
    world.setSeed(0x5EEDu); // 两次运行共用同一随机流
    loadChunks(world, -1, 1);
    // 确定性地形：石块地板、石块/台阶/水墙，以及爆炸中心与受击实体之间的遮挡墙。
    for (int x = -8; x <= 24; ++x)
      for (int z = -8; z <= 24; ++z)
        world.setBlock({x, 60, z}, Blocks::STONE.defaultState(), 0);
    for (int x = 2; x <= 14; ++x) {
      world.setBlock({x, 63, 2}, Blocks::STONE.defaultState(), 0);
      world.setBlock({x, 63, 14}, Blocks::STONE_SLAB.defaultState(), 0);
      world.setBlock({x, 64, 14}, Blocks::WATER.defaultState(), 0);
      world.setBlock({x, 63, 8},
                     (x % 3 == 0) ? Blocks::GLASS.defaultState()
                                  : Blocks::AIR.defaultState(),
                     0);
    }
    for (int x = 6; x <= 10; ++x)
      for (int y = 62; y <= 63; ++y)
        world.setBlock({x, y, 10}, Blocks::STONE.defaultState(), 0);
    auto victim = std::make_shared<LivingEntity>("minecraft:armor_stand");
    victim->setPos({8.5, 61.0, 11.0});
    world.addEntity(victim);
    world.disableExplosionGrid = disableGrid;
    world.explode(nullptr, {8.5, 62.0, 8.5}, 4.0f, false);
    for (int x = 0; x <= 16; ++x)
      for (int y = 58; y <= 68; ++y)
        for (int z = 0; z <= 16; ++z)
          result.blocks.push_back(world.getBlock({x, y, z}).id());
    result.destroyed = world.diagnostics().explosionStats.destroyed;
    result.probes = world.diagnostics().explosionStats.probes;
    result.health = victim->health();
    return result;
  };

  const Result fast = run(false);
  const Result slow = run(true);
  if (fast.blocks != slow.blocks)
    fail("2-bit grid changes the exploded block set");
  if (fast.destroyed != slow.destroyed)
    fail("2-bit grid changes the destroyed count");
  if (fast.health != slow.health)
    fail("2-bit grid changes the entity damage");
  // 开关必须真的生效，否则上面的比较没有区分力。
  if (!(fast.probes < slow.probes))
    fail("grid toggle did not take effect (probe counts are equal)");
}
// 窗口建好之后再写方块（含调色板扩容）也必须立即可见：逐格读现读 storage/nonEmpty；
// isAllAir* 只把“构造时已知非空气”的区段位当保守提示，其余区段一律现读。
void readsStayLiveAcrossWritesAndGrowth() {
  World world;
  loadChunks(world, -1, 1);
  const int y = world.minY() + 8;
  const int sectionY = world.minY() >> 4;

  const LocalSectionCache<2, 2, 2> cache(world, -1, world.minY(), -1);
  if (!cache.isAllAir())
    fail("fresh window must be all air");
  if (!cache.isAllAirInBox(0, y, 0, 0, y, 0))
    fail("fresh window box must be all air");
  if (world.sectionStorageBitsForTest(0, sectionY, 0) != 0)
    fail("empty section must not own storage");

  // 1) 构造之后的写入：逐格读和摘要都要翻转。
  world.setBlock({0, y, 0}, Blocks::STONE.defaultState(), 0);
  if (cache.getStateId(0, y, 0) != Blocks::STONE.defaultState().id())
    fail("cached read must see a block written after the window was built");
  if (cache.isAllAir())
    fail("isAllAir must see a block written after the window was built");
  if (cache.isAllAirInBox(0, y, 0, 0, y, 0))
    fail("isAllAirInBox must see a block written after the window was built");
  // 同一区段里另一格（区段粒度，按设计保守为 false），以及另一区段的空格。
  if (cache.isAllAirInBox(8, y, 8, 8, y, 8))
    fail("isAllAirInBox is section-granular and must report the written section");
  if (!cache.isAllAirInBox(8, y, -8, 8, y, -8))
    fail("untouched section must stay all air");

  // 2) 调色板扩容（1 -> 2 -> 4 bit）期间窗口读仍返回最新状态。
  const BlockState expected[] = {Blocks::STONE.defaultState(),
                                 Blocks::GLASS.defaultState(),
                                 Blocks::DIRT.defaultState(),
                                 Blocks::STONE_SLAB.defaultState(),
                                 Blocks::WATER.defaultState()};
  for (int i = 0; i < 5; ++i)
    world.setBlock({i, y, 0}, expected[i], 0);
  const std::uint8_t grownBits =
      world.sectionStorageBitsForTest(0, sectionY, 0);
  if (grownBits < 4)
    fail("palette must have grown past single-digit widths in this case");
  for (int i = 0; i < 5; ++i)
    if (cache.getStateId(i, y, 0) != expected[i].id())
      fail("cached read must survive palette growth at x=" +
           std::to_string(i));

  // 3) 构造时已有方块的窗口：删空之后逐格读立即变空气；isAllAir 现读为 true，
  //    而区段位提示让 isAllAirInBox 保守返回 false（文档化语义，安全方向）。
  const LocalSectionCache<2, 2, 2> solid(world, -1, world.minY(), -1);
  if (solid.isAllAir())
    fail("window built on non-air sections must not be all air");
  for (int i = 0; i < 5; ++i)
    world.setBlock({i, y, 0}, Blocks::AIR.defaultState(), 0);
  if (solid.getStateId(3, y, 0) != 0)
    fail("cached read must see removals made after the window was built");
  if (!solid.isAllAir())
    fail("isAllAir must see removals made after the window was built");
  if (solid.isAllAirInBox(3, y, 0, 3, y, 0))
    fail("section-level hint must stay conservative after removals");
  if (!solid.isAllAirInBox(-16, y, -16, -16, y, -16))
    fail("untouched section must still report all air");
}

void fluidStatePredicateMatchesAllRegisteredStates() {
  const std::size_t total = registeredStateCount();
  for (std::size_t id = 0; id < total; ++id) {
    const BlockState state =
        BlockState::fromId(static_cast<BlockState::Id>(id));
    const bool expected =
        !fluidStateOf(state).isEmpty() ||
        (isWaterloggedHost(state) && waterloggedOf(state));
    if (blockStateHasFluid(static_cast<BlockState::Id>(id)) != expected)
      fail("blockStateHasFluid mismatch for state " + std::string(state.name()) +
           " id=" + std::to_string(id));
  }

  const BlockState water0 = Blocks::WATER.defaultState();
  const BlockState waterFlow =
      water0.with(PropertyKind::Level, std::uint8_t{3});
  const BlockState lava0 = Blocks::LAVA.defaultState();
  const BlockState lavaFlow =
      lava0.with(PropertyKind::Level, std::uint8_t{5});
  const BlockState wetSlab =
      Blocks::STONE_SLAB.defaultState().with(PropertyKind::Waterlogged, 1);
  const BlockState drySlab =
      Blocks::STONE_SLAB.defaultState().with(PropertyKind::Waterlogged, 0);

  if (blockStateHasFluid(0) || blockStateHasFluid(Blocks::STONE.defaultState().id()) ||
      blockStateHasFluid(drySlab.id()))
    fail("dry states must not report fluid");
  for (const BlockState &wet :
       {water0, waterFlow, lava0, lavaFlow, wetSlab,
        Blocks::BUBBLE_COLUMN.defaultState(), Blocks::KELP.defaultState(),
        Blocks::KELP_PLANT.defaultState(), Blocks::SEAGRASS.defaultState(),
        Blocks::TALL_SEAGRASS.defaultState()}) {
    if (!blockStateHasFluid(wet.id()))
      fail("fluid-bearing state must report fluid: " + std::string(wet.name()));
  }
}

void sectionFluidCountTracksAllMutationsAndPromotions() {
  const BlockState air = Blocks::AIR.defaultState();
  const BlockState stone = Blocks::STONE.defaultState();
  const BlockState water = Blocks::WATER.defaultState();
  const BlockState lava = Blocks::LAVA.defaultState();
  const BlockState wetSlab =
      Blocks::STONE_SLAB.defaultState().with(PropertyKind::Waterlogged, 1);
  const BlockState drySlab =
      Blocks::STONE_SLAB.defaultState().with(PropertyKind::Waterlogged, 0);

  // 1. BlockSection::set transitions & share()
  {
    BlockSection sec;
    if (sec.fluidCount != 0 || sec.hasFluid())
      fail("fresh BlockSection must have fluidCount == 0");

    sec.set(10, water.id());
    if (sec.fluidCount != 1 || !sec.hasFluid())
      fail("air -> water must set fluidCount == 1");

    sec.set(10, lava.id());
    if (sec.fluidCount != 1)
      fail("water -> lava must keep fluidCount == 1");

    sec.set(10, wetSlab.id());
    if (sec.fluidCount != 1)
      fail("lava -> waterlogged=true slab must keep fluidCount == 1");

    sec.set(10, drySlab.id());
    if (sec.fluidCount != 0 || sec.hasFluid())
      fail("waterlogged=true -> waterlogged=false must decrement fluidCount to 0");

    sec.set(20, water.id());
    sec.set(20, stone.id());
    if (sec.fluidCount != 0 || sec.hasFluid())
      fail("water -> stone must decrement fluidCount to 0");

    sec.set(30, wetSlab.id());
    sec.set(31, lava.id());
    BlockSection shared = sec.share();
    if (shared.fluidCount != 2 || !shared.hasFluid())
      fail("share() must preserve fluidCount");

    sec.set(30, air.id());
    sec.set(31, air.id());
    if (sec.fluidCount != 0 || sec.hasFluid())
      fail("clearing all fluid cells must return fluidCount to 0");
  }

  // 2. Single-value fill & single -> storage transition
  {
    BlockSection uniform;
    uniform.setSingleValue(water.id());
    uniform.nonEmpty = kLightVolume;
    uniform.initSingleRandomTick(water.id());
    if (uniform.fluidCount != kLightVolume || !uniform.hasFluid())
      fail("initSingleRandomTick(water) must set fluidCount == 4096");

    uniform.set(0, stone.id());
    if (uniform.fluidCount != kLightVolume - 1)
      fail("replacing one cell in uniform water section must leave 4095");

    BlockSection dryUniform;
    dryUniform.setSingleValue(drySlab.id());
    dryUniform.nonEmpty = kLightVolume;
    dryUniform.initSingleRandomTick(drySlab.id());
    if (dryUniform.fluidCount != 0 || dryUniform.hasFluid())
      fail("initSingleRandomTick(drySlab) must leave fluidCount == 0");
  }

  // 3. World::importSectionBlocks, rawSetBlock, setBlock, and installGeneratedProtoChunk
  {
    World world;
    world.loadChunk(0, 0);
    std::array<BlockState::Id, 3> pal{air.id(), water.id(), wetSlab.id()};
    std::array<std::uint16_t, kLightVolume> indices{};
    indices[0] = 1;
    indices[5] = 2;
    indices[10] = 1;
    world.importSectionBlocks(0, 0, 4, pal, indices);
    if (world.sectionFluidCountForTest(0, 4, 0) != 3)
      fail("importSectionBlocks multi-palette must compute fluidCount == 3");

    world.rawSetBlock({1, 64, 0}, lava);
    if (world.sectionFluidCountForTest(0, 4, 0) != 4)
      fail("rawSetBlock must increment fluidCount");

    world.setBlock({5, 64, 0}, drySlab, 0);
    if (world.sectionFluidCountForTest(0, 4, 0) != 3)
      fail("setBlock waterlogged=true -> false must decrement fluidCount");

    std::array<BlockState::Id, 1> singleWater{water.id()};
    world.importSectionBlocks(0, 0, 5, singleWater, indices);
    if (world.sectionFluidCountForTest(0, 5, 0) != kLightVolume)
      fail("importSectionBlocks single water palette must set fluidCount == 4096");

    // Generated ProtoChunk promotion preserves exact fluidCount
    auto proto = std::make_shared<worldgen::ProtoChunk>(
        ChunkTicketPos{1, 0}, world.minY(), world.maxY() - world.minY());
    proto->setBlockState(16, 64, 0, water);
    proto->setBlockState(17, 64, 0, wetSlab);
    proto->setBlockState(18, 64, 0, drySlab);
    if (!world.installGeneratedProtoChunk(proto))
      fail("installGeneratedProtoChunk must succeed");
    if (world.sectionFluidCountForTest(1, 4, 0) != 2)
      fail("promoted chunk section must preserve fluidCount == 2");
    world.setBlock({16, 64, 0}, stone, 0);
    if (world.sectionFluidCountForTest(1, 4, 0) != 1)
      fail("post-promotion setBlock must update fluidCount");
  }
}

void palettedContainerAndCompactionTests() {
  // 1) BlockPalettedContainer widening: Single -> 1 -> 2 -> 4 -> 8 -> Direct16
  //    and down-packing via compact(): Direct16 -> 8 -> 4 -> 2 -> 1 -> Single.
  BlockPalettedContainer bc(0u);
  if (!bc.isSingle() || bc.bits() != 0)
    fail("fresh BlockPalettedContainer must be single-value");

  std::vector<BlockState::Id> distinct;
  distinct.reserve(270);
  for (BlockState::Id sid = 1; sid <= 270; ++sid)
    distinct.push_back(sid);

  // 2 states (0 + distinct[0]) -> 1 bit (when compactStart=true)
  bc.set(0, distinct[0], /*compactStart=*/true);
  if (bc.bits() != 1)
    fail("2 distinct states must use 1-bit storage");

  // 3 states -> 2 bits
  bc.set(1, distinct[1], /*compactStart=*/true);
  if (bc.bits() != 2)
    fail("3 distinct states must use 2-bit storage");

  // 5 states -> 4 bits
  for (std::size_t i = 2; i < 5; ++i)
    bc.set(i, distinct[i], /*compactStart=*/true);
  if (bc.bits() != 4)
    fail("6 distinct states must use 4-bit storage");

  // 17 states -> 8 bits
  for (std::size_t i = 5; i < 17; ++i)
    bc.set(i, distinct[i], /*compactStart=*/true);
  if (bc.bits() != 8)
    fail("18 distinct states must use 8-bit storage");

  // 257 states -> Direct 16-bit
  for (std::size_t i = 17; i < 260; ++i)
    bc.set(i, distinct[i], /*compactStart=*/true);
  if (bc.bits() != 16 || !bc.storage() || !bc.storage()->isDirect() ||
      bc.storage()->paletteSize != 0)
    fail("261 distinct states must widen to Direct 16-bit");
  for (std::size_t i = 0; i < 260; ++i) {
    if (bc.get(i) != distinct[i])
      fail("Direct16 cell mismatch");
  }
  if (bc.get(4095) != 0u)
    fail("Direct16 untouched cell must stay 0");

  // Overwrite cells 20..259 back to 0 -> 21 distinct states -> compact to 8-bit
  for (std::size_t i = 20; i < 260; ++i)
    bc.set(i, 0u);
  if (!bc.compact() || bc.bits() != 8 || bc.storage()->isDirect())
    fail("Direct16 with 21 states must compact down to 8-bit");
  for (std::size_t i = 0; i < 20; ++i)
    if (bc.get(i) != distinct[i])
      fail("8-bit compacted cell mismatch");

  // Overwrite cells 5..19 back to 0 -> 6 distinct states -> compact to 4-bit
  for (std::size_t i = 5; i < 20; ++i)
    bc.set(i, 0u);
  if (!bc.compact() || bc.bits() != 4)
    fail("8-bit with 6 states must compact down to 4-bit");

  // Overwrite cells 2..4 back to 0 -> 3 distinct states -> compact to 2-bit
  for (std::size_t i = 2; i < 5; ++i)
    bc.set(i, 0u);
  if (!bc.compact() || bc.bits() != 2)
    fail("4-bit with 3 states must compact down to 2-bit");

  // Overwrite cell 1 back to 0 -> 2 distinct states -> compact to 1-bit
  bc.set(1, 0u);
  if (!bc.compact() || bc.bits() != 1)
    fail("2-bit with 2 states must compact down to 1-bit");

  // Overwrite cell 0 back to 0 -> 1 distinct state -> collapse to SingleValue
  bc.set(0, 0u);
  if (!bc.compact() || !bc.isSingle() || bc.storage() != nullptr ||
      bc.singleValue() != 0u)
    fail("1-bit with 1 state must collapse to SingleValue");

  // 2) BlockSection::compact preserves tickingBlockCount + tickingMask + nonEmpty
  {
    BlockSection sec;
    const BlockState::Id grass = Blocks::GRASS_BLOCK.defaultState().id();
    const BlockState::Id stone = Blocks::STONE.defaultState().id();
    const BlockState::Id dirt = Blocks::DIRT.defaultState().id();
    const BlockState::Id oak = Blocks::OAK_LOG.defaultState().id();
    const BlockState::Id sand = Blocks::SAND.defaultState().id();
    sec.set(0, grass, /*compact=*/true);
    sec.set(1, stone, /*compact=*/true);
    sec.set(2, dirt, /*compact=*/true);
    sec.set(3, oak, /*compact=*/true);
    sec.set(4, sand, /*compact=*/true);
    if (sec.blocks.bits() != 4 || sec.tickingBlockCount != 1)
      fail("BlockSection must widen to 4-bit and track tickingBlockCount == 1");
    // Remove stone/dirt/oak/sand -> only air + grass remain
    sec.set(1, 0u, /*compact=*/true);
    sec.set(2, 0u, /*compact=*/true);
    sec.set(3, 0u, /*compact=*/true);
    sec.set(4, 0u, /*compact=*/true);
    if (!sec.compact() || sec.blocks.bits() != 1)
      fail("BlockSection::compact must shrink 4-bit to 1-bit");
    if (sec.tickingBlockCount != 1 || sec.nonEmpty != 1)
      fail("BlockSection::compact must preserve counters");
    BlockState::Id tickSid = 0;
    if (!sec.tryGetRandomlyTicking(0, tickSid) || tickSid != grass)
      fail("BlockSection::compact must rebuild BlockPaletteExtra::tickingMask");
    if (sec.tryGetRandomlyTicking(1, tickSid))
      fail("air cell must not report randomly ticking after compact");
  }

  // 3) World periodic compaction compacts dirty sections back to SingleValue.
  {
    World world;
    world.loadChunk(0, 0);
    const BlockState stone = Blocks::STONE.defaultState();
    const BlockState dirt = Blocks::DIRT.defaultState();
    const BlockState oak = Blocks::OAK_LOG.defaultState();
    const BlockState sand = Blocks::SAND.defaultState();
    const BlockState glass = Blocks::GLASS.defaultState();
    // Fill section y=0..15 with 5 block types -> 4-bit storage
    world.setBlock({0, 0, 0}, stone, 0);
    world.setBlock({1, 0, 0}, dirt, 0);
    world.setBlock({2, 0, 0}, oak, 0);
    world.setBlock({3, 0, 0}, sand, 0);
    world.setBlock({4, 0, 0}, glass, 0);
    const BlockSection *sec = world.loadedSectionAt(Pos{0, 0, 0});
    if (!sec || sec->blocks.bits() != 4)
      fail("world section must be 4-bit after 5 block types");
    // Clear 4 blocks leaving only stone + air -> periodic compact shrinks to 1-bit
    world.setBlock({1, 0, 0}, Blocks::AIR.defaultState(), 0);
    world.setBlock({2, 0, 0}, Blocks::AIR.defaultState(), 0);
    world.setBlock({3, 0, 0}, Blocks::AIR.defaultState(), 0);
    world.setBlock({4, 0, 0}, Blocks::AIR.defaultState(), 0);
    const std::size_t compacted = world.compactDirtyBlockSections(16);
    if (compacted == 0 || sec->blocks.bits() != 1)
      fail("compactDirtyBlockSections must shrink section from 4-bit to 1-bit");
    if (world.getBlock({0, 0, 0}) != stone ||
        world.getBlock({1, 0, 0}) != Blocks::AIR.defaultState())
      fail("block values must remain exact after World compaction");
  }

  // 4) BiomePalettedContainer widening & compacting: Single -> 1 -> 2 -> 4 -> Direct16 -> Single
  {
    BiomePalettedContainer bio(BiomeId{1});
    if (!bio.isSingle() || bio.get(0) != 1u || bio.get(63) != 1u)
      fail("fresh BiomePalettedContainer must be single-value");
    for (std::size_t i = 0; i < 17; ++i)
      bio.set(i, static_cast<BiomeId>(i + 2));
    if (bio.bits() != 16 || !bio.storage() || !bio.storage()->isDirect())
      fail("18 distinct biomes must widen to Direct 16-bit");
    for (std::size_t i = 0; i < 17; ++i)
      if (bio.get(i) != static_cast<BiomeId>(i + 2))
        fail("Biome Direct16 mismatch");
    for (std::size_t i = 1; i < 17; ++i)
      bio.set(i, BiomeId{1});
    if (!bio.compact() || bio.bits() != 1)
      fail("Biome Direct16 with 2 values must compact to 1-bit");
    bio.set(0, BiomeId{1});
    if (!bio.compact() || !bio.isSingle() || bio.storage() != nullptr)
      fail("Biome 1-bit with 1 value must collapse to SingleValue");
  }
}
} // namespace

int main() {
  readParityAcrossChunkBoundaries();
  allAirInBoxIsSoundAndSectionExact();
  explosionGridStaysInsideSectionCacheWindow();
  collisionShellTracksMutations();
  sharedSweepMatchesDirectionalClipping();
  collideSeesAcrossChunkBoundaries();
  explosionGridMatchesSlowPath();
  readsStayLiveAcrossWritesAndGrowth();
  fluidStatePredicateMatchesAllRegisteredStates();
  sectionFluidCountTracksAllMutationsAndPromotions();
  palettedContainerAndCompactionTests();
  return 0;
}
