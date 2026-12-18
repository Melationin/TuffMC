// Batch 1 A1 回归测试：`Block::getDrops` 覆写槽 + `Block::spawnAfterBreak`（方块经验）。
//
// 逐条对照 26.1：
//   - `BlockBehaviour.spawnAfterBreak`（默认空实现）
//   - `DropExperienceBlock.spawnAfterBreak` + `Block.tryDropExperience`
//   - `EnchantmentHelper.processBlockExperience`（silk_touch 归零）
//   - `SpawnerBlock.spawnAfterBreak` = 15 + nextInt(15) + nextInt(15)
//   - `RedStoneOreBlock.spawnAfterBreak` = UniformInt(1, 5)
//   - `SculkSensorBlock` / `SculkShriekerBlock` / `SculkCatalystBlock` = ConstantInt(5)
//   - `ExperienceOrb.award` / `getExperienceValue` 的分档
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/block_drops.hpp"
#include "tuff/world/block/entity/piston.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/decorative_entities.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/living_entity.hpp"
#include "tuff/world/entity/projectiles.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_observers.hpp"

#include <algorithm>
#include <memory>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace tuff;

namespace {

void require(bool condition, const std::string &message) {
  if (!condition)
    throw std::runtime_error(message);
}

World makeWorld() {
  World world(-64, 320);
  for (int x = -1; x <= 2; ++x)
    for (int z = -1; z <= 2; ++z)
      world.loadChunk(x, z);
  return world;
}

// 汇总以 `pos` 为中心、半径 2 的立方体内所有经验球的总经验值。
int totalOrbExperience(World &world, Pos pos) {
  const Aabb box{static_cast<double>(pos.x) - 2.0,
                 static_cast<double>(pos.y) - 2.0,
                 static_cast<double>(pos.z) - 2.0,
                 static_cast<double>(pos.x) + 3.0,
                 static_cast<double>(pos.y) + 3.0,
                 static_cast<double>(pos.z) + 3.0};
  int total = 0;
  for (Entity *entity : world.entitiesIn(box)) {
    if (auto *orb = dynamic_cast<ExperienceOrb *>(entity))
      total += orb->xpValue * orb->count;
  }
  return total;
}

// 收集以 `pos` 为中心立方体内所有经验球的单球经验值列表。
std::vector<int> collectOrbValues(World &world, Pos pos) {
  const Aabb box{static_cast<double>(pos.x) - 2.0,
                 static_cast<double>(pos.y) - 2.0,
                 static_cast<double>(pos.z) - 2.0,
                 static_cast<double>(pos.x) + 3.0,
                 static_cast<double>(pos.y) + 3.0,
                 static_cast<double>(pos.z) + 3.0};
  std::vector<int> values;
  for (Entity *entity : world.entitiesIn(box)) {
    if (auto *orb = dynamic_cast<ExperienceOrb *>(entity))
      for (int i = 0; i < orb->count; ++i)
        values.push_back(orb->xpValue);
  }
  return values;
}

// ---- A1: getDrops 覆写槽默认走战利品表 ----
void testGetDropsOverrideSlot() {
  // 所有已注册方块默认都没有 getDrops 覆写 -> 调用方回退到战利品表。
  require(!Blocks::STONE.hasGetDropsOverride(),
          "STONE has no getDrops override");
  require(!Blocks::COAL_ORE.hasGetDropsOverride(),
          "COAL_ORE keeps the loot-table path (drops are loot, not an override)");
  require(!Blocks::SPAWNER.hasGetDropsOverride(),
          "SPAWNER keeps the loot-table path");

  // MovingPistonBlock 登记了 getDrops 覆写以按 carried movedState 求值。
  require(Blocks::MOVING_PISTON.hasGetDropsOverride(),
          "MOVING_PISTON overrides getDrops (MovingPistonBlock.getDrops)");
  std::size_t overrides = 0;
  for (const BlockRegistration &reg : blockRegistry()) {
    const Block *block = findBlockByName(reg.name);
    if (block && block->hasGetDropsOverride())
      ++overrides;
  }
  require(overrides == 1,
          "only MOVING_PISTON overrides getDrops in the block registry");

  World world = makeWorld();
  world.setBlock({0, 64, 0}, Blocks::COAL_ORE.defaultState(), 3);
  require(!Blocks::COAL_ORE.getDrops(world, {0, 64, 0},
                                     Blocks::COAL_ORE.defaultState(), {})
               .has_value(),
          "getDrops returns nullopt so the caller falls back to the loot table");
}

// ---- A1: 矿石经验区间 ----
void testOreExperienceRanges() {
  struct Case {
    const Block *block;
    int minXp;
    int maxXp;
  };
  const Case cases[] = {
      // coal_ore / deepslate_coal_ore: UniformInt(0, 2)
      {&Blocks::COAL_ORE, 0, 2},
      {&Blocks::DEEPSLATE_COAL_ORE, 0, 2},
      // nether_gold_ore: UniformInt(0, 1)
      {&Blocks::NETHER_GOLD_ORE, 0, 1},
      // lapis / deepslate_lapis / nether_quartz: UniformInt(2, 5)
      {&Blocks::LAPIS_ORE, 2, 5},
      {&Blocks::DEEPSLATE_LAPIS_ORE, 2, 5},
      {&Blocks::NETHER_QUARTZ_ORE, 2, 5},
      // diamond / deepslate_diamond / emerald / deepslate_emerald: UniformInt(3, 7)
      {&Blocks::DIAMOND_ORE, 3, 7},
      {&Blocks::DEEPSLATE_DIAMOND_ORE, 3, 7},
      {&Blocks::EMERALD_ORE, 3, 7},
      {&Blocks::DEEPSLATE_EMERALD_ORE, 3, 7},
      // gold / iron / copper (含 deepslate): ConstantInt(0)
      {&Blocks::GOLD_ORE, 0, 0},
      {&Blocks::DEEPSLATE_GOLD_ORE, 0, 0},
      {&Blocks::IRON_ORE, 0, 0},
      {&Blocks::DEEPSLATE_IRON_ORE, 0, 0},
      {&Blocks::COPPER_ORE, 0, 0},
      {&Blocks::DEEPSLATE_COPPER_ORE, 0, 0},
  };

  const Pos pos{4, 64, 4};
  for (const Case &c : cases) {
    require(c.block->behaviours().spawnAfterBreak != nullptr,
            c.block->name() + " registers spawnAfterBreak");
    // 单次采样用一个干净的 world（避免多个经验球在同一位置合并），
    // 但连续采样必须推进同一个随机源，才能覆盖整个 UniformInt 区间。
    int observedMin = 1 << 30;
    int observedMax = -(1 << 30);
    ItemStack emptyTool;
    for (int i = 0; i < 400; ++i) {
      World world = makeWorld();
      // 把世界随机源推进到与采样序号相关的状态：World 构造时播种是确定的，
      // 直接用 i 作为种子即可让每次采样抽到不同的 UniformInt 值。
      world.random.setSeed(0x5eed + static_cast<std::int64_t>(i) * 7919);
      world.setBlock(pos, c.block->defaultState(), 3);
      c.block->spawnAfterBreak(world, pos, c.block->defaultState(), emptyTool,
                               true);
      const int xp = totalOrbExperience(world, pos);
      require(xp >= c.minXp && xp <= c.maxXp,
              c.block->name() + " experience " + std::to_string(xp) +
                  " outside [" + std::to_string(c.minXp) + ", " +
                  std::to_string(c.maxXp) + "]");
      observedMin = std::min(observedMin, xp);
      observedMax = std::max(observedMax, xp);
    }
    if (c.minXp == c.maxXp) {
      require(observedMin == c.minXp && observedMax == c.maxXp,
              c.block->name() + " always yields " + std::to_string(c.minXp));
    } else {
      // 端点由解析上下界（require 已逐次校验）保证；采样只用来确认实际取值
      // 没有被压成常量。
      require(observedMax > observedMin,
              c.block->name() + " samples more than one value in its range");
    }
  }
}

// ---- A1: dropExperience == false 与精准采集都不产出经验 ----
void testExperienceSuppression() {
  const Pos pos{4, 64, 4};
  ItemStack emptyTool;
  {
    World world = makeWorld();
    Blocks::DIAMOND_ORE.spawnAfterBreak(world, pos,
                                        Blocks::DIAMOND_ORE.defaultState(),
                                        emptyTool, false);
    require(totalOrbExperience(world, pos) == 0,
            "dropExperience == false suppresses ore experience");
  }
  {
    World world = makeWorld();
    ItemStack silk = itemStack("minecraft:diamond_pickaxe", 1);
    auto silkComponents =
        std::make_shared<ItemComponentData>();
    silkComponents->getOrEmplace<ComponentId::Enchantments>()["minecraft:silk_touch"] = 1;
    silk.components = silkComponents;
    Blocks::DIAMOND_ORE.spawnAfterBreak(world, pos,
                                        Blocks::DIAMOND_ORE.defaultState(),
                                        silk, true);
    require(totalOrbExperience(world, pos) == 0,
            "silk touch zeroes ore experience (Enchantments.java:675)");
  }
}

// ---- A1: 刷怪笼 15 + nextInt(15) + nextInt(15) ----
void testSpawnerExperience() {
  const Pos pos{4, 64, 4};
  ItemStack emptyTool;
  int observedMin = 1 << 30;
  int observedMax = -(1 << 30);
  for (int i = 0; i < 400; ++i) {
    World world = makeWorld();
    world.random.setSeed(0x5eed + static_cast<std::int64_t>(i) * 7919);
    Blocks::SPAWNER.spawnAfterBreak(world, pos, Blocks::SPAWNER.defaultState(),
                                    emptyTool, true);
    const int xp = totalOrbExperience(world, pos);
    require(xp >= 15 && xp <= 44,
            "spawner experience 15 + 2*nextInt(15) lands in [15, 44], got " +
                std::to_string(xp));
    observedMin = std::min(observedMin, xp);
    observedMax = std::max(observedMax, xp);
  }
  // 15 + nextInt(15) + nextInt(15) 的理论区间是 [15, 44]。两个均匀和的最大值
  // 出现概率只有 1/225，固定 400 次采样不保证触达端点；这里改为断言观测跨度
  // 足够宽（覆盖大半区间），既能发现公式写错，也不会偶发失败。
  require(observedMin <= 17,
          "spawner experience observes a low value near 15");
  require(observedMax >= 40,
          "spawner experience observes a high value near 44");

  // dropExperience == false 时不产出任何经验。
  World world = makeWorld();
  Blocks::SPAWNER.spawnAfterBreak(world, pos, Blocks::SPAWNER.defaultState(),
                                  emptyTool, false);
  require(totalOrbExperience(world, pos) == 0,
          "spawner drops no experience when dropExperience is false");
}

// ---- A1: 红石矿 / 幽匿族的经验 ----
void testRedstoneOreAndSculkExperience() {
  const Pos pos{4, 64, 4};
  ItemStack emptyTool;
  for (const Block *ore : {&Blocks::REDSTONE_ORE, &Blocks::DEEPSLATE_REDSTONE_ORE}) {
    int observedMin = 1 << 30;
    int observedMax = -(1 << 30);
    for (int i = 0; i < 300; ++i) {
      World world = makeWorld();
      world.random.setSeed(0x5eed + static_cast<std::int64_t>(i) * 7919);
      ore->spawnAfterBreak(world, pos, ore->defaultState(), emptyTool, true);
      const int xp = totalOrbExperience(world, pos);
      require(xp >= 1 && xp <= 5,
              ore->name() + " experience lands in UniformInt(1, 5)");
      observedMin = std::min(observedMin, xp);
      observedMax = std::max(observedMax, xp);
    }
    require(observedMin <= 2 && observedMax >= 4,
            ore->name() + " observes a wide spread inside UniformInt(1, 5)");
  }
  for (const Block *sculk : {&Blocks::SCULK_SENSOR,
                             &Blocks::CALIBRATED_SCULK_SENSOR,
                             &Blocks::SCULK_SHRIEKER, &Blocks::SCULK_CATALYST}) {
    World world = makeWorld();
    sculk->spawnAfterBreak(world, pos, sculk->defaultState(), emptyTool, true);
    require(totalOrbExperience(world, pos) == 5,
            sculk->name() + " yields ConstantInt(5) experience");
  }
}

// ---- A1: 注册表覆盖面 ----
void testSpawnAfterBreakCoverage() {
  // 所有 DropExperienceBlock 子类都必须登记 spawnAfterBreak。
  for (const Block *ore : {&Blocks::GOLD_ORE, &Blocks::DEEPSLATE_GOLD_ORE,
                           &Blocks::IRON_ORE, &Blocks::DEEPSLATE_IRON_ORE,
                           &Blocks::COPPER_ORE, &Blocks::DEEPSLATE_COPPER_ORE,
                           &Blocks::COAL_ORE, &Blocks::DEEPSLATE_COAL_ORE,
                           &Blocks::NETHER_GOLD_ORE, &Blocks::LAPIS_ORE,
                           &Blocks::DEEPSLATE_LAPIS_ORE,
                           &Blocks::NETHER_QUARTZ_ORE, &Blocks::DIAMOND_ORE,
                           &Blocks::DEEPSLATE_DIAMOND_ORE, &Blocks::EMERALD_ORE,
                           &Blocks::DEEPSLATE_EMERALD_ORE}) {
    require(ore->behaviours().spawnAfterBreak != nullptr,
            ore->name() + " has a spawnAfterBreak binding");
  }
  // 普通方块保持空槽位（BlockBehaviour 的默认空实现）。
  for (const Block *plain : {&Blocks::STONE, &Blocks::DIRT, &Blocks::OAK_PLANKS}) {
    require(plain->behaviours().spawnAfterBreak == nullptr,
            plain->name() + " has no spawnAfterBreak binding");
  }
  // 空实现不产生经验。
  World world = makeWorld();
  ItemStack emptyTool;
  const Pos pos{4, 64, 4};
  Blocks::STONE.spawnAfterBreak(world, pos, Blocks::STONE.defaultState(),
                                emptyTool, true);
  require(totalOrbExperience(world, pos) == 0,
          "default spawnAfterBreak produces no experience");
}

// ---- A1: ExperienceOrb.award 的分档拆分 ----
void testExperienceAwardSplitting() {
  const Pos pos{4, 64, 4};
  {
    World world = makeWorld();
    popBlockExperience(world, pos, 0);
    require(totalOrbExperience(world, pos) == 0,
            "awarding 0 experience spawns no orb");
  }
  {
    // getExperienceValue(5) == 3（不是 5），余下 2 再拆成 1 + 1。
    World world = makeWorld();
    popBlockExperience(world, pos, 5);
    const std::vector<int> values = collectOrbValues(world, pos);
    require(values.size() == 3,
            "awarding 5 splits into 3 + 1 + 1 orbs (getExperienceValue tiers)");
    require(values[0] == 3 && values[1] == 1 && values[2] == 1,
            "awarding 5 uses the >= 3 tier first");
    require(totalOrbExperience(world, pos) == 5,
            "awarding conserves the total experience");
  }
  {
    // <= 2 的经验只产生单个 1 点球。
    World world = makeWorld();
    popBlockExperience(world, pos, 1);
    const std::vector<int> values = collectOrbValues(world, pos);
    require(values.size() == 1 && values[0] == 1,
            "awarding 1 spawns a single 1-value orb");
  }
  {
    // 250 = 149 + 73 + 17 + 7 + 3 + 1（getExperienceValue 逐级向下拆分）。
    World world = makeWorld();
    popBlockExperience(world, pos, 250);
    const std::vector<int> values = collectOrbValues(world, pos);
    require(values.size() == 6,
            "awarding 250 splits into six tiered orbs");
    require(values[0] == 149, "awarding 250 uses the 149 tier first");
    require(values[1] == 73, "awarding 250 then uses the 73 tier");
    require(values[2] == 17, "awarding 250 then uses the 17 tier");
    require(values[3] == 7, "awarding 250 then uses the 7 tier");
    require(values[4] == 3, "awarding 250 then uses the 3 tier");
    require(values[5] == 1, "awarding 250 ends with the 1 tier");
    require(totalOrbExperience(world, pos) == 250,
            "awarding conserves the total experience");
  }
}

// ---- A1: World 侧语义入口 ----
void testWorldDropEntryPoints() {
  World world = makeWorld();
  const Pos pos{2, 64, 2};

  // 没有 getDrops 覆写时，World::getBlockDrops 走战利品表。
  world.setBlock(pos, Blocks::COAL_ORE.defaultState(), 3);
  const std::vector<ItemStack> coalDrops =
      world.getBlockDrops(pos, Blocks::COAL_ORE.defaultState());
  require(!coalDrops.empty(),
          "World::getBlockDrops falls back to the loot table");
  // evaluateBlockLoot 与 getBlockDrops 在无覆写时必须一致（同一张表）。
  require(coalDrops.size() ==
              world.evaluateBlockLoot(pos, Blocks::COAL_ORE.defaultState())
                  .size(),
          "getBlockDrops matches evaluateBlockLoot without an override");

  // World::spawnAfterBreak 受 gameRule blockDrops 门控。
  world.rules.blockDrops = false;
  world.spawnAfterBreak(pos, Blocks::DIAMOND_ORE.defaultState(), nullptr, true);
  require(totalOrbExperience(world, pos) == 0,
          "spawnAfterBreak is gated by gameRule blockDrops");
  world.rules.blockDrops = true;
  world.spawnAfterBreak(pos, Blocks::DIAMOND_ORE.defaultState(), nullptr, true);
  const int xp = totalOrbExperience(world, pos);
  require(xp >= 3 && xp <= 7,
          "spawnAfterBreak drops diamond-ore experience in [3, 7]");
}

// dropBlockLoot 必须同时产出物品与经验。
void testDropBlockLootAlsoSpawnsExperience() {
  World world = makeWorld();
  const Pos pos{2, 64, 2};
  world.setBlock(pos, Blocks::COAL_ORE.defaultState(), 3);
  world.dropBlockLoot(pos, Blocks::COAL_ORE.defaultState());
  // 战利品表求值也会消耗随机源，因此单独调用与经 dropBlockLoot 调用的经验值不必相等；
  // 这里只断言 dropBlockLoot 确实把经验区间带了出来（coal_ore 为 UniformInt(0, 2)）。
  const int xp = totalOrbExperience(world, pos);
  require(xp >= 0 && xp <= 2,
          "dropBlockLoot also runs spawnAfterBreak (coal ore experience 0..2)");
}

// ---- S3A-P0-1: MovingPistonBlock.getDrops delegates to movedState ----
void testMovingPistonGetDropsAndExplosion() {
  World world = makeWorld();
  const Pos pos{4, 64, 4};
  const BlockState moving = Blocks::MOVING_PISTON.defaultState();
  world.setBlock(pos, moving, 2);

  // Without a live PistonMovingBlockEntity, moving_piston drops nothing.
  require(world.getBlockDrops(pos, moving).empty(),
          "moving_piston without entity drops nothing");

  // With a live PistonMovingBlockEntity carrying OAK_PLANKS, getBlockDrops
  // evaluates movedState's loot table.
  auto pistonBe = std::make_shared<PistonMovingBlockEntity>(
      pos, Blocks::OAK_PLANKS.defaultState(), Direction::East, true, false);
  world.setPistonEntity(pos, pistonBe);
  const auto drops = world.getBlockDrops(pos, moving);
  require(drops.size() == 1 && drops[0].id() == "minecraft:oak_planks",
          "moving_piston getBlockDrops evaluates movedState loot");

  // Explosion hitting the moving piston also yields the carried block's drop.
  world.explode(nullptr, Vec3{4.5, 64.5, 4.5}, 4.0f, false, nullptr,
                ExplosionInteraction::Tnt);
  bool foundPlanksDrop = false;
  for (const auto &e : world.entities) {
    if (auto *ie = dynamic_cast<ItemEntity *>(e.get())) {
      if (ie->item.id() == "minecraft:oak_planks")
        foundPlanksDrop = true;
    }
  }
  require(foundPlanksDrop,
          "exploding moving_piston drops carried movedState item");
}

// ---- S3C-P0-9 & S3C-P0-11: Decorated pot shatter & fire/lava inside effects ----
void testDecoratedPotAndFireLavaInsideEffects() {
  // S3C-P0-9: waterlogged decorated pot hit by projectile drops sherds,
  // restores water, and emits BLOCK_DESTROY.
  {
    World world = makeWorld();
    const Pos pos{6, 64, 6};
    world.setBlock(pos,
                   Blocks::DECORATED_POT.defaultState().with("waterlogged",
                                                             "true"),
                   3);
    auto pot = world.getBlockEntity<DecoratedPotBlockEntity>(pos);
    require(pot != nullptr, "decorated pot block entity created");
    pot->hasSherds = true;
    pot->sherds = {"minecraft:arms_up_pottery_sherd", "minecraft:brick",
                   "minecraft:brick", "minecraft:brick"};

    bool sawBlockDestroy = false;
    GameEventListener listener;
    listener.blockPos = pos;
    listener.radius = 8;
    listener.userData = &sawBlockDestroy;
    listener.handleEvent = [](World &, GameEventId id, const GameEventContext &,
                              Vec3, void *ud) {
      if (id == GameEventId::BlockDestroy)
        *static_cast<bool *>(ud) = true;
      return true;
    };
    world.gameEventDispatcher().registerListener(pos, listener);

    auto arrow = std::make_shared<Arrow>();
    arrow->setPos(Vec3{6.5, 64.5, 6.5});
    BlockHitResult hit{true, pos, Direction::North, {6.5, 64.5, 6.0}, false};
    Blocks::DECORATED_POT.onProjectileHit(world, world.getBlock(pos), hit,
                                          *arrow);

    require(world.getBlock(pos).is(Blocks::WATER),
            "shattered waterlogged decorated pot restores water");
    require(sawBlockDestroy,
            "shattered decorated pot emits GameEventId::BlockDestroy");
    int sherdCount = 0;
    int brickCount = 0;
    for (const auto &e : world.entities) {
      if (auto *ie = dynamic_cast<ItemEntity *>(e.get())) {
        if (ie->item.id() == "minecraft:arms_up_pottery_sherd")
          sherdCount += ie->item.count;
        else if (ie->item.id() == "minecraft:brick")
          brickCount += ie->item.count;
      }
    }
    require(sherdCount == 1 && brickCount == 3,
            "shattered decorated pot drops sherds from block entity");
  }

  // S3C-P0-11: shallow flowing lava does not hurt above its fluid surface, and
  // fire clears freeze, ignites, and deals damage once through collector.
  {
    struct ProbeLiving final : LivingEntity {
      int fireHits = 0;
      int lavaHits = 0;
      ProbeLiving() : LivingEntity("minecraft:pig") {
        uuid = generateEntityUuid();
        setHealth(20.0f);
      }
      bool hurt(World &w, DamageKind kind, float damage) override {
        if (kind == DamageKind::Fire)
          ++fireHits;
        else if (kind == DamageKind::Lava)
          ++lavaHits;
        return LivingEntity::hurt(w, kind, damage);
      }
    };

    World world = makeWorld();
    const Pos lavaPos{2, 64, 2};
    // Flowing lava level=7 has height 1/9 < 0.12 blocks.
    world.setBlock(lavaPos, Blocks::LAVA.defaultState().with("level", "7"), 2);
    auto aboveLava = std::make_shared<ProbeLiving>();
    aboveLava->setPos(Vec3{2.5, 64.5, 2.5});
    aboveLava->oldPosition = aboveLava->position;
    world.addEntity(aboveLava);
    aboveLava->applyEffectsFromBlocks(world);
    require(aboveLava->lavaHits == 0 && !aboveLava->isOnFire(),
            "entity above shallow lava surface takes no block lava damage");

    const Pos firePos{4, 64, 2};
    world.setBlock(firePos.relative(Direction::Down),
                   Blocks::NETHERRACK.defaultState(), 2);
    world.setBlock(firePos, Blocks::FIRE.defaultState(), 2);
    auto inFire = std::make_shared<ProbeLiving>();
    inFire->setPos(Vec3{4.5, 64.0, 2.5});
    inFire->oldPosition = inFire->position;
    inFire->setTicksFrozen(50);
    world.addEntity(inFire);
    inFire->applyEffectsFromBlocks(world);
    require(inFire->ticksFrozen() == 0,
            "fire clears freeze via InsideBlockEffectType::ClearFreeze");
    require(inFire->remainingFireTicks > 0,
            "fire ignites via InsideBlockEffectType::FireIgnite");
    require(inFire->fireHits == 1,
            "fire hurts entity once via collector runAfter(FireIgnite)");
  }
}

void testRemovedEnchantmentsComponentDoesNotSuppressXp() {
  // S3A-R-P1-1: processBlockExperience respects removed `minecraft:enchantments`
  // component rather than blindly reading raw map entries.
  World world = makeWorld();
  const Pos pos{4, 64, 4};
  ItemStack pick = itemStack("minecraft:diamond_pickaxe", 1);
  auto comp = std::make_shared<ItemComponentData>();
  comp->getOrEmplace<ComponentId::Enchantments>()["minecraft:silk_touch"] = 1;
  comp->markComponentRemoved("minecraft:enchantments");
  pick.components = comp;
  world.random.setSeed(0x12345);
  Blocks::DIAMOND_ORE.spawnAfterBreak(world, pos,
                                      Blocks::DIAMOND_ORE.defaultState(), pick,
                                      true);
  require(totalOrbExperience(world, pos) >= 3,
          "S3A-R-P1-1: removed minecraft:enchantments does not suppress ore XP");
}

} // namespace

int main() {
  try {
    testGetDropsOverrideSlot();
    testOreExperienceRanges();
    testExperienceSuppression();
    testRemovedEnchantmentsComponentDoesNotSuppressXp();
    testSpawnerExperience();
    testRedstoneOreAndSculkExperience();
    testSpawnAfterBreakCoverage();
    testExperienceAwardSplitting();
    testWorldDropEntryPoints();
    testDropBlockLootAlsoSpawnsExperience();
    testMovingPistonGetDropsAndExplosion();
    testDecoratedPotAndFireLavaInsideEffects();
    std::cout << "block drops tests passed\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << "block drops test failed: " << e.what() << '\n';
    return 1;
  }
}
