#include "tuff/simulation/block_mutation.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/chunk/terrain_codec.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/mob/bee.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectile/projectile.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_use.hpp"
#include "tuff/world/level/block_entity_tickers.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_chunk_manager.hpp"
#include "tuff/world/level/world_game_rules.hpp"

#include <cassert>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace tuff;

namespace {

void tickN(World &w, int ticks) {
  for (int i = 0; i < ticks; ++i)
    w.tick();
}

void loadFlatArea(World &w, int minChunk = -1, int maxChunk = 2) {
  for (int cx = minChunk; cx <= maxChunk; ++cx) {
    for (int cz = minChunk; cz <= maxChunk; ++cz) {
      w.loadChunk(cx, cz);
    }
  }
  for (int x = minChunk * 16; x < (maxChunk + 1) * 16; ++x) {
    for (int z = minChunk * 16; z < (maxChunk + 1) * 16; ++z) {
      w.rawSetBlock({x, 63, z}, Blocks::STONE.defaultState());
    }
  }
}

void clearBox(World &w, int minX, int maxX, int minY, int maxY, int minZ,
              int maxZ) {
  for (int x = minX; x <= maxX; ++x) {
    for (int z = minZ; z <= maxZ; ++z) {
      w.loadChunk(x >> 4, z >> 4);
      for (int y = minY; y <= maxY; ++y)
        w.rawSetBlock({x, y, z}, Blocks::AIR.defaultState());
    }
  }
}

ItemStack makeEnchantedNamedApple(int count, std::string name) {
  ItemStack stack = itemStack(Items::APPLE, count);
  stack = withItemCustomName(std::move(stack), std::move(name));
  stack = withItemEnchantment(std::move(stack), "minecraft:unbreaking", 3);
  return stack;
}

ItemStack makeRichShulkerBox() {
  ItemStack innerSword =
      withItemEnchantment(withItemCustomName(itemStack(Items::DIAMOND_SWORD, 1),
                                             "Excalibur"),
                          "minecraft:sharpness", 5);
  ItemComponentData comp;
  comp.setCustomName("Vault Box");
  comp.getOrEmplace<ComponentId::Enchantments>().emplace("minecraft:unbreaking", 2);
  comp.getOrEmplace<ComponentId::Container>().push_back(innerSword);
  return withItemComponents(itemStack(Items::SHULKER_BOX, 1), std::move(comp));
}

void assertRichShulkerIntact(const ItemStack &s) {
  assert(s.is(Items::SHULKER_BOX));
  assert(s.count == 1);
  assert(s.components != nullptr);
  assert(s.components->customNamePlain() == "Vault Box");
  assert(s.enchantmentLevel("minecraft:unbreaking") == 2);
  assert(s.components->get<ComponentId::Container>() && s.components->get<ComponentId::Container>()->size() == 1);
  const ItemStack &inner = (*s.components->get<ComponentId::Container>())[0];
  assert(inner.is(Items::DIAMOND_SWORD));
  assert(inner.components != nullptr);
  assert(inner.components->customNamePlain() == "Excalibur");
  assert(inner.enchantmentLevel("minecraft:sharpness") == 5);
}

void assertEnchantedAppleIntact(const ItemStack &s, const std::string &name) {
  assert(s.is(Items::APPLE));
  assert(s.components != nullptr);
  assert(s.components->customNamePlain() == name);
  assert(s.enchantmentLevel("minecraft:unbreaking") == 3);
}

// ===========================================================================
// Audit #4: blockStateFromString & applyItemBlockStateComponent
// ===========================================================================
void testAudit4SafeBlockStateParsing() {
  const std::size_t stateCountBefore = registeredStateCount();

  const BlockState stairs =
      blockStateFromString("minecraft:oak_stairs[facing=north]");
  assert(stairs.is(Blocks::OAK_STAIRS));
  assert(stairs.isSchemaState());
  assert(stairs.getView("facing") == "north");
  assert(registeredStateCount() == stateCountBefore);

  const BlockState stairsWithBogus =
      blockStateFromString("minecraft:oak_stairs[facing=south,bogus=1]");
  assert(stairsWithBogus.is(Blocks::OAK_STAIRS));
  assert(stairsWithBogus.isSchemaState());
  assert(stairsWithBogus.getView("facing") == "south");
  assert(registeredStateCount() == stateCountBefore);

  const BlockState stoneBogus = blockStateFromString("minecraft:stone[bogus=1]");
  assert(stoneBogus.is(Blocks::STONE));
  assert(stoneBogus.isSchemaState());
  assert(registeredStateCount() == stateCountBefore);

  const BlockState stairsBadVal =
      blockStateFromString("minecraft:oak_stairs[facing=down]");
  assert(stairsBadVal.is(Blocks::OAK_STAIRS));
  assert(stairsBadVal.isSchemaState());
  assert(registeredStateCount() == stateCountBefore);

  const BlockState unknown = blockStateFromString("test:not_a_block[foo=bar]");
  assert(unknown.is(Blocks::AIR));
  assert(unknown.isSchemaState());
  assert(registeredStateCount() == stateCountBefore);

  ItemStack stairsItem = withItemBlockState(
      itemStack(Items::OAK_STAIRS, 1),
      {{"facing", "east"}, {"bogus", "1"}, {"half", "invalid"}});
  const BlockState applied =
      applyItemBlockStateComponent(stairsItem, Blocks::OAK_STAIRS.defaultState());
  assert(applied.is(Blocks::OAK_STAIRS));
  assert(applied.isSchemaState());
  assert(applied.getView("facing") == "east");
  assert(applied.getView("half") == "bottom");
  assert(registeredStateCount() == stateCountBefore);
}

// ===========================================================================
// Audit #8: Container, Hopper, Dispenser, Dropper, Throwable components
// ===========================================================================
void testAudit8ContainerComponents() {
  // 1. Breaking a chest preserves ItemStack::components via dropItemStackScattered.
  {
    World w;
    loadFlatArea(w);
    const Pos chestPos{4, 64, 4};
    w.setBlock(chestPos, Blocks::CHEST.defaultState().with("facing", "north"),
               3);
    auto chest = chestEntityAt(w, chestPos);
    assert(chest != nullptr);
    chest->setItem(0, makeEnchantedNamedApple(8, "Golden Heart"));
    chest->setItem(1, makeRichShulkerBox());
    w.removeBlock(chestPos, false);

    int appleTotal = 0;
    bool foundShulker = false;
    for (const auto &e : w.entities) {
      if (!e || e->isRemoved() || !e->isItemEntity())
        continue;
      const auto &item = static_cast<const ItemEntity &>(*e).item;
      if (item.is(Items::APPLE)) {
        assertEnchantedAppleIntact(item, "Golden Heart");
        appleTotal += item.count;
      } else if (item.is(Items::SHULKER_BOX)) {
        assertRichShulkerIntact(item);
        foundShulker = true;
      }
    }
    assert(appleTotal == 8);
    assert(foundShulker);
  }

  // 2. Hopper transfer preserves components (ContainerBlockEntity::removeItem).
  {
    World w;
    loadFlatArea(w);
    const Pos srcPos{6, 65, 4};
    const Pos hopPos{6, 64, 4};
    const Pos dstPos{7, 64, 4};
    w.setBlock(srcPos, Blocks::CHEST.defaultState().with("facing", "north"), 3);
    w.setBlock(hopPos, Blocks::HOPPER.defaultState().with("facing", "east"), 3);
    w.setBlock(dstPos, Blocks::CHEST.defaultState().with("facing", "north"), 3);
    auto src = chestEntityAt(w, srcPos);
    auto dst = chestEntityAt(w, dstPos);
    assert(src && dst);
    src->setItem(0, makeEnchantedNamedApple(3, "Hopper Apple"));
    src->setItem(1, makeRichShulkerBox());
    src->setChanged(w);

    tickN(w, 40);
    assertEnchantedAppleIntact(dst->getItem(0), "Hopper Apple");
    assert(dst->getItem(0).count == 3);
    assertRichShulkerIntact(dst->getItem(1));
  }

  // 3. Dispenser inserting water bottle & refusing different-component stacking.
  {
    World w;
    loadFlatArea(w);
    const Pos dispPos{15, 64, 15};
    const Pos waterPos{16, 64, 15};
    w.setBlock(dispPos,
               Blocks::DISPENSER.defaultState().with("facing", "east"), 3);
    w.setBlock({17, 64, 15}, Blocks::STONE.defaultState(), 3);
    w.setBlock({16, 64, 14}, Blocks::STONE.defaultState(), 3);
    w.setBlock({16, 64, 16}, Blocks::STONE.defaultState(), 3);
    w.setBlock(waterPos, Blocks::WATER.defaultState(), 3);
    auto disp = dispenserEntityAt(w, dispPos);
    assert(disp != nullptr);
    disp->setItem(0, itemStack(Items::GLASS_BOTTLE, 1));
    disp->setChanged(w);

    w.setBlock({14, 64, 15}, Blocks::REDSTONE_BLOCK.defaultState(), 3);
    tickN(w, 4);
    const ItemStack &filled = disp->getItem(0);
    assert(filled.is(Items::POTION));
    assert(filled.components != nullptr &&
           filled.components->get<ComponentId::PotionContents>() && filled.components->get<ComponentId::PotionContents>()->potionId == "minecraft:water");

    // insertItem preserves components and never stacks mismatched components.
    const Pos disp2Pos{15, 64, 20};
    w.setBlock(disp2Pos,
               Blocks::DISPENSER.defaultState().with("facing", "north"), 3);
    auto disp2 = dispenserEntityAt(w, disp2Pos);
    assert(disp2 != nullptr);
    assert(disp2->insertItem(w, makeEnchantedNamedApple(2, "Alpha")).empty());
    assert(disp2->insertItem(w, makeEnchantedNamedApple(3, "Beta")).empty());
    assert(disp2->insertItem(w, itemStack(Items::APPLE, 1)).empty());
    assert(disp2->insertItem(w, makeEnchantedNamedApple(4, "Alpha")).empty());
    assert(disp2->insertItem(w, makeRichShulkerBox()).empty());

    assertEnchantedAppleIntact(disp2->getItem(0), "Alpha");
    assert(disp2->getItem(0).count == 6);
    assertEnchantedAppleIntact(disp2->getItem(1), "Beta");
    assert(disp2->getItem(1).count == 3);
    assert(disp2->getItem(2).is(Items::APPLE) &&
           !disp2->getItem(2).hasNonEmptyComponents() &&
           disp2->getItem(2).count == 1);
    assertRichShulkerIntact(disp2->getItem(3));
  }

  // 4. Dropper ejecting into container and into air preserves components.
  {
    World w;
    loadFlatArea(w);
    const Pos dropPos{20, 64, 4};
    const Pos chestPos{21, 64, 4};
    w.setBlock(dropPos, Blocks::DROPPER.defaultState().with("facing", "east"),
               3);
    w.setBlock(chestPos, Blocks::CHEST.defaultState().with("facing", "north"),
               3);
    auto dropper = dispenserEntityAt(w, dropPos);
    auto chest = chestEntityAt(w, chestPos);
    assert(dropper && chest);
    dropper->setItem(0, makeRichShulkerBox());
    dropper->setChanged(w);

    w.setBlock({19, 64, 4}, Blocks::REDSTONE_BLOCK.defaultState(), 3);
    tickN(w, 4);
    assertRichShulkerIntact(chest->getItem(0));

    // Drop into air preserves components on spawned ItemEntity.
    w.removeBlock(chestPos, false);
    for (auto &e : w.entities)
      e->discard();
    w.removeBlock({19, 64, 4}, false);
    dropper->setItem(0, makeEnchantedNamedApple(2, "Dropped Apple"));
    dropper->setChanged(w);
    w.setBlock({19, 64, 4}, Blocks::REDSTONE_BLOCK.defaultState(), 3);
    tickN(w, 4);

    bool foundDropped = false;
    for (const auto &e : w.entities) {
      if (!e || e->isRemoved() || !e->isItemEntity())
        continue;
      const auto &item = static_cast<const ItemEntity &>(*e).item;
      if (item.is(Items::APPLE)) {
        assertEnchantedAppleIntact(item, "Dropped Apple");
        assert(item.count == 1);
        foundDropped = true;
      }
    }
    assert(foundDropped);
  }

  // 5. throwableUse preserves ItemStack::components on projectile item.
  {
    World w;
    loadFlatArea(w);
    ItemStack namedSnowball =
        withItemCustomName(itemStack(Items::SNOWBALL, 2), "Frostball");
    ItemUseParams params;
    params.eyePos = Vec3{4.5, 65.5, 4.5};
    params.yaw = 0.0f;
    params.pitch = 0.0f;
    const ItemUseResult res = Items::SNOWBALL.use(w, namedSnowball, params);
    assert(res.outcome == InteractionOutcome::Success);
    assert(namedSnowball.count == 1);

    bool foundProj = false;
    for (const auto &e : w.entities) {
      if (auto *sb = dynamic_cast<const Snowball *>(e.get())) {
        assert(sb->item.is(Items::SNOWBALL));
        assert(sb->item.count == 1);
        assert(sb->item.components != nullptr);
        assert(sb->item.components->customNamePlain() == "Frostball");
        foundProj = true;
      }
    }
    assert(foundProj);
  }
}

// ===========================================================================
// Audit #15: Spawner triggerEvent, SpawnData NBT + finalizeSpawn, Beehive
// ===========================================================================
void testAudit15SpawnerAndBeehive() {
  // 1. Spawner triggerEvent(1, 0) returns true without clobbering spawnDelay,
  //    and SpawnData.entity NBT CustomName is preserved.
  {
    World w;
    clearBox(w, 0, 15, 60, 70, 0, 15);
    const Pos pos{8, 64, 8};
    w.setBlock(pos, Blocks::SPAWNER.defaultState(), 3);
    auto spawner = blockEntityCast<SpawnerBlockEntity>(w.getBlockEntity(pos));
    assert(spawner != nullptr);
    spawner->minSpawnDelay = 80;
    spawner->maxSpawnDelay = 400;
    spawner->spawnDelay = 257;
    assert(Blocks::SPAWNER.triggerEvent(w, pos, w.getBlock(pos), 1, 0));
    assert(spawner->spawnDelay == 257);
    assert(!Blocks::SPAWNER.triggerEvent(w, pos, w.getBlock(pos), 2, 0));

    // Spawn with full SpawnData.entity NBT (CustomName + Silent).
    nbt::Tag entityNbt = nbt::Tag::makeCompound();
    entityNbt.put("id", nbt::Tag::makeString("minecraft:zombie"));
    entityNbt.put("CustomName", nbt::Tag::makeString("SpawnerBoss"));
    entityNbt.put("Silent", nbt::Tag::makeByte(1));
    nbt::Tag spawnData = nbt::Tag::makeCompound();
    spawnData.put("entity", std::move(entityNbt));
    spawner->spawnData = std::move(spawnData);
    spawner->spawnCount = 4;
    spawner->spawnRange = 2;
    spawner->spawnDelay = 0;

    auto player = std::make_shared<ServerPlayer>(w, Vec3{12.5, 64.0, 9.5}, "P");
    w.addEntity(player);

    // Run full world.tick() so blockEvent(1, 0) from spawnerDelay executes too.
    w.random.setSeed(12345);
    blockEntityTypeDesc(BlockEntityType::MobSpawner)
        .tickServer(w, pos, w.getBlock(pos), *spawner);
    const std::int16_t rolledDelay = spawner->spawnDelay;
    assert(rolledDelay >= 80 && rolledDelay < 400);
    // Drain queued block events via world.tick(); delay only decrements by 1
    // (or stays non-clobbered by triggerEvent).
    w.tick();
    assert(spawner->spawnDelay == rolledDelay ||
           spawner->spawnDelay == rolledDelay - 1);

    bool foundBoss = false;
    for (const auto &e : w.entities) {
      if (!e || e->isRemoved() || e->typeName() != "minecraft:zombie")
        continue;
      assert(e->customName().has_value() && *e->customName() == "SpawnerBoss");
      assert(e->isSilent());
      foundBoss = true;
    }
    assert(foundBoss);
  }

  // 2. Spawner calls Mob::finalizeSpawn when SpawnData.entity has only "id".
  {
    World w;
    clearBox(w, 0, 15, 60, 70, 0, 15);
    const Pos pos{8, 64, 8};
    w.setBlock(pos, Blocks::SPAWNER.defaultState(), 3);
    auto spawner = blockEntityCast<SpawnerBlockEntity>(w.getBlockEntity(pos));
    assert(spawner != nullptr);
    spawner->setEntityId("minecraft:skeleton");
    spawner->spawnCount = 4;
    spawner->spawnRange = 2;
    spawner->spawnDelay = 0;

    auto player = std::make_shared<ServerPlayer>(w, Vec3{12.5, 64.0, 9.5}, "P");
    w.addEntity(player);
    blockEntityTypeDesc(BlockEntityType::MobSpawner)
        .tickServer(w, pos, w.getBlock(pos), *spawner);

    bool foundSkeleton = false;
    for (const auto &e : w.entities) {
      if (auto *mob = dynamic_cast<Mob *>(e.get());
          mob && mob->typeName() == "minecraft:skeleton") {
        assert(mob->spawnReason() == EntitySpawnReason::Spawner);
        assert(mob->getItemBySlot(EquipmentSlot::MainHand).is(Items::BOW));
        foundSkeleton = true;
      }
    }
    assert(foundSkeleton);
  }

  // 3. TrialSpawner deserializes SpawnData.entity NBT and calls finalizeSpawn.
  {
    World w;
    clearBox(w, 0, 15, 60, 70, 0, 15);
    const Pos pos{8, 64, 8};
    w.setBlock(pos, Blocks::TRIAL_SPAWNER.defaultState(), 3);
    auto ts = blockEntityCast<TrialSpawnerBlockEntity>(w.getBlockEntity(pos));
    assert(ts != nullptr);

    nbt::Tag entityNbt = nbt::Tag::makeCompound();
    entityNbt.put("id", nbt::Tag::makeString("minecraft:zombie"));
    entityNbt.put("CustomName", nbt::Tag::makeString("TrialBoss"));
    nbt::Tag spawnData = nbt::Tag::makeCompound();
    spawnData.put("entity", std::move(entityNbt));
    ts->spawnData = std::move(spawnData);
    ts->normalConfig.spawnRange = 1;
    ts->normalConfig.ticksBetweenSpawn = 1;
    ts->normalConfig.totalMobs = 1;
    ts->normalConfig.simultaneousMobs = 1;
    ts->requiredPlayerRange = 14;

    auto player = std::make_shared<ServerPlayer>(w, Vec3{8.5, 64.0, 9.5}, "P");
    player->creative = false;
    player->spectator = false;
    w.addEntity(player);
    const auto &desc = blockEntityTypeDesc(BlockEntityType::TrialSpawner);
    for (int i = 0; i < 160 && ts->totalMobsSpawned < 1; ++i) {
      w.setGameTime(i);
      desc.tickServer(w, pos, w.getBlock(pos), *ts);
    }
    assert(ts->totalMobsSpawned == 1);
    bool foundTrialBoss = false;
    for (const auto &e : w.entities) {
      if (e && e->typeName() == "minecraft:zombie") {
        assert(e->customName().has_value() && *e->customName() == "TrialBoss");
        foundTrialBoss = true;
      }
    }
    assert(foundTrialBoss);

    // Also verify TrialSpawner calls finalizeSpawn when only "id" is set.
    World w2;
    clearBox(w2, 0, 15, 60, 70, 0, 15);
    w2.setBlock(pos, Blocks::TRIAL_SPAWNER.defaultState(), 3);
    auto ts2 = blockEntityCast<TrialSpawnerBlockEntity>(w2.getBlockEntity(pos));
    assert(ts2 != nullptr);
    ts2->overrideEntityToSpawn("minecraft:skeleton");
    ts2->normalConfig.spawnRange = 1;
    ts2->normalConfig.ticksBetweenSpawn = 1;
    ts2->normalConfig.totalMobs = 1;
    ts2->normalConfig.simultaneousMobs = 1;
    ts2->requiredPlayerRange = 14;
    auto player2 = std::make_shared<ServerPlayer>(w2, Vec3{8.5, 64.0, 9.5}, "P");
    player2->creative = false;
    player2->spectator = false;
    w2.addEntity(player2);
    for (int i = 0; i < 160 && ts2->totalMobsSpawned < 1; ++i) {
      w2.setGameTime(i);
      desc.tickServer(w2, pos, w2.getBlock(pos), *ts2);
    }
    assert(ts2->totalMobsSpawned == 1);
    bool foundSkel = false;
    for (const auto &e : w2.entities) {
      if (auto *mob = dynamic_cast<Mob *>(e.get());
          mob && mob->typeName() == "minecraft:skeleton") {
        assert(mob->spawnReason() == EntitySpawnReason::TrialSpawner);
        assert(mob->getItemBySlot(EquipmentSlot::MainHand).is(Items::BOW));
        foundSkel = true;
      }
    }
    assert(foundSkel);
  }

  // 4. BeehiveBlockEntity::releaseOccupant preserves bee CustomName & NoGravity.
  {
    World w;
    loadFlatArea(w);
    const Pos hivePos{4, 64, 4};
    w.setBlock(hivePos, Blocks::BEEHIVE.defaultState().with("facing", "south"),
               3);
    auto hive = beehiveEntityAt(w, hivePos);
    assert(hive != nullptr);

    auto bee = createEntityById(w, "minecraft:bee", Vec3{4.5, 65.0, 5.5});
    assert(bee != nullptr);
    bee->setCustomName("QueenBee");
    bee->setGlowingTag(true);
    bee->setSilent(true);
    assert(hive->addOccupant(w, hivePos, *bee, false));
    assert(bee->isRemoved());

    auto released = hive->emptyAllLivingFromHive(
        w, hivePos, w.getBlock(hivePos), nullptr, BeeReleaseStatus::Emergency);
    assert(released.size() == 1);
    const auto &rel = released[0];
    assert(rel != nullptr);
    assert(rel->customName().has_value() && *rel->customName() == "QueenBee");
    assert(rel->hasGlowingTag());
    assert(rel->isSilent());
    assert(rel->isNoGravity());
  }
}

// ===========================================================================
// P2: beaconUpdateBase respects world.reloadBlockTags + skeleton cleanup
// ===========================================================================
void testP2BeaconTagReloadAndSkeletonCleanup() {
  assert(!SkeletonBlockEntity::isSkeletonType(BlockEntityType::Sign));
  assert(!SkeletonBlockEntity::isSkeletonType(BlockEntityType::Beehive));

  const auto tempBase =
      std::filesystem::temp_directory_path() /
      ("tuff-audit-be-tags-" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  const auto tagDir = tempBase / "data/minecraft/tags/block";
  std::filesystem::create_directories(tagDir);
  {
    std::ofstream out(tagDir / "beacon_base_blocks.json");
    out << R"({"replace":true,"values":["minecraft:glass"]})";
  }

  World w;
  loadFlatArea(w);
  const Pos beaconPos{4, 64, 4};
  for (int lx = 3; lx <= 5; ++lx) {
    for (int lz = 3; lz <= 5; ++lz)
      w.rawSetBlock({lx, 63, lz}, Blocks::GLASS.defaultState());
  }
  w.primeHeightmaps(0, 0);
  w.setGameTime(0);
  w.setBlock(beaconPos, Blocks::BEACON.defaultState(), 3);
  auto beacon = beaconEntityAt(w, beaconPos);
  assert(beacon != nullptr);
  const auto &desc = blockEntityTypeDesc(BlockEntityType::Beacon);

  for (int i = 0; i < 3; ++i)
    desc.tickServer(w, beaconPos, w.getBlock(beaconPos), *beacon);
  assert(beacon->levels == 0);

  assert(w.reloadBlockTags({tempBase}).applied);
  w.setGameTime(80);
  for (int i = 0; i < 3; ++i)
    desc.tickServer(w, beaconPos, w.getBlock(beaconPos), *beacon);
  assert(beacon->levels == 1);

  std::filesystem::remove_all(tempBase);
}

void testHopperMachineLinks() {
  using Links = HopperBlockEntity::SleepLinks;
  using Sleep = ContainerSleepMode;
  for (const auto machine : {Blocks::CRAFTER.defaultState(),
                             Blocks::DROPPER.defaultState(),
                             Blocks::DISPENSER.defaultState()}) {
    World w;
    loadFlatArea(w);
    const Pos p{16, 64, 8};
    const Pos feeder{15, 64, 8};
    const Pos below{16, 63, 8};
    w.setBlock(p, machine, 3);
    w.setBlock(feeder, Blocks::HOPPER.defaultState().with("facing", "east"), 3);
    w.setBlock(below, Blocks::HOPPER.defaultState(), 3);
    const auto input = hopperEntityAt(w, feeder);
    const auto output = hopperEntityAt(w, below);
    const auto original = w.containerEntity(p);
    const auto &tickers = w.blockEntityTickers();
    tickN(w, 3);
    auto check = [&] {
      assert(w.containerEntity(p) == original && original->watchers.size() == 2);
      assert(tickers.hopperBlockWatchersByPos_.at(p).size() == 2);
      assert(input->sleepLinks == Links::Full && input->watchesItems);
      assert(output->sleepLinks == Links::Full && !output->watchesItems);
      assert(!tickers.hopperItemWatchersBySection_.empty());
      for (const auto &[key, group] : tickers.hopperItemWatchersBySection_)
        assert(group.hoppers.size() == 1 && group.hoppers.front().lock() == input);
    };
    check();
    for (int i = 0; i < 4; ++i) {
      auto next = w.getBlock(p).with("triggered", (i & 1) ? "false" : "true");
      if (machine.is(Blocks::CRAFTER) && i >= 2)
        next = next.with("crafting", (i & 1) ? "false" : "true");
      assert(w.setBlock(p, next, 2));
      check(); // before the next ticker could rebuild anything
      assert(tickers.containerTickerSlots.at(feeder)->sleepMode == Sleep::Active);
      assert(tickers.containerTickerSlots.at(below)->sleepMode == Sleep::Active);
      tickN(w, 2);
      check();
    }
    input->sleepOnlyCurrentTick(w);
    w.setBlock(p, machine.with("triggered", "true"), 2);
    assert(tickers.containerTickerSlots.at(feeder)->sleepMode == Sleep::SleepUntil);
    check();
    tickN(w, 2);
    original->setItem(0, itemStack(Items::APPLE, 1));
    original->setChanged(w);
    tickN(w, 1);
    assert(output->getItem(0).is(Items::APPLE));
    tickN(w, 10);
    check();
    const auto rotated = machine.is(Blocks::CRAFTER)
        ? machine.with("orientation", "east_up") : machine.with("facing", "east");
    assert(w.setBlock(p, rotated, 2));
    assert(original->watchers.empty() && input->sleepLinks == Links::None);
    tickN(w, 2);
    check();
    w.setBlock(p, rotated.with("triggered", "true"),
               2 | BlockUpdateFlags::kMovedByPiston);
    assert(original->watchers.empty());
    tickN(w, 2);
    check();
    w.removeBlockEntity(p);
    assert(original->watchers.empty() && input->sleepLinks == Links::None);
    w.ensureBlockEntity(p, w.getBlock(p));
    tickN(w, 2);
    const auto replacement = w.containerEntity(p);
    assert(replacement && replacement != original && replacement->watchers.size() == 2);
    w.unloadChunk(1, 0);
    assert(replacement->watchers.empty() && input->sleepLinks == Links::None);
    tickN(w, 2); // The feeder can sleep while its output is inaccessible.
    assert(replacement->watchers.empty());
    w.loadChunk(1, 0);
    tickN(w, 2);
    assert(replacement->watchers.size() == 2);
    input->setItem(0, itemStack(Items::DIAMOND, 1));
    input->setChanged(w);
    tickN(w, 1);
    assert(input->getItem(0).empty());
    assert(replacement->getItem(0).is(Items::DIAMOND) ||
           output->getItem(1).is(Items::DIAMOND));
  }
}

void testHopperPowerRetainsSleepLinks() {
  using Links = HopperBlockEntity::SleepLinks;
  World w;
  loadFlatArea(w);
  const Pos pos{8, 64, 8};
  const Pos power = pos.relative(Direction::North);
  const Pos dest = pos.relative(Direction::East);
  const Pos above = pos.relative(Direction::Up);
  const auto &tickers = w.blockEntityTickers();
  const auto &byPos = tickers.hopperBlockWatchersByPos_;

  // First sleep under power has no source, output or item subscription yet.
  w.setBlock(power, Blocks::REDSTONE_BLOCK.defaultState(), 3);
  w.setBlock(dest, Blocks::CHEST.defaultState(), 3);
  w.setBlock(pos, Blocks::HOPPER.defaultState().with("facing", "east"), 3);
  auto hopper = hopperEntityAt(w, pos);
  auto chest = chestEntityAt(w, dest);
  tickN(w, 3);
  assert(hopper && chest && hopper->sleepLinks == Links::SelfOnly);
  assert(byPos.at(pos).size() == 1 && chest->watchers.empty());
  assert(tickers.hopperItemWatchersBySection_.empty());
  w.removeBlock(power, false);
  tickN(w, 2);
  auto checkLinks = [&] {
    assert(hopper->sleepLinks == Links::Full);
    assert(byPos.at(pos).size() == 1 && byPos.at(dest).size() == 1);
    assert(byPos.at(above).size() == 1 && chest->watchers.size() == 1);
    assert(!tickers.hopperItemWatchersBySection_.empty());
    for (const auto &entry : tickers.hopperItemWatchersBySection_)
      assert(entry.second.hoppers.size() == 1);
  };
  checkLinks();
  for (int pulse = 0; pulse < 4; ++pulse) {
    w.setBlock(power, Blocks::REDSTONE_BLOCK.defaultState(), 3);
    assert(w.getBlock(pos).getView("enabled") == "false");
    checkLinks(); // before the ticker could rebuild anything
    tickN(w, 2);
    w.wakeHopperItemWatchers({8.5, 65.05, 8.5});
    tickN(w, 1);
    checkLinks();
    w.removeBlock(power, false);
    assert(w.getBlock(pos).getView("enabled") == "true");
    checkLinks();
    tickN(w, 2);
    for (const auto &entry : tickers.hopperItemWatchersBySection_)
      assert(entry.second.armed);
  }

  // Suppressed neighbor notifications must still wake the hopper on unlock.
  w.setBlock(pos, w.getBlock(pos).with("enabled", "false"), 2);
  hopper->setItem(0, itemStack(Items::APPLE, 1));
  hopper->setChanged(w);
  tickN(w, 3);
  assert(chest->getItem(0).empty());
  w.setBlock(pos, w.getBlock(pos).with("enabled", "true"), 2);
  tickN(w, 1);
  assert(chest->getItem(0).is(Items::APPLE));
  tickN(w, 10);
  checkLinks();

  // Inventory notifications preserve the one-tick skip. A block state
  // refresh reactivates the existing ticker just like a normal rebind.
  hopper->sleepOnlyCurrentTick(w);
  chest->setChanged(w);
  assert(tickers.containerTickerSlots.at(pos)->sleepMode ==
         ContainerSleepMode::SleepUntil);
  w.setBlock(pos, w.getBlock(pos).with("enabled", "false"), 2);
  assert(tickers.containerTickerSlots.at(pos)->sleepMode ==
         ContainerSleepMode::Active);
  w.setBlock(pos, w.getBlock(pos).with("enabled", "true"), 2);
  checkLinks();
  tickN(w, 3);

  // An upstream hopper watching this position also keeps its output links.
  const Pos upstream = pos.relative(Direction::West);
  w.setBlock(upstream, Blocks::HOPPER.defaultState().with("facing", "east"), 3);
  tickN(w, 3);
  auto feeder = hopperEntityAt(w, upstream);
  assert(feeder && byPos.at(pos).size() == 2);
  w.setBlock(power, Blocks::REDSTONE_BLOCK.defaultState(), 3);
  assert(feeder->sleepLinks == Links::Full && byPos.at(pos).size() == 2);
  tickN(w, 2);
  // Replacing a container while powered must still invalidate the old links.
  w.removeBlock(dest, false);
  assert(chest->watchers.empty());
  assert(hopper->sleepLinks == Links::None);
  tickN(w, 2);
  assert(hopper->sleepLinks == Links::SelfOnly);
  w.setBlock(above, Blocks::CHEST.defaultState(), 3);
  w.removeBlock(power, false);
  tickN(w, 3);
  auto src = chestEntityAt(w, above);
  assert(src && src->watchers.size() == 1 && !hopper->watchesItems);
  src->setItem(0, itemStack(Items::APPLE, 1));
  src->setChanged(w);
  tickN(w, 1);
  assert(hopper->getItem(0).is(Items::APPLE));
}

// ===========================================================================
// P1-5 (Part B): Sleeping Hopper observer maps shrink to empty on remove/unload
// ===========================================================================
void testAuditP15SleepingHopperObserverCleanup() {
  // 1) Breaking a sleeping hopper clears both block-pos and item-section watchers.
  {
    World w;
    loadFlatArea(w);
    const Pos hopPos{6, 64, 6};
    w.setBlock(hopPos, Blocks::HOPPER.defaultState().with("facing", "down"), 3);
    tickN(w, 4);
    const auto &tickers = w.blockEntityTickers();
    assert(!tickers.hopperBlockWatchersByPos_.empty());
    assert(!tickers.hopperItemWatchersBySection_.empty());

    w.removeBlock(hopPos, false);
    assert(tickers.hopperBlockWatchersByPos_.empty());
    assert(tickers.hopperItemWatchersBySection_.empty());
  }

  // 2) Two sleeping hoppers sharing destination/section: removing one keeps the
  //    other registered (in both world maps and chest->watchers); removing both
  //    shrinks all observer maps & container watchers to empty.
  {
    World w;
    loadFlatArea(w);
    const Pos dstPos{8, 72, 8};
    const Pos hopA{7, 72, 8};
    const Pos hopB{9, 72, 8};
    w.setBlock(dstPos, Blocks::CHEST.defaultState().with("facing", "north"), 3);
    w.setBlock(hopA, Blocks::HOPPER.defaultState().with("facing", "east"), 3);
    w.setBlock(hopB, Blocks::HOPPER.defaultState().with("facing", "west"), 3);
    auto chest = chestEntityAt(w, dstPos);
    auto hopperBEntity = hopperEntityAt(w, hopB);
    assert(chest != nullptr && hopperBEntity != nullptr);
    tickN(w, 4);
    const auto &tickers = w.blockEntityTickers();
    assert(!tickers.hopperBlockWatchersByPos_.empty());
    assert(!tickers.hopperItemWatchersBySection_.empty());
    assert(chest->watchers.size() == 2);
    assert(tickers.hopperBlockWatchersByPos_.at(dstPos).size() == 2);

    // One broadcast wakes both. Repeated events leave the same subscriptions
    // in place, and the next sleep re-arms the section.
    assert(tickers.hopperItemWatchersBySection_.size() == 1);
    const auto &section = tickers.hopperItemWatchersBySection_.begin()->second;
    for (int i = 0; i < 12; ++i) {
      assert(section.armed && section.hoppers.size() == 2);
      w.wakeHopperItemWatchers({7.5, 73.05, 8.5});
      w.wakeHopperItemWatchers({9.5, 73.05, 8.5});
      assert(!section.armed && section.hoppers.size() == 2);
      for (Pos p : {hopA, hopB})
        assert(tickers.containerTickerSlots.at(p)->sleepMode ==
               ContainerSleepMode::Active);
      assert(chest->watchers.size() == 2);
      assert(tickers.hopperBlockWatchersByPos_.at(dstPos).size() == 2);
      tickN(w, 1);
    }
    chest->setChanged(w);
    assert(chest->watchers.size() == 2);
    assert(tickers.containerTickerSlots.at(hopA)->sleepMode ==
           ContainerSleepMode::Active);
    w.removeBlock(hopA, false);
    assert(section.hoppers.size() == 1);
    assert(chest->watchers.size() == 1);
    assert(chest->watchers[0].lock().get() == hopperBEntity.get());
    assert(tickers.hopperBlockWatchersByPos_.at(dstPos).size() == 1);
    assert(tickers.hopperBlockWatchersByPos_.at(dstPos)[0].lock().get() ==
           hopperBEntity.get());
    assert(!tickers.hopperItemWatchersBySection_.empty());

    w.removeBlock(hopB, false);
    assert(chest->watchers.empty());
    assert(tickers.hopperBlockWatchersByPos_.empty());
    assert(tickers.hopperItemWatchersBySection_.empty());
  }

  // 2b) Rebinding the ticker invalidates dependencies. A cooldown skip
  //     keeps them alive and cannot be cancelled by a watcher notification.
  {
    World w;
    loadFlatArea(w);
    const Pos dstPos{12, 64, 8};
    const Pos hopPos{11, 64, 8};
    w.setBlock(dstPos, Blocks::CHEST.defaultState().with("facing", "north"), 3);
    w.setBlock(hopPos, Blocks::HOPPER.defaultState().with("facing", "east"), 3);
    auto chest = chestEntityAt(w, dstPos);
    auto hopper = hopperEntityAt(w, hopPos);
    assert(chest != nullptr && hopper != nullptr);
    tickN(w, 4);
    const auto &tickers = w.blockEntityTickers();
    assert(chest->watchers.size() == 1);
    assert(!tickers.hopperBlockWatchersByPos_.empty());
    assert(!tickers.hopperItemWatchersBySection_.empty());

    // Explicit ticker replacement must release even a retained subscription.
    w.registerContainerTicker(hopPos, hopper);
    assert(chest->watchers.empty());
    assert(tickers.hopperBlockWatchersByPos_.empty());
    assert(tickers.hopperItemWatchersBySection_.empty());

    // Put back to sleep, then leave via sleepOnlyCurrentTick.
    tickN(w, 4);
    assert(chest->watchers.size() == 1);
    assert(!tickers.hopperBlockWatchersByPos_.empty());
    hopper->sleepOnlyCurrentTick(w);
    chest->setChanged(w);
    w.wakeHopperItemWatchers({11.5, 65.05, 8.5});
    assert(tickers.containerTickerSlots.at(hopPos)->sleepMode ==
           ContainerSleepMode::SleepUntil);
    assert(chest->watchers.size() == 1);
    assert(tickers.hopperBlockWatchersByPos_.at(dstPos).size() == 1);
    tickN(w, 2);
    for (const auto &entry : tickers.hopperItemWatchersBySection_)
      assert(entry.second.armed);

    hopper->setItem(0, itemStack(Items::APPLE, 1));
    hopper->setChanged(w);
    tickN(w, 1);
    assert(chest->getItem(0).is(Items::APPLE));
    assert(chest->watchers.size() == 1);
    tickN(w, 10);
    assert(chest->watchers.size() == 1);

    // Turning away and covering the intake change the watched layout.
    w.setBlock(hopPos, Blocks::HOPPER.defaultState().with("facing", "west"), 3);
    tickN(w, 2);
    assert(chest->watchers.empty());
    assert(!tickers.hopperBlockWatchersByPos_.contains(dstPos));
    const Pos above = hopPos.relative(Direction::Up);
    w.setBlock(above, Blocks::CHEST.defaultState(), 3);
    tickN(w, 2);
    auto source = chestEntityAt(w, above);
    assert(source && source->watchers.size() == 1);
    assert(tickers.hopperItemWatchersBySection_.empty());

    // Reattach an inventory at the same block state after an intervening sleep.
    w.removeBlockEntity(above);
    tickN(w, 2);
    assert(source->watchers.empty());
    auto replacement = std::make_shared<ChestBlockEntity>(above);
    w.setBlockEntity(replacement);
    tickN(w, 2);
    assert(replacement->watchers.size() == 1);
    w.removeBlock(above, false);
    assert(replacement->watchers.empty());
    tickN(w, 2);
    assert(source->watchers.empty());
    assert(tickers.hopperItemWatchersBySection_.size() == 2);
  }

  // 3) Managed chunk eviction clears sleeping hopper observers without waking.
  {
    class LocalMemStore final : public RawChunkStore {
    public:
      StoreReadResult readChunk(const ChunkTicketPos &position) override {
        std::lock_guard lock(mutex_);
        auto it = chunks_.find(position);
        if (it == chunks_.end())
          return {StoreReadStatus::Missing, {}, "missing", std::nullopt};
        return {StoreReadStatus::Found, it->second, {}, std::nullopt};
      }
      StoreWriteResult writeChunk(const ChunkTicketPos &position,
                                  std::span<const std::uint8_t> bytes,
                                  int) override {
        std::lock_guard lock(mutex_);
        chunks_[position].assign(bytes.begin(), bytes.end());
        return {true, false, {}};
      }
      void setPayload(const ChunkTicketPos &position,
                      std::vector<std::uint8_t> bytes) {
        std::lock_guard lock(mutex_);
        chunks_[position] = std::move(bytes);
      }

    private:
      mutable std::mutex mutex_;
      std::map<ChunkTicketPos, std::vector<std::uint8_t>> chunks_;
    };

    class LocalEntityStore final : public RawEntityStore {
    public:
      StoreReadResult readEntities(const ChunkTicketPos &) override {
        return {StoreReadStatus::Missing, {}, "missing", std::nullopt};
      }
      StoreWriteResult writeEntities(const ChunkTicketPos &,
                                     std::span<const std::uint8_t>,
                                     int) override {
        return {true, false, {}};
      }
    };

    auto store = std::make_shared<LocalMemStore>();
    auto entityStore = std::make_shared<LocalEntityStore>();
    for (int cx = -2; cx <= 2; ++cx) {
      for (int cz = -2; cz <= 2; ++cz) {
        nbt::RootTag root{"Level", nbt::Tag::makeCompound()};
        root.value.put("DataVersion", nbt::Tag::makeInt(4786));
        root.value.put("xPos", nbt::Tag::makeInt(cx));
        root.value.put("zPos", nbt::Tag::makeInt(cz));
        root.value.put("yPos", nbt::Tag::makeInt(-4));
        root.value.put("Status", nbt::Tag::makeString("minecraft:full"));
        root.value.put("isLightOn", nbt::Tag::makeByte(1));
        root.value.put("sections", nbt::Tag::makeList(10, {}));
        store->setPayload({cx, cz}, terrain::encodeChunkNbt(root));
      }
    }

    World w(-64, 320);
    WorldChunkManager manager(w, store, 2, 4, {}, entityStore);
    manager.setForced({0, 0}, true);
    const auto waitLoaded = [&] {
      const auto deadline =
          std::chrono::steady_clock::now() + std::chrono::seconds(10);
      while (std::chrono::steady_clock::now() < deadline) {
        manager.pump();
        if (w.isChunkLoaded(0, 0) &&
            manager.tickReadiness({0, 0}).blockTicking)
          return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
      }
      return false;
    };
    assert(waitLoaded());

    assert(manager.setBlock({4, 64, 4},
                            Blocks::HOPPER.defaultState().with("facing", "down")));
    assert(manager.setBlock(
        {8, 64, 8},
        Blocks::HOPPER.defaultState().with("facing", "north").with("enabled",
                                                                   "false")));
    tickN(w, 4);
    const auto &tickers = w.blockEntityTickers();
    assert(!tickers.hopperBlockWatchersByPos_.empty());
    assert(!tickers.hopperItemWatchersBySection_.empty());

    manager.setForced({0, 0}, false);
    const auto waitEvicted = [&] {
      const auto deadline =
          std::chrono::steady_clock::now() + std::chrono::seconds(10);
      while (std::chrono::steady_clock::now() < deadline) {
        manager.pump();
        manager.serverTick(true, true);
        if (!w.isChunkLoaded(0, 0))
          return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
      }
      return false;
    };
    assert(waitEvicted());
    assert(tickers.hopperBlockWatchersByPos_.empty());
    assert(tickers.hopperItemWatchersBySection_.empty());
    assert(manager.close().complete);
  }
}

} // namespace

int main() {
  testAudit4SafeBlockStateParsing();
  testAudit8ContainerComponents();
  testAudit15SpawnerAndBeehive();
  testP2BeaconTagReloadAndSkeletonCleanup();
  testHopperMachineLinks();
  testHopperPowerRetainsSleepLinks();
  testAuditP15SleepingHopperObserverCleanup();
  std::cout << "audit_fixes_be_tests passed\n";
  return 0;
}
