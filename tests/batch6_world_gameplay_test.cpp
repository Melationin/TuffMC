#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/entity/decorative_entities.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/mob/aquatic_mobs.hpp"
#include "tuff/world/entity/mob/creaking.hpp"
#include "tuff/world/entity/mob/ender_dragon.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectiles.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/dimension.hpp"
#include "tuff/world/level/end_dragon_fight.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "tuff/world/level/portal.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_border.hpp"
#include "tuff/world/level/world_chunk_manager.hpp"
#include "tuff/world/level/world_observers.hpp"
#include "tuff/world/scores/boss_bar.hpp"
#include "tuff/world/scores/scoreboard.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace tuff;

void require(bool cond, const char *expr, int line) {
  if (!cond) {
    std::fprintf(stderr, "batch6_world_gameplay_test failed at line %d: %s\n",
                 line, expr);
    std::exit(1);
  }
}

#define B6_CHECK(cond) require((cond), #cond, __LINE__)

class EmptyMemoryChunkStore final : public RawChunkStore {
public:
  StoreReadResult readChunk(const ChunkTicketPos &) override {
    return {StoreReadStatus::Missing, {}, "missing", std::nullopt};
  }
  StoreWriteResult writeChunk(const ChunkTicketPos &,
                              std::span<const std::uint8_t>, int) override {
    return {true, false, {}};
  }
};

void fillFloor(World &world, int minX, int maxX, int y, int minZ, int maxZ,
               const Block &block = Blocks::STONE) {
  for (int x = minX; x <= maxX; ++x) {
    for (int z = minZ; z <= maxZ; ++z) {
      world.loadChunk(x >> 4, z >> 4);
      world.rawSetBlock(Pos{x, y, z}, block.defaultState());
    }
  }
}

void testDragonTicketAndBossBarObservers() {
  World world(endDimensionType(), 1000000, "minecraft:the_end");
  world.rules.spawnMobs = false;

  auto store = std::make_shared<EmptyMemoryChunkStore>();
  WorldChunkManager wcm(world, store, 3, 4);

  std::vector<std::pair<bool, int>> dragonEvents;
  auto prevTicketObs = world.observers().dragonTicketObserver;
  world.observers().dragonTicketObserver =
      [&](bool active, ChunkTicketPos center, int radius) {
        B6_CHECK(center == (ChunkTicketPos{0, 0}));
        B6_CHECK(radius == 9);
        dragonEvents.emplace_back(active, radius);
        if (prevTicketObs)
          prevTicketObs(active, center, radius);
      };

  std::vector<std::pair<std::uint8_t, int>> bossOps;
  world.observers().bossBarObserver = [&](const CustomBossBar &bar,
                                          std::uint8_t op) {
    if (bar.id == "minecraft:ender_dragon")
      bossOps.emplace_back(op, bar.value);
  };

  EndDragonFight *fight = world.dragonFight();
  B6_CHECK(fight != nullptr);
  fight->skipArenaLoadedCheck(true);
  fight->setNeedsStateScanning(false);

  auto player = std::make_shared<ServerPlayer>(world, Vec3{0.5, 64.0, 0.5});
  player->creative = false;
  player->spectator = false;
  world.addEntity(player);

  fight->tick(world);
  B6_CHECK(!dragonEvents.empty());
  B6_CHECK(dragonEvents.back().first == true);
  const auto &ticketsAtOrigin =
      wcm.ticketSources().tickets().storage().getTickets({0, 0});
  bool hasDragonTicket = false;
  for (const Ticket &t : ticketsAtOrigin) {
    if (t.type() == ticket_types::Dragon &&
        t.level() == ticket_levels::FullChunkLevel - 9) {
      hasDragonTicket = true;
    }
  }
  B6_CHECK(hasDragonTicket);
  B6_CHECK(!bossOps.empty() && bossOps.front().first == 0);

  // Damage dragon -> bossBarObserver UpdateProgress (op 2)
  std::shared_ptr<EnderDragon> dragon;
  for (const auto &ent : world.entities) {
    if (auto d = std::dynamic_pointer_cast<EnderDragon>(ent)) {
      dragon = d;
      break;
    }
  }
  B6_CHECK(dragon != nullptr);
  dragon->setHealth(100.0f);
  fight->updateDragon(world, *dragon);
  B6_CHECK(std::any_of(bossOps.begin(), bossOps.end(),
                       [](const auto &p) { return p.first == 2; }));

  // Remove player -> tick 20 times for player scan -> removes dragon ticket & bossbar.
  world.removeEntity(player);
  dragonEvents.clear();
  for (int i = 0; i < 20; ++i)
    fight->tick(world);
  B6_CHECK(!dragonEvents.empty());
  B6_CHECK(dragonEvents.back().first == false);
  bool stillHasDragonTicket = false;
  for (const Ticket &t :
       wcm.ticketSources().tickets().storage().getTickets({0, 0})) {
    if (t.type() == ticket_types::Dragon)
      stillHasDragonTicket = true;
  }
  B6_CHECK(!stillHasDragonTicket);
  B6_CHECK(bossOps.back().first == 1);
  (void)wcm.close();
}

void testEmptyDimensionPauseAndReset() {
  // 1. Default (emptyTimePauseEnabled == false, no players ever): keeps ticking past 300.
  {
    World headless;
    headless.loadChunk(0, 0);
    auto tnt = std::make_shared<PrimedTnt>(headless, Vec3{0.5, 64.0, 0.5});
    tnt->fuse = 400;
    headless.addEntity(tnt);
    for (int i = 0; i < 310; ++i)
      headless.tick();
    B6_CHECK(tnt->fuse == 90);
    B6_CHECK(headless.emptyTime() == 0);
  }

  // 2. Opt-in emptyTimePauseEnabled == true: pauses entities & block entities at emptyTime >= 300.
  World world;
  world.emptyTimePauseEnabled = true;
  world.loadChunk(0, 0);
  auto tnt = std::make_shared<PrimedTnt>(world, Vec3{0.5, 64.0, 0.5});
  tnt->fuse = 1000;
  world.addEntity(tnt);

  for (int i = 0; i < 299; ++i)
    world.tick();
  B6_CHECK(world.emptyTime() == 299);
  B6_CHECK(tnt->fuse == 701);

  // Tick 300: emptyTime becomes 300, entity & block entity tick skipped.
  world.tick();
  B6_CHECK(world.emptyTime() == 300);
  B6_CHECK(tnt->fuse == 701);

  for (int i = 0; i < 20; ++i)
    world.tick();
  B6_CHECK(world.emptyTime() == 320);
  B6_CHECK(tnt->fuse == 701);

  // Forced chunk / active ticket resets emptyTime and resumes ticking.
  bool keepActive = true;
  world.observers().hasActiveTickets = [&]() { return keepActive; };
  world.tick();
  B6_CHECK(world.emptyTime() == 1);
  B6_CHECK(tnt->fuse == 700);

  // Drop active ticket and advance back to pause, then join player to reset.
  keepActive = false;
  for (int i = 0; i < 299; ++i)
    world.tick();
  B6_CHECK(world.emptyTime() == 300);
  const int fuseWhilePaused = tnt->fuse;
  world.tick();
  B6_CHECK(tnt->fuse == fuseWhilePaused);

  auto player = std::make_shared<ServerPlayer>(world, Vec3{0.5, 64.0, 0.5});
  world.addEntity(player);
  world.tick();
  B6_CHECK(world.emptyTime() == 1);
  B6_CHECK(tnt->fuse == fuseWhilePaused - 1);
}

void testPistonWorldBorderBlocking() {
  World world;
  fillFloor(world, -2, 6, 63, -2, 2);
  world.worldBorder().setCenter(0.0, 0.0);
  world.worldBorder().setSize(6.0); // bounds [-3, 3)

  // Piston at x=2 facing East tries to extend into x=3 (outside border!).
  const Pos pistonPos{2, 64, 0};
  const Pos stonePos{3, 64, 0};
  const Pos leverPos{2, 65, 0};
  world.setBlock(stonePos, Blocks::STONE.defaultState(), 3);
  world.setBlock(
      pistonPos, Blocks::PISTON.defaultState().with("facing", "east"), 3);
  world.setBlock(leverPos,
                 Blocks::LEVER.defaultState()
                     .with("face", "floor")
                     .with("facing", "north")
                     .with("powered", "true"),
                 3);
  for (int i = 0; i < 10; ++i)
    world.tick();
  B6_CHECK(world.getBlock(stonePos).is(Blocks::STONE));
  B6_CHECK(world.getBlock(Pos{4, 64, 0}).isAir());

  // Expand border so x=3 is inside [-5, 5): piston now pushes stone to x=4!
  world.worldBorder().setSize(10.0);
  world.setBlock(leverPos,
                 Blocks::LEVER.defaultState()
                     .with("face", "floor")
                     .with("facing", "north")
                     .with("powered", "false"),
                 3);
  world.tick();
  world.setBlock(leverPos,
                 Blocks::LEVER.defaultState()
                     .with("face", "floor")
                     .with("facing", "north")
                     .with("powered", "true"),
                 3);
  for (int i = 0; i < 10; ++i)
    world.tick();
  B6_CHECK(world.getBlock(Pos{4, 64, 0}).is(Blocks::STONE));
}

void testVaultCreativePlayerInclusion() {
  World world;
  fillFloor(world, 0, 12, 63, 0, 12);
  const Pos vaultPos{6, 64, 6};
  world.setBlock(vaultPos, Blocks::VAULT.defaultState(), 18);
  auto vault = world.getBlockEntity<VaultBlockEntity>(vaultPos);
  B6_CHECK(vault != nullptr);

  // Spectator must remain excluded.
  auto spec = std::make_shared<ServerPlayer>(world, Vec3{7.5, 64.0, 6.5}, "Spec");
  spec->creative = false;
  spec->spectator = true;
  world.addEntity(spec);
  const auto &desc = blockEntityTypeDesc(BlockEntityType::Vault);
  desc.tickServer(world, vaultPos, world.getBlock(vaultPos), *vault);
  B6_CHECK(vaultStateOf(world.getBlock(vaultPos)) == VaultState::Inactive);
  B6_CHECK(vault->sharedData.connectedPlayers.empty());

  // Creative player must be included and activate Vault!
  auto creative =
      std::make_shared<ServerPlayer>(world, Vec3{7.5, 64.0, 6.5}, "Crea");
  creative->creative = true;
  creative->spectator = false;
  world.addEntity(creative);
  vault->serverData.stateUpdatingResumesAt = 0;
  desc.tickServer(world, vaultPos, world.getBlock(vaultPos), *vault);
  B6_CHECK(vaultStateOf(world.getBlock(vaultPos)) == VaultState::Active);
  B6_CHECK(vault->sharedData.connectedPlayers.size() == 1);
  B6_CHECK(vault->sharedData.connectedPlayers[0] == creative->uuid);

  // Creative player unlocks vault without consuming key.
  ItemStack key = itemStack("minecraft:trial_key", 1);
  bool consume = false;
  BlockUseContext ctx;
  ctx.heldItem = &key;
  ctx.creative = true;
  ctx.sourceEntity = creative.get();
  ctx.consumeHeldItem = &consume;
  B6_CHECK(Blocks::VAULT.useItemOn(world, vaultPos, world.getBlock(vaultPos),
                                   ctx));
  B6_CHECK(!consume);
  B6_CHECK(vaultStateOf(world.getBlock(vaultPos)) == VaultState::Unlocking);
}

void testCreakingHeartResinTrailParticles() {
  World world;
  fillFloor(world, -4, 4, 63, -4, 4);
  const Pos heartPos{0, 65, 0};
  world.rawSetBlock(Pos{0, 64, 0}, Blocks::PALE_OAK_LOG.defaultState());
  world.rawSetBlock(Pos{0, 66, 0}, Blocks::PALE_OAK_LOG.defaultState());
  world.setBlock(heartPos,
                 Blocks::CREAKING_HEART.defaultState()
                     .with("axis", "y")
                     .with("natural", "true")
                     .with("creaking_heart_state", "awake"),
                 18);
  auto heart = creakingHeartEntityAt(world, heartPos);
  B6_CHECK(heart != nullptr);

  auto creaking = std::make_shared<Creaking>();
  creaking->setPos(2.5, 64.0, 2.5);
  creaking->setTransient(heartPos);
  world.addEntity(creaking);
  heart->creakingUuid = creaking->uuid;

  std::vector<ParticleBroadcast> trails;
  world.observers().particleObserver = [&](const ParticleBroadcast &p) {
    if (p.particleId == "minecraft:trail")
      trails.push_back(p);
  };

  tuff::storage_detail::creakingHeartHurt(world, heartPos, *heart);
  B6_CHECK(trails.size() == 20);
  for (const auto &p : trails) {
    B6_CHECK(std::holds_alternative<TrailParticlePayload>(p.payload));
    const auto &tp = std::get<TrailParticlePayload>(p.payload);
    B6_CHECK(tp.rgb == 6250335);
    B6_CHECK(tp.duration >= 10 && tp.duration < 50);
  }

  trails.clear();
  const auto &desc = blockEntityTypeDesc(BlockEntityType::CreakingHeart);
  desc.tickServer(world, heartPos, world.getBlock(heartPos), *heart);
  // emitter == 100 > 50 emits 1 towards (16545810) and 1 away (6250335).
  B6_CHECK(trails.size() == 2);
  B6_CHECK(std::get<TrailParticlePayload>(trails[0].payload).rgb == 16545810);
  B6_CHECK(std::get<TrailParticlePayload>(trails[1].payload).rgb == 6250335);
}

void testArmorStandInteractAt() {
  World world;
  world.loadChunk(0, 0);
  auto player = std::make_shared<ServerPlayer>(world, Vec3{0.5, 64.0, 0.5});
  player->creative = false;
  player->spectator = false;
  world.addEntity(player);

  auto stand = std::make_shared<ArmorStand>(world, Vec3{1.5, 64.0, 0.5});
  stand->setShowArms(true);
  world.addEntity(stand);

  // Equip armor into each slot via player held items.
  player->setItemSlot(EquipmentSlot::MainHand,
                      itemStack("minecraft:iron_boots", 1));
  B6_CHECK(stand->interactAt(world, *player, {0.0, 0.2, 0.0}, false));
  B6_CHECK(stand->getItemBySlot(EquipmentSlot::Feet).is(Items::IRON_BOOTS));
  B6_CHECK(player->getItemBySlot(EquipmentSlot::MainHand).empty());

  player->setItemSlot(EquipmentSlot::MainHand,
                      itemStack("minecraft:iron_leggings", 1));
  B6_CHECK(stand->interactAt(world, *player, {0.0, 0.6, 0.0}, false));
  B6_CHECK(stand->getItemBySlot(EquipmentSlot::Legs).is(Items::IRON_LEGGINGS));

  player->setItemSlot(EquipmentSlot::MainHand,
                      itemStack("minecraft:iron_chestplate", 1));
  B6_CHECK(stand->interactAt(world, *player, {0.0, 1.2, 0.0}, false));
  B6_CHECK(
      stand->getItemBySlot(EquipmentSlot::Chest).is(Items::IRON_CHESTPLATE));

  player->setItemSlot(EquipmentSlot::MainHand,
                      itemStack("minecraft:iron_helmet", 1));
  B6_CHECK(stand->interactAt(world, *player, {0.0, 1.7, 0.0}, false));
  B6_CHECK(stand->getItemBySlot(EquipmentSlot::Head).is(Items::IRON_HELMET));

  player->setItemSlot(EquipmentSlot::MainHand, itemStack("minecraft:shield", 1));
  B6_CHECK(stand->interactAt(world, *player, {0.0, 1.0, 0.0}, false));
  B6_CHECK(stand->getItemBySlot(EquipmentSlot::OffHand).is(Items::SHIELD));

  // Click height Y removes the corresponding slot when mainhand is empty.
  B6_CHECK(stand->interactAt(world, *player, {0.0, 0.25, 0.0}, false));
  B6_CHECK(player->getItemBySlot(EquipmentSlot::MainHand).is(Items::IRON_BOOTS));
  B6_CHECK(stand->getItemBySlot(EquipmentSlot::Feet).empty());
  player->setItemSlot(EquipmentSlot::MainHand, {});

  B6_CHECK(stand->interactAt(world, *player, {0.0, 0.6, 0.0}, false));
  B6_CHECK(
      player->getItemBySlot(EquipmentSlot::MainHand).is(Items::IRON_LEGGINGS));
  player->setItemSlot(EquipmentSlot::MainHand, {});

  B6_CHECK(stand->interactAt(world, *player, {0.0, 1.2, 0.0}, false));
  B6_CHECK(player->getItemBySlot(EquipmentSlot::MainHand)
               .is(Items::IRON_CHESTPLATE));
  player->setItemSlot(EquipmentSlot::MainHand, {});

  B6_CHECK(stand->interactAt(world, *player, {0.0, 1.7, 0.0}, false));
  B6_CHECK(
      player->getItemBySlot(EquipmentSlot::MainHand).is(Items::IRON_HELMET));
  player->setItemSlot(EquipmentSlot::MainHand, {});

  // Small scale halves Y threshold (0.85 / 0.5 = 1.7 -> HEAD!).
  stand->setSmall(true);
  stand->setItemSlot(EquipmentSlot::Head,
                     itemStack("minecraft:iron_helmet", 1));
  B6_CHECK(stand->interactAt(world, *player, {0.0, 0.85, 0.0}, false));
  B6_CHECK(
      player->getItemBySlot(EquipmentSlot::MainHand).is(Items::IRON_HELMET));
  player->setItemSlot(EquipmentSlot::MainHand, {});

  // DisabledSlots bit 4 blocks Head interactions.
  stand->disabledSlots = (1 << 4);
  player->setItemSlot(EquipmentSlot::MainHand,
                      itemStack("minecraft:iron_helmet", 1));
  stand->setShowArms(false); // MainHand fallback also blocked when !showArms.
  B6_CHECK(!stand->interactAt(world, *player, {0.0, 0.85, 0.0}, false));
  B6_CHECK(stand->getItemBySlot(EquipmentSlot::Head).empty());
}

void testItemFrameInteract() {
  World world;
  world.loadChunk(0, 0);
  world.rawSetBlock(Pos{0, 64, 0}, Blocks::STONE.defaultState());

  auto player = std::make_shared<ServerPlayer>(world, Vec3{0.5, 64.0, 1.5});
  player->creative = false;
  player->spectator = false;
  world.addEntity(player);

  auto frame = std::make_shared<ItemFrame>(Pos{0, 64, 1}, Direction::South);
  world.addEntity(frame);

  std::vector<GameEventId> events;
  world.observers().gameEventObserver =
      [&](GameEventId id, Vec3, const GameEventContext &) {
        events.push_back(id);
      };
  std::vector<std::string> sounds;
  world.observers().soundObserver = [&](const SoundBroadcast &s) {
    sounds.push_back(s.soundId);
  };

  // Empty hand on empty frame -> false (PASS).
  B6_CHECK(!frame->interact(world, *player, false));

  // Place item from offhand -> consumes 1, sets framed item, emits BlockChange + add_item sound.
  player->setItemSlot(EquipmentSlot::OffHand, itemStack("minecraft:diamond", 2));
  B6_CHECK(frame->interact(world, *player, true));
  B6_CHECK(frame->framedItem().is(Items::DIAMOND));
  B6_CHECK(frame->framedItem().count == 1);
  B6_CHECK(player->getItemBySlot(EquipmentSlot::OffHand).count == 1);
  B6_CHECK(frame->rotation() == 0);
  B6_CHECK(!events.empty() && events.back() == GameEventId::BlockChange);
  B6_CHECK(!sounds.empty() &&
           sounds.back() == "minecraft:entity.item_frame.add_item");

  // Interact again -> rotates (rotation + 1) % 8, plays rotate_item sound.
  for (int i = 1; i <= 8; ++i) {
    B6_CHECK(frame->interact(world, *player, false));
    B6_CHECK(frame->rotation() == (i % 8));
    B6_CHECK(sounds.back() == "minecraft:entity.item_frame.rotate_item");
  }

  // Fixed frame refuses interaction.
  frame->fixed = true;
  B6_CHECK(!frame->interact(world, *player, false));
  B6_CHECK(frame->rotation() == 0);
}

void testElderGuardianGameEvent10() {
  World world;
  world.loadChunk(0, 0);
  auto player =
      std::make_shared<ServerPlayer>(world, Vec3{0.5, 64.0, 0.5}, "Diver");
  player->creative = false;
  player->spectator = false;
  world.addEntity(player);

  auto elder = std::dynamic_pointer_cast<ElderGuardian>(
      createMob(world, "minecraft:elder_guardian"));
  B6_CHECK(elder != nullptr);
  elder->setPos(5.0, 64.0, 0.5);
  world.addEntity(elder);
  // Ensure (tickCount + id) % 1200 == 0 on customServerAiStep.
  elder->tickCount = 1200 - (elder->id % 1200);

  std::vector<std::tuple<std::uint8_t, float, bool>> weatherEvents;
  world.observers().weatherEventObserver =
      [&](std::uint8_t ev, float param, bool dimOnly) {
        weatherEvents.emplace_back(ev, param, dimOnly);
      };

  elder->customServerAiStep(world);
  B6_CHECK(player->hasEffect(MobEffectId::MiningFatigue));
  B6_CHECK(std::any_of(weatherEvents.begin(), weatherEvents.end(),
                       [](const auto &t) {
                         return std::get<0>(t) == 10 &&
                                std::get<1>(t) == 1.0f &&
                                std::get<2>(t) == true;
                       }));
}

void testAllowEnteringNetherUsingPortals() {
  World overworld(overworldDimensionType(), 1000000, "minecraft:overworld");
  World nether(netherDimensionType(), 1000000, "minecraft:the_nether");
  fillFloor(overworld, -4, 4, 63, -4, 4);
  fillFloor(nether, -4, 4, 63, -4, 4);
  overworld.setBlock(Pos{0, 64, 0}, Blocks::NETHER_PORTAL.defaultState(), 18);
  nether.setBlock(Pos{0, 64, 0}, Blocks::NETHER_PORTAL.defaultState(), 18);

  auto findWorld = [&](std::string_view id) -> World * {
    if (id == "minecraft:overworld")
      return &overworld;
    if (id == "minecraft:the_nether")
      return &nether;
    return nullptr;
  };
  auto findMgr = [](std::string_view) -> WorldChunkManager * {
    return nullptr;
  };

  auto pig = createEntityById(overworld, "minecraft:pig", {0.5, 64.0, 0.5});
  overworld.addEntity(pig);

  overworld.rules.allowEnteringNetherUsingPortals = false;
  auto blocked = computePortalTransition(overworld, *pig, Pos{0, 64, 0},
                                         PortalKind::NetherPortal, findWorld,
                                         WorldBorderBounds{}, findMgr);
  B6_CHECK(!blocked.has_value());
  B6_CHECK(!teleportEntityThroughPortal(overworld, pig, Pos{0, 64, 0},
                                        findWorld, findMgr,
                                        WorldBorderBounds{}, {},
                                        PortalKind::NetherPortal));

  overworld.rules.allowEnteringNetherUsingPortals = true;
  auto allowed = computePortalTransition(overworld, *pig, Pos{0, 64, 0},
                                         PortalKind::NetherPortal, findWorld,
                                         WorldBorderBounds{}, findMgr);
  B6_CHECK(allowed.has_value());
  B6_CHECK(allowed->targetDimensionId == "minecraft:the_nether");
}

void testProjectileGameRules() {
  // 1. projectilesCanBreakBlocks
  World world;
  world.loadChunk(0, 0);
  const Pos chorusPos{2, 65, 2};
  const Pos potPos{4, 65, 2};
  const Pos dripPos{6, 65, 2};
  const Pos tntPos{8, 65, 2};
  world.setBlock(chorusPos, Blocks::CHORUS_FLOWER.defaultState(), 3);
  world.setBlock(potPos, Blocks::DECORATED_POT.defaultState(), 3);
  world.setBlock(dripPos, Blocks::POINTED_DRIPSTONE.defaultState(), 3);
  world.setBlock(tntPos, Blocks::TNT.defaultState(), 3);

  auto shootBlock = [&](auto proj, double x) {
    proj->setPos(x, 65.5, 1.4);
    proj->setDeltaMovement(0.0, 0.0, 1.5);
    proj->tick(world);
  };

  world.rules.projectilesCanBreakBlocks = false;
  shootBlock(std::make_shared<Snowball>(), 2.5);
  shootBlock(std::make_shared<Snowball>(), 4.5);
  B6_CHECK(world.getBlock(chorusPos).is(Blocks::CHORUS_FLOWER));
  B6_CHECK(world.getBlock(potPos).is(Blocks::DECORATED_POT));

  shootBlock(std::make_shared<ThrownTrident>(), 6.5);
  B6_CHECK(world.getBlock(dripPos).is(Blocks::POINTED_DRIPSTONE));

  // Vanilla 26.1 TntBlock.onProjectileHit checks projectile.mayInteract(level, pos)
  // rather than projectilesCanBreakBlocks; a burning arrow with no player owner
  // (or permitted player) still ignites TNT.
  auto fireArrow1 = std::make_shared<Arrow>();
  fireArrow1->igniteForSeconds(5.0f);
  shootBlock(fireArrow1, 8.5);
  B6_CHECK(world.getBlock(tntPos).isAir());

  world.setBlock(tntPos, Blocks::TNT.defaultState(), 3);
  world.rules.projectilesCanBreakBlocks = true;
  shootBlock(std::make_shared<Snowball>(), 2.5);
  shootBlock(std::make_shared<Snowball>(), 4.5);
  shootBlock(std::make_shared<ThrownTrident>(), 6.5);
  auto fireArrow2 = std::make_shared<Arrow>();
  fireArrow2->igniteForSeconds(5.0f);
  shootBlock(fireArrow2, 8.5);
  B6_CHECK(world.getBlock(chorusPos).isAir());
  B6_CHECK(world.getBlock(potPos).isAir());
  B6_CHECK(world.getBlock(dripPos).isAir());
  B6_CHECK(world.getBlock(tntPos).isAir());

  // 2. enderPearlsVanishOnDeath
  auto owner =
      std::make_shared<ServerPlayer>(world, Vec3{0.5, 64.0, 0.5}, "PearlOwner");
  owner->creative = false;
  owner->spectator = false;
  world.addEntity(owner);

  auto pearl1 = std::make_shared<ThrownEnderpearl>();
  pearl1->setOwner(owner.get());
  pearl1->setPos(0.5, 80.0, 0.5);
  pearl1->setDeltaMovement(0.0, 0.1, 0.0);
  world.addEntity(pearl1);

  auto pearl2 = std::make_shared<ThrownEnderpearl>();
  pearl2->setOwner(owner.get());
  pearl2->setPos(0.5, 80.0, 0.5);
  pearl2->setDeltaMovement(0.0, 0.1, 0.0);
  world.addEntity(pearl2);

  owner->kill(world);
  B6_CHECK(!owner->isAlive());

  int renewals = 0;
  world.observers().enderPearlTicketObserver = [&](int, int) -> std::int64_t {
    ++renewals;
    return 40;
  };
  world.rules.enderPearlsVanishOnDeath = false;
  pearl1->tick(world);
  B6_CHECK(renewals == 1);
  B6_CHECK(!pearl1->isRemoved());

  world.rules.enderPearlsVanishOnDeath = true;
  pearl2->tick(world);
  B6_CHECK(pearl2->isRemoved());
  B6_CHECK(renewals == 1);
}

void testSpectatorsGenerateChunks() {
  World world;
  auto store = std::make_shared<EmptyMemoryChunkStore>();
  WorldChunkManager wcm(world, store, 3, 4);

  world.rules.spectatorsGenerateChunks = false;
  const auto ignoredAdd = wcm.addPlayer(10, {0, 0}, /*spectator=*/true);
  B6_CHECK(!ignoredAdd.stateChanged);
  B6_CHECK(wcm.ticketSources().players().empty());

  // Enabling the gamerule and moving the spectator restores tickets.
  world.rules.spectatorsGenerateChunks = true;
  const auto enabledMove = wcm.movePlayer(10, {1, 0}, /*spectator=*/true);
  B6_CHECK(enabledMove.stateChanged);
  B6_CHECK(wcm.ticketSources().players().size() == 1);

  // Disabling the gamerule again drops the spectator's tickets.
  world.rules.spectatorsGenerateChunks = false;
  const auto disabledSet = wcm.setPlayer(10, true, {1, 0}, /*spectator=*/true);
  B6_CHECK(disabledSet.stateChanged);
  B6_CHECK(wcm.ticketSources().players().empty());
  (void)wcm.close();
}

void testWorldBorderScoreboardBossBarAndLeashObservers() {
  World world;
  world.loadChunk(0, 0);

  // WorldBorder observer
  int borderCallbacks = 0;
  double lastBorderSize = 0.0;
  world.observers().worldBorderObserver = [&](const WorldBorder &wb) {
    ++borderCallbacks;
    lastBorderSize = wb.size();
  };
  world.worldBorder().setCenter(10.0, -10.0);
  world.worldBorder().setSize(128.0);
  world.worldBorder().lerpSizeBetween(128.0, 64.0, 20, 0);
  world.worldBorder().setDamagePerBlock(0.5);
  world.worldBorder().setWarningBlocks(12);
  world.worldBorder().setWarningTime(150);
  B6_CHECK(borderCallbacks == 6);
  B6_CHECK(std::abs(lastBorderSize - 128.0) < 1.0e-6);

  // Scoreboard observer (attached on World::tick)
  std::vector<std::pair<std::string, std::string>> sbEvents;
  world.observers().scoreboardObserver = [&](std::string_view kind,
                                             std::string_view name) {
    sbEvents.emplace_back(std::string(kind), std::string(name));
  };
  world.tick();
  B6_CHECK(world.scoreboard().addObjective("pts", "dummy", "Points") != nullptr);
  world.scoreboard().setDisplaySlot(DisplaySlot::Sidebar, "pts");
  B6_CHECK(world.scoreboard().setScore("Alice", "pts", 42) != nullptr);
  B6_CHECK(world.scoreboard().resetScore("Alice", "pts"));
  B6_CHECK(world.scoreboard().addPlayerTeam("red") != nullptr);
  B6_CHECK(world.scoreboard().addPlayerToTeam("Alice", "red"));
  B6_CHECK(world.scoreboard().removePlayerFromTeam("Alice", "red"));
  B6_CHECK(world.scoreboard().removePlayerTeam("red"));
  B6_CHECK(world.scoreboard().removeObjective("pts"));
  B6_CHECK(sbEvents.size() == 9);

  // BossBarManager observer
  std::vector<std::pair<std::string, std::uint8_t>> barEvents;
  world.observers().bossBarObserver = [&](const CustomBossBar &bar,
                                          std::uint8_t op) {
    barEvents.emplace_back(bar.id, op);
  };
  auto &bars = BossBarManager::forWorld(world);
  CustomBossBar *bar =
      bars.create("custom:test", nbt::Tag::makeString("Test"), "Test");
  B6_CHECK(bar != nullptr);
  bar->value = 50;
  B6_CHECK(std::fabs(bar->progress() - 0.5f) < 1e-6f);
  // F2-R4: CustomBossEvent progress edge cases (max == 0 and max < 0).
  bar->value = 1;
  bar->max = 0;
  B6_CHECK(bar->progress() == 1.0f);
  bar->value = 0;
  bar->max = 0;
  B6_CHECK(bar->progress() == 0.0f);
  bar->value = -1;
  bar->max = 0;
  B6_CHECK(bar->progress() == 0.0f);
  bar->value = -3;
  bar->max = -6;
  B6_CHECK(std::fabs(bar->progress() - 0.5f) < 1e-6f);
  bar->value = 50;
  bar->max = 100;
  bars.notifyUpdated("custom:test", BossBarManager::kOpSyncPlayers);
  bars.notifyUpdated("custom:test", 2);
  B6_CHECK(bars.remove("custom:test"));
  B6_CHECK(barEvents.size() == 3);
  B6_CHECK(barEvents[0].second == BossBarManager::kOpSyncPlayers);
  B6_CHECK(barEvents[1].second == 2);
  B6_CHECK(barEvents[2].second == 1);
  BossBarManager::clearWorld(world);

  // EntityLeashObserver
  std::vector<std::pair<int, int>> leashEvents;
  world.observers().entityLeashObserver = [&](int leasheeId, int holderId) {
    leashEvents.emplace_back(leasheeId, holderId);
  };
  auto pig = createEntityById(world, "minecraft:pig", {0.5, 64.0, 0.5});
  auto holder = std::make_shared<ServerPlayer>(world, Vec3{2.5, 64.0, 0.5});
  world.addEntity(pig);
  world.addEntity(holder);
  world.tick(); // binds onLeashChanged wrapper to entityLeashObserver
  pig->setLeashedTo(*holder, true);
  pig->dropLeash(world, true, false);
  B6_CHECK(leashEvents.size() == 2);
  B6_CHECK(leashEvents[0].first == pig->id && leashEvents[0].second == holder->id);
  B6_CHECK(leashEvents[1].first == pig->id && leashEvents[1].second == 0);
}

} // namespace

int main() {
  testDragonTicketAndBossBarObservers();
  testEmptyDimensionPauseAndReset();
  testPistonWorldBorderBlocking();
  testVaultCreativePlayerInclusion();
  testCreakingHeartResinTrailParticles();
  testArmorStandInteractAt();
  testItemFrameInteract();
  testElderGuardianGameEvent10();
  testAllowEnteringNetherUsingPortals();
  testProjectileGameRules();
  testSpectatorsGenerateChunks();
  testWorldBorderScoreboardBossBarAndLeashObservers();
  std::cout << "batch6_world_gameplay tests passed\n";
  return 0;
}
