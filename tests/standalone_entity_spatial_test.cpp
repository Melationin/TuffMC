#include "tuff/core/allocator.hpp"
#include "tuff/simulation/entity_queries.hpp"
#include "tuff/simulation/entity_spatial_index.hpp"

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <iostream>
#include <limits>
#include <set>
#include <type_traits>
#include <vector>

using namespace tuff;

namespace {

struct TestSpatialEntity;
struct TestSpatialTraits;

using TestBucket = EntitySectionBucketOf<TestSpatialEntity, TestSpatialTraits>;
using TestStorage = EntitySectionStorageOf<TestSpatialEntity, TestSpatialTraits>;

static_assert(!std::is_copy_constructible_v<TestBucket>);
static_assert(!std::is_copy_assignable_v<TestBucket>);
static_assert(!std::is_move_constructible_v<TestBucket>);
static_assert(!std::is_move_assignable_v<TestBucket>);

static_assert(!std::is_copy_constructible_v<TestStorage>);
static_assert(!std::is_copy_assignable_v<TestStorage>);
static_assert(!std::is_move_constructible_v<TestStorage>);
static_assert(!std::is_move_assignable_v<TestStorage>);

struct TestSpatialEntity {
  static constexpr std::uint32_t kInvalidIndex =
      std::numeric_limits<std::uint32_t>::max();

  int id = 0;
  std::uint64_t sectionKey = 0;
  TestBucket *bucket = nullptr;
  std::uint32_t slotIndex = kInvalidIndex;

  Aabb bounds{};
  double posX = 0.0;
  double posZ = 0.0;
  bool active = true;
  bool pushable = false;
  bool hardCollider = false;
  bool minecart = false;
  bool item = false;
  bool simplePushTarget = false;
  std::uint16_t typeId = TestBucket::kUnknownTypeId;
};

struct TestSpatialTraits {
  static void bindSlot(TestSpatialEntity &entity, std::uint64_t sectionKey,
                       TestBucket *bucket, std::uint32_t index) noexcept {
    entity.sectionKey = sectionKey;
    entity.bucket = bucket;
    entity.slotIndex = index;
  }

  static void updateSlotIndex(TestSpatialEntity &entity,
                              std::uint32_t index) noexcept {
    entity.slotIndex = index;
  }

  static void clearSlotIfMatches(TestSpatialEntity &entity,
                                 const TestBucket *bucket) noexcept {
    if (entity.bucket == bucket) {
      entity.bucket = nullptr;
      entity.slotIndex = TestSpatialEntity::kInvalidIndex;
    }
  }

  static void clearSlot(TestSpatialEntity &entity) noexcept {
    entity.bucket = nullptr;
    entity.slotIndex = TestSpatialEntity::kInvalidIndex;
  }

  static std::uint32_t slotIndex(const TestSpatialEntity &entity) noexcept {
    return entity.slotIndex;
  }

  static EntitySpatialState
  captureState(const TestSpatialEntity &entity) noexcept {
    EntitySpatialState state{};
    state.bounds = entity.bounds;
    state.posX = entity.posX;
    state.posZ = entity.posZ;
    state.isActive = entity.active;
    state.isPushable = entity.pushable;
    state.isHardCollider = entity.hardCollider;
    state.isMinecart = entity.minecart;
    state.isItem = entity.item;
    state.isSimplePushTarget = entity.simplePushTarget;
    state.typeId = entity.typeId;
    return state;
  }
};

TestSpatialEntity makeEntity(int id, double x, double y, double z,
                             std::uint16_t typeId = 1u, bool active = true,
                             bool pushable = true, bool hardCollider = false) {
  TestSpatialEntity e;
  e.id = id;
  e.posX = x;
  e.posZ = z;
  e.bounds = {x - 0.3, y, z - 0.3, x + 0.3, y + 1.8, z + 0.3};
  e.active = active;
  e.pushable = pushable;
  e.hardCollider = hardCollider;
  e.simplePushTarget = active && pushable && !hardCollider;
  e.typeId = typeId;
  return e;
}

void testSectionKeyCodec() {
  struct Case {
    int x;
    int y;
    int z;
  };
  const Case cases[] = {
      {0, 0, 0},
      {1, 4, 2},
      {-1, -1, -1},
      {-17, -4, 35},
      {123456, 127, -654321},
      {-(1 << 25), -2048, -(1 << 25)},
      {(1 << 25) - 1, 2047, (1 << 25) - 1},
      {-(1 << 25), 2047, (1 << 25) - 1},
      {(1 << 25) - 1, -2048, -(1 << 25)},
  };
  for (const Case &c : cases) {
    const std::uint64_t key = sectionPosKey(c.x, c.y, c.z);
    assert(sectionKeyX(key) == c.x);
    assert(sectionKeyY(key) == c.y);
    assert(sectionKeyZ(key) == c.z);
  }

  assert(blockToSection(0.0) == 0);
  assert(blockToSection(15.99) == 0);
  assert(blockToSection(16.0) == 1);
  assert(blockToSection(-0.01) == -1);
  assert(blockToSection(-16.0) == -1);
  assert(blockToSection(-16.01) == -2);

  const Vec3 pos{-17.5, -64.25, 32.1};
  const std::uint64_t posKey = entitySectionKey(pos);
  assert(sectionKeyX(posKey) == -2);
  assert(sectionKeyY(posKey) == -5);
  assert(sectionKeyZ(posKey) == 2);

  const std::uint64_t colA = entityColumnKey(-12, 34);
  const std::uint64_t colB = entityColumnKey(34, -12);
  assert(colA != colB);
  assert(entitySpatialIndexVersion() >= 1);
}

void testBucketInlineAndOverflowCompactAndTypePlanes() {
  const std::uint64_t secKey = sectionPosKey(1, 4, -2);
  // 实体存储必须在 storage 之前声明，保证逆序析构时先析构 storage 再释放实体。
  std::vector<TestSpatialEntity> smallBatch(40);
  std::vector<TestSpatialEntity> extraBatch(110);
  TestStorage storage;

  // 1) <= 64 实体走 inlineWord（overflowWords 为空）
  for (int i = 0; i < 40; ++i) {
    smallBatch[i] = makeEntity(i, 16.5 + i * 0.1, 64.0, -31.5,
                               static_cast<std::uint16_t>((i % 3) + 1));
    storage.addEntity(smallBatch[i], secKey);
  }
  const TestBucket *bucket = storage.getSection(secKey);
  assert(bucket != nullptr);
  assert(bucket->size() == 40u);
  assert(bucket->liveCount() == 40u);
  assert(bucket->wordCount() == 1u);
  assert(bucket->active.overflowWords.empty());
  assert(bucket->pushable.overflowWords.empty());
  assert(bucket->hasType(1u));
  assert(bucket->hasType(2u));
  assert(bucket->hasType(3u));
  assert(!bucket->hasType(4u));

  // 2) 扩展到 150 个实体，触发 inlineWord -> overflowWords 迁移
  for (int i = 0; i < 110; ++i) {
    const std::uint16_t tid = (i < 5) ? 77u : static_cast<std::uint16_t>((i % 3) + 1);
    extraBatch[i] = makeEntity(100 + i, 17.0, 65.0, -30.0, tid);
    storage.addEntity(extraBatch[i], secKey);
  }
  assert(bucket->size() == 150u);
  assert(bucket->liveCount() == 150u);
  assert(bucket->wordCount() == 3u);
  assert(!bucket->active.overflowWords.empty());
  assert(!bucket->pushable.overflowWords.empty());
  assert(bucket->hasType(77u));
  assert(bucket->findTypePlane(77u) != nullptr);
  assert(bucket->findTypePlane(77u)->count == 5u);

  // 移除全部 typeId == 77 的实体，留下类型墓碑
  for (int i = 0; i < 5; ++i) {
    storage.removeFromBucket(extraBatch[i], secKey, extraBatch[i].bucket);
    assert(extraBatch[i].bucket == nullptr);
    assert(extraBatch[i].slotIndex == TestSpatialEntity::kInvalidIndex);
  }
  assert(!bucket->hasType(77u));
  assert(bucket->findTypePlane(77u) == nullptr);
  assert(bucket->hasDeadTypePlanes());
  assert(storage.compactPeriodic());
  assert(!bucket->hasDeadTypePlanes());

  // 3) 删到只剩 <= 64 个实体，触发 compact() 从 overflowWords 缩回 inlineWord，且保持插入序
  std::vector<int> expectedOrder;
  for (int i = 0; i < 40; ++i) {
    if (i % 2 == 0) {
      expectedOrder.push_back(smallBatch[i].id);
    } else {
      storage.removeFromBucket(smallBatch[i], secKey, smallBatch[i].bucket);
    }
  }
  for (int i = 5; i < 110; ++i) {
    if (i >= 95) {
      expectedOrder.push_back(extraBatch[i].id);
    } else {
      storage.removeFromBucket(extraBatch[i], secKey, extraBatch[i].bucket);
    }
  }
  assert(expectedOrder.size() == 35u);
  assert(bucket->liveCount() == 35u);
  assert(bucket->size() == 37u);
  assert(bucket->active.overflowWords.empty());
  assert(bucket->pushable.overflowWords.empty());
  assert(bucket->simplePushTarget.overflowWords.empty());

  TestBucket *mutBucket = const_cast<TestBucket *>(bucket);
  mutBucket->compact();
  assert(bucket->size() == 35u);
  assert(bucket->liveCount() == 35u);

  for (std::size_t i = 0; i < bucket->size(); ++i) {
    assert(bucket->entities[i] != nullptr);
    assert(bucket->entities[i]->id == expectedOrder[i]);
    assert(bucket->entities[i]->slotIndex == i);
    assert(bucket->entities[i]->bucket == bucket);
  }

  // 验证高水位容量收缩接口
  mutBucket->entities.reserve(256u);
  mutBucket->boxes.reserve(256u);
  mutBucket->posXZ.reserve(256u);
  mutBucket->typeIds.reserve(256u);
  assert(mutBucket->shrinkExcessCapacity());
}

void testFastAndSlowPathOrderEquivalence() {
  struct SecCoord {
    int sx;
    int sy;
    int sz;
  };
  const SecCoord coords[] = {
      {-2, -10, -2},
      {-2, 0, -1},
      {-1, -1, -1},
      {-1, 5, 0},
      {0, -32, 0},
      {0, 0, 0},
      {0, 31, 1},
      {1, -3, -2},
      {1, 12, 1},
      {1, 2, 0},
  };
  // 先声明实体存储再声明 storage，保证析构顺序安全。
  std::vector<TestSpatialEntity> entities(sizeof(coords) / sizeof(coords[0]));
  TestSpatialEntity highEntity = makeEntity(1001, 8.0, 40 * 16.0 + 2.0, 8.0, 5u);
  TestSpatialEntity lowEntity = makeEntity(1002, -8.0, -40 * 16.0 + 2.0, -8.0, 5u);
  TestStorage storage;
  for (std::size_t i = 0; i < entities.size(); ++i) {
    const SecCoord c = coords[i];
    entities[i] = makeEntity(static_cast<int>(i + 1), c.sx * 16.0 + 4.0,
                             c.sy * 16.0 + 4.0, c.sz * 16.0 + 4.0, 5u);
    storage.addEntity(entities[i], sectionPosKey(c.sx, c.sy, c.sz));
  }

  auto collectKeys = [&](const Aabb &queryBox, bool useFast) {
    std::vector<std::uint64_t> visited;
    auto visitor = [&](const TestBucket &b) {
      assert(!b.empty());
      visited.push_back(b.entities.front()->sectionKey);
    };
    if (useFast)
      storage.forEachAccessibleNonEmptySection(queryBox, visitor);
    else
      storage.forEachAccessibleNonEmptySectionSlow(queryBox, visitor);
    return visited;
  };

  // 真正命中快路径：扩展后 x in [-2, 1] (4列)、z in [-2, 1] (4列) => 16 <= 32 列，
  // 且 yMin = floor(-508 - 4)/16 = -32 >= -32，yMax = floor(496)/16 = 31 <= 31。
  const Aabb trueFastPathBox{-16.0, -508.0, -16.0, 16.0, 496.0, 16.0};
  assert(blockToSection(trueFastPathBox.minX - 2.0) == -2);
  assert(blockToSection(trueFastPathBox.maxX + 2.0) == 1);
  assert(blockToSection(trueFastPathBox.minZ - 2.0) == -2);
  assert(blockToSection(trueFastPathBox.maxZ + 2.0) == 1);
  assert(blockToSection(trueFastPathBox.minY - 4.0) == -32);
  assert(blockToSection(trueFastPathBox.maxY) == 31);
  const std::vector<std::uint64_t> fastOrder = collectKeys(trueFastPathBox, true);
  const std::vector<std::uint64_t> slowOrder = collectKeys(trueFastPathBox, false);
  assert(fastOrder.size() == entities.size());
  assert(fastOrder == slowOrder);

  // 跨 Z=0 的 forEachSectionInChunkRange 快路径顺序验证（z >= 0 先于 z < 0）。
  std::vector<std::uint64_t> chunkRangeOrder;
  storage.forEachSectionInChunkRange(-2, 1, -2, 1, [&](const TestBucket &b) {
    chunkRangeOrder.push_back(b.entities.front()->sectionKey);
  });
  assert(chunkRangeOrder == slowOrder);

  // 加入越界 Y（sy = 40 与 sy = -40），触发 outOfRangeYCount_ > 0 并验证回退等价性
  const std::uint64_t highKey = sectionPosKey(0, 40, 0);
  const std::uint64_t lowKey = sectionPosKey(-1, -40, -1);
  storage.addEntity(highEntity, highKey);
  storage.addEntity(lowEntity, lowKey);

  const Aabb wideBox{-40.0, -700.0, -40.0, 40.0, 700.0, 40.0};
  const std::vector<std::uint64_t> fallbackFast = collectKeys(wideBox, true);
  const std::vector<std::uint64_t> fallbackSlow = collectKeys(wideBox, false);
  assert(fallbackFast.size() == entities.size() + 2u);
  assert(fallbackFast == fallbackSlow);

  // 提前中止回调验证
  std::vector<std::uint64_t> earlyFast;
  storage.forEachAccessibleNonEmptySection(wideBox, [&](const TestBucket &b) {
    earlyFast.push_back(b.entities.front()->sectionKey);
    return earlyFast.size() < 3u;
  });
  assert(earlyFast.size() == 3u);
  assert(earlyFast[0] == fallbackSlow[0]);
  assert(earlyFast[1] == fallbackSlow[1]);
  assert(earlyFast[2] == fallbackSlow[2]);

  // 移除越界 Y 实体后应自动清理区段并恢复快路径
  storage.removeFromBucket(highEntity, highKey, highEntity.bucket);
  storage.removeFromBucket(lowEntity, lowKey, lowEntity.bucket);
  assert(storage.getSection(highKey) == nullptr);
  assert(storage.getSection(lowKey) == nullptr);
  assert(collectKeys(trueFastPathBox, true) == slowOrder);
}

void testChunkVisibilityAndFlagCounters() {
  const std::uint64_t sec0 = sectionPosKey(2, 4, -3);
  const std::uint64_t sec1 = sectionPosKey(2, 5, -3);

  TestSpatialEntity e0 = makeEntity(1, 34.0, 64.0, -40.0, 10u, true, true, false);
  TestSpatialEntity e1 = makeEntity(2, 34.0, 80.0, -40.0, 11u, true, false, true);
  TestStorage storage;
  storage.addEntity(e0, sec0);
  storage.addEntity(e1, sec1);

  assert(storage.totalPushables() == 1u);
  assert(storage.totalHardColliders() == 1u);
  assert(storage.totalOfType(10u) == 1u);
  assert(storage.totalOfType(11u) == 1u);
  const std::uint16_t queryTypes[] = {9u, 11u};
  assert(storage.hasAnyOfTypes(queryTypes));

  // Hidden 屏蔽区段查询
  storage.setChunkVisibility(2, -3, EntitySectionVisibility::Hidden);
  assert(storage.hasExplicitChunkVisibility(2, -3));
  assert(storage.chunkVisibility(2, -3) == EntitySectionVisibility::Hidden);
  assert(!storage.isChunkTicking(2, -3));
  assert(!storage.getSection(sec0)->isAccessible());
  assert(!storage.getSection(sec1)->isAccessible());

  int visited = 0;
  const Aabb box{30.0, 60.0, -45.0, 38.0, 88.0, -35.0};
  storage.forEachAccessibleNonEmptySection(box, [&](const TestBucket &) {
    ++visited;
  });
  assert(visited == 0);

  // Tracked 对空间查询可见但非 Ticking
  storage.setChunkVisibility(2, -3, EntitySectionVisibility::Tracked);
  assert(storage.getSection(sec0)->isAccessible());
  assert(!storage.getSection(sec0)->isTicking());
  storage.forEachAccessibleNonEmptySection(box, [&](const TestBucket &) {
    ++visited;
  });
  assert(visited == 2);

  // clearChunkVisibility 恢复默认 Ticking
  assert(storage.clearChunkVisibility(2, -3));
  assert(!storage.clearChunkVisibility(2, -3));
  assert(!storage.hasExplicitChunkVisibility(2, -3));
  assert(storage.isChunkTicking(2, -3));
  assert(storage.getSection(sec0)->isTicking());

  // setFlag 精确增量维护（重复置位不重复增减）
  TestBucket &b0 = *e0.bucket;
  storage.setFlag(b0, e0.slotIndex, EntitySectionFlag::Pushable, true);
  assert(storage.totalPushables() == 1u);
  storage.setFlag(b0, e0.slotIndex, EntitySectionFlag::Pushable, false);
  assert(storage.totalPushables() == 0u);
  storage.setFlag(b0, e0.slotIndex, EntitySectionFlag::HardCollider, true);
  assert(storage.totalHardColliders() == 2u);
  storage.setFlag(b0, e0.slotIndex, EntitySectionFlag::Active, false);
  assert(storage.totalOfType(10u) == 0u);
  assert(!b0.hasType(10u));
  storage.setFlag(b0, e0.slotIndex, EntitySectionFlag::Active, true);
  assert(storage.totalOfType(10u) == 1u);
  assert(b0.hasType(10u));
}

void testRemoveEmptySectionAndForEachTrackedAndDestructorCleanup() {
  TestSpatialEntity e1 = makeEntity(1, 4.0, 64.0, 4.0, 3u);
  TestSpatialEntity e2 = makeEntity(2, 20.0, 64.0, 4.0, 4u);
  TestSpatialEntity foreign = makeEntity(3, 4.0, 64.0, 4.0, 5u);
  TestBucket foreignBucket;

  {
    TestStorage storage;
    const std::uint64_t k1 = sectionPosKey(0, 4, 0);
    const std::uint64_t k2 = sectionPosKey(1, 4, 0);
    storage.addEntity(e1, k1);
    storage.addEntity(e2, k2);
    assert(storage.sectionCount() == 2u);

    // 移除 e1 后 k1 变空并自动移除区段
    storage.removeFromBucket(e1, k1, e1.bucket);
    assert(e1.bucket == nullptr);
    assert(e1.slotIndex == TestSpatialEntity::kInvalidIndex);
    assert(storage.sectionCount() == 1u);
    assert(storage.getSection(k1) == nullptr);

    // forEachSectionInChunkRange 仅看到 k2
    int rangeCount = 0;
    storage.forEachSectionInChunkRange(0, 1, 0, 0, [&](const TestBucket &b) {
      ++rangeCount;
      assert(b.liveCount() == 1u);
      assert(b.entities[0] == &e2);
    });
    assert(rangeCount == 1);

    // 模拟另一个属于别的桶的实体指针出现在当前桶（验证 clearSlotIfMatches 不会误清其他桶绑定）
    TestBucket &b2 = storage.getOrCreateSection(k2);
    foreign.bucket = &foreignBucket;
    foreign.slotIndex = 7u;
    b2.append(foreign, foreign.bounds, foreign.posX, foreign.posZ, true, false,
              false, false, false, false, 5u);

    std::vector<int> seenIds;
    storage.forEachTrackedEntity([&](TestSpatialEntity &e) {
      seenIds.push_back(e.id);
    });
    assert((seenIds == std::vector<int>{2, 3}));
  }

  // storage 析构时：e2 被清理，foreign 仍保留指向 foreignBucket 的绑定
  assert(e2.bucket == nullptr);
  assert(e2.slotIndex == TestSpatialEntity::kInvalidIndex);
  assert(foreign.bucket == &foreignBucket);
  assert(foreign.slotIndex == 7u);
}

void testDeferredCompactionDuringIterationAndInactiveRetention() {
  // P1-1: 64 槽位剩 33 活跃实体，在空间遍历回调内移除实体不得同步触发 compact()
  // 导致缓存位图 word 访问 bucket.boxes[63] 越界；遍历结束后再延迟压缩收口。
  {
    const std::uint64_t secKey = sectionPosKey(0, 4, 0);
    std::vector<TestSpatialEntity> batch(64);
    TestStorage storage;
    for (int i = 0; i < 64; ++i) {
      batch[i] = makeEntity(i + 1, 8.0, 64.0, 8.0, 1u);
      storage.addEntity(batch[i], secKey);
    }
    // 先移除前 31 个，留下 33 个活跃实体（含第 63 号槽位）。
    for (int i = 0; i < 31; ++i) {
      storage.removeFromBucket(batch[i], secKey, batch[i].bucket);
    }
    const TestBucket *bucket = storage.getSection(secKey);
    assert(bucket != nullptr);
    assert(bucket->size() == 64u);
    assert(bucket->liveCount() == 33u);
    assert(batch[63].slotIndex == 63u);

    const Aabb query{0.0, 60.0, 0.0, 16.0, 72.0, 16.0};
    bool sawSlot63 = false;
    bool removedOneDuringVisit = false;
    storage.forEachAccessibleNonEmptySection(query, [&](const TestBucket &b) {
      const std::size_t words = b.wordCount();
      for (std::size_t w = 0; w < words; ++w) {
        std::uint64_t word = b.active.wordAt(w);
        while (word != 0ull) {
          const unsigned bit = static_cast<unsigned>(std::countr_zero(word));
          word &= (word - 1ull);
          const std::size_t idx = (w << 6u) | bit;
          assert(idx < b.boxes.size());
          assert(idx < b.entities.size());
          TestSpatialEntity *e = b.entities[idx];
          if (!e)
            continue;
          if (!removedOneDuringVisit) {
            removedOneDuringVisit = true;
            // 移除一个实体使活跃数降到 32（达到 <= 50% 压缩阈值），
            // 遍历期间必须延迟压缩，不得缩小 b.boxes。
            storage.removeFromBucket(*e, secKey, e->bucket);
            assert(b.size() == 64u);
          }
          if (idx == 63u)
            sawSlot63 = true;
        }
      }
    });
    assert(removedOneDuringVisit);
    assert(sawSlot63);
    // 遍历结束后延迟压缩应已完成。
    assert(bucket->size() == 32u);
    assert(bucket->liveCount() == 32u);
    assert(batch[63].slotIndex == 31u);
  }

  // P1-2: 同桶加入 A、B，将 A 设为非活跃后移除 B：
  // 不得因 active.empty() 提前销毁区段而让 A 持有悬空 bucket* 或遗留错误计数。
  {
    const std::uint64_t secKey = sectionPosKey(3, 4, 3);
    TestSpatialEntity a = makeEntity(10, 50.0, 64.0, 50.0, 2u, true, true, true);
    TestSpatialEntity b = makeEntity(11, 50.0, 64.0, 50.0, 2u, true, true, true);
    TestStorage storage;
    storage.addEntity(a, secKey);
    storage.addEntity(b, secKey);
    assert(storage.totalPushables() == 2u);
    assert(storage.totalHardColliders() == 2u);

    storage.setFlag(*a.bucket, a.slotIndex, EntitySectionFlag::Active, false);
    storage.removeFromBucket(b, secKey, b.bucket);

    // 区段仍保留（occupiedCount == 1），但 empty() == true（无活跃实体），A 绑定依然有效。
    const TestBucket *sec = storage.getSection(secKey);
    assert(sec != nullptr);
    assert(sec->empty());
    assert(sec->occupiedCount() == 1u);
    assert(a.bucket == sec);
    assert(storage.totalPushables() == 1u);
    assert(storage.totalHardColliders() == 1u);

    // 显式移除 A 后区段彻底回收，计数全部归零。
    storage.removeFromBucket(a, secKey, a.bucket);
    assert(a.bucket == nullptr);
    assert(storage.getSection(secKey) == nullptr);
    assert(storage.totalPushables() == 0u);
    assert(storage.totalHardColliders() == 0u);
  }
}

void testStandaloneQueries() {
  const Aabb box{0, 0, 0, 4, 5, 4};
  const auto key = entitySectionKey({1, 2, 3});
  std::vector<TestSpatialEntity> records;
  records.reserve(128);
  TestStorage storage;
  storage.setChunkVisibility(0, 0, EntitySectionVisibility::Ticking);
  auto add = [&](int id, std::uint16_t type) {
    auto &e = records.emplace_back(makeEntity(id, 1, 2, 3, type));
    e.minecart = id == 0 || id == 3;
    e.item = id == 0 || id == 66;
    storage.addEntity(e, key);
  };
  const std::uint16_t types[] = {191, 1, 2, 3, 4, 5, 6, 7, 128, 65, 1, 192};
  for (int i = 0; i < 67; ++i)
    add(i, types[i % 10]);
  const auto all = [](const auto &) { return true; };
  assert(sim::entitiesIn(storage, box, all).size() == 67);
  std::vector<int> seen;
  assert(sim::visitEntitiesOfTypes(storage, box, types, [&](auto &e) {
    seen.push_back(e.id);
    if (e.id == 0) {
      storage.removeFromBucket(records[1], key, records[1].bucket);
      storage.setFlag(*e.bucket, 2, EntitySectionFlag::Active, false);
      // Invalidate cached type-plane pointers before the second word.
      for (int i = 67; i < 110; ++i)
        add(i, i);
      add(110, 1);
    }
    return true;
  }));
  assert(seen.size() == 65 && seen.front() == 0);
  for (int i = 3; i <= 66; ++i)
    assert(seen[i - 2] == i);
  const auto hits = sim::entitiesIn(storage, box, all);
  assert(hits.size() == 109 && hits[1]->id == 3 && hits.back()->id == 110);
  seen.clear();
  const auto flags = static_cast<std::uint8_t>(EntitySectionFlag::Minecart) |
                     static_cast<std::uint8_t>(EntitySectionFlag::Item);
  assert(!sim::visitEntitiesInFlags(storage, box, flags, [&](auto &e) {
    seen.push_back(e.id);
    if (e.id == 0)
      storage.removeFromBucket(records[3], key, records[3].bucket);
    return e.id != 66;
  }));
  assert((seen == std::vector<int>{0, 66}));
  int count = 0;
  assert(!sim::visitEntitiesOfTypes(storage, box, types, [&](auto &) {
    ++count;
    return false;
  }));
  assert(count == 1);
  storage.setChunkVisibility(0, 0, EntitySectionVisibility::Hidden);
  assert(sim::entitiesIn(storage, box, all).empty());
  assert(
      sim::visitEntitiesInFlags(storage, box, 0, [](auto &) { return false; }));
}

void testStandaloneEntityCollisions() {
  auto hard = makeEntity(1, 1, 2, 3, 1, true, false, true);
  auto soft = makeEntity(2, 1, 2, 3);
  TestStorage storage;
  const auto key = entitySectionKey({1, 2, 3});
  storage.setChunkVisibility(0, 0, EntitySectionVisibility::Ticking);
  storage.addEntity(hard, key);
  storage.addEntity(soft, key);
  const auto all = [](const auto &) { return true; };
  const auto excludeHard = [&](const auto &e) { return &e != &hard; };
  const auto box = hard.bounds;
  assert(sim::hasEntityCollision(storage, box, false, all));
  assert(!sim::hasEntityCollision(storage, box, false, excludeHard));
  assert(sim::hasEntityCollision(storage, box, true, excludeHard));
  std::vector<ShapeBox> out;
  Aabb adjacent = box;
  adjacent.minX = box.maxX;
  adjacent.maxX += 1.0;
  sim::collectEntityCollisions(storage, adjacent, false, all, out);
  assert(out.size() == 1 && out[0].x1 == box.maxX);
  assert(!sim::hasEntityCollision(storage, adjacent, false, all));
  adjacent.minX -= kCollisionEps * 0.5;
  assert(!sim::hasEntityCollision(storage, adjacent, false, all));
  adjacent.minX -= kCollisionEps;
  assert(sim::hasEntityCollision(storage, adjacent, false, all));
  adjacent.maxX = adjacent.minX;
  sim::collectEntityCollisions(storage, adjacent, true, all, out);
  assert(out.size() == 1);
  assert(!sim::hasEntityCollision(storage, adjacent, true, all));
}

} // namespace

int main() {
  testStandaloneQueries();
  testStandaloneEntityCollisions();
  testSectionKeyCodec();
  testBucketInlineAndOverflowCompactAndTypePlanes();
  testFastAndSlowPathOrderEquivalence();
  testChunkVisibilityAndFlagCounters();
  testRemoveEmptySectionAndForEachTrackedAndDestructorCleanup();
  testDeferredCompactionDuringIterationAndInactiveRetention();
  std::cout << "standalone_entity_spatial_test passed\n";
  return 0;
}
