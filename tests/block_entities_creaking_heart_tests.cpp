#include "tuff/core/nbt.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/level/engine_types.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_game_rules.hpp"
#include "tuff/world/level/world_observers.hpp"

#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <type_traits>
#include <vector>

using namespace tuff;

// CreakingHeartBlockEntity（\`CreakingHeartBlockEntity.java\` +
// \`CreakingHeartBlock.java\`）行为断言：
//   1. \`creaking\` UUID 的 IntArray 往返；空状态不写键；extraNbt 保留。
//   2. 日志对齐状态迁移：uprooted -> dormant（白天，有原木）-> awake（夜间）。
//   3. 怪物生成开启 + 夜间 + 32 格内生存玩家时生成并绑定 Creaking；
//      原木消失 / 方块移除时拆除。
//   4. \`creakingHurt\` 在 natural=true 时向相邻苍白橡木原木喷树脂。
//   5. 距离模拟输出 0（未绑定）与 15..0 缩放。
//   6. 类型识别：不再是骨架类型且零虚表。
namespace {

const BlockState airState() { return Blocks::AIR.defaultState(); }

bool nbtEqual(const nbt::Tag &a, const nbt::Tag &b) {
  if (a.type() != b.type())
    return false;
  switch (a.type()) {
  case 0:
    return true;
  case 1:
  case 2:
  case 3:
  case 4:
    return a.asNumber() == b.asNumber();
  case 5:
  case 6:
    return a.asReal() == b.asReal();
  case 7:
    return a.asBytes() == b.asBytes();
  case 8:
    return a.asStringView() == b.asStringView();
  case 9: {
    if (a.listElementType() != b.listElementType() ||
        a.asList().size() != b.asList().size())
      return false;
    for (std::size_t i = 0; i < a.asList().size(); ++i)
      if (!nbtEqual(a.asList()[i], b.asList()[i]))
        return false;
    return true;
  }
  case 10: {
    const auto &ca = a.asCompound();
    const auto &cb = b.asCompound();
    if (ca.size() != cb.size())
      return false;
    auto ai = ca.begin();
    auto bi = cb.begin();
    for (; ai != ca.end(); ++ai, ++bi) {
      if (ai->first != bi->first || !nbtEqual(ai->second, bi->second))
        return false;
    }
    return true;
  }
  case 11:
    return a.asInts() == b.asInts();
  case 12:
    return a.asLongs() == b.asLongs();
  default:
    return false;
  }
}

const nbt::Tag *field(const nbt::Tag &tag, std::string_view key) {
  return tag.get(std::string(key));
}

void fillFloor(World &world, int minX, int maxX, int y, int minZ, int maxZ) {
  for (int x = minX; x <= maxX; ++x)
    for (int z = minZ; z <= maxZ; ++z) {
      world.loadChunk(x >> 4, z >> 4);
      world.rawSetBlock(Pos{x, y, z}, Blocks::STONE.defaultState());
    }
}

BlockState heartState(bool natural, std::string_view heartStateValue) {
  return Blocks::CREAKING_HEART.defaultState()
      .with("axis", "y")
      .with("natural", natural ? "true" : "false")
      .with("creaking_heart_state", heartStateValue);
}

std::shared_ptr<CreakingHeartBlockEntity>
placeHeart(World &world, Pos pos, bool natural = true,
           std::string_view state = "awake") {
  world.loadChunk(pos.x >> 4, pos.z >> 4);
  world.setBlock(pos, heartState(natural, state), 18);
  auto heart = creakingHeartEntityAt(world, pos);
  assert(heart != nullptr);
  return heart;
}

void tickHeart(World &world, Pos pos, int times = 1) {
  const BlockEntityTypeDesc &desc =
      blockEntityTypeDesc(BlockEntityType::CreakingHeart);
  assert(desc.tickServer != nullptr);
  for (int i = 0; i < times; ++i) {
    auto be = world.getBlockEntity(pos);
    if (!be)
      return;
    desc.tickServer(world, pos, world.getBlock(pos), *be);
  }
}

std::shared_ptr<ServerPlayer> spawnPlayer(World &world, Vec3 pos,
                                          const char *name = "Tester") {
  auto player = std::make_shared<ServerPlayer>(world, pos, name);
  player->creative = false;
  world.addEntity(player);
  return player;
}

std::shared_ptr<Creaking> addBoundCreaking(World &world, Pos heartPos,
                                           Vec3 position) {
  auto creaking = std::make_shared<Creaking>();
  creaking->setPos(position);
  creaking->onGround = true;
  creaking->setTransient(heartPos);
  world.addEntity(creaking);
  return creaking;
}

// ===========================================================================
// 1. NBT
// ===========================================================================
void testNbtRoundTrip() {
  // 空状态：不写 \`creaking\` 键，load -> save 逐字节恒等。
  {
    auto empty = blockEntityTypeDesc(BlockEntityType::CreakingHeart)
                     .create({4, 64, -9}, heartState(true, "uprooted"));
    assert(empty != nullptr);
    const nbt::Tag first = saveBlockEntityWithId(*empty);
    assert(field(first, "creaking") == nullptr);
    auto loaded = loadBlockEntityFromNbt(first, heartState(true, "uprooted"));
    assert(loaded != nullptr);
    assert(nbtEqual(first, saveBlockEntityWithId(*loaded)));
  }

  // 绑定 UUID：TAG_Int_Array，4 个 int32。
  {
    auto heart = std::make_shared<CreakingHeartBlockEntity>(
        Pos{3, 65, -7}, heartState(true, "awake"));
    heart->creakingUuid = std::array<std::int32_t, 4>{0x11223344, -7, 0, 42};
    const nbt::Tag saved = saveBlockEntityWithId(*heart);
    const nbt::Tag *uuid = field(saved, "creaking");
    assert(uuid != nullptr && uuid->isIntArray());
    assert(uuid->asInts().size() == 4);
    assert(uuid->asInts()[0] == 0x11223344);
    assert(uuid->asInts()[1] == -7);
    assert(uuid->asInts()[3] == 42);

    auto loaded =
        blockEntityCast<CreakingHeartBlockEntity>(
            loadBlockEntityFromNbt(saved, heartState(true, "awake")));
    assert(loaded != nullptr);
    assert(loaded->creakingUuid.has_value());
    assert(*loaded->creakingUuid == *heart->creakingUuid);
    assert(nbtEqual(saved, saveBlockEntityWithId(*loaded)));
  }

  // 未知键经 extraNbt 原样保留。
  {
    nbt::Tag tag = nbt::Tag::makeCompound();
    tag.put("id", nbt::Tag::makeString("minecraft:creaking_heart"));
    tag.put("x", nbt::Tag::makeInt(1));
    tag.put("y", nbt::Tag::makeInt(64));
    tag.put("z", nbt::Tag::makeInt(2));
    tag.put("creaking",
            nbt::Tag::makeIntArray({9, 8, 7, 6}));
    nbt::Tag unknown = nbt::Tag::makeCompound();
    unknown.put("nested", nbt::Tag::makeString("keep-me"));
    tag.put("CustomUnknown", std::move(unknown));

    auto loaded = loadBlockEntityFromNbt(tag, heartState(true, "awake"));
    assert(loaded != nullptr);
    const nbt::Tag saved = saveBlockEntityWithId(*loaded);
    const nbt::Tag *custom = field(saved, "CustomUnknown");
    assert(custom != nullptr && custom->isCompound());
    const nbt::Tag *nested = field(*custom, "nested");
    assert(nested != nullptr && nested->isString());
    assert(nested->asStringView() == "keep-me");
    assert(loaded->extraNbt != nullptr);
  }
}

// ===========================================================================
// 2. 日志对齐状态迁移
// ===========================================================================
void testLogAlignmentTransitions() {
  World world;
  world.setSeed(1234);
  world.rules.spawnMobs = false;
  fillFloor(world, -4, 4, 63, -4, 4);
  const Pos heartPos{0, 65, 0};

  auto heart = placeHeart(world, heartPos, true, "uprooted");
  // 没有原木：即使白天也保持 uprooted。
  world.setDayTime(6000);
  tickHeart(world, heartPos, 30);
  assert(world.getBlock(heartPos).getView("creaking_heart_state") ==
         "uprooted");

  // 放上、下两根同轴苍白橡木原木 -> 白天 dormant。
  world.setBlock(heartPos.relative(Direction::Down),
                 Blocks::PALE_OAK_LOG.defaultState(), 18);
  world.setBlock(heartPos.relative(Direction::Up),
                 Blocks::PALE_OAK_LOG.defaultState(), 18);
  tickHeart(world, heartPos, 30);
  assert(world.getBlock(heartPos).getView("creaking_heart_state") ==
         "dormant");

  // 夜间（26.1 CREAKING_ACTIVE 时间线 12600..23401）-> awake。
  world.setDayTime(18000);
  tickHeart(world, heartPos, 30);
  assert(world.getBlock(heartPos).getView("creaking_heart_state") == "awake");

  // 原木消失 -> uprooted。
  world.setBlock(heartPos.relative(Direction::Down), airState(), 18);
  world.setBlock(heartPos.relative(Direction::Up), airState(), 18);
  tickHeart(world, heartPos, 30);
  assert(world.getBlock(heartPos).getView("creaking_heart_state") ==
         "uprooted");
}

// ===========================================================================
// 3. 生成 / 绑定 / 拆除
// ===========================================================================
void testSpawnBindAndTearDown() {
  World world;
  world.setSeed(777);
  world.difficulty = Difficulty::Normal;
  world.rules.spawnMobs = true;
  world.rules.spawnMonsters = true;
  fillFloor(world, -20, 20, 63, -20, 20);
  world.setDayTime(18000);
  const Pos heartPos{0, 65, 0};
  world.setBlock(heartPos.relative(Direction::Down),
                 Blocks::PALE_OAK_LOG.defaultState(), 18);
  world.setBlock(heartPos.relative(Direction::Up),
                 Blocks::PALE_OAK_LOG.defaultState(), 18);
  auto heart = placeHeart(world, heartPos, true, "awake");
  spawnPlayer(world, Vec3{0.5, 64.0, 8.5});

  for (int i = 0; i < 200 && !heart->creakingUuid; ++i)
    tickHeart(world, heartPos);
  assert(heart->creakingUuid.has_value());
  assert(world.getBlock(heartPos).getView("creaking_heart_state") == "awake");

  std::shared_ptr<Creaking> bound;
  for (const auto &entity : world.entities) {
    if (!entity || entity->uuid != *heart->creakingUuid)
      continue;
    bound = std::dynamic_pointer_cast<Creaking>(entity);
  }
  assert(bound != nullptr);
  assert(bound->getHomePos().has_value());
  assert(*bound->getHomePos() == heartPos);
  assert(!bound->isRemoved());

  // 原木消失但守护者仍存活：对应 26.1 `updateCreakingState`（!hasRequiredLogs && creakingInfo == null），
  // 不应提前拆除活体守护者，也不应进入 uprooted。
  world.setBlock(heartPos.relative(Direction::Down), airState(), 18);
  world.setBlock(heartPos.relative(Direction::Up), airState(), 18);
  tickHeart(world, heartPos, 30);
  assert(heart->creakingUuid.has_value());
  assert(!bound->isRemoved());
  assert(world.getBlock(heartPos).getView("creaking_heart_state") == "awake");

  // 进入白天后守护者按常规规则消散，随后缺少原木且无绑定时才转入 uprooted。
  world.setDayTime(6000);
  tickHeart(world, heartPos, 60);
  assert(!heart->creakingUuid.has_value());
  assert(bound->isRemoved());
  assert(world.getBlock(heartPos).getView("creaking_heart_state") ==
         "uprooted");
}

void testPreRemoveTearsDownProtector() {
  World world;
  world.setSeed(99);
  fillFloor(world, -4, 4, 63, -4, 4);
  const Pos heartPos{0, 65, 0};
  world.setBlock(heartPos.relative(Direction::Down),
                 Blocks::PALE_OAK_LOG.defaultState(), 18);
  world.setBlock(heartPos.relative(Direction::Up),
                 Blocks::PALE_OAK_LOG.defaultState(), 18);
  auto heart = placeHeart(world, heartPos, true, "awake");
  auto creaking = addBoundCreaking(world, heartPos, Vec3{3.5, 64.0, 3.5});
  heart->creakingUuid = creaking->uuid;
  assert(!creaking->isRemoved());

  // 破坏心方块 -> \`preRemoveSideEffects\` 拆除守护者。
  world.setBlock(heartPos, airState(), 3);
  assert(world.getBlock(heartPos).isAir());
  assert(creaking->isRemoved());
}

// ===========================================================================
// 4. creakingHurt -> spreadResin
// ===========================================================================
bool hasResinNear(const World &world, Pos center, int radius) {
  for (int x = center.x - radius; x <= center.x + radius; ++x)
    for (int y = center.y - radius; y <= center.y + radius; ++y)
      for (int z = center.z - radius; z <= center.z + radius; ++z)
        if (world.getBlock(Pos{x, y, z}).is(Blocks::RESIN_CLUMP))
          return true;
  return false;
}

void testHurtSpreadsResinForNaturalAndPlayerPlaced() {
  // natural=true：喷树脂。
  {
    World world;
    world.setSeed(4242);
    world.setDayTime(18000);
    fillFloor(world, -4, 4, 63, -4, 4);
    const Pos heartPos{0, 65, 0};
    world.setBlock(heartPos.relative(Direction::Down),
                   Blocks::PALE_OAK_LOG.defaultState(), 18);
    world.setBlock(heartPos.relative(Direction::Up),
                   Blocks::PALE_OAK_LOG.defaultState(), 18);
    auto heart = placeHeart(world, heartPos, true, "awake");
    auto creaking = addBoundCreaking(world, heartPos, Vec3{1.5, 64.0, 1.5});
    heart->creakingUuid = creaking->uuid;

    storage_detail::creakingHeartHurt(world, heartPos, *heart);
    assert(hasResinNear(world, heartPos, 3));
    assert(heart->emitter == CreakingHeartBlockEntity::kHurtCallTotalTicks);
  }

  // S3D-P1-25：natural=false（玩家放置的醒着的心）同样可喷树脂（natural 只限制破坏经验）。
  {
    World world;
    world.setSeed(4242);
    world.setDayTime(18000);
    fillFloor(world, -4, 4, 63, -4, 4);
    const Pos heartPos{0, 65, 0};
    world.setBlock(heartPos.relative(Direction::Down),
                   Blocks::PALE_OAK_LOG.defaultState(), 18);
    world.setBlock(heartPos.relative(Direction::Up),
                   Blocks::PALE_OAK_LOG.defaultState(), 18);
    auto heart = placeHeart(world, heartPos, false, "awake");
    auto creaking = addBoundCreaking(world, heartPos, Vec3{1.5, 64.0, 1.5});
    heart->creakingUuid = creaking->uuid;

    storage_detail::creakingHeartHurt(world, heartPos, *heart);
    assert(hasResinNear(world, heartPos, 3));
    assert(heart->emitter == CreakingHeartBlockEntity::kHurtCallTotalTicks);
  }
}

void testCreativePlayerAndStrictOriginRadius() {
  // S3D-P1-26：创造模式玩家在整数原点 < 32 内触发生成；精确距离 32.0 不触发。
  {
    World world;
    world.setSeed(888);
    world.difficulty = Difficulty::Normal;
    world.rules.spawnMobs = true;
    world.rules.spawnMonsters = true;
    fillFloor(world, -20, 40, 63, -20, 20);
    world.setDayTime(18000);
    const Pos heartPos{0, 65, 0};
    world.setBlock(heartPos.relative(Direction::Down),
                   Blocks::PALE_OAK_LOG.defaultState(), 18);
    world.setBlock(heartPos.relative(Direction::Up),
                   Blocks::PALE_OAK_LOG.defaultState(), 18);
    auto heart = placeHeart(world, heartPos, true, "awake");

    // 精确距离 32.0（到 (0,65,0) 距离平方 == 1024.0，但到中心 (0.5,65.5,0.5) 更近）不应触发。
    auto edgePlayer = std::make_shared<ServerPlayer>(
        world, Vec3{32.0, 65.0, 0.0}, "EdgeCreative");
    edgePlayer->creative = true;
    world.addEntity(edgePlayer);
    tickHeart(world, heartPos, 60);
    assert(!heart->creakingUuid.has_value());

    // 旁观者即使在 5 格内也不应触发。
    auto specPlayer = std::make_shared<ServerPlayer>(
        world, Vec3{5.0, 65.0, 0.0}, "Spec");
    specPlayer->creative = false;
    specPlayer->setSpectator(true);
    world.addEntity(specPlayer);
    tickHeart(world, heartPos, 60);
    assert(!heart->creakingUuid.has_value());

    // 创造模式玩家移到 < 32 内 -> 触发生成。
    edgePlayer->setPos(Vec3{10.0, 65.0, 0.0});
    for (int i = 0; i < 200 && !heart->creakingUuid; ++i)
      tickHeart(world, heartPos);
    assert(heart->creakingUuid.has_value());
  }
}

void testDaytimeThunderDoesNotWakeHeart() {
  // S3D-P1-27：白天雷暴不会激活 CREAKING_ACTIVE，心保持 dormant。
  World world;
  world.setSeed(999);
  world.rules.spawnMobs = false;
  fillFloor(world, -4, 4, 63, -4, 4);
  const Pos heartPos{0, 65, 0};
  world.setBlock(heartPos.relative(Direction::Down),
                 Blocks::PALE_OAK_LOG.defaultState(), 18);
  world.setBlock(heartPos.relative(Direction::Up),
                 Blocks::PALE_OAK_LOG.defaultState(), 18);
  auto heart = placeHeart(world, heartPos, true, "dormant");

  world.setDayTime(6000);
  world.weather().raining = true;
  world.weather().thundering = true;
  world.weather().rainLevel = 1.0f;
  world.weather().thunderLevel = 1.0f;
  assert(!heart->isCreakingActive(world));
  tickHeart(world, heartPos, 35);
  assert(world.getBlock(heartPos).getView("creaking_heart_state") == "dormant");

  world.setDayTime(12600);
  assert(heart->isCreakingActive(world));
  tickHeart(world, heartPos, 35);
  assert(world.getBlock(heartPos).getView("creaking_heart_state") == "awake");
}

// ===========================================================================
// 5. 距离模拟输出
// ===========================================================================
void testAnalogOutputByDistance() {
  World world;
  world.setSeed(5);
  fillFloor(world, -4, 4, 63, -4, 4);
  const Pos heartPos{0, 65, 0};
  auto heart = placeHeart(world, heartPos, true, "awake");

  // 未绑定 -> 0。
  assert(heart->computeAnalogOutputSignal(world) == 0);

  auto creaking = addBoundCreaking(world, heartPos, Vec3{0.5, 65.0, 0.5});
  heart->creakingUuid = creaking->uuid;
  // 距离 0 -> 15。
  assert(heart->computeAnalogOutputSignal(world) == 15);
  tickHeart(world, heartPos, 1);
  assert(heart->outputSignal == 15);
  assert(storage_detail::creakingHeartAnalogOutput(
             world, heartPos, world.getBlock(heartPos), *heart) == 15);

  // 距离 16 -> 15 - floor(16/32*15) = 8。
  creaking->setPos(Vec3{16.5, 65.0, 0.5});
  assert(heart->computeAnalogOutputSignal(world) == 8);

  // 距离 32 -> 0。
  creaking->setPos(Vec3{32.5, 65.0, 0.5});
  assert(heart->computeAnalogOutputSignal(world) == 0);

  // uprooted 的模拟输出恒为 0。
  assert(storage_detail::creakingHeartAnalogOutput(
             world, heartPos, heartState(true, "uprooted"), *heart) == 0);
}

// ===========================================================================
// 6. 类型识别与注册表
// ===========================================================================
void testRegistryPromotion() {
  assert(!SkeletonBlockEntity::isSkeletonType(BlockEntityType::CreakingHeart));
  static_assert(!std::is_polymorphic_v<CreakingHeartBlockEntity>);
  const BlockEntityTypeDesc &desc =
      blockEntityTypeDesc(BlockEntityType::CreakingHeart);
  assert(desc.create != nullptr);
  assert(desc.saveAdditional != nullptr);
  assert(desc.loadAdditional != nullptr);
  assert(desc.tickServer != nullptr);
  assert(desc.preRemoveSideEffects != nullptr);
  assert(desc.analogOutput != nullptr);
  assert(desc.hasGenericTicker());
  assert(desc.clientSynced());
  assert(desc.buildUpdateTag != nullptr);

  // buildUpdateTag 对应 Java \`getUpdateTag = saveCustomOnly\`。
  auto heart = std::make_shared<CreakingHeartBlockEntity>(
      Pos{0, 64, 0}, heartState(true, "awake"));
  heart->creakingUuid = std::array<std::int32_t, 4>{1, 2, 3, 4};
  nbt::Tag update = nbt::Tag::makeCompound();
  assert(desc.buildUpdateTag(*heart, update));
  const nbt::Tag *uuid = field(update, "creaking");
  assert(uuid != nullptr && uuid->isIntArray() && uuid->asInts().size() == 4);
}

// ===========================================================================
// 7. Batch R2 回归：S3D-P1-14（生成地形校验+事件）与 S3D-P1-15（归因 45 刻拆除）
// ===========================================================================
void testCreakingHeartBatchR2Fixes() {
  // S3D-P1-14: Leaves & non-full-top slabs are rejected; sturdy full floor spawns
  // with GameEvent::EntityPlace and entity event 60.
  {
    World world;
    world.setSeed(10101);
    world.difficulty = Difficulty::Normal;
    world.rules.spawnMobs = true;
    world.rules.spawnMonsters = true;
    world.setDayTime(18000);
    // Floor of leaves -> ON_TOP_OF_COLLIDER_NO_LEAVES rejects all positions.
    for (int x = -20; x <= 20; ++x)
      for (int z = -20; z <= 20; ++z) {
        world.loadChunk(x >> 4, z >> 4);
        world.rawSetBlock(Pos{x, 63, z}, Blocks::OAK_LEAVES.defaultState());
      }
    const Pos heartPos{0, 65, 0};
    world.setBlock(heartPos.relative(Direction::Down),
                   Blocks::PALE_OAK_LOG.defaultState(), 18);
    world.setBlock(heartPos.relative(Direction::Up),
                   Blocks::PALE_OAK_LOG.defaultState(), 18);
    // Cap the upper log with leaves so the Creaking cannot spawn on top of the log itself.
    world.rawSetBlock(Pos{0, 67, 0}, Blocks::OAK_LEAVES.defaultState());
    world.rawSetBlock(Pos{0, 68, 0}, Blocks::OAK_LEAVES.defaultState());
    auto heart = placeHeart(world, heartPos, true, "awake");
    spawnPlayer(world, Vec3{0.5, 64.0, 8.5});
    tickHeart(world, heartPos, 40);
    assert(!heart->creakingUuid.has_value());

    // Bottom stone slabs (top face not full sturdy) -> still rejected.
    for (int x = -20; x <= 20; ++x)
      for (int z = -20; z <= 20; ++z)
        world.rawSetBlock(Pos{x, 63, z},
                          Blocks::STONE_SLAB.defaultState().with("type",
                                                                 "bottom"));
    tickHeart(world, heartPos, 40);
    assert(!heart->creakingUuid.has_value());

    // Replace with sturdy stone floor -> spawns, emits EntityPlace + event 60.
    fillFloor(world, -20, 20, 63, -20, 20);
    bool sawEntityPlace = false;
    bool sawEvent60 = false;
    world.observers().gameEventObserver =
        [&](GameEventId id, Vec3, const GameEventContext &) {
          if (id == GameEventId::EntityPlace)
            sawEntityPlace = true;
        };
    world.observers().entityEventObserver = [&](int, std::uint8_t ev) {
      if (ev == 60)
        sawEvent60 = true;
    };
    for (int i = 0; i < 200 && !heart->creakingUuid; ++i)
      tickHeart(world, heartPos);
    world.observers().gameEventObserver = nullptr;
    world.observers().entityEventObserver = nullptr;
    assert(heart->creakingUuid.has_value());
    assert(sawEntityPlace);
    assert(sawEvent60);
  }

  // S3D-P1-15: playerWillDestroy & onExplosionHit enter attributed 45-tick teardown
  // instead of immediate discard.
  {
    World world;
    world.setSeed(20202);
    fillFloor(world, -4, 4, 63, -4, 4);
    const Pos heartPos{0, 65, 0};
    auto heart = placeHeart(world, heartPos, true, "awake");
    auto creaking = addBoundCreaking(world, heartPos, Vec3{3.5, 64.0, 3.5});
    heart->creakingUuid = creaking->uuid;

    Blocks::CREAKING_HEART.playerWillDestroy(
        world, heartPos, world.getBlock(heartPos), false);
    assert(!heart->creakingUuid.has_value());
    assert(creaking->isTearingDown());
    assert(creaking->health() == 0.0f);
    assert(!creaking->isRemoved());

    // Breaking the block afterwards must not abruptly discard the tearing-down creaking.
    world.setBlock(heartPos, airState(), 3);
    assert(!creaking->isRemoved());

    // After ticking past Creaking's 45-tick teardown window, Creaking discards.
    for (int t = 0; t < 50 && !creaking->isRemoved(); ++t)
      world.tick();
    assert(creaking->isRemoved());
  }

  {
    World world;
    world.setSeed(30303);
    fillFloor(world, -4, 4, 63, -4, 4);
    const Pos heartPos{0, 65, 0};
    auto heart = placeHeart(world, heartPos, true, "awake");
    auto creaking = addBoundCreaking(world, heartPos, Vec3{3.5, 64.0, 3.5});
    heart->creakingUuid = creaking->uuid;

    ExplosionHitContext ectx;
    ectx.interaction = ExplosionBlockInteraction::Destroy;
    Blocks::CREAKING_HEART.onExplosionHit(
        world, heartPos, world.getBlock(heartPos), ectx);
    assert(!heart->creakingUuid.has_value());
    assert(creaking->isTearingDown());
    assert(creaking->health() == 0.0f);
    assert(!creaking->isRemoved());
  }
}

} // namespace

int main() {
  testNbtRoundTrip();
  testLogAlignmentTransitions();
  testSpawnBindAndTearDown();
  testPreRemoveTearsDownProtector();
  testHurtSpreadsResinForNaturalAndPlayerPlaced();
  testCreativePlayerAndStrictOriginRadius();
  testDaytimeThunderDoesNotWakeHeart();
  testAnalogOutputByDistance();
  testRegistryPromotion();
  testCreakingHeartBatchR2Fixes();
  std::cout << "block_entities_creaking_heart_tests passed\n";
  return 0;
}
