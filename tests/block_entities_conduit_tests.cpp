#include "tuff/core/nbt.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/mob/monster.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/level/engine_types.hpp"
#include "tuff/world/level/world.hpp"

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

// ConduitBlockEntity（`ConduitBlockEntity.java` + `ConduitBlock.java`）行为断言：
//   1. `Target` UUID 的 IntArray 往返；空状态不写键；extraNbt 保留。
//   2. 3x3x3 水体校验：缺 1 格水就禁止激活。
//   3. 5x5x5 正交框架：< 16 不激活；16 激活并给 32 格内水/雨中的玩家
//      ConduitPower（260 刻，amplifier 0）；干玩家与超距玩家不受影响；
//      42 全部框架激活 + 狩猎（range 96）。
//   4. 狩猎：8 格内水中的敌对生物受到 4.0 magic 伤害且 `targetUuid` 绑定。
//   5. 类型识别：不再是骨架类型且零虚表。
namespace {

BlockState conduitState() {
  return Blocks::CONDUIT.defaultState().with("waterlogged", "true");
}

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

void loadArea(World &world, Pos pos, int radius) {
  for (int x = pos.x - radius; x <= pos.x + radius; ++x)
    for (int z = pos.z - radius; z <= pos.z + radius; ++z)
      world.loadChunk(x >> 4, z >> 4);
}

void setBlockRaw(World &world, Pos pos, const BlockState &state) {
  world.loadChunk(pos.x >> 4, pos.z >> 4);
  world.rawSetBlock(pos, state);
}

// 对应 `ConduitBlockEntity.updateShape` 的 5x5x5 正交环枚举，
// 总计 42 个位置（3 个 16 格环，两两在轴端重叠 2 格）。
std::vector<Pos> ringOffsets() {
  std::vector<Pos> out;
  for (int ox = -2; ox <= 2; ++ox) {
    for (int oy = -2; oy <= 2; ++oy) {
      for (int oz = -2; oz <= 2; ++oz) {
        const int ax = std::abs(ox);
        const int ay = std::abs(oy);
        const int az = std::abs(oz);
        if ((ax > 1 || ay > 1 || az > 1) &&
            ((ox == 0 && (ay == 2 || az == 2)) ||
             (oy == 0 && (ax == 2 || az == 2)) ||
             (oz == 0 && (ax == 2 || ay == 2))))
          out.push_back(Pos{ox, oy, oz});
      }
    }
  }
  return out;
}

void fillWaterCube(World &world, Pos center) {
  for (int ox = -1; ox <= 1; ++ox)
    for (int oy = -1; oy <= 1; ++oy)
      for (int oz = -1; oz <= 1; ++oz)
        if (!(ox == 0 && oy == 0 && oz == 0))
          setBlockRaw(world,
                      Pos{center.x + ox, center.y + oy, center.z + oz},
                      Blocks::WATER.defaultState());
}

// 建立 3x3x3 全水环境，放置 conduit，并按需铺前 `frameCount` 个框架方块。
std::shared_ptr<ConduitBlockEntity> placeConduit(World &world, Pos pos,
                                                 int frameCount) {
  loadArea(world, pos, 4);
  fillWaterCube(world, pos);
  world.setBlock(pos, conduitState(), 3);
  auto conduit = conduitEntityAt(world, pos);
  assert(conduit != nullptr);
  const std::vector<Pos> offsets = ringOffsets();
  assert(offsets.size() == 42);
  for (int i = 0; i < frameCount; ++i)
    setBlockRaw(world, Pos{pos.x + offsets[static_cast<std::size_t>(i)].x,
                           pos.y + offsets[static_cast<std::size_t>(i)].y,
                           pos.z + offsets[static_cast<std::size_t>(i)].z},
                Blocks::PRISMARINE.defaultState());
  return conduit;
}

void tickConduit(World &world, Pos pos) {
  const BlockEntityTypeDesc &desc =
      blockEntityTypeDesc(BlockEntityType::Conduit);
  assert(desc.tickServer != nullptr);
  auto be = world.getBlockEntity(pos);
  assert(be != nullptr);
  desc.tickServer(world, pos, world.getBlock(pos), *be);
}

std::shared_ptr<ServerPlayer> spawnPlayer(World &world, Vec3 pos,
                                          const char *name = "Tester") {
  auto player = std::make_shared<ServerPlayer>(world, pos, name);
  player->creative = false;
  world.addEntity(player);
  return player;
}

std::shared_ptr<Zombie> spawnZombie(World &world, Vec3 pos) {
  auto zombie = std::make_shared<Zombie>("minecraft:zombie");
  zombie->setPos(pos);
  zombie->onGround = true;
  world.addEntity(zombie);
  return zombie;
}

// ===========================================================================
// 1. NBT
// ===========================================================================
void testNbtRoundTrip() {
  // 空状态：不写 `Target` 键，load -> save 逐字节恒等。
  {
    auto empty = blockEntityTypeDesc(BlockEntityType::Conduit)
                     .create({4, 64, -9}, conduitState());
    assert(empty != nullptr);
    const nbt::Tag first = saveBlockEntityWithId(*empty);
    assert(field(first, "Target") == nullptr);
    auto loaded = loadBlockEntityFromNbt(first, conduitState());
    assert(loaded != nullptr);
    assert(nbtEqual(first, saveBlockEntityWithId(*loaded)));
  }

  // 绑定 UUID：TAG_Int_Array，4 个 int32。
  {
    auto conduit = std::make_shared<ConduitBlockEntity>(
        Pos{3, 65, -7}, conduitState());
    conduit->targetUuid = std::array<std::int32_t, 4>{0x11223344, -7, 0, 42};
    const nbt::Tag saved = saveBlockEntityWithId(*conduit);
    const nbt::Tag *uuid = field(saved, "Target");
    assert(uuid != nullptr && uuid->isIntArray());
    assert(uuid->asInts().size() == 4);
    assert(uuid->asInts()[0] == 0x11223344);
    assert(uuid->asInts()[1] == -7);
    assert(uuid->asInts()[3] == 42);

    auto loaded = blockEntityCast<ConduitBlockEntity>(
        loadBlockEntityFromNbt(saved, conduitState()));
    assert(loaded != nullptr);
    assert(loaded->targetUuid.has_value());
    assert(*loaded->targetUuid == *conduit->targetUuid);
    assert(nbtEqual(saved, saveBlockEntityWithId(*loaded)));
  }

  // 未知键经 extraNbt 原样保留。
  {
    nbt::Tag tag = nbt::Tag::makeCompound();
    tag.put("id", nbt::Tag::makeString("minecraft:conduit"));
    tag.put("x", nbt::Tag::makeInt(1));
    tag.put("y", nbt::Tag::makeInt(64));
    tag.put("z", nbt::Tag::makeInt(2));
    tag.put("Target", nbt::Tag::makeIntArray({9, 8, 7, 6}));
    nbt::Tag unknown = nbt::Tag::makeCompound();
    unknown.put("nested", nbt::Tag::makeString("keep-me"));
    tag.put("CustomUnknown", std::move(unknown));

    auto loaded = loadBlockEntityFromNbt(tag, conduitState());
    assert(loaded != nullptr);
    const nbt::Tag saved = saveBlockEntityWithId(*loaded);
    const nbt::Tag *custom = field(saved, "CustomUnknown");
    assert(custom != nullptr && custom->isCompound());
    const nbt::Tag *nested = field(*custom, "nested");
    assert(nested != nullptr && nested->isString());
    assert(nested->asStringView() == "keep-me");
    assert(field(saved, "Target") != nullptr);
    assert(loaded->extraNbt != nullptr);
  }
}

// ===========================================================================
// 2. 3x3x3 水体校验
// ===========================================================================
void testWaterCubeRequirement() {
  World world;
  world.setSeed(4321);
  world.rules.spawnMobs = false;
  const Pos pos{4, 64, 4};
  placeConduit(world, pos, 16);

  world.setGameTime(0);
  tickConduit(world, pos);
  auto conduit = conduitEntityAt(world, pos);
  assert(conduit != nullptr);
  assert(conduit->isActive);
  assert(conduit->effectBlocks.size() == 16);

  // 任意一格水被替换为石头，3x3x3 校验失败：effectBlocks 清空、不再激活。
  setBlockRaw(world, Pos{pos.x - 1, pos.y + 1, pos.z}, Blocks::STONE.defaultState());
  world.setGameTime(40);
  tickConduit(world, pos);
  conduit = conduitEntityAt(world, pos);
  assert(conduit != nullptr);
  assert(!conduit->isActive);
  assert(conduit->effectBlocks.empty());
  assert(!conduit->targetUuid.has_value());
}

// ===========================================================================
// 3. 框架数量、效果范围与狩猎阈值
// ===========================================================================
void testFrameCountsAndEffects() {
  const Pos pos{4, 64, 4};

  // < 16：不激活，无效果。
  {
    World world;
    world.setSeed(1);
    world.rules.spawnMobs = false;
    placeConduit(world, pos, 15);
    auto player = spawnPlayer(world, Vec3{pos.x + 0.5, pos.y + 0.5, pos.z + 1.5});
    setBlockRaw(world, Pos{pos.x, pos.y, pos.z + 1},
                Blocks::WATER.defaultState());
    world.setGameTime(0);
    tickConduit(world, pos);
    auto conduit = conduitEntityAt(world, pos);
    assert(conduit != nullptr);
    assert(!conduit->isActive);
    assert(conduit->effectBlocks.size() == 15);
    assert(!player->hasEffect(MobEffectId::ConduitPower));
  }

  // 16：激活；range = 16 / 7 * 16 = 32，水中玩家获得 ConduitPower(260, 0)。
  {
    World world;
    world.setSeed(2);
    world.rules.spawnMobs = false;
    placeConduit(world, pos, 16);

    auto wet = spawnPlayer(world, Vec3{pos.x + 1.5, pos.y + 0.5, pos.z + 0.5});
    setBlockRaw(world, Pos{pos.x + 1, pos.y, pos.z},
                Blocks::WATER.defaultState());
    // 干玩家（范围内但不在水/雨中）。
    auto dry = spawnPlayer(world, Vec3{pos.x + 0.5, pos.y + 8.5, pos.z + 0.5},
                           "Dry");
    setBlockRaw(world, Pos{pos.x, pos.y + 8, pos.z}, Blocks::AIR.defaultState());
    // 超距玩家（40 格外）。
    auto far = spawnPlayer(world, Vec3{pos.x + 40.5, pos.y + 0.5, pos.z + 0.5},
                           "Far");
    setBlockRaw(world, Pos{pos.x + 40, pos.y, pos.z},
                Blocks::WATER.defaultState());

    world.setGameTime(0);
    tickConduit(world, pos);
    auto conduit = conduitEntityAt(world, pos);
    assert(conduit != nullptr);
    assert(conduit->isActive);
    assert(conduit->isHunting == false);
    assert(conduit->effectBlocks.size() == 16);
    assert(wet->hasEffect(MobEffectId::ConduitPower));
    const MobEffectInstance *effect = wet->getEffect(MobEffectId::ConduitPower);
    assert(effect != nullptr);
    assert(effect->duration == 260);
    assert(effect->amplifier == 0);
    assert(effect->ambient);
    assert(effect->visible);
    assert(!dry->hasEffect(MobEffectId::ConduitPower));
    assert(!far->hasEffect(MobEffectId::ConduitPower));
  }

  // 42：全部框架 -> 狩猎；range = 42 / 7 * 16 = 96。
  {
    World world;
    world.setSeed(3);
    world.rules.spawnMobs = false;
    placeConduit(world, pos, 42);
    auto wet = spawnPlayer(world, Vec3{pos.x + 1.5, pos.y + 0.5, pos.z + 0.5});
    setBlockRaw(world, Pos{pos.x + 1, pos.y, pos.z},
                Blocks::WATER.defaultState());
    auto farWater = spawnPlayer(world,
                                Vec3{pos.x + 80.5, pos.y + 0.5, pos.z + 0.5},
                                "FarWater");
    setBlockRaw(world, Pos{pos.x + 80, pos.y, pos.z},
                Blocks::WATER.defaultState());
    auto farDry = spawnPlayer(world,
                              Vec3{pos.x + 80.5, pos.y + 20.5, pos.z + 0.5},
                              "FarDry");
    setBlockRaw(world, Pos{pos.x + 80, pos.y + 20, pos.z},
                Blocks::AIR.defaultState());

    world.setGameTime(0);
    tickConduit(world, pos);
    auto conduit = conduitEntityAt(world, pos);
    assert(conduit != nullptr);
    assert(conduit->isActive);
    assert(conduit->isHunting);
    assert(conduit->effectBlocks.size() == 42);
    assert(wet->hasEffect(MobEffectId::ConduitPower));
    // 80 格在 96 范围内。
    assert(farWater->hasEffect(MobEffectId::ConduitPower));
    assert(!farDry->hasEffect(MobEffectId::ConduitPower));

    const MobEffectInstance *effect = farWater->getEffect(MobEffectId::ConduitPower);
    assert(effect != nullptr && effect->duration == 260);
  }
}

// ===========================================================================
// 4. 狩猎攻击
// ===========================================================================
void testHuntingAttack() {
  World world;
  world.setSeed(4);
  world.rules.spawnMobs = false;
  const Pos pos{4, 64, 4};
  placeConduit(world, pos, 42);
  auto zombie =
      spawnZombie(world, Vec3{pos.x + 3.5, static_cast<double>(pos.y), pos.z + 0.5});
  setBlockRaw(world, Pos{pos.x + 3, pos.y, pos.z}, Blocks::WATER.defaultState());
  setBlockRaw(world, Pos{pos.x + 3, pos.y + 1, pos.z},
              Blocks::WATER.defaultState());
  const float before = zombie->health();
  assert(before == 20.0f);

  world.setGameTime(0);
  tickConduit(world, pos);

  auto conduit = conduitEntityAt(world, pos);
  assert(conduit != nullptr);
  assert(conduit->isActive);
  assert(conduit->isHunting);
  assert(conduit->targetUuid.has_value());
  assert(*conduit->targetUuid == zombie->uuid);
  assert(zombie->health() == before - 4.0f);
}

// S3D-P2-2：对应 `ConduitBlockEntity.serverTick`（ConduitBlockEntity.java:93-110,199-209）：
// 潮涌核心失活（!active）时不清空已存 `targetUuid`；仅在仍激活但不再狩猎（16 <= frame < 42）
// 时经 `updateAndAttackTarget(..., false)` 清空。
void testInactivePreservesTargetUuid() {
  World world;
  world.setSeed(17);
  world.rules.spawnMobs = false;
  const Pos pos{4, 64, 4};
  placeConduit(world, pos, 42);
  auto zombie =
      spawnZombie(world, Vec3{pos.x + 3.5, static_cast<double>(pos.y), pos.z + 0.5});
  setBlockRaw(world, Pos{pos.x + 3, pos.y, pos.z}, Blocks::WATER.defaultState());
  setBlockRaw(world, Pos{pos.x + 3, pos.y + 1, pos.z},
              Blocks::WATER.defaultState());

  world.setGameTime(0);
  tickConduit(world, pos);
  auto conduit = conduitEntityAt(world, pos);
  assert(conduit != nullptr);
  assert(conduit->isActive && conduit->isHunting);
  assert(conduit->targetUuid.has_value() && *conduit->targetUuid == zombie->uuid);
  const float hpAfterFirstHit = zombie->health();
  assert(hpAfterFirstHit == 16.0f);

  // 破坏 3x3x3 水体使潮涌核心失活：targetUuid 必须保留且不再攻击。
  setBlockRaw(world, Pos{pos.x - 1, pos.y + 1, pos.z}, Blocks::STONE.defaultState());
  world.setGameTime(40);
  tickConduit(world, pos);
  assert(!conduit->isActive);
  assert(!conduit->isHunting);
  assert(conduit->targetUuid.has_value() && *conduit->targetUuid == zombie->uuid);
  assert(zombie->health() == hpAfterFirstHit);

  // 恢复水体但拆除部分框架至 16 块（active=true, isHunting=false）：
  // updateAndAttackTarget(..., false) 应清空 targetUuid。
  setBlockRaw(world, Pos{pos.x - 1, pos.y + 1, pos.z}, Blocks::WATER.defaultState());
  const std::vector<Pos> offsets = ringOffsets();
  for (int i = 16; i < 42; ++i) {
    const Pos o = offsets[static_cast<std::size_t>(i)];
    setBlockRaw(world, Pos{pos.x + o.x, pos.y + o.y, pos.z + o.z},
                Blocks::WATER.defaultState());
  }
  world.setGameTime(80);
  tickConduit(world, pos);
  assert(conduit->isActive);
  assert(!conduit->isHunting);
  assert(!conduit->targetUuid.has_value());
  assert(zombie->health() == hpAfterFirstHit);
}

// S3D-P1-4：潮涌核心狩猎目标按 Java `instanceof Enemy` 过滤，排除非 Enemy 的
// ZombieNautilus，同时命中实现 Enemy 的 Slime。
void testConduitEnemyPredicate() {
  World world;
  world.setSeed(29);
  world.rules.spawnMobs = false;
  const Pos pos{4, 64, 4};
  placeConduit(world, pos, 42);
  setBlockRaw(world, Pos{pos.x + 3, pos.y, pos.z}, Blocks::WATER.defaultState());
  setBlockRaw(world, Pos{pos.x + 3, pos.y + 1, pos.z},
              Blocks::WATER.defaultState());

  auto nautilus = createMob(world, "minecraft:zombie_nautilus");
  assert(nautilus != nullptr);
  nautilus->setPos(Vec3{pos.x + 3.5, static_cast<double>(pos.y), pos.z + 0.5});
  world.addEntity(nautilus);
  const float nautilusHp = nautilus->health();

  world.setGameTime(0);
  tickConduit(world, pos);
  auto conduit = conduitEntityAt(world, pos);
  assert(conduit != nullptr);
  assert(conduit->isActive && conduit->isHunting);
  assert(!conduit->targetUuid.has_value());
  assert(nautilus->health() == nautilusHp);

  // 加入实现 Enemy 接口的 Slime：应被选中并受到 4.0 伤害。
  auto slime = createMob(world, "minecraft:slime");
  assert(slime != nullptr);
  slime->setPos(Vec3{pos.x + 3.5, static_cast<double>(pos.y), pos.z + 0.5});
  slime->attributes().ensure(AttributeId::MaxHealth).setBaseValue(16.0);
  slime->setHealth(10.0f);
  world.addEntity(slime);

  world.setGameTime(40);
  tickConduit(world, pos);
  assert(conduit->targetUuid.has_value() && *conduit->targetUuid == slime->uuid);
  assert(slime->health() == 6.0f);
  assert(nautilus->health() == nautilusHp);
}

// ===========================================================================
// 5. 类型识别
// ===========================================================================
void testTypeIdentity() {
  static_assert(!std::is_polymorphic_v<ConduitBlockEntity>);
  assert(!SkeletonBlockEntity::isSkeletonType(BlockEntityType::Conduit));
  const BlockEntityTypeDesc &desc =
      blockEntityTypeDesc(BlockEntityType::Conduit);
  assert(desc.clientSynced());
  assert(desc.buildUpdateTag != nullptr);
  assert(desc.create != nullptr);
  assert(desc.tickServer != nullptr);

  // getUpdateTag = saveCustomOnly：只含 Target（空状态为空复合标签）。
  ConduitBlockEntity conduit(Pos{1, 2, 3}, conduitState());
  nbt::Tag update = nbt::Tag::makeCompound();
  assert(desc.buildUpdateTag(conduit, update));
  assert(update.isCompound());
  assert(update.get("Target") == nullptr);
  conduit.targetUuid = std::array<std::int32_t, 4>{1, 2, 3, 4};
  nbt::Tag withTarget = nbt::Tag::makeCompound();
  assert(desc.buildUpdateTag(conduit, withTarget));
  assert(withTarget.get("Target") != nullptr);
  assert(withTarget.get("Target")->asInts().size() == 4);
}

} // namespace

int main() {
  testNbtRoundTrip();
  testWaterCubeRequirement();
  testFrameCountsAndEffects();
  testHuntingAttack();
  testInactivePreservesTargetUuid();
  testConduitEnemyPredicate();
  testTypeIdentity();
  std::cout << "block_entities_conduit_tests: all assertions passed\n";
  return 0;
}
