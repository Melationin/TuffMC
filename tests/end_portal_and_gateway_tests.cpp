#include "tuff/world/entity/entity.hpp"
#include "tuff/world/level/portal.hpp"
#include "tuff/world/level/world_observers.hpp"

#include "tuff/core/nbt.hpp"
#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/entity/mob/villager.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectiles.hpp"
#include "tuff/world/level/server_worlds.hpp"
#include "tuff/world/level/tickets.hpp"
#include "tuff/world/level/world_chunk_manager.hpp"
#include "tuff/world/level/world_observers.hpp"
#include "tuff/world/levelgen/chunk_generator.hpp"

#include <cassert>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

using namespace tuff;

namespace {

void buildFloor(World &w, int minX, int maxX, int y, int minZ, int maxZ,
                const BlockState &state) {
  for (int x = minX; x <= maxX; ++x)
    for (int z = minZ; z <= maxZ; ++z)
      w.setBlock({x, y, z}, state, 2);
}

void buildObsidianFrame(World &w, Pos bottomLeftInterior, PortalAxis axis,
                        int interiorWidth, int interiorHeight) {
  const Direction dir =
      axis == PortalAxis::X ? Direction::West : Direction::South;
  const BlockState obs = Blocks::OBSIDIAN.defaultState();
  auto stepDir = [](Pos p, Direction d, int k) -> Pos {
    switch (d) {
    case Direction::East:
      return {p.x + k, p.y, p.z};
    case Direction::West:
      return {p.x - k, p.y, p.z};
    case Direction::North:
      return {p.x, p.y, p.z - k};
    case Direction::South:
      return {p.x, p.y, p.z + k};
    case Direction::Up:
      return {p.x, p.y + k, p.z};
    case Direction::Down:
      return {p.x, p.y - k, p.z};
    }
    return p;
  };
  for (int i = -1; i <= interiorWidth; ++i) {
    w.setBlock(
        stepDir({bottomLeftInterior.x, bottomLeftInterior.y - 1, bottomLeftInterior.z},
                dir, i),
        obs, 3);
    w.setBlock(stepDir({bottomLeftInterior.x,
                        bottomLeftInterior.y + interiorHeight,
                        bottomLeftInterior.z},
                       dir, i),
               obs, 3);
  }
  for (int h = 0; h < interiorHeight; ++h) {
    w.setBlock(
        stepDir({bottomLeftInterior.x, bottomLeftInterior.y + h, bottomLeftInterior.z},
                dir, -1),
        obs, 3);
    w.setBlock(stepDir({bottomLeftInterior.x, bottomLeftInterior.y + h,
                        bottomLeftInterior.z},
                       dir, interiorWidth),
               obs, 3);
  }
}

struct TempDir {
  std::filesystem::path path;
  explicit TempDir(const char *tag) {
    const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
    path = std::filesystem::temp_directory_path() /
           (std::string("redstone-end-portal-") + tag + "-" +
            std::to_string(now));
    std::filesystem::remove_all(path);
    std::filesystem::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
};

class EmptyEndTestGenerator final : public worldgen::ChunkGenerator {
public:
  int minY() const noexcept override { return 0; }
  int height() const noexcept override { return 256; }
  int chunkMinY() const noexcept override { return 0; }
  int chunkHeight() const noexcept override { return 256; }
  int seaLevel() const noexcept override { return 0; }

  void fillFromNoise(worldgen::WorldGenRegion &, worldgen::ProtoChunk &,
                     std::int64_t) override {}
};

class FlatNetherTestGenerator final : public worldgen::ChunkGenerator {
public:
  int minY() const noexcept override { return 0; }
  int height() const noexcept override { return 256; }
  int chunkMinY() const noexcept override { return 0; }
  int chunkHeight() const noexcept override { return 256; }
  int seaLevel() const noexcept override { return 32; }

  void fillFromNoise(worldgen::WorldGenRegion &, worldgen::ProtoChunk &chunk,
                     std::int64_t) override {
    const BlockState netherrack = Blocks::NETHERRACK.defaultState();
    const int baseX = chunk.pos().x * 16;
    const int baseZ = chunk.pos().z * 16;
    for (int lx = 0; lx < 16; ++lx) {
      for (int lz = 0; lz < 16; ++lz) {
        chunk.setBlockState(baseX + lx, 69, baseZ + lz, netherrack);
      }
    }
  }
};

ServerWorldSet makeOverworldAndEndWorlds() {
  ServerWorldSet worlds;
  auto owLevel = std::make_unique<DimensionLevel>();
  owLevel->stem = {"minecraft:overworld", "minecraft:overworld",
                   overworldDimensionType()};
  owLevel->world = std::make_unique<World>();
  owLevel->world->setDimension(owLevel->stem.type, owLevel->stem.id);
  owLevel->world->loadChunk(0, 0);

  auto endLevel = std::make_unique<DimensionLevel>();
  endLevel->stem = {"minecraft:the_end", "minecraft:the_end",
                    endDimensionType()};
  endLevel->world = std::make_unique<World>(0, 256);
  endLevel->world->setDimension(endLevel->stem.type, endLevel->stem.id);
  endLevel->world->loadChunk(0, 0);
  endLevel->world->loadChunk(6, 0);
  endLevel->world->loadChunk(6, -1);

  worlds.levels().push_back(std::move(owLevel));
  worlds.levels().push_back(std::move(endLevel));
  return worlds;
}

void testProjectileDimensionLookup() {
  auto worlds = makeOverworldAndEndWorlds();
  worlds.bindClockReaders();
  auto &ow = *worlds.levels()[0]->world;
  auto &end = *worlds.levels()[1]->world;
  auto player = std::make_shared<ServerPlayer>(ow, Vec3{2, 70, 2}, "Pearl");
  player->creative = false;
  player->spectator = false;
  ow.addEntity(player);
  player->setDeltaMovement(0.25, 0.1, -0.5);
  auto pearl = std::make_shared<ThrownEnderpearl>();
  pearl->setOwnerUuid(player->uuid);
  pearl->setPos(5, 80, 5);
  pearl->setOldPosAndRot();
  end.addEntity(pearl);
  assert(pearl->getOwner(end) == player.get());
  assert(pearl->getOwner(end) == player.get());
  const auto hp = player->health();
  pearl->hitTargetOrDeflectSelf(end, BlockHitResult{});
  assert(pearl->isRemoved());
  assert(!ow.hasEntityUuid(player->uuid) && end.hasEntityUuid(player->uuid));
  assert(player->lastWorldPtr() == &end && player->position.y == 80);
  assert(player->deltaMovement.x == 0.25 && player->deltaMovement.z == -0.5);
  assert(player->health() == hp - 5);

  // A UUID-only pearl has no cached reference to the removed player.
  auto orphan = std::make_shared<ThrownEnderpearl>();
  orphan->setOwnerUuid(player->uuid);
  orphan->setPos(4, 90, 4);
  ow.addEntity(orphan);
  player->discard();
  ow.rules.enderPearlsVanishOnDeath = false;
  end.rules.enderPearlsVanishOnDeath = true;
  bool connected = false;
  ow.observers().findConnectedPlayer = [&](const auto &uuid) {
    return connected && uuid == player->uuid ? player : nullptr;
  };
  orphan->tick(ow);
  assert(!orphan->isRemoved());
  connected = true;
  assert(!orphan->getOwner(ow));
  player->wonGame = true;
  orphan->tick(ow);
  assert(!orphan->isRemoved());
  player->wonGame = false;
  orphan->tick(ow);
  assert(orphan->isRemoved());
}

void testTypedPortalProcessSwitchingAndInstantTransition() {
  ServerWorldSet worlds = makeOverworldAndEndWorlds();
  World &ow = *worlds.levels()[0]->world;
  World &endW = *worlds.levels()[1]->world;

  buildFloor(ow, 2, 10, 69, 2, 10, Blocks::STONE.defaultState());
  ow.setBlock({5, 70, 5}, Blocks::END_PORTAL.defaultState(), 3);

  // Survival player has 80-tick delay in NetherPortal, but 0-tick instant transition in EndPortal!
  auto player = std::make_shared<ServerPlayer>(ow, Vec3{2.5, 70.0, 2.5}, "Surv");
  player->creative = false;
  ow.addEntity(player);
  assert(player->portalTransitionTime(ow) == 80);

  // Start accumulating NetherPortal time, then switch to EndPortal -> resets portalTime and transfers immediately!
  player->setAsInsidePortal({3, 70, 3}, PortalKind::NetherPortal);
  assert(player->portalProcess().kind == PortalKind::NetherPortal);
  player->applyClientMovement(ow, {5.5, 70.0, 5.5}, 15.0f, -20.0f, true);
  assert(player->portalProcess().active);
  assert(player->portalProcess().kind == PortalKind::EndPortal);
  assert(player->portalProcess().portalTime == 0);

  worlds.tick();
  assert(ow.entities.empty());
  assert(endW.entities.size() == 1);
  assert(endW.entities[0] == player);
  assert(std::abs(player->position.x - 100.5) < 1e-6);
  assert(std::abs(player->position.y - 49.0) < 1e-6);
  assert(std::abs(player->position.z - 0.5) < 1e-6);
  assert(std::abs(player->yaw - 90.0f) < 1e-4f);
  assert(std::abs(player->pitch - (-20.0f)) < 1e-4f);
  assert(player->portalCooldown == 10);
  assert(!player->portalProcess().active);

  // Passenger cannot use END_PORTAL independently; vehicle brings passenger through.
  ow.loadChunk(0, 0);
  auto cart = std::make_shared<Minecart>(ow, Vec3{5.5, 70.5, 5.5});
  auto villager = std::make_shared<Villager>();
  villager->setNoAi(true);
  villager->setPos(5.5, 70.5, 5.5);
  ow.addEntity(cart);
  ow.addEntity(villager);
  assert(villager->startRiding(*cart, true));
  assert(!villager->canUsePortal(false));

  worlds.tick(); // cart enters END_PORTAL
  assert(!villager->portalProcess().active);
  assert(cart->portalProcess().active);
  assert(cart->portalProcess().kind == PortalKind::EndPortal);
  worlds.tick(); // cart + villager transfer together to End
  assert(ow.entities.empty());
  assert(endW.entities.size() == 3);
  assert(villager->isPassenger());
  assert(villager->getVehicle().get() == cart.get());
  assert(std::abs(cart->position.x - 100.5) < 1e-6);
  assert(std::abs(cart->position.y - 50.0) < 1e-6);
  assert(std::abs(cart->position.z - 0.5) < 1e-6);
}

void testFallingBlockEndTransferBeforeLanding() {
  auto worlds = makeOverworldAndEndWorlds();
  World &ow = *worlds.levels()[0]->world;
  World &end = *worlds.levels()[1]->world;
  // Tick the End first so we can inspect the fresh copy before its first tick.
  std::swap(worlds.levels()[0], worlds.levels()[1]);
  ow.setBlock({6, 69, 5}, Blocks::STONE.defaultState(), 2);
  ow.setBlock({5, 70, 5}, Blocks::END_PORTAL.defaultState(), 2);
  // The edge of the bounding box intersects the portal during the fall,
  // while the centre lands on the adjacent solid support.
  auto sand = std::make_shared<FallingBlockEntity>(
      ow, Vec3{6.1, 71.0, 5.5}, Blocks::RED_SAND.defaultState());
  sand->deltaMovement = {0, -1.1, 0};
  sand->time = 12;
  sand->setHurtsEntities(1.5f, 17);
  sand->blockData = nbt::Tag::makeCompound();
  sand->commandTags.insert("portal_test");
  ow.addEntity(sand);
  worlds.tick();

  assert(sand->isRemoved() && sand->forceTickAfterTeleportToDuplicate);
  assert(ow.getBlock({6, 70, 5}).is(Blocks::RED_SAND));
  assert(!ow.hasPendingPortalTransfer(sand->id));
  assert(end.getBlock({100, 48, 0}).is(Blocks::OBSIDIAN));
  std::shared_ptr<FallingBlockEntity> copy;
  for (const auto &e : end.entities) {
    if (auto b = std::dynamic_pointer_cast<FallingBlockEntity>(e)) {
      assert(!copy);
      copy = b;
    }
  }
  assert(copy && copy != sand && !copy->isRemoved());
  assert(copy->uuid == sand->uuid && copy->time == 13);
  assert(copy->blockState.is(Blocks::RED_SAND));
  assert(copy->hurtEntities && copy->fallDamageMax == 17);
  assert(copy->blockData && copy->commandTags.contains("portal_test"));
  assert(copy->portalCooldown == sand->portalCooldown && copy->portalCooldown > 0);
  assert(copy->portalProcess().kind == PortalKind::EndPortal);
  assert(copy->portalProcess().active && !copy->forceTickAfterTeleportToDuplicate);
  assert(copy->position.x == 100.5 && copy->position.y == 50.0);
  sand->time = 99;
  assert(copy->time == 13);
}

void testFallingBlockPortalControls() {
  {
    auto worlds = makeOverworldAndEndWorlds();
    World &ow = *worlds.levels()[0]->world;
    World &end = *worlds.levels()[1]->world;
    ow.setWorldSpawn({3, 64, 3});
    ow.setBlock({3, 63, 3}, Blocks::STONE.defaultState(), 2);
    end.setBlock({6, 69, 5}, Blocks::STONE.defaultState(), 2);
    end.setBlock({5, 70, 5}, Blocks::END_PORTAL.defaultState(), 2);
    auto gravel = std::make_shared<FallingBlockEntity>(
        end, Vec3{6.1, 71.0, 5.5}, Blocks::GRAVEL.defaultState());
    gravel->deltaMovement = {0, -1.1, 0};
    end.addEntity(gravel);
    worlds.tick();
    assert(gravel->isRemoved() && gravel->forceTickAfterTeleportToDuplicate);
    assert(end.getBlock({6, 70, 5}).is(Blocks::GRAVEL));
    assert(ow.entities.size() == 1);
    auto copy = std::dynamic_pointer_cast<FallingBlockEntity>(ow.entities.front());
    assert(copy && copy != gravel && copy->uuid == gravel->uuid);
    assert(copy->blockState.is(Blocks::GRAVEL) && copy->time == 1);
  }
  {
    auto worlds = makeOverworldAndEndWorlds();
    World &end = *worlds.levels()[1]->world;
    const Pos entry{5, 75, 5};
    end.setBlock(entry, Blocks::END_GATEWAY.defaultState(), 3);
    auto gateway = end.getBlockEntity<EndGatewayBlockEntity>(entry);
    assert(gateway);
    gateway->setExitPosition({9, 70, 9}, /*exact=*/true);
    auto sand = std::make_shared<FallingBlockEntity>(
        end, Vec3{5.5, 75.5, 5.5}, Blocks::SAND.defaultState());
    end.addEntity(sand);
    worlds.tick();
    assert(!sand->isRemoved() && !sand->forceTickAfterTeleportToDuplicate);
    assert(sand->position.x == 9.5 && sand->position.y == 70.0);
    assert(sand->time == 1 && gateway->isCoolingDown());
  }
  {
    auto worlds = makeOverworldAndEndWorlds();
    World &ow = *worlds.levels()[0]->world;
    World &end = *worlds.levels()[1]->world;
    ow.setBlock({5, 70, 5}, Blocks::END_PORTAL.defaultState(), 2);
    auto sand = std::make_shared<FallingBlockEntity>(
        ow, Vec3{5.5, 70.6, 5.5}, Blocks::SAND.defaultState());
    ow.addEntity(sand);
    worlds.tick();
    // Normal order: the destination gets a tick in this same server tick.
    assert(sand->isRemoved() && ow.entities.empty());
    assert(end.entities.size() == 1);
    auto copy = std::dynamic_pointer_cast<FallingBlockEntity>(end.entities.front());
    assert(copy && copy->time == 2 && copy->position.y < 50.0);
  }
  {
    auto worlds = makeOverworldAndEndWorlds();
    worlds.levels().pop_back(); // destination unavailable
    World &ow = *worlds.levels()[0]->world;
    ow.setBlock({6, 69, 5}, Blocks::STONE.defaultState(), 2);
    ow.setBlock({5, 70, 5}, Blocks::END_PORTAL.defaultState(), 2);
    auto sand = std::make_shared<FallingBlockEntity>(
        ow, Vec3{6.1, 71.0, 5.5}, Blocks::SAND.defaultState());
    sand->deltaMovement = {0, -1.1, 0};
    ow.addEntity(sand);
    worlds.tick();
    assert(sand->portalCooldown > 0 && !sand->forceTickAfterTeleportToDuplicate);
    assert(ow.getBlock({6, 70, 5}).is(Blocks::SAND));
  }
  {
    auto worlds = makeOverworldAndEndWorlds();
    World &ow = *worlds.levels()[0]->world;
    auto &dest = *worlds.levels()[1];
    dest.stem = {"minecraft:the_nether", "minecraft:the_nether",
                 netherDimensionType()};
    World &nether = *dest.world;
    nether.setDimension(dest.stem.type, dest.stem.id);
    std::swap(worlds.levels()[0], worlds.levels()[1]);
    for (World *w : {&ow, &nether}) {
      buildObsidianFrame(*w, {8, 70, 8}, PortalAxis::X, 2, 3);
      w->setBlock({8, 70, 8}, Blocks::FIRE.defaultState(), 3);
      assert(w->getBlock({7, 70, 8}).is(Blocks::NETHER_PORTAL));
    }
    auto sand = std::make_shared<FallingBlockEntity>(
        ow, Vec3{7.5, 71.5, 8.5}, Blocks::SAND.defaultState());
    sand->deltaMovement = {0, -0.25, 0};
    ow.addEntity(sand);
    worlds.tick();
    assert(sand->isRemoved() && !sand->forceTickAfterTeleportToDuplicate);
    assert(nether.entities.size() == 1);
    auto copy = std::dynamic_pointer_cast<FallingBlockEntity>(nether.entities.front());
    assert(copy && copy != sand && copy->time == 1);
    // Destination sees post-gravity velocity before source air drag.
    assert(std::abs(copy->deltaMovement.y + 0.29) < 1e-7);
    assert(std::abs(sand->deltaMovement.y + 0.29 * 0.98) < 1e-7);
  }
}

void testEndPortalPlatformGenerationAndDropBlocks() {
  ServerWorldSet worlds = makeOverworldAndEndWorlds();
  World &ow = *worlds.levels()[0]->world;
  World &endW = *worlds.levels()[1]->world;

  // Pre-fill End destination around (100, 49, 0) with stone blocks to verify
  // EndPlatformFeature breaks/drops existing blocks and clears 3 air layers!
  for (int dx = -2; dx <= 2; ++dx) {
    for (int dz = -2; dz <= 2; ++dz) {
      for (int y = 48; y <= 51; ++y) {
        endW.setBlock({100 + dx, y, dz}, Blocks::STONE.defaultState(), 2);
      }
    }
  }

  buildFloor(ow, 3, 7, 69, 3, 7, Blocks::STONE.defaultState());
  ow.setBlock({5, 70, 5}, Blocks::END_PORTAL.defaultState(), 3);

  auto mob = std::make_shared<Villager>();
  mob->setNoAi(true);
  mob->setPos(5.5, 70.4, 5.5);
  mob->yaw = 10.0f;
  mob->pitch = 5.0f;
  ow.addEntity(mob);

  worlds.tick(); // mob enters END_PORTAL
  worlds.tick(); // mob teleports to End

  assert(ow.entities.empty());
  assert(!endW.entities.empty());
  assert(std::abs(mob->position.x - 100.5) < 1e-6);
  assert(std::abs(mob->position.y - 50.0) < 1e-6);
  assert(std::abs(mob->position.z - 0.5) < 1e-6);
  assert(std::abs(mob->yaw - 90.0f) < 1e-4f);
  assert(std::abs(mob->pitch - 5.0f) < 1e-4f);

  // Verify 5x5 obsidian at y=48 and 3 air layers at y=49, 50, 51, plus dropped items.
  for (int dx = -2; dx <= 2; ++dx) {
    for (int dz = -2; dz <= 2; ++dz) {
      assert(endW.getBlock({100 + dx, 48, dz}).is(Blocks::OBSIDIAN));
      for (int y = 49; y <= 51; ++y) {
        assert(endW.getBlock({100 + dx, y, dz}).isAir());
      }
    }
  }
  bool sawCobblestoneDrop = false;
  for (const auto &e : endW.entities) {
    if (e && e->isItemEntity()) {
      const auto *itemEnt = static_cast<const ItemEntity *>(e.get());
      if (itemEnt->item.id() == "minecraft:cobblestone")
        sawCobblestoneDrop = true;
    }
  }
  assert(sawCobblestoneDrop);
}

void testEndPortalColdEndChunkLoaderAndCustomDimension() {
  TempDir tmp("end-cold-custom");
  const std::filesystem::path endRegionDir =
      tmp.path / "dimensions" / "minecraft" / "the_end" / "region";
  std::filesystem::create_directories(endRegionDir);

  ServerWorldSet worlds;
  auto customLevel = std::make_unique<DimensionLevel>();
  DimensionTypeSpec aetherType = overworldDimensionType();
  aetherType.id = "custom:aether";
  aetherType.coordinateScale = 2.0;
  customLevel->stem = {"custom:aether", "custom:aether", aetherType};
  customLevel->world = std::make_unique<World>();
  customLevel->world->setDimension(aetherType, "custom:aether");
  customLevel->world->loadChunk(0, 0);

  auto endLevel = std::make_unique<DimensionLevel>();
  endLevel->stem = {"minecraft:the_end", "minecraft:the_end",
                    endDimensionType()};
  endLevel->world = std::make_unique<World>(0, 256);
  endLevel->world->setDimension(endLevel->stem.type, endLevel->stem.id);
  auto endGen = std::make_shared<EmptyEndTestGenerator>();
  endLevel->generator = endGen;
  endLevel->chunkManager = std::make_unique<WorldChunkManager>(
      *endLevel->world, endRegionDir, 3, 10, EntityChunkDataProbe{},
      std::shared_ptr<RawEntityStore>{}, endGen);
  endLevel->chunkManager->setGenerationThreads(2);

  World &aether = *customLevel->world;
  World &endW = *endLevel->world;
  assert(endW.chunkMap().worldChunkCount() == 0);

  aether.setBlock({5, 70, 5}, Blocks::END_PORTAL.defaultState(), 3);
  auto player =
      std::make_shared<ServerPlayer>(aether, Vec3{5.5, 70.4, 5.5}, "AetherP");
  aether.addEntity(player);

  worlds.levels().push_back(std::move(customLevel));
  worlds.levels().push_back(std::move(endLevel));

  player->applyClientMovement(aether, {5.5, 70.4, 5.5}, 0.0f, 0.0f, true);
  worlds.tick();

  assert(aether.entities.empty());
  assert(endW.entities.size() == 1);
  assert(endW.entities[0] == player);
  assert(endW.isChunkLoaded(6, 0));
  assert(endW.isChunkLoaded(6, -1));
  assert(endW.getBlock({100, 48, 0}).is(Blocks::OBSIDIAN));
  assert(std::abs(player->position.x - 100.5) < 1e-6);
  assert(std::abs(player->position.y - 49.0) < 1e-6);
  assert(std::abs(player->position.z - 0.5) < 1e-6);

  const ChunkShutdownResult shutdown = worlds.levels()[1]->chunkManager->close();
  assert(shutdown.complete);
}

void testEndPortalExitingEndToRespawnAndWorldSpawn() {
  // 1. ServerPlayer with valid bed respawn -> returns to bed stand-up pos, sets wonGame & seenCredits.
  {
    ServerWorldSet worlds = makeOverworldAndEndWorlds();
    World &ow = *worlds.levels()[0]->world;
    World &endW = *worlds.levels()[1]->world;

    buildFloor(ow, 0, 15, 63, 0, 15, Blocks::STONE.defaultState());
    ow.setWorldSpawn({3, 64, 3});
    ow.setBlock({10, 64, 10},
                Blocks::RED_BED.defaultState()
                    .with("facing", "north")
                    .with("part", "head"),
                3);
    ow.setBlock({10, 64, 11},
                Blocks::RED_BED.defaultState()
                    .with("facing", "north")
                    .with("part", "foot"),
                3);

    endW.setBlock({0, 64, 0}, Blocks::END_PORTAL.defaultState(), 3);
    auto player =
        std::make_shared<ServerPlayer>(endW, Vec3{0.5, 64.4, 0.5}, "Winner");
    player->respawnPos = Pos{10, 64, 10};
    player->respawnDimensionId = "minecraft:overworld";
    player->respawnYaw = 0.0f;
    assert(!player->seenCredits);
    assert(!player->wonGame);

    bool handlerSawCredits = false;
    worlds.setPlayerPortalTransferHandler(
        [&](const PlayerPortalTransferRequest &req) -> bool {
          handlerSawCredits = req.transition.showEndCredits;
          return false; // fall back to offline transfer in World
        });
    endW.addEntity(player);

    player->applyClientMovement(endW, {0.5, 64.4, 0.5}, 0.0f, 0.0f, true);
    worlds.tick();

    assert(handlerSawCredits);
    assert(player->wonGame);
    assert(player->seenCredits);
    assert(endW.entities.empty());
    assert(ow.entities.size() == 1);
    assert(std::abs(player->position.y - 64.0) < 1e-6);
    assert(std::abs(player->position.x - 10.5) <= 2.0);
    assert(std::abs(player->position.z - 10.5) <= 2.0);

    // Second End->Overworld exit has showEndCredits == false because seenCredits is true!
    player->portalCooldown = 0;
    assert(ow.detachEntityForDimensionTransfer(player));
    player->setPos(0.5, 64.4, 0.5);
    endW.addEntity(player);
    handlerSawCredits = true;
    player->applyClientMovement(endW, {0.5, 64.4, 0.5}, 0.0f, 0.0f, true);
    worlds.tick();
    assert(!handlerSawCredits);
    assert(ow.entities.size() == 1);
  }

  // 2. ServerPlayer with valid RespawnAnchor in Nether (does NOT consume charges!).
  {
    ServerWorldSet worlds = makeOverworldAndEndWorlds();
    auto netherLevel = std::make_unique<DimensionLevel>();
    netherLevel->stem = {"minecraft:the_nether", "minecraft:the_nether",
                         netherDimensionType()};
    netherLevel->world = std::make_unique<World>(0, 256);
    netherLevel->world->setDimension(netherLevel->stem.type, netherLevel->stem.id);
    netherLevel->world->loadChunk(0, 0);
    World &nether = *netherLevel->world;
    World &endW = *worlds.levels()[1]->world;
    worlds.levels().push_back(std::move(netherLevel));

    buildFloor(nether, 4, 8, 69, 4, 8, Blocks::NETHERRACK.defaultState());
    nether.setBlock(
        {6, 70, 6},
        Blocks::RESPAWN_ANCHOR.defaultState().with("charges", "2"), 3);

    endW.setBlock({0, 64, 0}, Blocks::END_PORTAL.defaultState(), 3);
    auto player =
        std::make_shared<ServerPlayer>(endW, Vec3{0.5, 64.4, 0.5}, "AnchorP");
    player->respawnPos = Pos{6, 70, 6};
    player->respawnDimensionId = "minecraft:the_nether";
    endW.addEntity(player);

    player->applyClientMovement(endW, {0.5, 64.4, 0.5}, 0.0f, 0.0f, true);
    worlds.tick();
    assert(endW.entities.empty());
    assert(nether.entities.size() == 1);
    assert(propertyValue(nether.getBlock({6, 70, 6}), PropertyKind::Charges, 0) ==
           2);
    assert(std::abs(player->position.x - 6.5) <= 2.0);
    assert(std::abs(player->position.z - 6.5) <= 2.0);
  }

  // 3. ServerPlayer without respawn block + non-player Villager -> Overworld worldSpawn.
  {
    ServerWorldSet worlds = makeOverworldAndEndWorlds();
    World &ow = *worlds.levels()[0]->world;
    World &endW = *worlds.levels()[1]->world;

    buildFloor(ow, 5, 9, 64, 5, 9, Blocks::STONE.defaultState());
    ow.setWorldSpawn({7, 65, 7});
    endW.setBlock({1, 64, 1}, Blocks::END_PORTAL.defaultState(), 3);

    auto player =
        std::make_shared<ServerPlayer>(endW, Vec3{1.5, 64.4, 1.5}, "NoBed");
    player->respawnPos = Pos{12, 65, 12}; // missing bed!
    endW.addEntity(player);

    auto mob = std::make_shared<Villager>();
    mob->setNoAi(true);
    mob->setPos(1.5, 64.4, 1.5);
    endW.addEntity(mob);

    player->applyClientMovement(endW, {1.5, 64.4, 1.5}, 0.0f, 0.0f, true);
    worlds.tick(); // player teleports immediately, mob enters portal
    worlds.tick(); // mob teleports
    assert(endW.entities.empty());
    assert(ow.entities.size() == 2);
    assert(std::abs(player->position.x - 7.5) < 1e-6);
    assert(std::abs(player->position.y - 65.0) < 1e-6);
    assert(std::abs(player->position.z - 7.5) < 1e-6);
    assert(std::abs(mob->position.x - 7.5) < 1e-6);
    assert(std::abs(mob->position.y - 65.0) < 1e-6);
    assert(std::abs(mob->position.z - 7.5) < 1e-6);
  }
}

void testEndGatewayNbtAndCooldownAndTeleports() {
  // 1. EndGatewayBlockEntity NBT round-trip (Age, exit_portal, ExactTeleport).
  {
    EndGatewayBlockEntity gw(Pos{12, 75, -8}, Blocks::END_GATEWAY.defaultState());
    gw.age = 420;
    gw.setExitPosition(Pos{200, 70, 300}, true);
    const nbt::Tag saved = saveBlockEntityWithId(gw);
    assert(saved.get("Age") && saved.get("Age")->asNumber() == 420);
    assert(saved.get("exit_portal") &&
           saved.get("exit_portal")->isIntArray() &&
           saved.get("exit_portal")->asInts() ==
               (std::vector<std::int32_t>{200, 70, 300}));
    assert(saved.get("ExactTeleport") && saved.get("ExactTeleport")->asNumber() == 1);

    auto loaded = blockEntityCast<EndGatewayBlockEntity>(
        loadBlockEntityFromNbt(saved, Blocks::END_GATEWAY.defaultState()));
    assert(loaded != nullptr);
    assert(loaded->age == 420);
    assert(loaded->exitPortal == (Pos{200, 70, 300}));
    assert(loaded->exactTeleport);
  }

  // 2. ExactTeleport + cooldown=40 + BlockEvent(1, 0) + ThrownEnderpearl + ServerPlayer handler!
  {
    ServerWorldSet worlds = makeOverworldAndEndWorlds();
    World &endW = *worlds.levels()[1]->world;
    for (int cx = 12; cx <= 13; ++cx)
      for (int cz = 18; cz <= 19; ++cz)
        endW.loadChunk(cx, cz);

    std::vector<BlockEvent> observedEvents;
    endW.observers().blockEventObserver = [&](const BlockEvent &ev) {
      observedEvents.push_back(ev);
    };

    const Pos gwPos{5, 75, 5};
    endW.setBlock(Pos{5, 74, 5}, Blocks::BEDROCK.defaultState(), 3);
    endW.setBlock(gwPos, Blocks::END_GATEWAY.defaultState(), 3);
    auto gw = endGatewayEntityAt(endW, gwPos);
    assert(gw != nullptr);
    gw->setExitPosition(Pos{200, 70, 300}, /*exact=*/true);

    bool sameDimHandlerCalled = false;
    worlds.setPlayerPortalTransferHandler(
        [&](const PlayerPortalTransferRequest &req) -> bool {
          sameDimHandlerCalled = (&req.sourceWorld == &req.targetWorld);
          req.playerEntity->setPos(req.transition.position);
          req.playerEntity->deltaMovement = req.transition.deltaMovement;
          return true;
        });

    auto player =
        std::make_shared<ServerPlayer>(endW, Vec3{5.5, 75.4, 5.5}, "GwPlayer");
    player->yaw = 42.0f;
    player->pitch = -11.0f;
    endW.addEntity(player);
    const int initialPlayerId = player->id;

    // Player enters gateway -> triggers cooldown=40 & BlockEvent(1,0) & teleports on tick 1.
    player->applyClientMovement(endW, {5.5, 75.4, 5.5}, 42.0f, -11.0f, true);
    assert(gw->isCoolingDown());
    assert(gw->teleportCooldown == 40);

    // Second entity entering on same tick is blocked by gw->isCoolingDown()!
    auto blockedMob = std::make_shared<Villager>();
    blockedMob->setNoAi(true);
    blockedMob->setPos(5.5, 75.4, 5.5);
    endW.addEntity(blockedMob);

    worlds.tick();
    assert(sameDimHandlerCalled);
    assert(player->id == initialPlayerId); // same-dimension did NOT re-allocate id!
    assert(std::abs(player->position.x - 200.5) < 1e-6);
    assert(std::abs(player->position.y - 70.0) < 1e-6);
    assert(std::abs(player->position.z - 300.5) < 1e-6);
    assert(player->portalCooldown == 10);
    assert(!observedEvents.empty());
    assert(observedEvents.back().pos == gwPos);
    assert(observedEvents.back().type == 1);
    assert(observedEvents.back().data == 0);
    // runEvents set teleportCooldown=40 before tickGenericBlockEntities decremented it to 39!
    assert(gw->teleportCooldown == 39);
    assert(gw->age == 1);

    // Blocked mob stays at gateway while gateway is cooling down.
    assert(std::abs(blockedMob->position.x - 5.5) < 1e-6);
    for (int t = 0; t < 38; ++t) {
      worlds.tick();
      assert(std::abs(blockedMob->position.x - 5.5) < 1e-6);
    }
    assert(gw->teleportCooldown == 1);
    worlds.tick(); // cooldown reaches 0
    assert(!gw->isCoolingDown());

    // Next tick: blockedMob enters gateway; tick after: teleports to (200.5, 70, 300.5)!
    worlds.tick();
    assert(gw->isCoolingDown());
    worlds.tick();
    assert(std::abs(blockedMob->position.x - 200.5) < 1e-6);
    assert(std::abs(blockedMob->position.y - 70.0) < 1e-6);
    assert(std::abs(blockedMob->position.z - 300.5) < 1e-6);
    assert(blockedMob->portalCooldown == 300);

    // Wait out cooldown, then fire a ThrownEnderpearl through the gateway!
    for (int t = 0; t < 40; ++t)
      worlds.tick();
    assert(!gw->isCoolingDown());

    auto pearl = std::make_shared<ThrownEnderpearl>();
    pearl->setPos(5.5, 75.5, 5.5);
    pearl->oldPosition = pearl->position;
    pearl->deltaMovement = Vec3{0.0, 0.0, 0.0};
    pearl->yaw = 77.0f;
    pearl->pitch = 15.0f;
    endW.addEntity(pearl);
    const int pearlId = pearl->id;

    // Matches ThrowableProjectile.java:61-62: applyEffectsFromBlocks runs before
    // super.tick() (handlePortal), so the pearl enters the gateway and teleports
    // to exact exit with yaw=0, pitch=0, zero vel on the very same tick.
    worlds.tick();
    assert(gw->isCoolingDown());
    assert(pearl->id == pearlId);
    assert(std::abs(pearl->position.x - 200.5) < 1e-6);
    assert(std::abs(pearl->position.z - 300.5) < 1e-6);
    assert(std::abs(pearl->yaw - 0.0f) < 1e-4f);
    assert(std::abs(pearl->pitch - 0.0f) < 1e-4f);
  }

  // 3. Non-exact teleport searches 5-block radius for highest safe non-bedrock block.
  {
    World endW(0, 256);
    endW.setDimension(endDimensionType(), "minecraft:the_end");
    endW.loadChunk(0, 0);
    endW.loadChunk(12, 18);
    endW.loadChunk(12, 19);
    endW.loadChunk(13, 18);
    endW.loadChunk(13, 19);

    const Pos gwPos{5, 75, 5};
    endW.setBlock(gwPos, Blocks::END_GATEWAY.defaultState(), 3);
    auto gw = endGatewayEntityAt(endW, gwPos);
    assert(gw != nullptr);
    gw->setExitPosition(Pos{200, 70, 300}, /*exact=*/false);

    // Bedrock at (200, 80, 300) must be ignored; highest non-bedrock at (203, 74, 298) wins!
    endW.setBlock({200, 80, 300}, Blocks::BEDROCK.defaultState(), 2);
    endW.setBlock({201, 71, 300}, Blocks::END_STONE.defaultState(), 2);
    endW.setBlock({203, 74, 298}, Blocks::END_STONE.defaultState(), 2);

    auto mob = std::make_shared<Villager>();
    mob->setNoAi(true);
    mob->setPos(5.5, 75.4, 5.5);
    endW.addEntity(mob);

    auto findWorld = [&](std::string_view id) -> World * {
      return id == "minecraft:the_end" ? &endW : nullptr;
    };
    assert(teleportEntityThroughPortal(endW, mob, gwPos, findWorld, {}, {}, {},
                                       PortalKind::EndGateway));
    assert(std::abs(mob->position.x - 203.5) < 1e-6);
    assert(std::abs(mob->position.y - 75.0) < 1e-6);
    assert(std::abs(mob->position.z - 298.5) < 1e-6);
  }

  // 4. Auto exit-portal discovery in minecraft:the_end with WorldChunkManager!
  {
    TempDir tmp("gw-auto-exit");
    const std::filesystem::path endRegionDir =
        tmp.path / "dimensions" / "minecraft" / "the_end" / "region";
    std::filesystem::create_directories(endRegionDir);

    World endW(0, 256);
    endW.setDimension(endDimensionType(), "minecraft:the_end");
    auto endGen = std::make_shared<EmptyEndTestGenerator>();
    WorldChunkManager endMgr(endW, endRegionDir, 3, 10, EntityChunkDataProbe{},
                             std::shared_ptr<RawEntityStore>{}, endGen);
    endMgr.setGenerationThreads(2);
    const std::array<ChunkTicketPos, 1> originChunk{{{0, 0}}};
    endMgr.ensureChunksLoadedSync(originChunk, /*allowGenerate=*/true);
    assert(endW.isChunkLoaded(0, 0));

    const Pos gwPos{10, 75, 0};
    endW.setBlock(gwPos, Blocks::END_GATEWAY.defaultState(), 3);
    auto gw = endGatewayEntityAt(endW, gwPos);
    assert(gw != nullptr);
    assert(!gw->exitPortal.has_value());

    auto mob = std::make_shared<Villager>();
    mob->setNoAi(true);
    mob->setPos(10.5, 75.4, 0.5);
    endW.addEntity(mob);

    auto findWorld = [&](std::string_view id) -> World * {
      return id == "minecraft:the_end" ? &endW : nullptr;
    };
    auto findMgr = [&](std::string_view id) -> WorldChunkManager * {
      return id == "minecraft:the_end" ? &endMgr : nullptr;
    };
    assert(teleportEntityThroughPortal(endW, mob, gwPos, findWorld, findMgr,
                                       {}, {}, PortalKind::EndGateway));
    // Gateway bound exitPortal at ~ (1024, surface + 10, 0) and placed return gateway linking to gwPos!
    assert(gw->exitPortal.has_value());
    assert(std::abs(gw->exitPortal->x - 1024) <= 256);
    assert(endW.getBlock(*gw->exitPortal).is(Blocks::END_GATEWAY));
    auto returnGw = endGatewayEntityAt(endW, *gw->exitPortal);
    assert(returnGw != nullptr);
    assert(returnGw->exitPortal == gwPos);
    assert(std::abs(mob->position.x - static_cast<double>(gw->exitPortal->x) - 0.5) <= 6.0);

    const ChunkShutdownResult shutdown = endMgr.close();
    assert(shutdown.complete);
  }

  // 5. S3D-P2-6: Gateway at (0, *, 0) preserves the zero direction vector per
  // Vec3.normalize() (Vec3.java:84-86) instead of substituting (+1, 0, 0).
  {
    World endW(0, 256);
    endW.setDimension(endDimensionType(), "minecraft:the_end");
    for (int cx = -1; cx <= 1; ++cx)
      for (int cz = -1; cz <= 1; ++cz)
        endW.loadChunk(cx, cz);
    for (int cx = 63; cx <= 65; ++cx)
      for (int cz = -1; cz <= 1; ++cz)
        endW.loadChunk(cx, cz);

    // Place valid end stone in chunk (0, 0) AND at x=1024 so the old (+1,0,0)
    // fallback would have resolved to (1024, 70, 0).
    endW.setBlock({4, 60, 4}, Blocks::END_STONE.defaultState(), 2);
    endW.setBlock({1024, 60, 0}, Blocks::END_STONE.defaultState(), 2);

    const Pos gwPos{0, 75, 0};
    endW.setBlock(gwPos, Blocks::END_GATEWAY.defaultState(), 3);
    auto gw = endGatewayEntityAt(endW, gwPos);
    assert(gw != nullptr);
    assert(!gw->exitPortal.has_value());

    auto mob = std::make_shared<Villager>();
    mob->setNoAi(true);
    mob->setPos(0.5, 75.4, 0.5);
    endW.addEntity(mob);

    auto findWorld = [&](std::string_view id) -> World * {
      return id == "minecraft:the_end" ? &endW : nullptr;
    };
    assert(teleportEntityThroughPortal(endW, mob, gwPos, findWorld, {}, {}, {},
                                       PortalKind::EndGateway));
    assert(gw->exitPortal.has_value());
    assert(*gw->exitPortal == (Pos{4, 70, 4}));
    assert(endW.getBlock({4, 70, 4}).is(Blocks::END_GATEWAY));
    assert(endW.getBlock({1024, 70, 0}).isAir());
    auto returnGw = endGatewayEntityAt(endW, *gw->exitPortal);
    assert(returnGw != nullptr);
    assert(returnGw->exitPortal == gwPos);
  }
}

void testCustomDimensionNetherPortalScaling() {
  TempDir tmp("custom-dim-nether");
  const std::filesystem::path netherRegionDir =
      tmp.path / "dimensions" / "minecraft" / "the_nether" / "region";
  std::filesystem::create_directories(netherRegionDir);

  ServerWorldSet worlds;
  auto customLevel = std::make_unique<DimensionLevel>();
  DimensionTypeSpec aetherType = overworldDimensionType();
  aetherType.id = "custom:aether";
  aetherType.coordinateScale = 2.0;
  customLevel->stem = {"custom:aether", "custom:aether", aetherType};
  customLevel->world = std::make_unique<World>();
  customLevel->world->setDimension(aetherType, "custom:aether");
  customLevel->world->loadChunk(5, 10);

  auto netherLevel = std::make_unique<DimensionLevel>();
  netherLevel->stem = {"minecraft:the_nether", "minecraft:the_nether",
                       netherDimensionType()};
  netherLevel->world = std::make_unique<World>(0, 256);
  netherLevel->world->setDimension(netherLevel->stem.type, netherLevel->stem.id);
  auto flatGen = std::make_shared<FlatNetherTestGenerator>();
  netherLevel->generator = flatGen;
  netherLevel->chunkManager = std::make_unique<WorldChunkManager>(
      *netherLevel->world, netherRegionDir, 3, 10, EntityChunkDataProbe{},
      std::shared_ptr<RawEntityStore>{}, flatGen);
  netherLevel->chunkManager->setGenerationThreads(2);

  World &aether = *customLevel->world;
  World &nether = *netherLevel->world;
  // BaseFireBlock.inPortalDimension remains false for custom dimensions; NetherPortalBlock still teleports!
  assert(!isInPortalDimension(aether));

  buildFloor(aether, 78, 84, 69, 158, 162, Blocks::OBSIDIAN.defaultState());
  buildObsidianFrame(aether, {81, 70, 160}, PortalAxis::X, 2, 3);
  const BlockState portalX =
      Blocks::NETHER_PORTAL.defaultState().with("axis", "x");
  for (int dx = 0; dx < 2; ++dx)
    for (int dy = 0; dy < 3; ++dy)
      aether.setBlock({81 - dx, 70 + dy, 160}, portalX, 18);

  auto item = std::make_shared<ItemEntity>(
      aether, Vec3{80.5, 70.1, 160.5}, itemStack("minecraft:emerald", 2), Vec3{});
  aether.addEntity(item);

  worlds.levels().push_back(std::move(customLevel));
  worlds.levels().push_back(std::move(netherLevel));

  worlds.tick(); // item enters portal
  worlds.tick(); // transfers to Nether at 2.0 / 8.0 = 0.25x -> (20, 70, 40)!

  assert(aether.entities.empty());
  assert(nether.entities.size() == 1);
  assert(nether.entities[0] == item);
  assert(std::abs(item->position.x - 20.0) <= 18.0);
  assert(std::abs(item->position.z - 40.0) <= 18.0);
  assert(nether.pois().countInRange({20, 70, 40}, 20,
                                    poiTypeMask(PoiTypeId::NetherPortal),
                                    PoiOccupancy::Any) == 6);

  const ChunkShutdownResult shutdown = worlds.levels()[1]->chunkManager->close();
  assert(shutdown.complete);
}

void testEndPortalVelocityRotationAndExitSemantics() {
  // 26.1 EndPortalBlock.java:89-110 + Relative.java:23 + PositionMoveRotation.java:40-63:
  // Entering the End uses relatives = Relative.union(Relative.DELTA, Set.of(Relative.X_ROT))
  // where Relative.DELTA = {DELTA_X, DELTA_Y, DELTA_Z, ROTATE_DELTA}, yRot = 90° (WEST), xRot = 0°.
  ServerWorldSet worlds = makeOverworldAndEndWorlds();
  World &ow = *worlds.levels()[0]->world;
  World &endW = *worlds.levels()[1]->world;
  buildFloor(ow, 0, 10, 63, 0, 10, Blocks::STONE.defaultState());
  ow.setWorldSpawn({5, 64, 5});

  auto findWorld = [&](std::string_view id) -> World * {
    if (id == "minecraft:overworld")
      return &ow;
    if (id == "minecraft:the_end")
      return &endW;
    return nullptr;
  };

  // 1. Facing South (yaw=0) moving South (+Z): turning West (yaw=90) rotates
  // velocity by diffYRot = -90° so forward momentum now points West (-X).
  {
    auto mob = std::make_shared<Villager>();
    mob->setNoAi(true);
    mob->setPos(5.5, 64.0, 5.5);
    mob->yaw = 0.0f;
    mob->pitch = 15.0f;
    mob->deltaMovement = Vec3{0.0, 0.25, 1.0};
    ow.addEntity(mob);

    const auto transition = computeEndPortalTransition(
        ow, *mob, Pos{5, 64, 5}, findWorld);
    assert(transition.has_value());
    assert(transition->absoluteYaw == 90.0f);
    assert(!transition->absolutePitch.has_value());
    assert(std::abs(transition->deltaMovement.x - (-1.0)) < 1e-6);
    assert(std::abs(transition->deltaMovement.y - 0.25) < 1e-6);
    assert(std::abs(transition->deltaMovement.z - 0.0) < 1e-6);

    assert(teleportEntityThroughPortal(ow, mob, Pos{5, 64, 5}, findWorld, {},
                                       {}, {}, PortalKind::EndPortal));
    assert(std::abs(mob->yaw - 90.0f) < 1e-4f);
    assert(std::abs(mob->pitch - 15.0f) < 1e-4f);
    assert(std::abs(mob->deltaMovement.x - (-1.0)) < 1e-6);
    assert(std::abs(mob->deltaMovement.y - 0.25) < 1e-6);
    assert(std::abs(mob->deltaMovement.z - 0.0) < 1e-6);
  }

  // 2. Already facing West (yaw=90): diffYRot=0 -> velocity unchanged.
  {
    auto mob = std::make_shared<Villager>();
    mob->setNoAi(true);
    mob->setPos(5.5, 64.0, 5.5);
    mob->yaw = 90.0f;
    mob->pitch = -10.0f;
    mob->deltaMovement = Vec3{0.3, -0.2, 0.7};

    const auto transition = computeEndPortalTransition(
        ow, *mob, Pos{5, 64, 5}, findWorld);
    assert(transition.has_value());
    assert(std::abs(transition->deltaMovement.x - 0.3) < 1e-6);
    assert(std::abs(transition->deltaMovement.y - (-0.2)) < 1e-6);
    assert(std::abs(transition->deltaMovement.z - 0.7) < 1e-6);
  }

  // 3. Unclamped pitch (120°) rotates deltaMovement by diffXRot = +30° around X.
  {
    auto mob = std::make_shared<Villager>();
    mob->setNoAi(true);
    mob->setPos(5.5, 64.0, 5.5);
    mob->yaw = 90.0f;
    mob->pitch = 120.0f;
    mob->deltaMovement = Vec3{0.0, 1.0, 0.0};

    const auto transition = computeEndPortalTransition(
        ow, *mob, Pos{5, 64, 5}, findWorld);
    assert(transition.has_value());
    const double expectedCos = std::cos(30.0 * 3.14159265358979323846 / 180.0);
    const double expectedSin = std::sin(30.0 * 3.14159265358979323846 / 180.0);
    assert(std::abs(transition->deltaMovement.x - 0.0) < 1e-5);
    assert(std::abs(transition->deltaMovement.y - expectedCos) < 1e-5);
    assert(std::abs(transition->deltaMovement.z - (-expectedSin)) < 1e-5);
  }

  // 4. Exiting End: non-player preserves velocity & rotation; player zeroes velocity.
  {
    auto mob = std::make_shared<Villager>();
    mob->setNoAi(true);
    mob->setPos(0.5, 64.0, 0.5);
    mob->yaw = 35.0f;
    mob->pitch = -20.0f;
    mob->deltaMovement = Vec3{0.4, -0.1, -0.6};
    const auto mobExit = computeEndPortalTransition(
        endW, *mob, Pos{0, 64, 0}, findWorld);
    assert(mobExit.has_value());
    assert(!mobExit->absoluteYaw.has_value());
    assert(!mobExit->absolutePitch.has_value());
    assert(std::abs(mobExit->deltaMovement.x - 0.4) < 1e-6);
    assert(std::abs(mobExit->deltaMovement.y - (-0.1)) < 1e-6);
    assert(std::abs(mobExit->deltaMovement.z - (-0.6)) < 1e-6);

    auto player = std::make_shared<ServerPlayer>(endW, Vec3{0.5, 64.0, 0.5}, "ExitVel");
    player->deltaMovement = Vec3{0.4, -0.1, -0.6};
    const auto playerExit = computeEndPortalTransition(
        endW, *player, Pos{0, 64, 0}, findWorld);
    assert(playerExit.has_value());
    assert(std::abs(playerExit->deltaMovement.x) < 1e-6);
    assert(std::abs(playerExit->deltaMovement.y) < 1e-6);
    assert(std::abs(playerExit->deltaMovement.z) < 1e-6);
  }
}

} // namespace

int main() {
  testProjectileDimensionLookup();
  testTypedPortalProcessSwitchingAndInstantTransition();
  testFallingBlockEndTransferBeforeLanding();
  testFallingBlockPortalControls();
  testEndPortalPlatformGenerationAndDropBlocks();
  testEndPortalColdEndChunkLoaderAndCustomDimension();
  testEndPortalExitingEndToRespawnAndWorldSpawn();
  testEndPortalVelocityRotationAndExitSemantics();
  testEndGatewayNbtAndCooldownAndTeleports();
  testCustomDimensionNetherPortalScaling();
  std::cout << "All end_portal_and_gateway tests passed.\n";
  return 0;
}
