#include "tuff/core/nbt.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_game_rules.hpp"

#include <cassert>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <type_traits>
#include <vector>

using namespace tuff;

// TrialSpawnerBlockEntity（`TrialSpawnerBlockEntity.java` + trialspawner 包）
// 的行为断言：
//   1. 11 个持久字段的 NBT 往返、空状态逐字节恒等、extraNbt 保留、buildUpdateTag。
//   2. 刷怪蛋右键设置实体并消耗物品。
//   3. 6 状态 FSM 全流程（检测玩家 -> 生成 -> 清怪 -> 等待弹射 -> 弹射 -> 冷却 -> 等待）。
//   4. BadOmen -> TrialOmen 与 ominous 方块属性。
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

nbt::Tag spawnDataTag(std::string_view entityId) {
  nbt::Tag entity = nbt::Tag::makeCompound();
  entity.put("id", nbt::Tag::makeString(entityId));
  nbt::Tag data = nbt::Tag::makeCompound();
  data.put("entity", std::move(entity));
  return data;
}

nbt::Tag configTag() {
  nbt::Tag config = nbt::Tag::makeCompound();
  config.put("spawn_range", nbt::Tag::makeInt(5));
  config.put("total_mobs", nbt::Tag::makeFloat(9.0f));
  config.put("simultaneous_mobs", nbt::Tag::makeFloat(3.0f));
  config.put("total_mobs_added_per_player", nbt::Tag::makeFloat(1.5f));
  config.put("simultaneous_mobs_added_per_player",
             nbt::Tag::makeFloat(0.5f));
  config.put("ticks_between_spawn", nbt::Tag::makeInt(3));
  nbt::Tag potentials = nbt::Tag::makeList(10);
  {
    nbt::Tag entry = nbt::Tag::makeCompound();
    entry.put("weight", nbt::Tag::makeInt(4));
    entry.put("data", spawnDataTag("minecraft:zombie"));
    potentials.asList().push_back(std::move(entry));
  }
  config.put("spawn_potentials", std::move(potentials));
  nbt::Tag tables = nbt::Tag::makeList(10);
  {
    nbt::Tag entry = nbt::Tag::makeCompound();
    entry.put("data",
              nbt::Tag::makeString("minecraft:spawners/trial_chamber/key"));
    entry.put("weight", nbt::Tag::makeInt(2));
    tables.asList().push_back(std::move(entry));
  }
  config.put("loot_tables_to_eject", std::move(tables));
  config.put("items_to_drop_when_ominous",
             nbt::Tag::makeString(
                 "minecraft:spawners/trial_chamber/items_to_drop_when_ominous"));
  return config;
}

nbt::Tag allFieldsTag() {
  nbt::Tag tag = nbt::Tag::makeCompound();
  // extraNbt 先写（saveBlockEntityWithId 的既有顺序）。
  tag.put("KeepMe", nbt::Tag::makeString("kept"));
  tag.put("id", nbt::Tag::makeString("minecraft:trial_spawner"));
  tag.put("x", nbt::Tag::makeInt(3));
  tag.put("y", nbt::Tag::makeInt(64));
  tag.put("z", nbt::Tag::makeInt(-7));
  tag.put("registered_players", uuidListTag({100, 200}));
  tag.put("current_mobs", uuidListTag({300}));
  tag.put("cooldown_ends_at", nbt::Tag::makeLong(1234));
  tag.put("next_mob_spawns_at", nbt::Tag::makeLong(5678));
  tag.put("total_mobs_spawned", nbt::Tag::makeInt(2));
  tag.put("spawn_data", spawnDataTag("minecraft:zombie"));
  tag.put("ejecting_loot_table",
          nbt::Tag::makeString("minecraft:spawners/trial_chamber/key"));
  tag.put("normal_config", configTag());
  tag.put("ominous_config",
          nbt::Tag::makeString(
              "minecraft:trial_spawner/trial_chamber/melee/zombie/ominous"));
  tag.put("target_cooldown_length", nbt::Tag::makeInt(77));
  tag.put("required_player_range", nbt::Tag::makeInt(22));
  return tag;
}

std::shared_ptr<TrialSpawnerBlockEntity> placeTrialSpawner(World &world,
                                                           Pos pos) {
  world.loadChunk(pos.x >> 4, pos.z >> 4);
  world.rawSetBlock(pos, Blocks::TRIAL_SPAWNER.defaultState());
  auto be = blockEntityTypeDesc(BlockEntityType::TrialSpawner)
                .create(pos, Blocks::TRIAL_SPAWNER.defaultState());
  assert(be != nullptr);
  world.setBlockEntity(be);
  return world.getBlockEntity<TrialSpawnerBlockEntity>(pos);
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

void tickOnce(World &world, Pos pos, TrialSpawnerBlockEntity &spawner) {
  world.setGameTime(world.gameTime() + 1);
  blockEntityTypeDesc(BlockEntityType::TrialSpawner)
      .tickServer(world, pos, world.getBlock(pos), spawner);
}

TrialSpawnerState stateAt(World &world, Pos pos) {
  return trialSpawnerStateOf(world.getBlock(pos));
}

std::shared_ptr<ServerPlayer> spawnSurvivalPlayer(World &world, Vec3 pos) {
  auto player = std::make_shared<ServerPlayer>(world, pos, "Tester");
  player->creative = false;
  player->spectator = false;
  world.addEntity(player);
  return player;
}

std::size_t countMobs(World &world, std::string_view typeName) {
  std::size_t count = 0;
  for (const auto &entity : world.entities) {
    if (entity && !entity->isRemoved() && entity->typeName() == typeName)
      ++count;
  }
  return count;
}

void discardMobs(World &world, std::string_view typeName) {
  for (const auto &entity : world.entities) {
    if (entity && !entity->isRemoved() && entity->typeName() == typeName)
      entity->discard();
  }
}

// 1. 11 个字段的 NBT 往返 + 空状态 + extraNbt + buildUpdateTag。
void testNbtRoundTrip() {
  const nbt::Tag tag = allFieldsTag();
  const BlockState state = Blocks::TRIAL_SPAWNER.defaultState();
  auto be = blockEntityCast<TrialSpawnerBlockEntity>(
      loadBlockEntityFromNbt(tag, state));
  assert(be != nullptr && be->type == BlockEntityType::TrialSpawner);
  assert(be->registeredPlayers.size() == 2);
  assert(be->registeredPlayers[0] ==
         (std::array<std::int32_t, 4>{100, 101, 102, 103}));
  assert(be->currentMobs.size() == 1);
  assert(be->cooldownEndsAt == 1234);
  assert(be->nextMobSpawnsAt == 5678);
  assert(be->totalMobsSpawned == 2);
  assert(be->entityId() == "minecraft:zombie");
  assert(be->ejectingLootTable.has_value());
  assert(*be->ejectingLootTable == "minecraft:spawners/trial_chamber/key");
  assert(be->normalConfig.spawnRange == 5);
  assert(be->normalConfig.totalMobs == 9.0f);
  assert(be->normalConfig.simultaneousMobs == 3.0f);
  assert(be->normalConfig.totalMobsAddedPerPlayer == 1.5f);
  assert(be->normalConfig.simultaneousMobsAddedPerPlayer == 0.5f);
  assert(be->normalConfig.ticksBetweenSpawn == 3);
  assert(be->normalConfig.spawnPotentials.has_value());
  assert(be->normalConfig.lootTablesToEject.size() == 1);
  assert(be->normalConfig.lootTablesToEject[0].id ==
         "minecraft:spawners/trial_chamber/key");
  assert(be->ominousConfigTag.has_value());
  assert(be->ominousConfigTag->isString());
  // 字符串形式的 ominous_config 只能解析出缺省运行期配置。
  assert(be->ominousConfig.spawnRange ==
         TrialSpawnerConfig::kDefaultSpawnRange);
  assert(be->targetCooldownLength == 77);
  assert(be->requiredPlayerRange == 22);
  assert(be->extraNbt && field(*be->extraNbt, "KeepMe"));

  const nbt::Tag saved = saveBlockEntityWithId(*be);
  // 键序：extraNbt -> id/x/y/z -> 11 个字段的声明顺序。
  assert(saved.asCompound().keys() ==
         (std::vector<std::string>{
             "KeepMe", "id", "x", "y", "z", "registered_players",
             "current_mobs", "cooldown_ends_at", "next_mob_spawns_at",
             "total_mobs_spawned", "spawn_data", "ejecting_loot_table",
             "normal_config", "ominous_config", "target_cooldown_length",
             "required_player_range"}));
  assert(field(saved, "registered_players")->isList());
  assert(field(saved, "registered_players")->listElementType() == 11);
  assert(field(saved, "cooldown_ends_at")->isLong());
  assert(field(saved, "next_mob_spawns_at")->isLong());
  assert(field(saved, "total_mobs_spawned")->isInt());
  assert(field(saved, "spawn_data")->isCompound());
  assert(field(saved, "ejecting_loot_table")->isString());
  assert(field(saved, "normal_config")->isCompound());
  assert(field(saved, "ominous_config")->isString());
  assert(field(saved, "target_cooldown_length")->isInt());
  assert(field(saved, "required_player_range")->isInt());
  // 二次往返逐字节恒等。
  auto reloaded = blockEntityCast<TrialSpawnerBlockEntity>(
      loadBlockEntityFromNbt(saved, state));
  assert(reloaded != nullptr);
  assert(nbtEqual(saved, saveBlockEntityWithId(*reloaded)));

  // 空状态：11 个字段一个都不凭空写出（与 {id,x,y,z} 逐字节恒等）。
  auto empty = blockEntityCast<TrialSpawnerBlockEntity>(
      blockEntityTypeDesc(BlockEntityType::TrialSpawner)
          .create({0, 64, 0}, state));
  assert(empty != nullptr);
  const nbt::Tag emptySaved = saveBlockEntityWithId(*empty);
  for (std::string_view key :
       {"registered_players", "current_mobs", "cooldown_ends_at",
        "next_mob_spawns_at", "total_mobs_spawned", "spawn_data",
        "ejecting_loot_table", "normal_config", "ominous_config",
        "target_cooldown_length", "required_player_range"}) {
    assert(field(emptySaved, key) == nullptr);
  }
  assert(emptySaved.asCompound().keys() ==
         (std::vector<std::string>{"id", "x", "y", "z"}));

  // buildUpdateTag：ACTIVE 时带 next_mob_spawns_at，且总是带 spawn_data。
  const BlockEntityTypeDesc &desc =
      blockEntityTypeDesc(BlockEntityType::TrialSpawner);
  assert(desc.clientSynced());
  empty->cachedState = state.with(
      PropertyKind::TrialSpawnerState,
      static_cast<std::uint8_t>(TrialSpawnerState::Active));
  empty->nextMobSpawnsAt = 999;
  empty->spawnData = spawnDataTag("minecraft:pig");
  nbt::Tag updateTag = nbt::Tag::makeCompound();
  assert(desc.buildUpdateTag(*empty, updateTag));
  assert(field(updateTag, "next_mob_spawns_at") != nullptr);
  assert(field(updateTag, "next_mob_spawns_at")->asNumber() == 999);
  assert(field(updateTag, "spawn_data") != nullptr);
  assert(field(updateTag, "registered_players") == nullptr);
}

// 2. 刷怪蛋右键。
void testSpawnEggClick() {
  World world;
  clearArea(world);
  const Pos pos{4, 64, 4};
  auto spawner = placeTrialSpawner(world, pos);
  assert(spawner != nullptr);

  ItemStack egg = itemStack("minecraft:zombie_spawn_egg", 2);
  BlockUseContext ctx;
  ctx.heldItem = &egg;
  ctx.creative = false;
  bool consume = false;
  ctx.consumeHeldItem = &consume;
  assert(Blocks::TRIAL_SPAWNER.useItemOn(world, pos, world.getBlock(pos), ctx));
  assert(spawner->entityId() == "minecraft:zombie");
  assert(consume);
  // S3D-P0-16: TrialSpawner.overrideEntityToSpawn enters INACTIVE until next tick.
  assert(stateAt(world, pos) == TrialSpawnerState::Inactive);
  assert(spawner->spawnData.has_value());

  // 创造模式不消耗。
  ItemStack creativeEgg = itemStack("minecraft:skeleton_spawn_egg", 1);
  BlockUseContext creativeCtx;
  creativeCtx.heldItem = &creativeEgg;
  creativeCtx.creative = true;
  bool creativeConsume = false;
  creativeCtx.consumeHeldItem = &creativeConsume;
  assert(Blocks::TRIAL_SPAWNER.useItemOn(world, pos, world.getBlock(pos),
                                         creativeCtx));
  assert(spawner->entityId() == "minecraft:skeleton");
  assert(!creativeConsume);

  // 非刷怪蛋直接拒绝。
  ItemStack stone = itemStack("minecraft:stone", 1);
  BlockUseContext stoneCtx;
  stoneCtx.heldItem = &stone;
  assert(!Blocks::TRIAL_SPAWNER.useItemOn(world, pos, world.getBlock(pos),
                                          stoneCtx));

  // spawner_blocks_work=false 时失败且不改写。
  WorldGameRules rules;
  rules.spawnerBlocksWork = false;
  world.applyGameRules(rules);
  ItemStack disabledEgg = itemStack("minecraft:pig_spawn_egg", 1);
  BlockUseContext disabledCtx;
  disabledCtx.heldItem = &disabledEgg;
  disabledCtx.creative = false;
  bool disabledConsume = false;
  disabledCtx.consumeHeldItem = &disabledConsume;
  assert(!Blocks::TRIAL_SPAWNER.useItemOn(world, pos, world.getBlock(pos),
                                          disabledCtx));
  assert(spawner->entityId() == "minecraft:skeleton");
  assert(!disabledConsume);
}

// 3. 6 状态 FSM 全流程。
void testFullStateMachine() {
  World world;
  clearArea(world);
  const Pos pos{8, 64, 8};
  auto spawner = placeTrialSpawner(world, pos);
  assert(spawner != nullptr);
  spawner->overrideEntityToSpawn("minecraft:zombie");
  spawner->normalConfig.spawnRange = 1;
  spawner->normalConfig.ticksBetweenSpawn = 1;
  spawner->normalConfig.totalMobs = 2;
  spawner->normalConfig.simultaneousMobs = 2;
  spawner->targetCooldownLength = 5;
  spawner->requiredPlayerRange = 14;

  // INACTIVE -> WAITING_FOR_PLAYERS（已配置生物）。
  tickOnce(world, pos, *spawner);
  assert(stateAt(world, pos) == TrialSpawnerState::WaitingForPlayers);

  auto player = spawnSurvivalPlayer(world, Vec3{8.5, 64.0, 9.5});
  assert(player != nullptr);

  // 20 刻扫描节流内必有一次检测 -> ACTIVE。
  for (int i = 0;
       i < 45 && stateAt(world, pos) != TrialSpawnerState::Active; ++i) {
    tickOnce(world, pos, *spawner);
  }
  assert(stateAt(world, pos) == TrialSpawnerState::Active);
  assert(!spawner->registeredPlayers.empty());

  // 检测后会延迟 40 刻再生成；两只僵尸全部生成。
  for (int i = 0; i < 120 && spawner->totalMobsSpawned < 2; ++i)
    tickOnce(world, pos, *spawner);
  assert(spawner->totalMobsSpawned == 2);
  assert(countMobs(world, "minecraft:zombie") == 2);
  assert(spawner->currentMobs.size() == 2);

  // 杀死全部已生成生物 -> ACTIVE 检测到 finish -> WAITING_FOR_REWARD_EJECTION。
  discardMobs(world, "minecraft:zombie");
  tickOnce(world, pos, *spawner);
  assert(spawner->currentMobs.empty());
  assert(stateAt(world, pos) ==
         TrialSpawnerState::WaitingForRewardEjection);

  // 等待 40 刻 -> EJECTING_REWARD。
  for (int i = 0;
       i < 45 && stateAt(world, pos) !=
                     TrialSpawnerState::EjectingReward;
       ++i) {
    tickOnce(world, pos, *spawner);
  }
  assert(stateAt(world, pos) == TrialSpawnerState::EjectingReward);

  // 弹射 1 个奖励物品到刷怪笼上方（缺省战利品数据缺失时回退到 trial_key）。
  tickOnce(world, pos, *spawner);
  assert(spawner->registeredPlayers.empty());
  // 奖励物品必须真的作为 ItemEntity 生成在刷怪笼上方 `pos + (0.5, 1.1, 0.5)`。
  // "掉落物是 bread 还是 trial_key" 取决于战利品表是否载入，这里只断言
  // "有一件非空物品被弹射到正确高度"。
  bool ejected = false;
  for (const auto &entity : world.entities) {
    if (!entity || entity->isRemoved() || !entity->isItemEntity())
      continue;
    const auto *itemEntity = static_cast<const ItemEntity *>(entity.get());
    if (itemEntity->item.empty())
      continue;
    if (itemEntity->position.y > 65.0 && itemEntity->position.y < 65.3)
      ejected = true;
  }
  assert(ejected);

  // 再等 20 刻 -> COOLDOWN；冷却 5 刻后清 ominous、重置并回到 WAITING。
  for (int i = 0;
       i < 25 && stateAt(world, pos) != TrialSpawnerState::Cooldown; ++i) {
    tickOnce(world, pos, *spawner);
  }
  assert(stateAt(world, pos) == TrialSpawnerState::Cooldown);
  for (int i = 0;
       i < 10 &&
       stateAt(world, pos) != TrialSpawnerState::WaitingForPlayers;
       ++i) {
    tickOnce(world, pos, *spawner);
  }
  assert(stateAt(world, pos) == TrialSpawnerState::WaitingForPlayers);
  assert(!spawner->ominous);
  assert(spawner->totalMobsSpawned == 0);
  assert(spawner->currentMobs.empty());
}

// 4. BadOmen -> TrialOmen，并把方块属性 ominous 置 true。
void testOminousFlow() {
  World world;
  clearArea(world);
  const Pos pos{8, 64, 8};
  auto spawner = placeTrialSpawner(world, pos);
  assert(spawner != nullptr);
  spawner->overrideEntityToSpawn("minecraft:zombie");
  spawner->normalConfig.spawnRange = 1;
  spawner->normalConfig.ticksBetweenSpawn = 1;

  auto player = spawnSurvivalPlayer(world, Vec3{8.5, 64.0, 9.5});
  assert(player != nullptr);
  assert(player->addEffect(
      MobEffectInstance(MobEffectId::BadOmen, 200, 2)));

  for (int i = 0;
       i < 45 && stateAt(world, pos) != TrialSpawnerState::Active; ++i) {
    tickOnce(world, pos, *spawner);
  }
  assert(stateAt(world, pos) == TrialSpawnerState::Active);
  assert(world.getBlock(pos).getView("ominous") == "true");
  assert(spawner->ominous);
  assert(!player->hasEffect(MobEffectId::BadOmen));
  assert(player->hasEffect(MobEffectId::TrialOmen));
  const MobEffectInstance *trialOmen =
      player->getEffect(MobEffectId::TrialOmen);
  assert(trialOmen != nullptr);
  assert(trialOmen->duration == 18000 * 3);
  assert(trialOmen->amplifier == 0);
}

// 5. 不再是骨架类型 / 非多态 / 描述表接线。
void testNotSkeletonType() {
  assert(!SkeletonBlockEntity::isSkeletonType(BlockEntityType::TrialSpawner));
  static_assert(!std::is_polymorphic_v<TrialSpawnerBlockEntity>);
  const BlockEntityTypeDesc &desc =
      blockEntityTypeDesc(BlockEntityType::TrialSpawner);
  assert(desc.hasGenericTicker());
  assert(desc.clientSynced());
  assert(desc.tickServer != nullptr);
  assert(desc.buildUpdateTag != nullptr);
  assert(desc.create != nullptr);
  assert(desc.saveAdditional != nullptr);
  assert(desc.loadAdditional != nullptr);
  // 空状态也必须有稳定描述表项（注册表测试会调用 buildUpdateTag）。
  nbt::Tag scratch = nbt::Tag::makeCompound();
  assert(desc.buildUpdateTag(*desc.create({0, 0, 0},
                                          Blocks::AIR.defaultState()),
                             scratch));
}

} // namespace

int main() {
  testNbtRoundTrip();
  testSpawnEggClick();
  testFullStateMachine();
  testOminousFlow();
  testNotSkeletonType();
  std::cout << "block_entities_trial_spawner_tests passed\n";
  return 0;
}
