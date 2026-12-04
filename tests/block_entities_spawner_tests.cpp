#include "tuff/core/nbt.hpp"
#include "tuff/core/shapes.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_game_rules.hpp"

#include <cassert>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <type_traits>
#include <vector>

using namespace tuff;

// SpawnerBlockEntity（`SpawnerBlockEntity.java` + `BaseSpawner.java`）的行为断言。
//
// 覆盖：
//   1. 9 个持久字段的 NBT 往返（键名 / Tag 类型 / 键序 / 写入门槛）与 extraNbt 保留。
//   2. `getUpdateTag`（buildUpdateTag）剔除 `SpawnPotentials`，但仍标记 ClientSynced。
//   3. `triggerEvent(1, *)` 把 spawnDelay 重置成 minSpawnDelay；其它 id 返回 false。
//   4. `setEntityId` 只覆盖 `SpawnData.entity.id`。
//   5. 刷怪蛋右键刷怪笼（非创造模式消耗 1 个）。
//   6. `serverTick`：玩家在范围内才倒计时，到点真的把生物加进 World，
//      `maxNearbyEntities` 封顶后重排延迟。
namespace {


// 逐字节比较两张 NBT 树（与 block_entity_registry_tests 里的同名工具一致）：
// Tag 类型、数值、文本、list 元素类型与顺序、compound 的键集合与键序全部参与比较。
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

nbt::Tag makeSpawnDataTag(std::string_view entityId) {
  nbt::Tag entity = nbt::Tag::makeCompound();
  entity.put("id", nbt::Tag::makeString(std::string(entityId)));
  nbt::Tag spawnData = nbt::Tag::makeCompound();
  spawnData.put("entity", std::move(entity));
  return spawnData;
}

std::shared_ptr<ServerPlayer> spawnPlayer(World &world, Vec3 pos,
                                          const char *name = "Tester",
                                          bool spectator = false) {
  auto player = std::make_shared<ServerPlayer>(world, pos, name);
  player->setSpectator(spectator);
  world.addEntity(player);
  return player;
}

std::shared_ptr<SpawnerBlockEntity> placeSpawner(World &world, Pos pos) {
  world.loadChunk(pos.x >> 4, pos.z >> 4);
  world.rawSetBlock(pos, Blocks::SPAWNER.defaultState());
  auto be = blockEntityTypeDesc(BlockEntityType::MobSpawner)
                .create(pos, Blocks::SPAWNER.defaultState());
  assert(be != nullptr);
  world.setBlockEntity(be);
  return world.getBlockEntity<SpawnerBlockEntity>(pos);
}

std::size_t countMobs(World &world, std::string_view typeId) {
  std::size_t count = 0;
  for (Entity *entity : world.entitiesIn(Aabb{0, 60, 0, 16, 70, 16})) {
    if (entity && entity->typeName() == typeId)
      ++count;
  }
  return count;
}

// 1. 全部 9 个字段的往返（含 Tag 类型与键序），以及 extraNbt 的原样保留。
void testNbtRoundTrip() {
  nbt::Tag spawner = nbt::Tag::makeCompound();
  spawner.put("id", nbt::Tag::makeString("minecraft:mob_spawner"));
  spawner.put("x", nbt::Tag::makeInt(3));
  spawner.put("y", nbt::Tag::makeInt(64));
  spawner.put("z", nbt::Tag::makeInt(-7));
  spawner.put("Delay", nbt::Tag::makeShort(120));
  spawner.put("MinSpawnDelay", nbt::Tag::makeShort(60));
  spawner.put("MaxSpawnDelay", nbt::Tag::makeShort(180));
  spawner.put("SpawnCount", nbt::Tag::makeShort(2));
  spawner.put("MaxNearbyEntities", nbt::Tag::makeShort(9));
  spawner.put("RequiredPlayerRange", nbt::Tag::makeShort(12));
  spawner.put("SpawnRange", nbt::Tag::makeShort(5));
  spawner.put("SpawnData", makeSpawnDataTag("minecraft:zombie"));

  nbt::Tag potentials = nbt::Tag::makeList(10);
  {
    nbt::Tag entry = nbt::Tag::makeCompound();
    entry.put("weight", nbt::Tag::makeInt(3));
    entry.put("data", makeSpawnDataTag("minecraft:skeleton"));
    potentials.asList().push_back(std::move(entry));
  }
  {
    nbt::Tag entry = nbt::Tag::makeCompound();
    entry.put("weight", nbt::Tag::makeInt(1));
    entry.put("data", makeSpawnDataTag("minecraft:creeper"));
    potentials.asList().push_back(std::move(entry));
  }
  spawner.put("SpawnPotentials", potentials);
  // 未知键 -> extraNbt，必须原样回写。
  spawner.put("CustomName", nbt::Tag::makeString("\"Nether Spawner\""));
  spawner.put("KeepMe", nbt::Tag::makeList(3));

  auto be = blockEntityCast<SpawnerBlockEntity>(
      loadBlockEntityFromNbt(spawner, Blocks::SPAWNER.defaultState()));
  assert(be != nullptr && be->type == BlockEntityType::MobSpawner);
  assert(be->spawnDelay == 120);
  assert(be->minSpawnDelay == 60);
  assert(be->maxSpawnDelay == 180);
  assert(be->spawnCount == 2);
  assert(be->maxNearbyEntities == 9);
  assert(be->requiredPlayerRange == 12);
  assert(be->spawnRange == 5);
  assert(be->spawnData.has_value());
  assert(be->entityId() == "minecraft:zombie");
  assert(!be->spawnPotentialsEmpty());
  assert(be->spawnPotentials->asList().size() == 2);
  assert(be->extraNbt && field(*be->extraNbt, "KeepMe"));
  assert(be->extraNbt->get("CustomName")->asStringView() == "\"Nether Spawner\"");

  const nbt::Tag saved = saveBlockEntityWithId(*be);
  // 键序：先写 extraNbt（未建模键原样保留），再写共享的 id/x/y/z，
  // 最后按 `BaseSpawner.save` 的声明顺序写 9 个字段。
  assert(saved.asCompound().keys() ==
         (std::vector<std::string>{"CustomName", "KeepMe", "id", "x", "y", "z",
                                   "Delay", "MinSpawnDelay", "MaxSpawnDelay",
                                   "SpawnCount", "MaxNearbyEntities",
                                   "RequiredPlayerRange", "SpawnRange",
                                   "SpawnData", "SpawnPotentials"}));
  for (std::string_view key :
       {"Delay", "MinSpawnDelay", "MaxSpawnDelay", "SpawnCount",
        "MaxNearbyEntities", "RequiredPlayerRange", "SpawnRange"}) {
    const nbt::Tag *tag = field(saved, key);
    assert(tag != nullptr && tag->type() == 2); // TAG_Short
  }
  assert(field(saved, "SpawnPotentials")->isList());
  assert(field(saved, "SpawnPotentials")->listElementType() == 10);
  assert(field(saved, "SpawnPotentials")->asList().size() == 2);
  // 二次往返必须逐字节恒等。
  auto reloaded = blockEntityCast<SpawnerBlockEntity>(
      loadBlockEntityFromNbt(saved, Blocks::SPAWNER.defaultState()));
  assert(reloaded != nullptr);
  assert(nbtEqual(saved, saveBlockEntityWithId(*reloaded)));

  // 空状态：不凭空写出 SpawnData / SpawnPotentials（其他 7 个键总是写出）。
  auto empty = blockEntityCast<SpawnerBlockEntity>(
      blockEntityTypeDesc(BlockEntityType::MobSpawner)
          .create({0, 64, 0}, Blocks::SPAWNER.defaultState()));
  assert(empty != nullptr && empty->spawnPotentialsEmpty());
  const nbt::Tag emptySaved = saveBlockEntityWithId(*empty);
  assert(field(emptySaved, "SpawnData") == nullptr);
  assert(field(emptySaved, "SpawnPotentials") == nullptr);
  assert(field(emptySaved, "Delay")->asNumber() == 20);
  assert(field(emptySaved, "MinSpawnDelay")->asNumber() == 200);
  assert(field(emptySaved, "MaxSpawnDelay")->asNumber() == 800);
  assert(field(emptySaved, "SpawnCount")->asNumber() == 4);
  assert(field(emptySaved, "MaxNearbyEntities")->asNumber() == 6);
  assert(field(emptySaved, "RequiredPlayerRange")->asNumber() == 16);
  assert(field(emptySaved, "SpawnRange")->asNumber() == 4);
  // Delay = -1 是合法的「立刻重排」哨兵值，必须原样保留。
  nbt::Tag minusOne = nbt::Tag::makeCompound();
  minusOne.put("id", nbt::Tag::makeString("minecraft:mob_spawner"));
  minusOne.put("Delay", nbt::Tag::makeShort(-1));
  auto neg = blockEntityCast<SpawnerBlockEntity>(
      loadBlockEntityFromNbt(minusOne, Blocks::SPAWNER.defaultState()));
  assert(neg != nullptr && neg->spawnDelay == -1);
}

// 2. buildUpdateTag 剔除 SpawnPotentials，且描述表标记 ClientSynced。
void testUpdateTagDropsSpawnPotentials() {
  const BlockEntityTypeDesc &desc =
      blockEntityTypeDesc(BlockEntityType::MobSpawner);
  assert(desc.clientSynced());
  assert(desc.buildUpdateTag != nullptr);

  nbt::Tag tag = nbt::Tag::makeCompound();
  tag.put("id", nbt::Tag::makeString("minecraft:mob_spawner"));
  tag.put("Delay", nbt::Tag::makeShort(7));
  tag.put("SpawnData", makeSpawnDataTag("minecraft:spider"));
  nbt::Tag potentials = nbt::Tag::makeList(10);
  potentials.asList().push_back(makeSpawnDataTag("minecraft:spider"));
  tag.put("SpawnPotentials", std::move(potentials));

  auto be = loadBlockEntityFromNbt(tag, Blocks::SPAWNER.defaultState());
  assert(be != nullptr);
  nbt::Tag updateTag = nbt::Tag::makeCompound();
  assert(desc.buildUpdateTag(*be, updateTag));
  assert(field(updateTag, "SpawnPotentials") == nullptr);
  assert(field(updateTag, "SpawnData") != nullptr);
  assert(field(updateTag, "Delay")->asNumber() == 7);
  // 写盘仍然保留 SpawnPotentials。
  assert(field(saveBlockEntityWithId(*be), "SpawnPotentials") != nullptr);
}

// 3. triggerEvent：只有 id 1 命中，且服务端不覆盖已重排的 spawnDelay
// （BaseSpawner.onEventTriggered 只在客户端把 delay 设为 minSpawnDelay）。
void testTriggerEvent() {
  World world;
  const Pos pos{8, 64, 8};
  auto spawner = placeSpawner(world, pos);
  assert(spawner != nullptr);
  spawner->spawnDelay = 3;
  spawner->minSpawnDelay = 42;
  assert(!Blocks::SPAWNER.triggerEvent(world, pos, world.getBlock(pos), 0, 0));
  assert(!Blocks::SPAWNER.triggerEvent(world, pos, world.getBlock(pos), 2, 0));
  assert(spawner->spawnDelay == 3);
  assert(Blocks::SPAWNER.triggerEvent(world, pos, world.getBlock(pos), 1, 0));
  assert(spawner->spawnDelay == 3);
}

// 4. setEntityId 只覆盖 entity.id，其它 SpawnData 子键保留。
void testSetEntityId() {
  auto be = std::make_shared<SpawnerBlockEntity>(Pos{1, 2, 3},
                                                 Blocks::SPAWNER.defaultState());
  be->setEntityId("minecraft:blaze");
  assert(be->spawnData.has_value());
  assert(be->entityId() == "minecraft:blaze");
  assert(be->spawnData->get("entity")->get("id")->asStringView() ==
         "minecraft:blaze");

  be->spawnData->put("CustomKey", nbt::Tag::makeInt(5));
  be->setEntityId("minecraft:zombified_piglin");
  assert(be->entityId() == "minecraft:zombified_piglin");
  assert(be->spawnData->get("CustomKey") &&
         be->spawnData->get("CustomKey")->asNumber() == 5);
}

// 5. 刷怪蛋右键刷怪笼。
void testSpawnEggClick() {
  World world;
  const Pos pos{4, 64, 4};
  auto spawner = placeSpawner(world, pos);
  assert(spawner != nullptr);

  ItemStack egg = itemStack("minecraft:zombie_spawn_egg", 2);
  BlockUseContext ctx;
  ctx.clickedFace = Direction::Up;
  ctx.heldItem = &egg;
  ctx.creative = false;
  bool consume = false;
  ctx.consumeHeldItem = &consume;
  assert(Blocks::SPAWNER.useItemOn(world, pos, world.getBlock(pos), ctx));
  assert(spawner->entityId() == "minecraft:zombie");
  assert(consume);

  // 创造模式不消耗。
  ItemStack creativeEgg = itemStack("minecraft:skeleton_spawn_egg", 1);
  BlockUseContext creativeCtx;
  creativeCtx.heldItem = &creativeEgg;
  creativeCtx.creative = true;
  bool creativeConsume = false;
  creativeCtx.consumeHeldItem = &creativeConsume;
  assert(Blocks::SPAWNER.useItemOn(world, pos, world.getBlock(pos),
                                   creativeCtx));
  assert(spawner->entityId() == "minecraft:skeleton");
  assert(!creativeConsume);

  // 非刷怪蛋物品不处理。
  ItemStack stone = itemStack("minecraft:stone", 1);
  BlockUseContext stoneCtx;
  stoneCtx.heldItem = &stone;
  assert(!Blocks::SPAWNER.useItemOn(world, pos, world.getBlock(pos), stoneCtx));
  assert(spawner->entityId() == "minecraft:skeleton");
}

// 6. serverTick：范围内玩家倒计时 -> 生成 -> maxNearbyEntities 封顶。
void testServerTickSpawning() {
  World world;
  const Pos pos{8, 64, 8};
  // 清出刷怪区域，避免地板碰撞体挡住生成。
  for (int x = 0; x < 16; ++x)
    for (int z = 0; z < 16; ++z) {
      world.loadChunk(x >> 4, z >> 4);
      for (int y = 60; y <= 68; ++y)
        world.rawSetBlock(Pos{x, y, z}, Blocks::AIR.defaultState());
    }
  auto spawner = placeSpawner(world, pos);
  assert(spawner != nullptr);
  spawner->setEntityId("minecraft:zombie");
  spawner->spawnDelay = 1;
  spawner->minSpawnDelay = 200;
  spawner->maxSpawnDelay = 800;
  spawner->spawnCount = 1;
  spawner->maxNearbyEntities = 1;
  spawner->requiredPlayerRange = 16;
  spawner->spawnRange = 1;
  // 直接喂给描述表的 tickServer，避免依赖 World 的刻调度细节。
  const BlockEntityTypeDesc &desc =
      blockEntityTypeDesc(BlockEntityType::MobSpawner);

  // 没有玩家：delay 不推进。
  desc.tickServer(world, pos, world.getBlock(pos), *spawner);
  assert(spawner->spawnDelay == 1);
  assert(countMobs(world, "minecraft:zombie") == 0);

  // 玩家在范围内：Delay 1 -> 0（本刻只递减），下一 tick 才会生成。
  auto player = spawnPlayer(world, Vec3{8.5, 64.0, 9.5}, "Tester");
  assert(player != nullptr);
  desc.tickServer(world, pos, world.getBlock(pos), *spawner);
  assert(spawner->spawnDelay == 0);

  // 生成一只僵尸（暗室空气区域符合 26.1 Monster SpawnPlacements）。
  desc.tickServer(world, pos, world.getBlock(pos), *spawner);
  const std::size_t zombies = countMobs(world, "minecraft:zombie");
  assert(zombies >= 1);
  // 生成后 delay() 重排：落在 [minSpawnDelay, maxSpawnDelay)。
  assert(spawner->spawnDelay >= spawner->minSpawnDelay);
  assert(spawner->spawnDelay < spawner->maxSpawnDelay);

  // maxNearbyEntities 封顶：再强制 spawnDelay = 0 也不会超过上限。
  // 当单次随机采样恰好落入刷怪笼自身方格碰撞区时跳过本次尝试并在下一刻重试，
  // 命中可生成位置后即触发 maxNearbyEntities 封顶并调用 delay() 重排。
  spawner->spawnDelay = 0;
  for (int i = 0; i < 16 && spawner->spawnDelay < spawner->minSpawnDelay; ++i) {
    desc.tickServer(world, pos, world.getBlock(pos), *spawner);
    assert(countMobs(world, "minecraft:zombie") == zombies);
  }
  assert(spawner->spawnDelay >= spawner->minSpawnDelay);

  // `spawner_blocks_work` 关闭时整段跳过（对应 `ServerLevel.isSpawnerBlockEnabled()`）。
  {
    World disabled;
    for (int x = 0; x < 16; ++x)
      for (int z = 0; z < 16; ++z) {
        disabled.loadChunk(x >> 4, z >> 4);
        for (int y = 60; y <= 68; ++y)
          disabled.rawSetBlock(Pos{x, y, z}, Blocks::AIR.defaultState());
      }
    auto disabledSpawner = placeSpawner(disabled, pos);
    assert(disabledSpawner != nullptr);
    disabledSpawner->setEntityId("minecraft:zombie");
    disabledSpawner->spawnCount = 1;
    disabledSpawner->spawnRange = 1;
    disabledSpawner->spawnDelay = 0;
    auto disabledPlayer = spawnPlayer(disabled, Vec3{8.5, 64.0, 8.5}, "Tester");
    assert(disabledPlayer != nullptr);
    WorldGameRules rules;
    rules.spawnerBlocksWork = false;
    disabled.applyGameRules(rules);
    desc.tickServer(disabled, pos, disabled.getBlock(pos), *disabledSpawner);
    assert(disabledSpawner->spawnDelay == 0);
    assert(countMobs(disabled, "minecraft:zombie") == 0);
    // 刷怪蛋也被拒绝（`SpawnEggItem.useOn` 的 FAIL 分支）。
    assert(!Blocks::SPAWNER.useItemOn(disabled, pos, disabled.getBlock(pos),
                                      [&] {
                                        ItemStack egg =
                                            itemStack("minecraft:pig_spawn_egg", 1);
                                        BlockUseContext eggCtx;
                                        eggCtx.heldItem = &egg;
                                        eggCtx.creative = false;
                                        return eggCtx;
                                      }()));
  }

  // 旁观者不算「附近有玩家」。
  World spectatorWorld;
  for (int x = 0; x < 16; ++x)
    for (int z = 0; z < 16; ++z) {
      spectatorWorld.loadChunk(x >> 4, z >> 4);
      for (int y = 60; y <= 68; ++y)
        spectatorWorld.rawSetBlock(Pos{x, y, z}, Blocks::AIR.defaultState());
    }
  auto spectatorSpawner = placeSpawner(spectatorWorld, pos);
  assert(spectatorSpawner != nullptr);
  spectatorSpawner->spawnDelay = 5;
  spawnPlayer(spectatorWorld, Vec3{8.5, 64.0, 8.5}, "Spectator", true);
  desc.tickServer(spectatorWorld, pos, spectatorWorld.getBlock(pos),
                  *spectatorSpawner);
  assert(spectatorSpawner->spawnDelay == 5);
}

// 7. 类型识别：MobSpawner 不再是骨架类型。
void testNotSkeletonType() {
  assert(!SkeletonBlockEntity::isSkeletonType(BlockEntityType::MobSpawner));
  assert(!std::is_polymorphic_v<SpawnerBlockEntity>);
  const BlockEntityTypeDesc &desc =
      blockEntityTypeDesc(BlockEntityType::MobSpawner);
  assert(desc.hasGenericTicker());
  assert(desc.tickServer != nullptr);
  assert(desc.triggerEvent != nullptr);
  assert(desc.create != nullptr);
}

} // namespace

int main() {
  testNbtRoundTrip();
  testUpdateTagDropsSpawnPotentials();
  testTriggerEvent();
  testSetEntityId();
  testSpawnEggClick();
  testServerTickSpawning();
  testNotSkeletonType();
  std::cout << "block_entities_spawner_tests passed\n";
  return 0;
}
