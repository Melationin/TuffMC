#include "tuff/commands/builtin_commands.hpp"
#include "tuff/commands/command.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/block/entity/sculk_entities.hpp"
#include "tuff/world/chunk/storage.hpp"
#include "tuff/world/entity/decorative_entities.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/mob/livestock.hpp"
#include "tuff/world/entity/mob/monster.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectile/projectile.hpp"
#include "tuff/world/entity/vehicles.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/server_worlds.hpp"
#include "tuff/world/level/world.hpp"

#include <cmath>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

using namespace tuff;

namespace {

void require(bool condition, const std::string &message) {
  if (!condition)
    throw std::runtime_error(message);
}

void buildFloor(World &world, int minCx = -1, int maxCx = 1, int minCz = -1,
                int maxCz = 1, int y = 63) {
  for (int cx = minCx; cx <= maxCx; ++cx) {
    for (int cz = minCz; cz <= maxCz; ++cz) {
      world.loadChunk(cx, cz);
      for (int lx = 0; lx < 16; ++lx) {
        for (int lz = 0; lz < 16; ++lz) {
          world.rawSetBlock({cx * 16 + lx, y, cz * 16 + lz},
                            Blocks::STONE.defaultState());
        }
      }
      world.primeHeightmaps(cx, cz);
    }
  }
}

int countItemEntities(const World &world) {
  int total = 0;
  for (const auto &e : world.entities) {
    if (e && !e->isRemoved()) {
      if (const auto *ie = dynamic_cast<const ItemEntity *>(e.get()))
        total += ie->item.count;
    }
  }
  return total;
}

// ---------------------------------------------------------------------------
// 3.7: /gamerule expansion, game_rules.dat persistence, simulation wiring
// ---------------------------------------------------------------------------
void testGameRulesExpansionAndPersistence() {
  command::Dispatcher dispatcher;
  command::registerGameRuleCommand(dispatcher);

  World world;
  buildFloor(world);
  WorldGameRules rules;
  command::Context ctx;
  ctx.world = &world;
  ctx.gameRules = &rules;

  command::Source admin;
  admin.permissionLevel = 2;
  admin.world = &world;

  // Defaults match 26.1 GameRules.java
  require(rules.mobGriefing == true, "mob_griefing defaults true");
  require(rules.maxEntityCramming == 24, "max_entity_cramming defaults 24");
  require(rules.spreadVines == true, "spread_vines defaults true");
  require(rules.fireSpreadRadiusAroundPlayer == 128,
          "fire_spread_radius_around_player defaults 128");
  require(rules.raids == true, "raids defaults true");
  require(rules.entityDrops == true, "entity_drops defaults true");
  require(rules.pvp == true, "pvp defaults true");
  require(rules.naturalHealthRegeneration == true,
          "natural_health_regeneration defaults true");
  require(rules.mobExplosionDropDecay == true,
          "mob_explosion_drop_decay defaults true");
  require(rules.tntExplosionDropDecay == false,
          "tnt_explosion_drop_decay defaults false");
  require(rules.fallDamage == true, "fall_damage defaults true");
  require(rules.fireDamage == true, "fire_damage defaults true");
  require(rules.drowningDamage == true, "drowning_damage defaults true");
  require(rules.freezeDamage == true, "freeze_damage defaults true");
  require(rules.spawnWardens == true, "spawn_wardens defaults true");

  // Command parsing and mutation for new rules
  require(dispatcher.run("gamerule mob_griefing false", admin, ctx) == 0,
          "gamerule mob_griefing false");
  require(!rules.mobGriefing && !world.rules.mobGriefing,
          "mob_griefing updated");
  require(dispatcher.run("gamerule max_entity_cramming 0", admin, ctx) == 0,
          "gamerule max_entity_cramming 0");
  require(rules.maxEntityCramming == 0 && world.rules.maxEntityCramming == 0,
          "max_entity_cramming updated");
  require(dispatcher.run("gamerule spread_vines false", admin, ctx) == 0,
          "gamerule spread_vines false");
  require(!rules.spreadVines && !world.rules.spreadVines,
          "spread_vines updated");
  require(dispatcher.run("gamerule fire_spread_radius_around_player -1", admin,
                         ctx) == -1,
          "gamerule fire_spread_radius_around_player -1");
  require(rules.fireSpreadRadiusAroundPlayer == -1,
          "fire_spread_radius_around_player updated");
  require(dispatcher.run("gamerule raids false", admin, ctx) == 0,
          "gamerule raids false");
  require(!rules.raids && !world.rules.raids, "raids updated");
  require(dispatcher.run("gamerule entity_drops false", admin, ctx) == 0,
          "gamerule entity_drops false");
  require(!rules.entityDrops && !world.rules.entityDrops,
          "entity_drops updated");
  require(dispatcher.run("gamerule pvp false", admin, ctx) == 0,
          "gamerule pvp false");
  require(!rules.pvp && !world.rules.pvp, "pvp updated");
  require(dispatcher.run("gamerule natural_health_regeneration false", admin,
                         ctx) == 0,
          "gamerule natural_health_regeneration false");
  require(!rules.naturalHealthRegeneration &&
              !world.rules.naturalHealthRegeneration,
          "natural_health_regeneration updated");
  require(dispatcher.run("gamerule mob_explosion_drop_decay false", admin,
                         ctx) == 0,
          "gamerule mob_explosion_drop_decay false");
  require(!rules.mobExplosionDropDecay, "mob_explosion_drop_decay updated");
  require(dispatcher.run("gamerule tnt_explosion_drop_decay true", admin,
                         ctx) == 1,
          "gamerule tnt_explosion_drop_decay true");
  require(rules.tntExplosionDropDecay, "tnt_explosion_drop_decay updated");
  require(dispatcher.run("gamerule fall_damage false", admin, ctx) == 0,
          "gamerule fall_damage false");
  require(dispatcher.run("gamerule fire_damage false", admin, ctx) == 0,
          "gamerule fire_damage false");
  require(dispatcher.run("gamerule drowning_damage false", admin, ctx) == 0,
          "gamerule drowning_damage false");
  require(dispatcher.run("gamerule freeze_damage false", admin, ctx) == 0,
          "gamerule freeze_damage false");
  require(dispatcher.run("gamerule spawn_wardens false", admin, ctx) == 0,
          "gamerule spawn_wardens false");
  require(!rules.fallDamage && !rules.fireDamage && !rules.drowningDamage &&
              !rules.freezeDamage && !rules.spawnWardens,
          "player damage and warden gamerules updated");

  // game_rules.dat persistence round-trip
  const auto scratch =
      std::filesystem::temp_directory_path() / "tuff_stage_c_gamerules_test";
  std::filesystem::remove_all(scratch);
  std::filesystem::create_directories(scratch);
  saveWorldGameRules(scratch, rules);
  const WorldGameRules reloaded =
      loadWorldGameRules(gameRulesPath(scratch));
  require(reloaded.mobGriefing == false && reloaded.maxEntityCramming == 0 &&
              reloaded.spreadVines == false &&
              reloaded.fireSpreadRadiusAroundPlayer == -1 &&
              reloaded.raids == false && reloaded.entityDrops == false &&
              reloaded.pvp == false &&
              reloaded.naturalHealthRegeneration == false &&
              reloaded.mobExplosionDropDecay == false &&
              reloaded.tntExplosionDropDecay == true &&
              reloaded.fallDamage == false && reloaded.fireDamage == false &&
              reloaded.drowningDamage == false &&
              reloaded.freezeDamage == false && reloaded.spawnWardens == false,
          "all new and previously missing gamerules round-trip in game_rules.dat");
  std::filesystem::remove_all(scratch);
}

void testGameRulesSimulationEffects() {
  // 1. mob_griefing=false prevents Creeper explosion from breaking blocks
  {
    World world;
    buildFloor(world);
    world.setBlock({4, 64, 4}, Blocks::STONE.defaultState(), 3);
    world.rules.mobGriefing = false;
    auto creeper = std::make_shared<Creeper>();
    creeper->setPos(4.5, 64.0, 5.5);
    creeper->setMaxSwell(1);
    creeper->ignite();
    world.addEntity(creeper);
    auto victim = std::make_shared<ServerPlayer>(world, Vec3{4.5, 64.0, 6.5}, "V");
    victim->creative = false;
    world.addEntity(victim);
    const float hpBefore = victim->health();
    for (int t = 0; t < 3 && !creeper->isRemoved(); ++t)
      world.tick();
    require(creeper->isRemoved(), "creeper exploded and discarded");
    require(world.getBlock({4, 64, 4}).is(Blocks::STONE),
            "mob_griefing=false stops creeper block destruction");
    require(victim->health() < hpBefore,
            "mob_griefing=false still damages players from creeper blast");
  }

  // 2. tnt_explosion_drop_decay (default false -> 100% drops) vs mob_explosion_drop_decay
  {
    auto runTntDropCase = [](bool decay, int &destroyed, int &dropped) {
      World w;
      w.setSeed(1234);
      buildFloor(w);
      for (int x = 1; x <= 7; ++x)
        for (int z = 1; z <= 7; ++z)
          w.setBlock({x, 64, z}, Blocks::STONE.defaultState(), 3);
      w.rules.tntExplosionDropDecay = decay;
      auto tnt = std::make_shared<PrimedTnt>(w, Vec3{4.5, 65.0, 4.5});
      tnt->fuse = 1;
      w.addEntity(tnt);
      w.tick();
      int remaining = 0;
      for (int x = 1; x <= 7; ++x)
        for (int z = 1; z <= 7; ++z)
          if (!w.getBlock({x, 64, z}).isAir())
            ++remaining;
      destroyed = 49 - remaining;
      dropped = countItemEntities(w);
    };
    int dNoDecay = 0, iNoDecay = 0;
    runTntDropCase(false, dNoDecay, iNoDecay);
    require(dNoDecay > 0 && iNoDecay == dNoDecay,
            "TNT with tnt_explosion_drop_decay=false drops 100% of blocks");
    int dDecay = 0, iDecay = 0;
    runTntDropCase(true, dDecay, iDecay);
    require(dDecay == dNoDecay && iDecay > 0 && iDecay < dDecay,
            "TNT with tnt_explosion_drop_decay=true decays drops");

    // Creeper with mob_explosion_drop_decay=false drops 100% vs default true decays
    auto runCreeperDropCase = [](bool decay, int &destroyed, int &dropped) {
      World w;
      w.setSeed(4321);
      buildFloor(w);
      for (int x = 0; x <= 8; ++x)
        for (int z = 0; z <= 8; ++z)
          w.setBlock({x, 63, z}, Blocks::OBSIDIAN.defaultState(), 3);
      for (int x = 1; x <= 7; ++x)
        for (int z = 1; z <= 7; ++z)
          w.setBlock({x, 64, z}, Blocks::DIRT.defaultState(), 3);
      w.rules.mobExplosionDropDecay = decay;
      auto creeper = std::make_shared<Creeper>();
      creeper->setPos(4.5, 64.5, 4.5);
      creeper->setMaxSwell(1);
      creeper->ignite();
      w.addEntity(creeper);
      for (int t = 0; t < 3 && !creeper->isRemoved(); ++t)
        w.tick();
      require(creeper->isRemoved(), "creeper exploded");
      int remaining = 0;
      for (int x = 1; x <= 7; ++x)
        for (int z = 1; z <= 7; ++z)
          if (!w.getBlock({x, 64, z}).isAir())
            ++remaining;
      destroyed = 49 - remaining;
      dropped = countItemEntities(w);
    };
    int cdDecay = 0, ciDecay = 0;
    runCreeperDropCase(true, cdDecay, ciDecay);
    require(cdDecay > 0 && ciDecay > 0 && ciDecay < cdDecay,
            "Creeper with mob_explosion_drop_decay=true decays drops");
    int cdFull = 0, ciFull = 0;
    runCreeperDropCase(false, cdFull, ciFull);
    require(cdFull == cdDecay && ciFull == cdFull,
            "Creeper with mob_explosion_drop_decay=false drops 100%");
  }

  // 3. max_entity_cramming=0 disables cramming damage
  {
    World w;
    w.setSeed(77);
    buildFloor(w);
    w.rules.maxEntityCramming = 0;
    std::vector<std::shared_ptr<Sheep>> sheepList;
    for (int i = 0; i < 26; ++i) {
      auto s = std::make_shared<Sheep>();
      s->setPos(4.5, 64.0, 4.5);
      s->oldPosition = s->position;
      w.addEntity(s);
      sheepList.push_back(s);
    }
    for (int t = 0; t < 20; ++t)
      w.tick();
    for (const auto &s : sheepList) {
      require(s->health() == s->maxHealth(),
              "max_entity_cramming=0 prevents cramming damage");
    }
  }

  // 4. pvp=false blocks player-vs-player damage; pvp=true allows it
  {
    World w;
    buildFloor(w);
    auto p1 = std::make_shared<ServerPlayer>(w, Vec3{4.5, 64.0, 4.5}, "P1");
    auto p2 = std::make_shared<ServerPlayer>(w, Vec3{5.5, 64.0, 4.5}, "P2");
    p1->creative = false;
    p2->creative = false;
    w.addEntity(p1);
    w.addEntity(p2);

    w.rules.pvp = false;
    const DamageSource pvpSrc =
        DamageSource::fromKind(DamageKind::PlayerAttack, p1.get(), p1.get());
    require(!p2->hurtServer(w, pvpSrc, 4.0f),
            "pvp=false blocks player attack damage");
    require(p2->health() == p2->maxHealth(), "p2 took no damage when pvp=false");

    w.rules.pvp = true;
    require(p2->hurtServer(w, pvpSrc, 4.0f),
            "pvp=true allows player attack damage");
    require(p2->health() < p2->maxHealth(), "p2 took damage when pvp=true");
  }

  // 5. natural_health_regeneration=false disables natural food regen
  {
    World w;
    buildFloor(w);
    auto p = std::make_shared<ServerPlayer>(w, Vec3{4.5, 64.0, 4.5}, "Regen");
    p->creative = false;
    p->setHealth(10.0f);
    p->foodData.foodLevel = 20;
    p->foodData.saturationLevel = 5.0f;
    w.addEntity(p);

    w.rules.naturalHealthRegeneration = false;
    for (int t = 0; t < 25; ++t)
      w.tick();
    require(p->health() == 10.0f,
            "natural_health_regeneration=false stops natural regen");

    w.rules.naturalHealthRegeneration = true;
    for (int t = 0; t < 25; ++t)
      w.tick();
    require(p->health() > 10.0f,
            "natural_health_regeneration=true restores health");
  }

  // 6. fall_damage, fire_damage, drowning_damage, freeze_damage & spawn_wardens
  {
    World w;
    buildFloor(w);
    auto p = std::make_shared<ServerPlayer>(w, Vec3{4.5, 64.0, 4.5}, "Dmg");
    p->creative = false;
    w.addEntity(p);

    w.rules.fallDamage = false;
    require(!p->hurtServer(w, DamageSource::fromKind(DamageKind::Fall), 5.0f),
            "fall_damage=false blocks fall damage");
    w.rules.fireDamage = false;
    require(!p->hurtServer(w, DamageSource::fromKind(DamageKind::Fire), 5.0f),
            "fire_damage=false blocks fire damage");
    w.rules.drowningDamage = false;
    require(!p->hurtServer(w, DamageSource::fromKind(DamageKind::Drown), 5.0f),
            "drowning_damage=false blocks drowning damage");
    w.rules.freezeDamage = false;
    require(!p->hurtServer(w, DamageSource::fromKind(DamageKind::Freeze), 5.0f),
            "freeze_damage=false blocks freeze damage");
    require(p->health() == p->maxHealth(),
            "all gated damage types left player unharmed");

    // spawn_wardens=false prevents SculkShrieker from incrementing warningLevel
    const Pos shriekerPos{6, 64, 6};
    w.setBlock(shriekerPos,
               Blocks::SCULK_SHRIEKER.defaultState().with("can_summon", "true"),
               3);
    auto be = w.getBlockEntity<SculkShriekerBlockEntity>(shriekerPos);
    require(be != nullptr, "sculk shrieker block entity created");
    w.rules.spawnWardens = false;
    be->tryShriek(w, p.get());
    require(p->wardenSpawnTracker.warningLevel == 0,
            "spawn_wardens=false prevents warden warning level increase");
  }
}

// ---------------------------------------------------------------------------
// 3.17: entity_drops gamerule gates FallingBlockEntity, Boat, Minecart, ItemFrame
// ---------------------------------------------------------------------------
void testEntityDropsRule() {
  // 1. FallingBlockEntity landing on non-survivable block (torch)
  {
    World w;
    buildFloor(w);
    w.rules.entityDrops = false;
    w.setBlock({4, 64, 4}, Blocks::TORCH.defaultState(), 3);
    auto sand = std::make_shared<FallingBlockEntity>(
        w, Vec3{4.5, 64.2, 4.5}, Blocks::SAND.defaultState());
    w.addEntity(sand);
    for (int t = 0; t < 15 && !sand->isRemoved(); ++t)
      w.tick();
    require(sand->isRemoved(), "falling sand removed after failing to place");
    require(countItemEntities(w) == 0,
            "entity_drops=false prevents falling block item drop");
  }

  // 2. Boat & ChestBoat destruction
  {
    World w;
    buildFloor(w);
    w.rules.entityDrops = false;
    auto boat = std::make_shared<ChestBoat>(
        w, Vec3{4.5, 64.0, 4.5}, "minecraft:oak_chest_boat",
        "minecraft:oak_chest_boat");
    boat->setContainerItem(0, itemStack("minecraft:diamond", 3));
    w.addEntity(boat);
    boat->hurt(w, DamageKind::PlayerAttack, 100.0f);
    require(boat->isRemoved(), "boat destroyed");
    require(countItemEntities(w) == 0,
            "entity_drops=false prevents boat & chest contents drop");
  }

  // 3. Minecart & MinecartChest destruction
  {
    World w;
    buildFloor(w);
    w.rules.entityDrops = false;
    auto cart = std::make_shared<MinecartChest>(w, Vec3{4.5, 64.0625, 4.5});
    cart->setContainerItem(0, itemStack("minecraft:iron_ingot", 5));
    w.addEntity(cart);
    cart->hurt(w, DamageKind::PlayerAttack, 100.0f);
    require(cart->isRemoved(), "minecart destroyed");
    require(countItemEntities(w) == 0,
            "entity_drops=false prevents minecart & container drops");
  }

  // 4. ItemFrame destruction
  {
    World w;
    buildFloor(w);
    w.setBlock({4, 64, 4}, Blocks::STONE.defaultState(), 3);
    w.rules.entityDrops = false;
    auto frame =
        std::make_shared<ItemFrame>(Pos{4, 64, 5}, Direction::South);
    frame->setFramedItem(w, itemStack("minecraft:apple", 1));
    w.addEntity(frame);
    frame->hurt(w, DamageKind::Explosion, 10.0f);
    require(frame->isRemoved(), "item frame destroyed");
    require(countItemEntities(w) == 0,
            "entity_drops=false prevents item frame & framed item drop");
  }
}

// ---------------------------------------------------------------------------
// 3.6: /seed default permission level (LEVEL_GAMEMASTERS = 2)
// ---------------------------------------------------------------------------
void testSeedCommandPermission() {
  command::Dispatcher dispatcher;
  command::registerSeedCommand(dispatcher);

  World world;
  world.setSeed(987654321ULL);
  command::Context ctx;
  ctx.world = &world;
  ctx.worldSeed = 987654321LL;

  command::Source userSrc;
  userSrc.permissionLevel = 0;
  userSrc.world = &world;
  require(dispatcher.run("seed", userSrc, ctx) == -1,
          "/seed rejected at permission level 0");

  command::Source adminSrc;
  adminSrc.permissionLevel = 2;
  adminSrc.world = &world;
  require(dispatcher.run("seed", adminSrc, ctx) ==
              static_cast<int>(ctx.worldSeed),
          "/seed succeeds at permission level 2");
}

// ---------------------------------------------------------------------------
// 3.8: Wind charge creative-flying zero-impulse & hitPlayers tracking
// ---------------------------------------------------------------------------
void testWindChargeCreativeFlyingExemption() {
  World w;
  buildFloor(w);

  auto creativeFlying =
      std::make_shared<ServerPlayer>(w, Vec3{4.5, 65.0, 4.5}, "Flyer");
  creativeFlying->creative = true;
  creativeFlying->flying = true;
  w.addEntity(creativeFlying);

  auto survival =
      std::make_shared<ServerPlayer>(w, Vec3{4.5, 65.0, 5.5}, "Walker");
  survival->creative = false;
  survival->flying = false;
  w.addEntity(survival);

  const ExplosionResult windRes =
      w.explodeTriggerBlock(nullptr, {4.5, 64.5, 5.0}, 2.0f, 1.22f);
  require(creativeFlying->deltaMovement.lengthSqr() == 0.0,
          "wind charge gives ZERO impulse to creative-flying player");
  require(survival->deltaMovement.lengthSqr() > 0.01,
          "wind charge gives normal impulse to survival player");
  require(windRes.hitPlayers.size() == 1 &&
              windRes.hitPlayers[0].entityId == survival->id,
          "wind charge hitPlayers includes survival and excludes creative-flying");

  // Regular TNT explosion still pushes creative-flying player, but excludes from hitPlayers
  creativeFlying->setDeltaMovement({});
  survival->setDeltaMovement({});
  auto tnt = std::make_shared<PrimedTnt>(w, Vec3{4.5, 64.5, 5.0});
  const ExplosionResult tntRes =
      w.explode(tnt.get(), {4.5, 64.5, 5.0}, 4.0f, false, nullptr,
                ExplosionInteraction::Tnt);
  require(creativeFlying->deltaMovement.lengthSqr() > 0.01,
          "regular TNT still applies knockback impulse to creative-flying player");
  require(survival->deltaMovement.lengthSqr() > 0.01,
          "regular TNT applies knockback impulse to survival player");
  require(tntRes.hitPlayers.size() == 1 &&
              tntRes.hitPlayers[0].entityId == survival->id,
          "regular TNT hitPlayers excludes creative-flying player");
}

// ---------------------------------------------------------------------------
// 3.15 & 3.16: Explosion drop stack merging & Util.shuffle(toBlow, random)
// ---------------------------------------------------------------------------
void testExplosionMergingAndShuffle() {
  // 3.15: Stack merging capped at 16 per combined ItemEntity
  {
    World w;
    w.setSeed(2026);
    buildFloor(w);
    w.rules.tntExplosionDropDecay = false;
    for (int x = 0; x <= 8; ++x)
      for (int z = 0; z <= 8; ++z)
        w.setBlock({x, 63, z}, Blocks::OBSIDIAN.defaultState(), 3);
    for (int x = 1; x <= 7; ++x)
      for (int z = 1; z <= 7; ++z)
        w.setBlock({x, 64, z}, Blocks::DIRT.defaultState(), 3);
    auto tnt = std::make_shared<PrimedTnt>(w, Vec3{4.5, 64.5, 4.5});
    w.explode(tnt.get(), {4.5, 64.5, 4.5}, 4.0f, false, nullptr,
              ExplosionInteraction::Tnt);
    int totalItems = 0;
    int stackCount = 0;
    for (const auto &e : w.entities) {
      if (const auto *ie = dynamic_cast<const ItemEntity *>(e.get())) {
        require(ie->item.count <= 16,
                "combined explosion ItemEntity stack count must not exceed 16");
        totalItems += ie->item.count;
        ++stackCount;
      }
    }
    require(totalItems > 16 && stackCount >= 2,
            "multiple combined stacks created when drops exceed 16");
  }

  // 3.16: Util.shuffle(toBlow, random) changes fire/drop order with seed
  {
    auto collectFireSet = [](std::uint64_t fireSeed) {
      World w;
      w.setSeed(100); // same ray seed first
      buildFloor(w, -1, 1, -1, 1, 63);
      for (int x = 1; x <= 7; ++x)
        for (int z = 1; z <= 7; ++z)
          w.setBlock({x, 64, z}, Blocks::STONE.defaultState(), 3);
      // Use a fresh seed right before explode; since toBlow ray RNG consumes 1352 floats,
      // different initial seeds produce different shuffles & fire sets.
      w.setSeed(fireSeed);
      w.explode(nullptr, {4.5, 65.5, 4.5}, 3.5f, true, nullptr,
                ExplosionInteraction::Block);
      std::vector<Pos> fires;
      for (int x = -2; x <= 10; ++x)
        for (int y = 63; y <= 69; ++y)
          for (int z = -2; z <= 10; ++z)
            if (w.getBlock({x, y, z}).is(Blocks::FIRE))
              fires.push_back({x, y, z});
      return fires;
    };
    const auto f1 = collectFireSet(111);
    const auto f2 = collectFireSet(222);
    require(!f1.empty() && !f2.empty() && f1 != f2,
            "different RNG seeds yield different shuffled explosion fire placements");
  }
}

// ---------------------------------------------------------------------------
// 3.24: Tick freeze simulation scope
// ---------------------------------------------------------------------------
void testTickFreezeScope() {
  World w;
  buildFloor(w);

  // Scheduled block tick (repeater / torch / explicit) + standalone mob + player + ridden boat
  const Pos dustPos{10, 64, 10};
  w.setBlock(dustPos, Blocks::REPEATER.defaultState().with("delay", "1"), 3);
  w.scheduleTick(dustPos, Blocks::REPEATER, 2);

  auto cow = std::make_shared<Cow>();
  cow->setPos(8.5, 64.0, 8.5);
  cow->setDeltaMovement({0.2, 0.0, 0.0});
  w.addEntity(cow);

  auto player =
      std::make_shared<ServerPlayer>(w, Vec3{2.5, 64.0, 2.5}, "FreezePlayer");
  player->creative = false;
  w.addEntity(player);

  // Minecart is server-authoritative even with a ServerPlayer passenger (unlike
  // AbstractBoat, whose controlling ServerPlayer is client-authoritative per
  // AbstractBoat.java:231-251 / Entity.java:3518-3530).
  auto cart = std::make_shared<Minecart>(w, Vec3{4.5, 64.0, 4.5});
  cart->setDeltaMovement({0.25, 0.0, 0.0});
  w.addEntity(cart);

  auto passenger =
      std::make_shared<ServerPlayer>(w, Vec3{4.5, 64.0, 4.5}, "Rider");
  passenger->creative = false;
  w.addEntity(passenger);
  require(passenger->startRiding(*cart, true), "rider mounts minecart");

  const std::int64_t timeBefore = w.gameTime();
  const int cowTicksBefore = cow->tickCount;
  const Vec3 cowPosBefore = cow->position;
  const int playerTicksBefore = player->tickCount;
  const int cartTicksBefore = cart->tickCount;
  const int riderTicksBefore = passenger->tickCount;
  const double cartXBefore = cart->position.x;

  // Freeze world for 5 ticks
  for (int i = 0; i < 5; ++i)
    w.tick(false);

  require(w.gameTime() == timeBefore, "gameTime stays frozen during tick freeze");
  require(w.hasScheduledTick(dustPos, Blocks::REPEATER),
          "scheduled block ticks stay queued during tick freeze");
  require(cow->tickCount == cowTicksBefore &&
              cow->position.x == cowPosBefore.x,
          "non-player un-ridden mob stays frozen");
  require(player->tickCount == playerTicksBefore + 5,
          "ServerPlayer still ticks normally during tick freeze");
  require(cart->tickCount == cartTicksBefore + 5 &&
              cart->position.x > cartXBefore,
          "vehicle carrying a ServerPlayer still ticks and moves during tick freeze");
  require(passenger->tickCount == riderTicksBefore + 5,
          "riding ServerPlayer still ticks during tick freeze");
}

} // namespace

int main() {
  testGameRulesExpansionAndPersistence();
  testGameRulesSimulationEffects();
  testEntityDropsRule();
  testSeedCommandPermission();
  testWindChargeCreativeFlyingExemption();
  testExplosionMergingAndShuffle();
  testTickFreezeScope();
  return 0;
}
