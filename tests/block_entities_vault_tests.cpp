#include "tuff/core/nbt.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "tuff/world/level/world.hpp"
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

// VaultBlockEntity（`VaultBlockEntity.java` + vault 包）的行为断言：
//   1. config / shared_data / server_data 的 NBT 往返、空状态逐字节恒等、
//      extraNbt 保留、buildUpdateTag 只含 shared_data。
//   2. 4 状态 FSM：inactive -> active -> unlocking -> ejecting -> inactive，
//      钥匙消耗、奖励名单、真实 ItemEntity 弹射。
//   3. 已奖励玩家不能二次解锁；第二名未奖励玩家可以激活并解锁。
//   4. ominous vault 拒绝普通钥匙、接受 ominous 钥匙。
//   5. 不再是骨架类型 / 非多态。
namespace {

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

nbt::Tag uuidTag(std::int32_t base) {
  return nbt::Tag::makeIntArray({base, base + 1, base + 2, base + 3});
}

nbt::Tag uuidListTag(std::initializer_list<std::int32_t> bases) {
  nbt::Tag list = nbt::Tag::makeList(11);
  for (std::int32_t base : bases)
    list.asList().push_back(uuidTag(base));
  return list;
}

nbt::Tag itemTag(std::string_view id, int count) {
  nbt::Tag item = nbt::Tag::makeCompound();
  item.put("id", nbt::Tag::makeString(id));
  item.put("count", nbt::Tag::makeInt(count));
  return item;
}

nbt::Tag itemListTag() {
  nbt::Tag list = nbt::Tag::makeList(10);
  list.asList().push_back(itemTag("minecraft:diamond", 2));
  list.asList().push_back(itemTag("minecraft:emerald", 1));
  return list;
}

nbt::Tag configTag() {
  nbt::Tag config = nbt::Tag::makeCompound();
  config.put("loot_table",
             nbt::Tag::makeString("minecraft:chests/trial_chambers/reward_rare"));
  config.put("activation_range", nbt::Tag::makeDouble(5.0));
  config.put("deactivation_range", nbt::Tag::makeDouble(5.5));
  config.put("key_item", itemTag("minecraft:ominous_trial_key", 2));
  config.put("override_loot_table_to_display",
             nbt::Tag::makeString(
                 "minecraft:chests/trial_chambers/reward_ominous_unique"));
  return config;
}

nbt::Tag sharedDataTag() {
  nbt::Tag shared = nbt::Tag::makeCompound();
  shared.put("display_item", itemTag("minecraft:emerald", 3));
  shared.put("connected_players", uuidListTag({100, 200}));
  shared.put("connected_particles_range", nbt::Tag::makeDouble(6.0));
  return shared;
}

nbt::Tag serverDataTag() {
  nbt::Tag server = nbt::Tag::makeCompound();
  server.put("rewarded_players", uuidListTag({300}));
  server.put("state_updating_resumes_at", nbt::Tag::makeLong(1234));
  server.put("items_to_eject", itemListTag());
  server.put("total_ejections_needed", nbt::Tag::makeInt(2));
  return server;
}

nbt::Tag allFieldsTag() {
  nbt::Tag tag = nbt::Tag::makeCompound();
  // extraNbt 由 saveBlockEntityWithId 先写。
  tag.put("KeepMe", nbt::Tag::makeString("kept"));
  tag.put("id", nbt::Tag::makeString("minecraft:vault"));
  tag.put("x", nbt::Tag::makeInt(3));
  tag.put("y", nbt::Tag::makeInt(64));
  tag.put("z", nbt::Tag::makeInt(-7));
  tag.put("config", configTag());
  tag.put("shared_data", sharedDataTag());
  tag.put("server_data", serverDataTag());
  return tag;
}

std::shared_ptr<VaultBlockEntity> placeVault(World &world, Pos pos,
                                             BlockState state) {
  world.loadChunk(pos.x >> 4, pos.z >> 4);
  world.rawSetBlock(pos, state);
  auto be = blockEntityTypeDesc(BlockEntityType::Vault).create(pos, state);
  assert(be != nullptr);
  world.setBlockEntity(be);
  auto vault = world.getBlockEntity<VaultBlockEntity>(pos);
  assert(vault != nullptr);
  return vault;
}

void clearArea(World &world) {
  for (int x = 0; x < 16; ++x) {
    for (int z = 0; z < 16; ++z) {
      world.loadChunk(x >> 4, z >> 4);
      for (int y = 60; y <= 68; ++y)
        world.rawSetBlock(Pos{x, y, z}, Blocks::AIR.defaultState());
    }
  }
}

std::shared_ptr<ServerPlayer> spawnSurvivalPlayer(World &world, Vec3 pos,
                                                  std::string name) {
  auto player = std::make_shared<ServerPlayer>(world, pos, std::move(name));
  player->creative = false;
  player->spectator = false;
  world.addEntity(player);
  return player;
}

void tickVault(World &world, Pos pos) {
  world.setGameTime(world.gameTime() + 1);
  auto be = world.getBlockEntity(pos);
  assert(be != nullptr);
  blockEntityTypeDesc(BlockEntityType::Vault)
      .tickServer(world, pos, world.getBlock(pos), *be);
}

VaultState stateAt(World &world, Pos pos) {
  return vaultStateOf(world.getBlock(pos));
}

std::size_t countItemEntities(const World &world) {
  std::size_t count = 0;
  for (const auto &entity : world.entities) {
    if (entity && !entity->isRemoved() && entity->typeName() == "minecraft:item")
      ++count;
  }
  return count;
}

// 1. 三个子 compound 的 NBT 往返 + 空状态 + extraNbt + buildUpdateTag。
void testNbtRoundTrip() {
  const nbt::Tag tag = allFieldsTag();
  const BlockState state = Blocks::VAULT.defaultState();
  auto be = blockEntityCast<VaultBlockEntity>(
      loadBlockEntityFromNbt(tag, state));
  assert(be != nullptr && be->type == BlockEntityType::Vault);
  assert(be->config.lootTable ==
         "minecraft:chests/trial_chambers/reward_rare");
  assert(be->config.activationRange == 5.0);
  assert(be->config.deactivationRange == 5.5);
  assert(be->config.keyItem.is(Items::OMINOUS_TRIAL_KEY));
  assert(be->config.keyItem.count == 2);
  assert(be->config.overrideLootTableToDisplay.has_value());
  assert(*be->config.overrideLootTableToDisplay ==
         "minecraft:chests/trial_chambers/reward_ominous_unique");

  assert(be->sharedData.displayItem.is(Items::EMERALD));
  assert(be->sharedData.displayItem.count == 3);
  assert(be->sharedData.connectedPlayers.size() == 2);
  assert(be->sharedData.connectedPlayers[0] ==
         (VaultUuid{100, 101, 102, 103}));
  assert(be->sharedData.connectedParticlesRange == 6.0);

  assert(be->serverData.rewardedPlayers.size() == 1);
  assert(be->serverData.rewardedPlayers[0] ==
         (VaultUuid{300, 301, 302, 303}));
  assert(be->serverData.stateUpdatingResumesAt == 1234);
  assert(be->serverData.itemsToEject.size() == 2);
  assert(be->serverData.itemsToEject[0].is(Items::DIAMOND));
  assert(be->serverData.itemsToEject[0].count == 2);
  assert(be->serverData.itemsToEject[1].is(Items::EMERALD));
  assert(be->serverData.totalEjectionsNeeded == 2);
  assert(be->extraNbt && field(*be->extraNbt, "KeepMe"));

  const nbt::Tag saved = saveBlockEntityWithId(*be);
  assert(saved.asCompound().keys() ==
         (std::vector<std::string>{"KeepMe", "id", "x", "y", "z", "config",
                                   "shared_data", "server_data"}));
  assert(field(saved, "config")->isCompound());
  assert(field(saved, "shared_data")->isCompound());
  assert(field(saved, "server_data")->isCompound());

  // 二次往返逐字节恒等。
  auto reloaded = blockEntityCast<VaultBlockEntity>(
      loadBlockEntityFromNbt(saved, state));
  assert(reloaded != nullptr);
  assert(nbtEqual(saved, saveBlockEntityWithId(*reloaded)));

  // 空状态：三个可选 compound 都不凭空写出。
  auto empty = blockEntityCast<VaultBlockEntity>(
      blockEntityTypeDesc(BlockEntityType::Vault)
          .create({0, 64, 0}, state));
  assert(empty != nullptr);
  const nbt::Tag emptySaved = saveBlockEntityWithId(*empty);
  for (std::string_view key : {"config", "shared_data", "server_data"})
    assert(field(emptySaved, key) == nullptr);
  assert(emptySaved.asCompound().keys() ==
         (std::vector<std::string>{"id", "x", "y", "z"}));
  assert(nbtEqual(emptySaved,
                  saveBlockEntityWithId(
                      *blockEntityCast<VaultBlockEntity>(
                          loadBlockEntityFromNbt(emptySaved, state)))));

  // buildUpdateTag：只含 shared_data，不含 config / server_data。
  const BlockEntityTypeDesc &desc =
      blockEntityTypeDesc(BlockEntityType::Vault);
  assert(desc.clientSynced());
  be->sharedData.displayItem = itemStack("minecraft:diamond", 1);
  nbt::Tag updateTag = nbt::Tag::makeCompound();
  assert(desc.buildUpdateTag(*be, updateTag));
  assert(updateTag.asCompound().keys() ==
         (std::vector<std::string>{"shared_data"}));
  assert(field(updateTag, "shared_data")->isCompound());
  assert(field(*field(updateTag, "shared_data"), "display_item") != nullptr);
  assert(field(*field(updateTag, "shared_data"), "connected_players") !=
         nullptr);
  assert(field(updateTag, "server_data") == nullptr);
  assert(field(updateTag, "config") == nullptr);
  // 空 shared_data 也要写出（Java 无条件 store）。
  auto fresh = blockEntityCast<VaultBlockEntity>(
      blockEntityTypeDesc(BlockEntityType::Vault).create({0, 64, 0}, state));
  nbt::Tag freshTag = nbt::Tag::makeCompound();
  assert(desc.buildUpdateTag(*fresh, freshTag));
  assert(field(freshTag, "shared_data") != nullptr);
  assert(field(freshTag, "server_data") == nullptr);
}

// 2. 4 状态 FSM 全流程 + 真实 ItemEntity。
void testStateMachineAndEjection() {
  World world;
  clearArea(world);
  const Pos pos{8, 64, 8};
  auto vault = placeVault(world, pos, Blocks::VAULT.defaultState());
  assert(stateAt(world, pos) == VaultState::Inactive);

  auto player = spawnSurvivalPlayer(world, Vec3{9.5, 64.0, 8.5}, "Alpha");
  tickVault(world, pos);
  assert(stateAt(world, pos) == VaultState::Active);
  assert(!vault->sharedData.displayItem.empty());
  assert(vault->sharedData.connectedPlayers.size() == 1);

  // 插入普通试炼钥匙：消耗钥匙、记录玩家、进入 unlocking。
  ItemStack key = itemStack("minecraft:trial_key", 1);
  BlockUseContext ctx;
  ctx.heldItem = &key;
  ctx.creative = false;
  ctx.sourceEntity = player.get();
  bool consume = false;
  ctx.consumeHeldItem = &consume;
  assert(Blocks::VAULT.useItemOn(world, pos, world.getBlock(pos), ctx));
  assert(consume);
  if (consume && key.count > 0)
    --key.count;
  assert(key.count == 0);
  assert(stateAt(world, pos) == VaultState::Unlocking);
  assert(vault->serverData.rewardedPlayers.size() == 1);
  assert(vault->serverData.rewardedPlayers[0] == player->uuid);
  assert(!vault->serverData.itemsToEject.empty());
  assert(vault->serverData.totalEjectionsNeeded ==
         static_cast<int>(vault->serverData.itemsToEject.size()));
  const std::size_t expectedDrops = vault->serverData.itemsToEject.size();
  assert(vault->serverData.stateUpdatingResumesAt ==
         world.gameTime() + VaultBlockEntity::kUnlockingDelayTicks);

  // unlocking -> ejecting。
  for (int i = 0; i < 25 && stateAt(world, pos) != VaultState::Ejecting; ++i)
    tickVault(world, pos);
  assert(stateAt(world, pos) == VaultState::Ejecting);

  // ejecting：逐个弹出真实 ItemEntity。
  for (int i = 0; i < 200 && !vault->serverData.itemsToEject.empty(); ++i)
    tickVault(world, pos);
  assert(vault->serverData.itemsToEject.empty());
  assert(countItemEntities(world) >= expectedDrops);

  // 奖励玩家不再算作连接玩家 -> 回到 inactive（关闸门音效在 onExit 播放）。
  for (int i = 0;
       i < 200 && stateAt(world, pos) != VaultState::Inactive; ++i)
    tickVault(world, pos);
  assert(stateAt(world, pos) == VaultState::Inactive);
  assert(vault->sharedData.connectedPlayers.empty());

  // 3. 已奖励玩家不能二次解锁，第二名额外的未奖励玩家可以。
  auto player2 = spawnSurvivalPlayer(world, Vec3{7.5, 64.0, 8.5}, "Beta");
  for (int i = 0; i < 200 && stateAt(world, pos) != VaultState::Active; ++i)
    tickVault(world, pos);
  assert(stateAt(world, pos) == VaultState::Active);
  assert(vault->sharedData.connectedPlayers.size() == 1);
  assert(vault->sharedData.connectedPlayers[0] == player2->uuid);

  ItemStack again = itemStack("minecraft:trial_key", 1);
  BlockUseContext firstCtx;
  firstCtx.heldItem = &again;
  firstCtx.creative = false;
  firstCtx.sourceEntity = player.get();
  bool firstConsume = false;
  firstCtx.consumeHeldItem = &firstConsume;
  // 原版 `tryInsertKey` 对已奖励玩家播放 reject 音效并返回 SUCCESS_SERVER。
  assert(Blocks::VAULT.useItemOn(world, pos, world.getBlock(pos), firstCtx));
  assert(!firstConsume);
  assert(again.count == 1);
  assert(stateAt(world, pos) == VaultState::Active);
  assert(vault->serverData.rewardedPlayers.size() == 1);

  ItemStack second = itemStack("minecraft:trial_key", 1);
  BlockUseContext secondCtx;
  secondCtx.heldItem = &second;
  secondCtx.creative = false;
  secondCtx.sourceEntity = player2.get();
  bool secondConsume = false;
  secondCtx.consumeHeldItem = &secondConsume;
  assert(Blocks::VAULT.useItemOn(world, pos, world.getBlock(pos), secondCtx));
  assert(secondConsume);
  assert(stateAt(world, pos) == VaultState::Unlocking);
  assert(vault->serverData.rewardedPlayers.size() == 2);
}

// 4. Ominous vault：使用显式配置的 ominous_trial_key，且 ominous=true 不得覆盖显式配置的普通钥匙（S3D-P1-22）。
void testOminousKey() {
  World world;
  clearArea(world);
  const Pos pos{4, 64, 4};
  BlockState ominous = Blocks::VAULT.defaultState().with(
      PropertyKind::Ominous, static_cast<std::uint8_t>(1));
  auto vault = placeVault(world, pos, ominous);
  assert(vault != nullptr);
  vault->config.keyItem = itemStack("minecraft:ominous_trial_key", 1);

  auto player = spawnSurvivalPlayer(world, Vec3{5.5, 64.0, 4.5}, "Ominous");
  for (int i = 0; i < 5 && stateAt(world, pos) != VaultState::Active; ++i)
    tickVault(world, pos);
  assert(stateAt(world, pos) == VaultState::Active);

  ItemStack normalKey = itemStack("minecraft:trial_key", 1);
  BlockUseContext normalCtx;
  normalCtx.heldItem = &normalKey;
  normalCtx.creative = false;
  normalCtx.sourceEntity = player.get();
  bool normalConsume = false;
  normalCtx.consumeHeldItem = &normalConsume;
  assert(Blocks::VAULT.useItemOn(world, pos, world.getBlock(pos), normalCtx));
  assert(!normalConsume);
  assert(normalKey.count == 1);
  assert(stateAt(world, pos) == VaultState::Active);
  assert(vault->serverData.rewardedPlayers.empty());

  ItemStack ominousKey = itemStack("minecraft:ominous_trial_key", 1);
  BlockUseContext ominousCtx;
  ominousCtx.heldItem = &ominousKey;
  ominousCtx.creative = false;
  ominousCtx.sourceEntity = player.get();
  bool ominousConsume = false;
  ominousCtx.consumeHeldItem = &ominousConsume;
  assert(Blocks::VAULT.useItemOn(world, pos, world.getBlock(pos), ominousCtx));
  assert(ominousConsume);
  assert(stateAt(world, pos) == VaultState::Unlocking);
  assert(vault->serverData.rewardedPlayers.size() == 1);

  // S3D-P1-22: ominous=true 但显式配置带自定义组件的普通 trial_key，不得被替换或剥离组件。
  const Pos pos2{8, 64, 4};
  auto customOminous = placeVault(world, pos2, ominous);
  ItemComponentData comp;
  comp.setCustomName("SpecialKey");
  customOminous->config.keyItem =
      withItemComponents(itemStack("minecraft:trial_key", 1), comp);
  for (int i = 0; i < 5 && stateAt(world, pos2) != VaultState::Active; ++i)
    tickVault(world, pos2);
  assert(stateAt(world, pos2) == VaultState::Active);

  // ominous_trial_key 与无组件的普通 trial_key 均应被拒。
  ItemStack wrongOminous = itemStack("minecraft:ominous_trial_key", 1);
  ominousCtx.heldItem = &wrongOminous;
  ominousConsume = false;
  assert(Blocks::VAULT.useItemOn(world, pos2, world.getBlock(pos2), ominousCtx));
  assert(!ominousConsume);
  assert(stateAt(world, pos2) == VaultState::Active);

  ItemStack plainTrial = itemStack("minecraft:trial_key", 1);
  normalCtx.heldItem = &plainTrial;
  normalConsume = false;
  assert(Blocks::VAULT.useItemOn(world, pos2, world.getBlock(pos2), normalCtx));
  assert(!normalConsume);
  assert(stateAt(world, pos2) == VaultState::Active);

  // 携带匹配组件的 trial_key 应被接受并解锁。
  ItemStack matchingKey =
      withItemComponents(itemStack("minecraft:trial_key", 1), comp);
  normalCtx.heldItem = &matchingKey;
  normalConsume = false;
  assert(Blocks::VAULT.useItemOn(world, pos2, world.getBlock(pos2), normalCtx));
  assert(normalConsume);
  assert(stateAt(world, pos2) == VaultState::Unlocking);
}

// 5. Track 3-D P1 回归：S3D-P1-21（LUCK + TOOL 传入战利品上下文）与 S3D-P1-23（14/20 节奏与开闸音效时机）。
void testVaultP1Fixes() {
  // S3D-P1-21: 传入玩家 Luck 属性与原始插入钥匙（TOOL）。
  {
    auto registry = std::make_shared<LootTableRegistry>();
    std::string err;
    assert(registry->loadSingleJson(
        "test:vault_luck_tool",
        R"({"type":"minecraft:vault","pools":[{
          "rolls":1,
          "conditions":[{"condition":"minecraft:match_tool","predicate":{"items":"minecraft:trial_key"}}],
          "entries":[
            {"type":"minecraft:item","name":"minecraft:emerald","weight":0,"quality":100},
            {"type":"minecraft:item","name":"minecraft:stick","weight":1,"quality":-100}
          ]
        }]})",
        err));

    World world;
    world.setLootTables(registry);
    clearArea(world);
    const Pos pos{4, 64, 4};
    auto vault = placeVault(
        world, pos,
        Blocks::VAULT.defaultState().with(
            PropertyKind::VaultState,
            static_cast<std::uint8_t>(VaultState::Active)));
    vault->config.lootTable = "test:vault_luck_tool";
    vault->config.keyItem = itemStack("minecraft:trial_key", 1);

    auto player = spawnSurvivalPlayer(world, Vec3{5.5, 64.0, 4.5}, "Lucky");
    player->attributes().ensure(AttributeId::Luck).setBaseValue(10.0);

    ItemStack key = itemStack("minecraft:trial_key", 1);
    BlockUseContext ctx;
    ctx.heldItem = &key;
    ctx.creative = false;
    ctx.sourceEntity = player.get();
    bool consume = false;
    ctx.consumeHeldItem = &consume;
    assert(Blocks::VAULT.useItemOn(world, pos, world.getBlock(pos), ctx));
    assert(consume);
    assert(stateAt(world, pos) == VaultState::Unlocking);
    assert(vault->serverData.itemsToEject.size() == 1);
    assert(vault->serverData.itemsToEject[0].is(Items::EMERALD));
  }

  // S3D-P1-23: +14 刻进入 Ejecting（仅此时播放一次 open_shutter），+34 刻首次弹射。
  {
    auto registry = std::make_shared<LootTableRegistry>();
    std::string err;
    assert(registry->loadSingleJson(
        "test:vault_cadence",
        R"({"type":"minecraft:vault","pools":[{
          "rolls":2,
          "entries":[{"type":"minecraft:item","name":"minecraft:diamond"}]
        }]})",
        err));

    World world;
    world.setLootTables(registry);
    clearArea(world);
    world.setGameTime(100);
    const Pos pos{6, 64, 6};
    auto vault = placeVault(
        world, pos,
        Blocks::VAULT.defaultState().with(
            PropertyKind::VaultState,
            static_cast<std::uint8_t>(VaultState::Active)));
    vault->config.lootTable = "test:vault_cadence";

    auto player = spawnSurvivalPlayer(world, Vec3{7.5, 64.0, 6.5}, "Cadence");
    int insertSounds = 0;
    int openShutterSounds = 0;
    std::int64_t openShutterTick = -1;
    world.observers().soundObserver = [&](const SoundBroadcast &s) {
      if (s.soundId == "minecraft:block.vault.insert_item")
        ++insertSounds;
      if (s.soundId == "minecraft:block.vault.open_shutter") {
        ++openShutterSounds;
        openShutterTick = world.gameTime();
      }
    };

    ItemStack key = itemStack("minecraft:trial_key", 1);
    BlockUseContext ctx;
    ctx.heldItem = &key;
    ctx.creative = false;
    ctx.sourceEntity = player.get();
    assert(Blocks::VAULT.useItemOn(world, pos, world.getBlock(pos), ctx));
    assert(stateAt(world, pos) == VaultState::Unlocking);
    assert(vault->serverData.stateUpdatingResumesAt == 114);
    assert(insertSounds == 1);
    assert(openShutterSounds == 0);

    // +1..+13 刻仍在 Unlocking。
    for (int i = 0; i < 13; ++i) {
      tickVault(world, pos);
      assert(stateAt(world, pos) == VaultState::Unlocking);
      assert(openShutterSounds == 0);
      assert(countItemEntities(world) == 0);
    }

    // +14 刻转入 Ejecting 并恰好播放一次 open_shutter，下一次弹射排在 +34 刻。
    tickVault(world, pos);
    assert(world.gameTime() == 114);
    assert(stateAt(world, pos) == VaultState::Ejecting);
    assert(openShutterSounds == 1);
    assert(openShutterTick == 114);
    assert(vault->serverData.stateUpdatingResumesAt == 134);
    assert(countItemEntities(world) == 0);

    // +15..+33 刻尚未弹射。
    for (int i = 0; i < 19; ++i) {
      tickVault(world, pos);
      assert(countItemEntities(world) == 0);
    }

    // +34 刻首次弹射 1 件物品，+54 刻弹射第 2 件。
    tickVault(world, pos);
    assert(world.gameTime() == 134);
    assert(countItemEntities(world) == 1);
    assert(openShutterSounds == 1);
    for (int i = 0; i < 19; ++i) {
      tickVault(world, pos);
      assert(countItemEntities(world) == 1);
    }
    tickVault(world, pos);
    assert(world.gameTime() == 154);
    assert(countItemEntities(world) == 2);
  }
}

// 5. 不再是骨架 / 非多态 / 状态名映射。
void testRegistryFacts() {
  static_assert(!std::is_polymorphic_v<VaultBlockEntity>);
  assert(!SkeletonBlockEntity::isSkeletonType(BlockEntityType::Vault));
  assert(blockEntityTypeDesc(BlockEntityType::Vault).clientSynced());
  assert(blockEntityTypeDesc(BlockEntityType::Vault).tickServer != nullptr);
  assert(blockEntityTypeDesc(BlockEntityType::Vault).autoEnsureOnPlace());
  for (VaultState state : {VaultState::Inactive, VaultState::Active,
                           VaultState::Unlocking, VaultState::Ejecting}) {
    assert(vaultStateFromName(vaultStateName(state)) == state);
  }
  VaultServerData data;
  for (int i = 0; i < VaultServerData::kMaxRewardPlayers + 5; ++i)
    data.addToRewardedPlayer(VaultUuid{i, i, i, i});
  assert(static_cast<int>(data.rewardedPlayers.size()) ==
         VaultServerData::kMaxRewardPlayers);
  // FIFO：最早 5 个被淘汰。
  assert(data.rewardedPlayers.front() == (VaultUuid{5, 5, 5, 5}));
}

// 6. S3D-P1-13: Vault reward ejection spawns at Y + 1.075 with pickupDelay == 0
//    and upward dispenser velocity.
void testVaultUpwardDispenseSpawn() {
  World world;
  clearArea(world);
  const Pos pos{6, 64, 6};
  auto vault = placeVault(
      world, pos,
      Blocks::VAULT.defaultState().with(
          PropertyKind::VaultState,
          static_cast<std::uint8_t>(VaultState::Ejecting)));
  vault->serverData.itemsToEject.push_back(itemStack("minecraft:diamond", 1));
  vault->serverData.totalEjectionsNeeded = 1;
  vault->serverData.stateUpdatingResumesAt = 0;

  tickVault(world, pos);
  bool verified = false;
  for (const auto &e : world.entities) {
    if (auto *ie = dynamic_cast<ItemEntity *>(e.get());
        ie && !ie->isRemoved() && ie->item.is(Items::DIAMOND)) {
      assert(std::fabs(ie->position.x - 6.5) < 1e-6);
      assert(std::fabs(ie->position.y - 65.075) < 1e-6);
      assert(std::fabs(ie->position.z - 6.5) < 1e-6);
      assert(ie->pickupDelay == 0);
      assert(ie->deltaMovement.y > 0.0);
      verified = true;
    }
  }
  assert(verified);
}

} // namespace

int main() {
  testNbtRoundTrip();
  testStateMachineAndEjection();
  testOminousKey();
  testVaultP1Fixes();
  testRegistryFacts();
  testVaultUpwardDispenseSpawn();
  std::cout << "block_entities_vault tests passed\n";
  return 0;
}
