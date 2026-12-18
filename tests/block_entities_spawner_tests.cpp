#include "tuff/core/nbt.hpp"
#include "tuff/core/shapes.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/item/primed_tnt.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/mob/bee.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_game_rules.hpp"
#include "tuff/world/level/world_observers.hpp"
#include "tuff/world/loot/loot_table_registry.hpp"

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
    ItemStack pigEgg = itemStack("minecraft:pig_spawn_egg", 1);
    BlockUseContext eggCtx;
    eggCtx.heldItem = &pigEgg;
    eggCtx.creative = false;
    assert(!Blocks::SPAWNER.useItemOn(disabled, pos, disabled.getBlock(pos),
                                      eggCtx));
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

// 8. P0 回归断言（覆盖 S3D-P0-1/2/3/5/6/7/8/9/10/11/16/17/18 与 S3B-P0-5）。
void testSignFilteredListEncoding() {
  // S3D-P0-1: messages 全为字符串、filtered_messages 含样式 compound 时独立编码。
  SignTextData text;
  text.setLiteralMessages({"plain0", "plain1", "plain2", "plain3"});
  nbt::Tag styled = nbt::Tag::makeCompound();
  styled.put("text", nbt::Tag::makeString("filtered_styled"));
  styled.put("color", nbt::Tag::makeString("red"));
  text.filteredMessages[1] = styled;

  const nbt::Tag encoded = text.toTag();
  const nbt::Tag *rawMsgs = encoded.get("messages");
  const nbt::Tag *filtMsgs = encoded.get("filtered_messages");
  assert(rawMsgs && rawMsgs->isList() && rawMsgs->listElementType() == 8);
  assert(filtMsgs && filtMsgs->isList() && filtMsgs->listElementType() == 10);
  assert(filtMsgs->asList()[0].isCompound() &&
         filtMsgs->asList()[0].get("")->asStringView() == "plain0");
  assert(filtMsgs->asList()[1].isCompound() &&
         filtMsgs->asList()[1].get("text")->asStringView() == "filtered_styled" &&
         filtMsgs->asList()[1].get("color")->asStringView() == "red");

  const SignTextData reloaded = SignTextData::fromTag(encoded);
  assert(reloaded.messages[0].isString() &&
         reloaded.messages[0].asStringView() == "plain0");
  assert(reloaded.filteredMessages[0].isString() &&
         reloaded.filteredMessages[0].asStringView() == "plain0");
  assert(reloaded.filteredMessages[1].isCompound() &&
         reloaded.filteredMessages[1].get("text")->asStringView() ==
             "filtered_styled");
  assert(nbtEqual(encoded, reloaded.toTag()));
}

void testDecodeItemsListDefaultSlotZero() {
  // S3D-P0-2: 省略 Slot 时按 ItemStackWithSlot.CODEC 缺省为槽位 0。
  nbt::Tag root = nbt::Tag::makeCompound();
  nbt::Tag items = nbt::Tag::makeList(10);
  nbt::Tag entry = nbt::Tag::makeCompound();
  entry.put("id", nbt::Tag::makeString("minecraft:apple"));
  entry.put("count", nbt::Tag::makeInt(3));
  items.asList().push_back(std::move(entry));
  root.put("Items", std::move(items));

  std::vector<ItemStack> decoded(4);
  decodeItemsList(root, decoded);
  assert(decoded[0].is(Items::APPLE) && decoded[0].count == 3);
  assert(decoded[1].empty());
}

void testDecoratedPotUnpackLoot() {
  // S3D-P0-3: 未打开的战利品陶罐在比较器读取、玩家放入、破坏掉落时都会先解包并清 LootTable。
  auto registry = std::make_shared<LootTableRegistry>();
  std::string err;
  const bool ok = registry->loadSingleJson(
      "test:pot_loot",
      R"({"type":"minecraft:chest","pools":[{"rolls":1,"entries":[{"type":"minecraft:item","name":"minecraft:emerald"}]}]})",
      err);
  assert(ok);

  // 1) analogOutput 解包
  {
    World world;
    world.setLootTables(registry);
    world.loadChunk(0, 0);
    const Pos pos{2, 64, 2};
    world.setBlock(pos, Blocks::DECORATED_POT.defaultState(), 2);
    auto pot = decoratedPotEntityAt(world, pos);
    assert(pot != nullptr);
    pot->lootTable = "test:pot_loot";
    const int sig = Blocks::DECORATED_POT.getAnalogOutputSignal(
        world, pos, world.getBlock(pos), Direction::North);
    assert(sig > 0);
    assert(!pot->lootTable.has_value());
    assert(pot->item.is(Items::EMERALD));
  }

  // 2) useItemOn 先解包，再按解包后的物品判定是否可堆叠并保存
  {
    World world;
    world.setLootTables(registry);
    world.loadChunk(0, 0);
    const Pos pos{3, 64, 2};
    world.setBlock(pos, Blocks::DECORATED_POT.defaultState(), 2);
    auto pot = decoratedPotEntityAt(world, pos);
    assert(pot != nullptr);
    pot->lootTable = "test:pot_loot";

    ItemStack stick = itemStack("minecraft:stick", 1);
    BlockUseContext ctx;
    ctx.heldItem = &stick;
    bool consumed = false;
    ctx.consumeHeldItem = &consumed;
    assert(!Blocks::DECORATED_POT.useItemOn(world, pos, world.getBlock(pos), ctx));
    assert(!consumed);
    assert(!pot->lootTable.has_value());
    assert(pot->item.is(Items::EMERALD) && pot->item.count == 1);

    ItemStack emerald = itemStack("minecraft:emerald", 1);
    ctx.heldItem = &emerald;
    assert(Blocks::DECORATED_POT.useItemOn(world, pos, world.getBlock(pos), ctx));
    assert(consumed);
    assert(pot->item.is(Items::EMERALD) && pot->item.count == 2);
    const nbt::Tag saved = saveBlockEntityWithId(*pot);
    assert(saved.get("LootTable") == nullptr);
    assert(saved.get("item") != nullptr);
  }

  // 3) preRemove 破坏掉落时解包并掉出战利品
  {
    World world;
    world.setLootTables(registry);
    world.loadChunk(0, 0);
    const Pos pos{4, 64, 2};
    world.setBlock(pos, Blocks::DECORATED_POT.defaultState(), 2);
    auto pot = decoratedPotEntityAt(world, pos);
    assert(pot != nullptr);
    pot->lootTable = "test:pot_loot";
    world.setBlock(pos, Blocks::AIR.defaultState(), 2);
    bool foundEmerald = false;
    for (const auto &ent : world.entities) {
      if (ent && !ent->isRemoved() && ent->isItemEntity()) {
        const auto *ie = static_cast<const ItemEntity *>(ent.get());
        if (ie->item.is(Items::EMERALD))
          foundEmerald = true;
      }
    }
    assert(foundEmerald);
  }
}

void testVaultP0Fixes() {
  // S3D-P0-5: 省略 config 时默认 trial_key；存在 config 且省略 key_item 时为空钥匙并可无损往返。
  {
    const BlockState vaultState = Blocks::VAULT.defaultState();
    nbt::Tag absent = nbt::Tag::makeCompound();
    absent.put("id", nbt::Tag::makeString("minecraft:vault"));
    auto defaultVault = blockEntityCast<VaultBlockEntity>(
        loadBlockEntityFromNbt(absent, vaultState));
    assert(defaultVault && defaultVault->config.keyItem.is(Items::TRIAL_KEY));

    nbt::Tag keyless = nbt::Tag::makeCompound();
    keyless.put("id", nbt::Tag::makeString("minecraft:vault"));
    keyless.put("config", nbt::Tag::makeCompound());
    auto loadedKeyless = blockEntityCast<VaultBlockEntity>(
        loadBlockEntityFromNbt(keyless, vaultState));
    assert(loadedKeyless && loadedKeyless->config.keyItem.empty());

    const nbt::Tag savedKeyless = saveBlockEntityWithId(*loadedKeyless);
    assert(savedKeyless.get("config") != nullptr);
    assert(savedKeyless.get("config")->get("key_item") == nullptr);
    auto reloadedKeyless = blockEntityCast<VaultBlockEntity>(
        loadBlockEntityFromNbt(savedKeyless, vaultState));
    assert(reloadedKeyless && reloadedKeyless->config.keyItem.empty());
  }

  // S3D-P0-6 & S3D-P0-7: 多物品钥匙按配置数量扣减；空战利品表不合成回退、不扣钥匙、不解锁、不记名。
  {
    auto registry = std::make_shared<LootTableRegistry>();
    std::string err;
    assert(registry->loadSingleJson(
        "test:vault_reward",
        R"({"type":"minecraft:chest","pools":[{"rolls":1,"entries":[{"type":"minecraft:item","name":"minecraft:gold_ingot"}]}]})",
        err));
    assert(registry->loadSingleJson(
        "test:vault_empty", R"({"type":"minecraft:chest","pools":[]})", err));

    World world;
    world.setLootTables(registry);
    world.loadChunk(0, 0);
    const Pos pos{5, 64, 5};
    const BlockState activeState = Blocks::VAULT.defaultState().with(
        PropertyKind::VaultState, static_cast<std::uint8_t>(VaultState::Active));
    world.setBlock(pos, activeState, 2);
    auto vault = vaultEntityAt(world, pos);
    assert(vault != nullptr);
    vault->config.keyItem = itemStack("minecraft:trial_key", 3);
    vault->config.lootTable = "test:vault_empty";

    auto player = spawnPlayer(world, Vec3{5.5, 64.0, 6.5}, "VaultTester");
    player->creative = false;
    player->spectator = false;
    ItemStack keys = itemStack("minecraft:trial_key", 5);
    BlockUseContext ctx;
    ctx.heldItem = &keys;
    ctx.creative = false;
    ctx.sourceEntity = player.get();
    bool consumed = false;
    int consumeCount = 0;
    ctx.consumeHeldItem = &consumed;
    ctx.consumeHeldCount = &consumeCount;

    assert(Blocks::VAULT.useItemOn(world, pos, world.getBlock(pos), ctx));
    assert(!consumed && consumeCount == 0);
    assert(vaultStateOf(world.getBlock(pos)) == VaultState::Active);
    assert(vault->serverData.rewardedPlayers.empty());
    assert(vault->serverData.itemsToEject.empty());

    vault->config.lootTable = "test:vault_reward";
    assert(Blocks::VAULT.useItemOn(world, pos, world.getBlock(pos), ctx));
    assert(consumed && consumeCount == 3);
    assert(vaultStateOf(world.getBlock(pos)) == VaultState::Unlocking);
    assert(vault->serverData.rewardedPlayers.size() == 1);
    assert(vault->serverData.itemsToEject.size() == 1 &&
           vault->serverData.itemsToEject[0].is(Items::GOLD_INGOT));
  }
}

void testTrialSpawnerP0Fixes() {
  // S3D-P0-8: 显式空 loot_tables_to_eject 与省略区分；空战利品不合成钥匙。
  {
    nbt::Tag emptyTables = nbt::Tag::makeCompound();
    emptyTables.put("loot_tables_to_eject", nbt::Tag::makeList(10));
    const TrialSpawnerConfig cfgEmpty =
        TrialSpawnerConfig::fromTag(emptyTables, false);
    assert(cfgEmpty.lootTablesToEject.empty());

    const TrialSpawnerConfig cfgOmitted =
        TrialSpawnerConfig::fromTag(nbt::Tag::makeCompound(), false);
    assert(!cfgOmitted.lootTablesToEject.empty());

    // 空战利品表弹射不得合成试炼钥匙。
    auto registry = std::make_shared<LootTableRegistry>();
    std::string err;
    assert(registry->loadSingleJson(
        "test:trial_empty", R"({"type":"minecraft:empty","pools":[]})", err));
    World world;
    world.setLootTables(registry);
    world.loadChunk(0, 0);
    const Pos pos{4, 64, 4};
    world.setBlock(
        pos,
        Blocks::TRIAL_SPAWNER.defaultState().with(
            PropertyKind::TrialSpawnerState,
            static_cast<std::uint8_t>(TrialSpawnerState::EjectingReward)),
        2);
    auto ts = trialSpawnerEntityAt(world, pos);
    assert(ts != nullptr);
    ts->registeredPlayers.push_back(std::array<std::int32_t, 4>{1, 2, 3, 4});
    ts->ejectingLootTable = "test:trial_empty";
    ts->cooldownEndsAt = 0;
    blockEntityTypeDesc(BlockEntityType::TrialSpawner)
        .tickServer(world, pos, world.getBlock(pos), *ts);
    int droppedItems = 0;
    for (const auto &ent : world.entities) {
      if (ent && !ent->isRemoved() && ent->isItemEntity())
        ++droppedItems;
    }
    assert(droppedItems == 0);
  }

  // S3D-P0-9: Peaceful 与 spawnMobs=false 门控试炼状态机并重置统计。
  {
    World world;
    for (int x = 0; x < 16; ++x)
      for (int z = 0; z < 16; ++z) {
        world.loadChunk(x >> 4, z >> 4);
        for (int y = 60; y <= 68; ++y)
          world.rawSetBlock(Pos{x, y, z}, Blocks::AIR.defaultState());
      }
    const Pos pos{8, 64, 8};
    world.setBlock(
        pos,
        Blocks::TRIAL_SPAWNER.defaultState().with(
            PropertyKind::TrialSpawnerState,
            static_cast<std::uint8_t>(TrialSpawnerState::WaitingForPlayers)),
        2);
    auto ts = trialSpawnerEntityAt(world, pos);
    assert(ts != nullptr);
    ts->overrideEntityToSpawn("minecraft:zombie");
    auto player = spawnPlayer(world, Vec3{8.5, 64.0, 9.5}, "TrialPlayer");
    player->creative = false;
    player->spectator = false;
    const auto &desc = blockEntityTypeDesc(BlockEntityType::TrialSpawner);

    world.setDifficulty(Difficulty::Peaceful);
    for (int i = 0; i < 25; ++i) {
      world.setGameTime(world.gameTime() + 1);
      desc.tickServer(world, pos, world.getBlock(pos), *ts);
    }
    assert(trialSpawnerStateOf(world.getBlock(pos)) ==
           TrialSpawnerState::WaitingForPlayers);
    assert(ts->registeredPlayers.empty());

    world.setDifficulty(Difficulty::Normal);
    WorldGameRules rules;
    rules.spawnMobs = false;
    world.applyGameRules(rules);
    world.setBlock(
        pos,
        Blocks::TRIAL_SPAWNER.defaultState().with(
            PropertyKind::TrialSpawnerState,
            static_cast<std::uint8_t>(TrialSpawnerState::Active)),
        2);
    ts->registeredPlayers.push_back(player->uuid);
    ts->totalMobsSpawned = 2;
    desc.tickServer(world, pos, world.getBlock(pos), *ts);
    assert(trialSpawnerStateOf(world.getBlock(pos)) ==
           TrialSpawnerState::WaitingForPlayers);
    assert(ts->registeredPlayers.empty() && ts->totalMobsSpawned == 0);
  }

  // S3D-P0-16: 刷怪蛋点击只替换 spawnPotentials，保留自定义配置并进入 inactive。
  {
    World world;
    world.loadChunk(0, 0);
    const Pos pos{4, 64, 4};
    world.setBlock(
        pos,
        Blocks::TRIAL_SPAWNER.defaultState().with(
            PropertyKind::TrialSpawnerState,
            static_cast<std::uint8_t>(TrialSpawnerState::Active)),
        2);
    auto ts = trialSpawnerEntityAt(world, pos);
    assert(ts != nullptr);
    ts->normalConfig.spawnRange = 7;
    ts->normalConfig.totalMobs = 11.0f;
    ts->normalConfig.ticksBetweenSpawn = 15;
    ts->normalConfig.lootTablesToEject = {{"test:custom_reward", 5}};
    ts->normalConfig.itemsToDropWhenOminous = "test:custom_ominous_items";
    ts->ominousConfig.spawnRange = 9;
    ts->ominousConfig.lootTablesToEject = {{"test:custom_ominous_reward", 3}};

    ItemStack egg = itemStack("minecraft:skeleton_spawn_egg", 1);
    BlockUseContext ctx;
    ctx.heldItem = &egg;
    ctx.creative = false;
    bool consumed = false;
    ctx.consumeHeldItem = &consumed;
    assert(Blocks::TRIAL_SPAWNER.useItemOn(world, pos, world.getBlock(pos), ctx));
    assert(consumed);
    assert(trialSpawnerStateOf(world.getBlock(pos)) ==
           TrialSpawnerState::Inactive);
    assert(ts->normalConfig.spawnRange == 7);
    assert(ts->normalConfig.totalMobs == 11.0f);
    assert(ts->normalConfig.ticksBetweenSpawn == 15);
    assert(ts->normalConfig.lootTablesToEject.size() == 1 &&
           ts->normalConfig.lootTablesToEject[0].id == "test:custom_reward");
    assert(ts->normalConfig.itemsToDropWhenOminous ==
           "test:custom_ominous_items");
    assert(ts->ominousConfig.spawnRange == 9);
    assert(ts->normalConfigTag.has_value() && ts->ominousConfigTag.has_value());
    assert(ts->entityId() == "minecraft:skeleton");
  }

  // S3D-P0-18: 转入 ominous 时先掉落已追踪生物的保留装备（dropChance > 1.0f），再 discard。
  {
    World world;
    for (int x = 0; x < 16; ++x)
      for (int z = 0; z < 16; ++z) {
        world.loadChunk(x >> 4, z >> 4);
        for (int y = 60; y <= 68; ++y)
          world.rawSetBlock(Pos{x, y, z}, Blocks::AIR.defaultState());
      }
    const Pos pos{8, 64, 8};
    world.setBlock(
        pos,
        Blocks::TRIAL_SPAWNER.defaultState().with(
            PropertyKind::TrialSpawnerState,
            static_cast<std::uint8_t>(TrialSpawnerState::Active)),
        2);
    auto ts = trialSpawnerEntityAt(world, pos);
    assert(ts != nullptr);
    ts->overrideEntityToSpawn("minecraft:zombie");
    auto mob = createMob(world, "minecraft:zombie");
    assert(mob != nullptr);
    mob->setPos(Vec3{8.5, 64.0, 10.5});
    mob->setItemSlot(EquipmentSlot::MainHand,
                     itemStack("minecraft:diamond_sword", 1));
    mob->setGuaranteedDrop(EquipmentSlot::MainHand);
    mob->setItemSlot(EquipmentSlot::Head,
                     itemStack("minecraft:iron_helmet", 1));
    // 默认 0.085f（非保留装备）不应掉落。
    world.addEntity(mob);
    ts->currentMobs.push_back(mob->uuid);

    auto player = spawnPlayer(world, Vec3{8.5, 64.0, 9.5}, "OmenPlayer");
    player->creative = false;
    player->spectator = false;
    assert(player->addEffect(MobEffectInstance(MobEffectId::TrialOmen, 200, 0)));
    const auto &desc = blockEntityTypeDesc(BlockEntityType::TrialSpawner);
    for (int i = 0; i < 25 && !ts->ominous; ++i) {
      world.setGameTime(world.gameTime() + 1);
      desc.tickServer(world, pos, world.getBlock(pos), *ts);
    }
    assert(ts->ominous);
    assert(mob->isRemoved());
    bool droppedSword = false;
    bool droppedHelmet = false;
    for (const auto &ent : world.entities) {
      if (!ent || ent->isRemoved() || !ent->isItemEntity())
        continue;
      const auto *ie = static_cast<const ItemEntity *>(ent.get());
      if (ie->item.is(Items::DIAMOND_SWORD))
        droppedSword = true;
      if (ie->item.is(Items::IRON_HELMET))
        droppedHelmet = true;
    }
    assert(droppedSword);
    assert(!droppedHelmet);
  }
}

void testBeehiveExplosionAndLecternOrder() {
  // S3D-P0-10 / S3B-P0-5: TNT 爆炸摧毁蜂箱前紧急释放其中的蜜蜂。
  {
    World world;
    for (int x = 0; x < 16; ++x)
      for (int z = 0; z < 16; ++z) {
        world.loadChunk(x >> 4, z >> 4);
        for (int y = 60; y <= 68; ++y)
          world.rawSetBlock(Pos{x, y, z}, Blocks::AIR.defaultState());
      }
    const Pos hivePos{8, 64, 8};
    world.setBlock(hivePos, Blocks::BEEHIVE.defaultState(), 2);
    auto hive = beehiveEntityAt(world, hivePos);
    assert(hive != nullptr);
    auto bee = std::make_shared<Bee>();
    bee->setPos(Vec3{8.5, 65.0, 8.5});
    assert(hive->addOccupant(world, hivePos, *bee, false));
    assert(hive->occupantCount() == 1);

    auto tnt = std::make_shared<PrimedTnt>(world, Vec3{8.5, 64.5, 9.5});
    world.addEntity(tnt);
    world.explode(tnt.get(), Vec3{8.5, 64.5, 9.5}, 4.0f, false);
    assert(world.getBlock(hivePos).isAir());
    assert(countMobs(world, "minecraft:bee") == 1);
  }

  // S3D-P0-11: LecternBlockEntity::setPage 先标脏/通知比较器，再拉高 POWERED 脉冲。
  {
    World world;
    world.loadChunk(0, 0);
    const Pos pos{6, 64, 6};
    world.setBlock(
        pos,
        Blocks::LECTERN.defaultState().with(PropertyKind::HasBook,
                                            std::uint8_t{1}),
        2);
    auto lectern = lecternEntityAt(world, pos);
    assert(lectern != nullptr);
    ItemComponentData bookComp;
    bookComp.getOrEmplace<ComponentId::WritableBookContent>().pages = {"p1", "p2", "p3"};
    lectern->setBook(
        withItemComponents(itemStack("minecraft:writable_book", 1), bookComp));

    bool sawMutationBeforePower = false;
    world.observers().blockEntityMutationObserver = [&](Pos p) {
      if (p == pos && !sawMutationBeforePower) {
        assert(world.getBlock(pos).getView("powered", "false") == "false");
        sawMutationBeforePower = true;
      }
    };
    assert(lectern->setPage(world, pos, 1));
    assert(sawMutationBeforePower);
    assert(world.getBlock(pos).getView("powered", "false") == "true");
    assert(world.hasScheduledTick(pos, BlockRef(Blocks::LECTERN)));
  }
}

void testRiderTreeUuidPreflight() {
  // S3D-P0-17: 乘客 UUID 已存在时，整棵骑乘树被预检拒绝（根载具与乘客均不入世界）。
  World world;
  for (int x = 0; x < 16; ++x)
    for (int z = 0; z < 16; ++z) {
      world.loadChunk(x >> 4, z >> 4);
      for (int y = 60; y <= 68; ++y)
        world.rawSetBlock(Pos{x, y, z}, Blocks::AIR.defaultState());
    }
  const std::array<std::int32_t, 4> collidingUuid{11, 22, 33, 44};
  auto existing = createMob(world, "minecraft:skeleton");
  assert(existing != nullptr);
  existing->uuid = collidingUuid;
  existing->setPos(Vec3{2.5, 64.0, 2.5});
  assert(world.addEntity(existing) != nullptr);

  // 直接测试 entity_codec::addEntityTreeToWorld 预检。
  {
    auto root = createMob(world, "minecraft:spider");
    auto rider = createMob(world, "minecraft:skeleton");
    assert(root && rider);
    root->setPos(Vec3{4.5, 64.0, 4.5});
    rider->setPos(Vec3{4.5, 65.0, 4.5});
    rider->uuid = collidingUuid;
    assert(rider->startRiding(*root, true, false));
    const std::size_t beforeCount = world.entities.size();
    entity_codec::addEntityTreeToWorld(world, root);
    assert(world.entities.size() == beforeCount);
  }

  // 刷怪笼生成包含冲突乘客 UUID 的骑乘树时整棵拒绝，不残留根载具。
  {
    const Pos pos{8, 64, 8};
    auto spawner = placeSpawner(world, pos);
    assert(spawner != nullptr);
    nbt::Tag passenger = nbt::Tag::makeCompound();
    passenger.put("id", nbt::Tag::makeString("minecraft:skeleton"));
    passenger.put("UUID", nbt::Tag::makeIntArray({11, 22, 33, 44}));
    nbt::Tag passengers = nbt::Tag::makeList(10);
    passengers.asList().push_back(std::move(passenger));

    nbt::Tag entity = nbt::Tag::makeCompound();
    entity.put("id", nbt::Tag::makeString("minecraft:spider"));
    entity.put("Pos", nbt::Tag::makeList(6, {nbt::Tag::makeDouble(8.5),
                                             nbt::Tag::makeDouble(65.0),
                                             nbt::Tag::makeDouble(8.5)}));
    entity.put("Passengers", std::move(passengers));

    nbt::Tag spawnData = nbt::Tag::makeCompound();
    spawnData.put("entity", std::move(entity));
    spawner->spawnData = std::move(spawnData);
    spawner->spawnDelay = 0;
    spawner->spawnCount = 1;
    spawner->minSpawnDelay = 200;
    spawner->maxSpawnDelay = 800;
    auto player = spawnPlayer(world, Vec3{8.5, 64.0, 9.5}, "RiderTester");
    assert(player != nullptr);

    const std::size_t spidersBefore = countMobs(world, "minecraft:spider");
    const auto &desc = blockEntityTypeDesc(BlockEntityType::MobSpawner);
    desc.tickServer(world, pos, world.getBlock(pos), *spawner);
    assert(countMobs(world, "minecraft:spider") == spidersBefore);
    assert(spawner->spawnDelay >= spawner->minSpawnDelay);
  }
}

void testSpawnerP1Fixes() {
  // S3D-P1-13: 运行期 32 位整数字段 + Delay 读 short / 其余 6 字段读 int / 写盘全 TAG_Short。
  {
    World world;
    for (int x = 0; x < 16; ++x)
      for (int z = 0; z < 16; ++z) {
        world.loadChunk(x >> 4, z >> 4);
        for (int y = 60; y <= 68; ++y)
          world.rawSetBlock(Pos{x, y, z}, Blocks::AIR.defaultState());
      }
    nbt::Tag tag = nbt::Tag::makeCompound();
    tag.put("id", nbt::Tag::makeString("minecraft:mob_spawner"));
    tag.put("x", nbt::Tag::makeInt(8));
    tag.put("y", nbt::Tag::makeInt(64));
    tag.put("z", nbt::Tag::makeInt(8));
    tag.put("Delay", nbt::Tag::makeInt(40000));
    tag.put("MinSpawnDelay", nbt::Tag::makeInt(40000));
    tag.put("MaxSpawnDelay", nbt::Tag::makeInt(40001));
    tag.put("SpawnCount", nbt::Tag::makeInt(40000));
    tag.put("MaxNearbyEntities", nbt::Tag::makeInt(40000));
    tag.put("RequiredPlayerRange", nbt::Tag::makeInt(40000));
    tag.put("SpawnRange", nbt::Tag::makeInt(40000));

    auto loaded = blockEntityCast<SpawnerBlockEntity>(
        loadBlockEntityFromNbt(tag, Blocks::SPAWNER.defaultState()));
    assert(loaded != nullptr);
    assert(loaded->spawnDelay == static_cast<std::int16_t>(40000));
    assert(loaded->minSpawnDelay == 40000);
    assert(loaded->maxSpawnDelay == 40001);
    assert(loaded->spawnCount == 40000);
    assert(loaded->maxNearbyEntities == 40000);
    assert(loaded->requiredPlayerRange == 40000);
    assert(loaded->spawnRange == 40000);

    // 触发 spawnerDelay：必须保持正 32 位值 40000，不得溢出为负数。
    const Pos pos{8, 64, 8};
    world.rawSetBlock(pos, Blocks::SPAWNER.defaultState());
    loaded->spawnDelay = -1;
    world.setBlockEntity(loaded);
    auto player = spawnPlayer(world, Vec3{8.5, 64.0, 9.5}, "P13");
    assert(player != nullptr);
    blockEntityTypeDesc(BlockEntityType::MobSpawner)
        .tickServer(world, pos, world.getBlock(pos), *loaded);
    assert(loaded->spawnDelay == 39999); // -1 -> delay() sets 40000, then >0 decrements to 39999.

    const nbt::Tag saved = saveBlockEntityWithId(*loaded);
    for (std::string_view key :
         {"Delay", "MinSpawnDelay", "MaxSpawnDelay", "SpawnCount",
          "MaxNearbyEntities", "RequiredPlayerRange", "SpawnRange"}) {
      const nbt::Tag *f = field(saved, key);
      assert(f != nullptr && f->type() == 2); // TAG_Short
    }
  }

  // S3D-P1-14: 缺失 SpawnData 物化默认项；未知实体 ID 与损坏 NBT 均立即走 spawnerDelay 且不替补实体。
  {
    const auto &desc = blockEntityTypeDesc(BlockEntityType::MobSpawner);
    // 1) 空 SpawnData 物化并立刻重排延迟。
    {
      World world;
      const Pos pos{8, 64, 8};
      auto spawner = placeSpawner(world, pos);
      spawner->spawnDelay = 0;
      spawner->minSpawnDelay = 220;
      spawner->maxSpawnDelay = 220;
      auto player = spawnPlayer(world, Vec3{8.5, 64.0, 9.5}, "P14a");
      assert(player != nullptr);
      desc.tickServer(world, pos, world.getBlock(pos), *spawner);
      assert(spawner->spawnData.has_value());
      assert(spawner->spawnDelay == 220);
    }
    // 2) 未知实体 ID 立即走 spawnerDelay。
    {
      World world;
      const Pos pos{8, 64, 8};
      auto spawner = placeSpawner(world, pos);
      spawner->setEntityId("test:unknown_mob");
      spawner->spawnDelay = 0;
      spawner->minSpawnDelay = 150;
      spawner->maxSpawnDelay = 150;
      auto player = spawnPlayer(world, Vec3{8.5, 64.0, 9.5}, "P14b");
      assert(player != nullptr);
      desc.tickServer(world, pos, world.getBlock(pos), *spawner);
      assert(spawner->spawnDelay == 150);
    }
    // 3) 损坏实体 NBT 不得替补默认实体，且立即走 spawnerDelay。
    {
      World world;
      for (int x = 0; x < 16; ++x)
        for (int z = 0; z < 16; ++z) {
          world.loadChunk(x >> 4, z >> 4);
          for (int y = 60; y <= 68; ++y)
            world.rawSetBlock(Pos{x, y, z}, Blocks::AIR.defaultState());
        }
      const Pos pos{8, 64, 8};
      auto spawner = placeSpawner(world, pos);
      nbt::Tag ent = nbt::Tag::makeCompound();
      ent.put("id", nbt::Tag::makeString("minecraft:zombie"));
      ent.put("Pos", nbt::Tag::makeList(6, {nbt::Tag::makeDouble(8.5),
                                            nbt::Tag::makeDouble(65.0),
                                            nbt::Tag::makeDouble(8.5)}));
      // 非法长度的 Rotation 列表导致 decodeEntityNbt 失败。
      ent.put("Rotation", nbt::Tag::makeList(5, {nbt::Tag::makeFloat(0.0f)}));
      nbt::Tag sd = nbt::Tag::makeCompound();
      sd.put("entity", std::move(ent));
      spawner->spawnData = std::move(sd);
      spawner->spawnDelay = 0;
      spawner->minSpawnDelay = 175;
      spawner->maxSpawnDelay = 175;
      auto player = spawnPlayer(world, Vec3{8.5, 64.0, 9.5}, "P14c");
      assert(player != nullptr);
      desc.tickServer(world, pos, world.getBlock(pos), *spawner);
      assert(countMobs(world, "minecraft:zombie") == 0);
      assert(spawner->spawnDelay == 175);
    }
  }

  // S3D-P1-15: Monster Spawner 解析并应用 SpawnData.equipment（含按槽位 map 与统一 float）。
  {
    auto registry = std::make_shared<LootTableRegistry>();
    std::string err;
    assert(registry->loadSingleJson(
        "test:spawner_equip",
        R"({"type":"minecraft:equipment","pools":[
          {"rolls":1,"entries":[{"type":"minecraft:item","name":"minecraft:iron_helmet"}]},
          {"rolls":1,"entries":[{"type":"minecraft:item","name":"minecraft:iron_sword"}]}
        ]})",
        err));

    World world;
    world.setLootTables(registry);
    for (int x = 0; x < 16; ++x)
      for (int z = 0; z < 16; ++z) {
        world.loadChunk(x >> 4, z >> 4);
        for (int y = 60; y <= 68; ++y)
          world.rawSetBlock(Pos{x, y, z}, Blocks::AIR.defaultState());
      }
    const Pos pos{8, 64, 8};
    auto spawner = placeSpawner(world, pos);
    nbt::Tag ent = nbt::Tag::makeCompound();
    ent.put("id", nbt::Tag::makeString("minecraft:zombie"));
    ent.put("Pos", nbt::Tag::makeList(6, {nbt::Tag::makeDouble(8.5),
                                          nbt::Tag::makeDouble(65.0),
                                          nbt::Tag::makeDouble(8.5)}));
    nbt::Tag chances = nbt::Tag::makeCompound();
    chances.put("head", nbt::Tag::makeFloat(0.75f));
    chances.put("mainhand", nbt::Tag::makeFloat(0.25f));
    nbt::Tag eq = nbt::Tag::makeCompound();
    eq.put("loot_table", nbt::Tag::makeString("test:spawner_equip"));
    eq.put("slot_drop_chances", std::move(chances));
    nbt::Tag sd = nbt::Tag::makeCompound();
    sd.put("entity", std::move(ent));
    sd.put("equipment", std::move(eq));
    spawner->spawnData = std::move(sd);
    spawner->spawnDelay = 0;
    spawner->spawnCount = 1;
    auto player = spawnPlayer(world, Vec3{8.5, 64.0, 9.5}, "P15");
    assert(player != nullptr);
    blockEntityTypeDesc(BlockEntityType::MobSpawner)
        .tickServer(world, pos, world.getBlock(pos), *spawner);
    bool checked = false;
    for (const auto &e : world.entities) {
      if (auto *mob = dynamic_cast<Mob *>(e.get());
          mob && mob->typeName() == "minecraft:zombie") {
        assert(mob->getItemBySlot(EquipmentSlot::Head).is(Items::IRON_HELMET));
        assert(mob->getItemBySlot(EquipmentSlot::MainHand).is(Items::IRON_SWORD));
        assert(std::fabs(mob->dropChance(EquipmentSlot::Head) - 0.75f) < 1e-5f);
        assert(std::fabs(mob->dropChance(EquipmentSlot::MainHand) - 0.25f) < 1e-5f);
        checked = true;
      }
    }
    assert(checked);
  }
}

void testSpawnerBatchR2Fixes() {
  // S3D-P1-9: MaxNearbyEntities counts by exact Java runtime class:
  // all 9 wood boats share Boat.class; all 9 wood chest boats share
  // ChestBoat.class; bamboo_raft / bamboo_chest_raft are distinct classes.
  {
    auto setupWorld = []() {
      World w;
      for (int x = 0; x < 16; ++x)
        for (int z = 0; z < 16; ++z) {
          w.loadChunk(x >> 4, z >> 4);
          for (int y = 60; y <= 68; ++y)
            w.rawSetBlock(Pos{x, y, z}, Blocks::AIR.defaultState());
        }
      return w;
    };

    auto makeExplicitSpawnData = [](std::string_view id) {
      nbt::Tag ent = nbt::Tag::makeCompound();
      ent.put("id", nbt::Tag::makeString(std::string(id)));
      ent.put("Pos", nbt::Tag::makeList(6, {nbt::Tag::makeDouble(8.5),
                                            nbt::Tag::makeDouble(65.0),
                                            nbt::Tag::makeDouble(8.5)}));
      nbt::Tag sd = nbt::Tag::makeCompound();
      sd.put("entity", std::move(ent));
      return sd;
    };

    // 1) spruce_boat blocks oak_boat when maxNearbyEntities == 1.
    {
      World world = setupWorld();
      const Pos pos{8, 64, 8};
      auto spawner = placeSpawner(world, pos);
      spawner->spawnData = makeExplicitSpawnData("minecraft:oak_boat");
      spawner->spawnDelay = 0;
      spawner->spawnCount = 1;
      spawner->maxNearbyEntities = 1;
      spawner->minSpawnDelay = 200;
      spawner->maxSpawnDelay = 200;
      auto player = spawnPlayer(world, Vec3{8.5, 64.0, 9.5}, "BoatA");
      assert(player != nullptr);
      auto existing = createEntityById(world, "minecraft:spruce_boat",
                                       Vec3{8.5, 65.0, 10.5});
      assert(existing != nullptr);
      world.addEntity(existing);
      blockEntityTypeDesc(BlockEntityType::MobSpawner)
          .tickServer(world, pos, world.getBlock(pos), *spawner);
      assert(countMobs(world, "minecraft:oak_boat") == 0);
      assert(spawner->spawnDelay == 200);
    }

    // 2) bamboo_raft (Raft.class) does NOT block oak_boat (Boat.class).
    {
      World world = setupWorld();
      const Pos pos{8, 64, 8};
      auto spawner = placeSpawner(world, pos);
      spawner->spawnData = makeExplicitSpawnData("minecraft:oak_boat");
      spawner->spawnDelay = 0;
      spawner->spawnCount = 1;
      spawner->maxNearbyEntities = 1;
      spawner->minSpawnDelay = 200;
      spawner->maxSpawnDelay = 200;
      auto player = spawnPlayer(world, Vec3{8.5, 64.0, 9.5}, "BoatB");
      assert(player != nullptr);
      auto raft = createEntityById(world, "minecraft:bamboo_raft",
                                   Vec3{8.5, 65.0, 10.5});
      assert(raft != nullptr);
      world.addEntity(raft);
      blockEntityTypeDesc(BlockEntityType::MobSpawner)
          .tickServer(world, pos, world.getBlock(pos), *spawner);
      assert(countMobs(world, "minecraft:oak_boat") == 1);
    }

    // 3) birch_chest_boat blocks oak_chest_boat; bamboo_chest_raft does not.
    {
      World world = setupWorld();
      const Pos pos{8, 64, 8};
      auto spawner = placeSpawner(world, pos);
      spawner->spawnData = makeExplicitSpawnData("minecraft:oak_chest_boat");
      spawner->spawnDelay = 0;
      spawner->spawnCount = 1;
      spawner->maxNearbyEntities = 1;
      spawner->minSpawnDelay = 200;
      spawner->maxSpawnDelay = 200;
      auto player = spawnPlayer(world, Vec3{8.5, 64.0, 9.5}, "ChestBoatA");
      assert(player != nullptr);
      auto other = createEntityById(world, "minecraft:birch_chest_boat",
                                    Vec3{8.5, 65.0, 10.5});
      assert(other != nullptr);
      world.addEntity(other);
      blockEntityTypeDesc(BlockEntityType::MobSpawner)
          .tickServer(world, pos, world.getBlock(pos), *spawner);
      assert(countMobs(world, "minecraft:oak_chest_boat") == 0);
      assert(spawner->spawnDelay == 200);
    }
  }

  // S3D-P1-10: CustomSpawnRules preserves signed (rawSkyLight - skyDarken).
  {
    World world;
    for (int x = 0; x < 16; ++x)
      for (int z = 0; z < 16; ++z) {
        world.loadChunk(x >> 4, z >> 4);
        for (int y = 60; y <= 68; ++y)
          world.rawSetBlock(Pos{x, y, z}, Blocks::AIR.defaultState());
      }
    const Pos pos{8, 64, 8};
    auto spawner = placeSpawner(world, pos);
    nbt::Tag ent = nbt::Tag::makeCompound();
    ent.put("id", nbt::Tag::makeString("minecraft:zombie"));
    ent.put("Pos", nbt::Tag::makeList(6, {nbt::Tag::makeDouble(8.5),
                                          nbt::Tag::makeDouble(65.0),
                                          nbt::Tag::makeDouble(8.5)}));
    nbt::Tag skyRange = nbt::Tag::makeCompound();
    skyRange.put("min_inclusive", nbt::Tag::makeInt(0));
    skyRange.put("max_inclusive", nbt::Tag::makeInt(7));
    nbt::Tag rules = nbt::Tag::makeCompound();
    rules.put("sky_light_limit", std::move(skyRange));
    nbt::Tag sd = nbt::Tag::makeCompound();
    sd.put("entity", std::move(ent));
    sd.put("custom_spawn_rules", std::move(rules));
    spawner->spawnData = std::move(sd);
    spawner->spawnDelay = 0;
    spawner->spawnCount = 1;
    spawner->minSpawnDelay = 200;
    spawner->maxSpawnDelay = 200;
    auto player = spawnPlayer(world, Vec3{8.5, 64.0, 9.5}, "SkyDarkenTester");
    assert(player != nullptr);

    // rawSkyLight == 0, skyDarken == 11 -> effective sky light == -11 (< 0): rejected.
    world.skyDarken = 11;
    blockEntityTypeDesc(BlockEntityType::MobSpawner)
        .tickServer(world, pos, world.getBlock(pos), *spawner);
    assert(countMobs(world, "minecraft:zombie") == 0);

    // skyDarken == 0 -> effective sky light == 0 (in [0, 7]): allowed.
    world.skyDarken = 0;
    spawner->spawnDelay = 0;
    blockEntityTypeDesc(BlockEntityType::MobSpawner)
        .tickServer(world, pos, world.getBlock(pos), *spawner);
    assert(countMobs(world, "minecraft:zombie") == 1);
  }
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
  testSignFilteredListEncoding();
  testDecodeItemsListDefaultSlotZero();
  testDecoratedPotUnpackLoot();
  testVaultP0Fixes();
  testTrialSpawnerP0Fixes();
  testBeehiveExplosionAndLecternOrder();
  testRiderTreeUuidPreflight();
  testSpawnerP1Fixes();
  testSpawnerBatchR2Fixes();
  std::cout << "block_entities_spawner_tests passed\n";
  return 0;
}
