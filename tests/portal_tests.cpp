#include "tuff/world/entity/entity.hpp"
#include "tuff/world/level/portal.hpp"

#include "tuff/core/nbt.hpp"
#include "tuff/world/entity/mob/villager.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/level/poi.hpp"
#include "tuff/world/chunk/region.hpp"
#include "tuff/world/level/server_worlds.hpp"
#include "tuff/core/shapes.hpp"
#include "tuff/world/level/tickets.hpp"
#include "tuff/world/level/world_chunk_manager.hpp"
#include "tuff/world/levelgen/chunk_generator.hpp"

#include <cassert>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <thread>

using namespace tuff;

namespace {

void buildObsidianFrame(World &w, Pos bottomLeftInterior, PortalAxis axis,
                        int interiorWidth, int interiorHeight,
                        bool includeCorners = true) {
  const Direction dir =
      axis == PortalAxis::X ? Direction::West : Direction::South;
  const Direction back = opposite(dir);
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
  (void)back;

  const BlockState obs = Blocks::OBSIDIAN.defaultState();
  const int wStart = includeCorners ? -1 : 0;
  const int wEnd = includeCorners ? interiorWidth : (interiorWidth - 1);
  for (int i = wStart; i <= wEnd; ++i) {
    w.setBlock(stepDir({bottomLeftInterior.x, bottomLeftInterior.y - 1,
                        bottomLeftInterior.z},
                       dir, i),
               obs, 3);
    w.setBlock(stepDir({bottomLeftInterior.x,
                        bottomLeftInterior.y + interiorHeight,
                        bottomLeftInterior.z},
                       dir, i),
               obs, 3);
  }
  for (int h = 0; h < interiorHeight; ++h) {
    w.setBlock(stepDir({bottomLeftInterior.x, bottomLeftInterior.y + h,
                        bottomLeftInterior.z},
                       dir, -1),
               obs, 3);
    w.setBlock(stepDir({bottomLeftInterior.x, bottomLeftInterior.y + h,
                        bottomLeftInterior.z},
                       dir, interiorWidth),
               obs, 3);
  }
}

void buildFloor(World &w, int minX, int maxX, int y, int minZ, int maxZ,
                const BlockState &state) {
  for (int x = minX; x <= maxX; ++x)
    for (int z = minZ; z <= maxZ; ++z)
      w.setBlock({x, y, z}, state, 2);
}

void testBlockPropertiesAndShapes() {
  assert(Blocks::NETHER_PORTAL.supported());
  assert(Blocks::FIRE.supported());
  assert(Blocks::SOUL_FIRE.supported());

  const BlockState portalX =
      Blocks::NETHER_PORTAL.defaultState().with("axis", "x");
  const BlockState portalZ =
      Blocks::NETHER_PORTAL.defaultState().with("axis", "z");
  assert(collisionShape(portalX).empty());
  assert(collisionShape(portalZ).empty());
  assert(!outlineShape(portalX).empty());
  assert(!outlineShape(portalZ).empty());
  assert(collisionShape(Blocks::FIRE.defaultState()).empty());
  assert(!outlineShape(Blocks::FIRE.defaultState()).empty());
  assert(collisionShape(Blocks::SOUL_FIRE.defaultState()).empty());
  assert(!outlineShape(Blocks::SOUL_FIRE.defaultState()).empty());
}

void testPortalShapeBoundsAndIgnition() {
  // 1. Minimal 2x3 portal without corners on X axis and Z axis.
  {
    World w;
    w.loadChunk(0, 0);
    w.loadChunk(-1, 0);
    buildObsidianFrame(w, {5, 65, 5}, PortalAxis::X, 2, 3, false);

    // Fire inside frame creates NETHER_PORTAL across all 2x3 cells.
    assert(w.setBlock({5, 65, 5}, Blocks::FIRE.defaultState(), 3));
    for (int dx = 0; dx < 2; ++dx) {
      for (int dy = 0; dy < 3; ++dy) {
        const Pos p{5 - dx, 65 + dy, 5};
        assert(w.getBlock(p).is(Blocks::NETHER_PORTAL));
        assert(w.getBlock(p).get("axis") == "x");
        assert(w.pois().getType({p.x, p.y, p.z}) == PoiTypeId::NetherPortal);
      }
    }

    // Placing/breaking a block on the wrong (perpendicular Z) side must NOT break portal.
    assert(w.setBlock({5, 66, 6}, Blocks::STONE.defaultState(), 3));
    assert(w.setBlock({5, 66, 6}, Blocks::AIR.defaultState(), 3));
    assert(w.getBlock({5, 65, 5}).is(Blocks::NETHER_PORTAL));

    // Breaking a single obsidian top frame block collapses all 6 portal blocks.
    assert(w.setBlock({4, 68, 5}, Blocks::AIR.defaultState(), 3));
    for (int dx = 0; dx < 2; ++dx) {
      for (int dy = 0; dy < 3; ++dy) {
        const Pos p{5 - dx, 65 + dy, 5};
        assert(w.getBlock(p).isAir());
        assert(w.pois().getType({p.x, p.y, p.z}) == PoiTypeId::None);
      }
    }
  }

  // 2. Z-axis portal ignited by Soul Fire + interior break cascade.
  {
    World w(0, 256);
    w.setDimension(netherDimensionType(), "minecraft:the_nether");
    w.loadChunk(0, 0);
    buildObsidianFrame(w, {4, 70, 4}, PortalAxis::Z, 3, 4, true);

    assert(w.setBlock({4, 70, 5}, Blocks::SOUL_FIRE.defaultState(), 3));
    for (int dz = 0; dz < 3; ++dz) {
      for (int dy = 0; dy < 4; ++dy) {
        const Pos p{4, 70 + dy, 4 + dz};
        assert(w.getBlock(p).is(Blocks::NETHER_PORTAL));
        assert(w.getBlock(p).get("axis") == "z");
      }
    }

    // Breaking one interior portal block collapses the whole sheet.
    assert(w.setBlock({4, 71, 5}, Blocks::AIR.defaultState(), 3));
    for (int dz = 0; dz < 3; ++dz) {
      for (int dy = 0; dy < 4; ++dy) {
        assert(w.getBlock({4, 70 + dy, 4 + dz}).isAir());
      }
    }
  }

  // 3. Undersize (1x3, 2x2) and oversize (22x3) frames must be rejected.
  {
    World w;
    for (int cx = -2; cx <= 2; ++cx)
      w.loadChunk(cx, 0);

    // 1x3 too narrow
    buildObsidianFrame(w, {2, 65, 2}, PortalAxis::X, 1, 3, true);
    assert(!PortalShape::findEmptyPortalShape(w, {2, 65, 2}, PortalAxis::X)
                .has_value());

    // 2x2 too short
    buildObsidianFrame(w, {8, 65, 2}, PortalAxis::X, 2, 2, true);
    assert(!PortalShape::findEmptyPortalShape(w, {8, 65, 2}, PortalAxis::X)
                .has_value());

    // 22x3 too wide (> 21)
    buildObsidianFrame(w, {25, 65, 10}, PortalAxis::X, 22, 3, true);
    assert(!PortalShape::findEmptyPortalShape(w, {25, 65, 10}, PortalAxis::X)
                .has_value());

    // 21x21 max valid portal
    buildObsidianFrame(w, {25, 65, 14}, PortalAxis::X, 21, 21, true);
    auto maxShape =
        PortalShape::findEmptyPortalShape(w, {25, 65, 14}, PortalAxis::X);
    assert(maxShape.has_value());
    assert(maxShape->width() == 21 && maxShape->height() == 21);
  }

  // 4. Fire inside obsidian frame in minecraft:the_end must NOT light a portal.
  {
    World endWorld(0, 256);
    endWorld.setDimension(endDimensionType(), "minecraft:the_end");
    endWorld.loadChunk(0, 0);
    buildObsidianFrame(endWorld, {5, 65, 5}, PortalAxis::X, 2, 3, true);
    assert(endWorld.setBlock({5, 65, 5}, Blocks::FIRE.defaultState(), 3));
    assert(endWorld.getBlock({5, 65, 5}).is(Blocks::FIRE));
    assert(!endWorld.getBlock({4, 65, 5}).is(Blocks::NETHER_PORTAL));
  }
}

void testPortalForcerSearchAndCreation() {
  // 1. Closest portal selection: horizontal distSqr ASC, then lowest Y ASC,
  // plus Nether (16) vs Overworld (128) search radius & border filtering.
  {
    World w(0, 256);
    w.setDimension(netherDimensionType(), "minecraft:the_nether");
    for (int cx = 0; cx <= 2; ++cx)
      w.loadChunk(cx, 0);

    // Build two portals at same X/Z column with equal distance squared (9) from y=75:
    // upper portal blocks y=78..80 (dy=+3) vs lower portal blocks y=70..72 (dy=-3).
    // Vanilla ties break by lowest Y -> {10, 72, 5}.
    buildObsidianFrame(w, {10, 78, 5}, PortalAxis::X, 2, 3, true);
    w.setBlock({10, 78, 5}, Blocks::FIRE.defaultState(), 3);
    buildObsidianFrame(w, {10, 70, 5}, PortalAxis::X, 2, 3, true);
    w.setBlock({10, 70, 5}, Blocks::FIRE.defaultState(), 3);

    // Also build a farther portal at (5, 75, 5) for radius tests.
    buildObsidianFrame(w, {5, 75, 5}, PortalAxis::X, 2, 3, true);
    w.setBlock({5, 75, 5}, Blocks::FIRE.defaultState(), 3);

    PortalForcer forcer(w);
    auto closest = forcer.findClosestPortalPosition({10, 75, 5}, true);
    assert(closest.has_value());
    assert(*closest == (Pos{10, 72, 5}));

    // Radius 16 misses portal > 16 blocks away, while Overworld radius 128 finds it.
    auto outOfNetherRadius = forcer.findClosestPortalPosition({30, 75, 5}, true);
    assert(!outOfNetherRadius.has_value());
    auto inOverworldRadius = forcer.findClosestPortalPosition({30, 75, 5}, false);
    assert(inOverworldRadius.has_value());
  }

  // 2. PortalForcer::createPortal prefers full -1/+1 clearance over partial,
  // and falls back to Y=70 obsidian platform when terrain is empty loaded chunks.
  {
    World w;
    for (int cx = -1; cx <= 1; ++cx)
      for (int cz = -1; cz <= 1; ++cz)
        w.loadChunk(cx, cz);

    // Loaded air chunks with no ground -> fallback obsidian platform at Y=70.
    PortalForcer forcer(w);
    auto created = forcer.createPortal({2, 40, 2}, PortalAxis::X);
    assert(created.has_value());
    assert(created->axis1Size == 2 && created->axis2Size == 3);
    assert(created->minCorner.y == 70);
    for (int dx = 0; dx < 2; ++dx)
      for (int dy = 0; dy < 3; ++dy)
        assert(w.getBlock({created->minCorner.x + dx, 70 + dy, created->minCorner.z})
                   .is(Blocks::NETHER_PORTAL));
  }
}

void testUngeneratedDestinationAbortsWithoutPortalOrTeleport() {
  // Case A: Target dimension is completely missing.
  {
    World ow;
    ow.setDimension(overworldDimensionType(), "minecraft:overworld");
    ow.loadChunk(0, 0);
    buildObsidianFrame(ow, {5, 65, 5}, PortalAxis::X, 2, 3, true);
    assert(ow.setBlock({5, 65, 5}, Blocks::FIRE.defaultState(), 3));

    auto item = std::make_shared<ItemEntity>(
        ow, Vec3{4.5, 65.1, 5.5}, itemStack("minecraft:diamond", 1), Vec3{});
    ow.addEntity(item);

    auto noNether = [](std::string_view) -> World * { return nullptr; };
    assert(!teleportEntityThroughPortal(ow, item, {4, 65, 5}, noNether));
    assert(ow.entities.size() == 1);
    assert(!item->isRemoved());
  }

  // Case B: Destination Nether world exists, but target chunks around (0, 0)
  // are UNLOADED / UNGENERATED. Must NOT create a portal and must NOT teleport!
  {
    ServerWorldSet worlds;
    auto owLevel = std::make_unique<DimensionLevel>();
    owLevel->stem = {"minecraft:overworld", "minecraft:overworld",
                     overworldDimensionType()};
    owLevel->world = std::make_unique<World>();
    owLevel->world->setDimension(owLevel->stem.type, owLevel->stem.id);
    owLevel->world->loadChunk(0, 0);

    auto netherLevel = std::make_unique<DimensionLevel>();
    netherLevel->stem = {"minecraft:the_nether", "minecraft:the_nether",
                         netherDimensionType()};
    netherLevel->world = std::make_unique<World>(0, 256);
    netherLevel->world->setDimension(netherLevel->stem.type, netherLevel->stem.id);
    // Intentionally do NOT load chunk (0, 0) in netherLevel!
    // Load only a distant unrelated chunk (50, 50) to verify partial worlds still
    // refuse to teleport into an ungenerated destination region.
    netherLevel->world->loadChunk(50, 50);

    World &ow = *owLevel->world;
    World &nether = *netherLevel->world;
    buildObsidianFrame(ow, {5, 70, 5}, PortalAxis::X, 2, 3, true);
    assert(ow.setBlock({5, 70, 5}, Blocks::FIRE.defaultState(), 3));

    auto item = std::make_shared<ItemEntity>(
        ow, Vec3{4.5, 70.1, 5.5}, itemStack("minecraft:emerald", 3), Vec3{});
    ow.addEntity(item);

    worlds.levels().push_back(std::move(owLevel));
    worlds.levels().push_back(std::move(netherLevel));

    // Tick twice: tick 1 enters portal, tick 2 handlePortal attempts teleport.
    worlds.tick();
    worlds.tick();

    // Destination was ungenerated: entity stays in Overworld, nothing in Nether,
    // no portal POIs created in Nether.
    assert(ow.entities.size() == 1);
    assert(ow.entities[0] == item);
    assert(!item->isRemoved());
    assert(nether.entities.empty());
    assert(nether.pois().countInRange({0, 70, 0}, 64,
                                      poiTypeMask(PoiTypeId::NetherPortal),
                                      PoiOccupancy::Any) == 0);
    assert(!nether.isChunkLoaded(0, 0));
  }
}

std::vector<std::uint8_t> makeFullAirChunkNbt(const ChunkTicketPos &position) {
  auto add = [](nbt::Tag &parent, const std::string &k, nbt::Tag val) {
    parent.put(k, std::move(val));
  };
  auto number = [](int type, std::int64_t v) {
    return nbt::Tag::makeIntKind(static_cast<std::uint8_t>(type), v);
  };
  auto str = [](const std::string &s) {
    return nbt::Tag::makeString(s);
  };
  nbt::RootTag root;
  root.name = "Level";
  root.value = nbt::Tag::makeCompound();
  add(root.value, "DataVersion", number(3, 4786));
  add(root.value, "xPos", number(3, position.x));
  add(root.value, "zPos", number(3, position.z));
  add(root.value, "Status", str("minecraft:full"));
  add(root.value, "isLightOn", number(1, 1));
  nbt::Tag air = nbt::Tag::makeCompound();
  add(air, "Name", str("minecraft:air"));
  nbt::Tag palette = nbt::Tag::makeList(10);
  palette.asList().push_back(std::move(air));
  nbt::Tag states = nbt::Tag::makeCompound();
  add(states, "palette", std::move(palette));
  nbt::Tag section = nbt::Tag::makeCompound();
  add(section, "Y", number(1, 4));
  add(section, "block_states", std::move(states));
  nbt::Tag sections = nbt::Tag::makeList(10);
  sections.asList().push_back(std::move(section));
  add(root.value, "sections", std::move(sections));
  return nbt::writeRoot(root);
}

struct InMemoryTestChunkStore final : RawChunkStore {
  StoreReadResult readChunk(const ChunkTicketPos &position) override {
    if (position.x >= -3 && position.x <= 3 && position.z >= -2 &&
        position.z <= 4) {
      return {StoreReadStatus::Found, makeFullAirChunkNbt(position), {},
              std::nullopt};
    }
    return {StoreReadStatus::Missing, {}, "not generated", std::nullopt};
  }
  StoreWriteResult writeChunk(const ChunkTicketPos &,
                              std::span<const std::uint8_t>, int) override {
    return {true, false, {}};
  }
};

void testCrossDimensionTeleportScaleTicketAndCooldown() {
  // Full 2-dimension setup via ServerWorldSet + RawChunkStore-backed WorldChunkManager
  // on Nether to verify TicketType::Portal placement and 1:8 / 8:1 teleportation.
  ServerWorldSet worlds;

  auto owLevel = std::make_unique<DimensionLevel>();
  owLevel->stem = {"minecraft:overworld", "minecraft:overworld",
                   overworldDimensionType()};
  owLevel->world = std::make_unique<World>();
  owLevel->world->setDimension(owLevel->stem.type, owLevel->stem.id);
  for (int cx = 4; cx <= 6; ++cx)
    for (int cz = 9; cz <= 11; ++cz)
      owLevel->world->loadChunk(cx, cz);

  auto netherLevel = std::make_unique<DimensionLevel>();
  netherLevel->stem = {"minecraft:the_nether", "minecraft:the_nether",
                       netherDimensionType()};
  netherLevel->world = std::make_unique<World>(0, 256);
  netherLevel->world->setDimension(netherLevel->stem.type, netherLevel->stem.id);
  auto netherStore = std::make_shared<InMemoryTestChunkStore>();
  netherLevel->chunkManager = std::make_unique<WorldChunkManager>(
      *netherLevel->world, netherStore, 3, 10,
      [](const ChunkTicketPos &) -> EntityChunkDataResult {
        return {EntityChunkDataResult::Status::Empty, {}};
      });

  // Load 5x5+ chunk area around Nether destination (chunk (0, 1) -> block (10, 70, 20))
  // so WorldChunkManager fullRing(2) entity ticking readiness is satisfied.
  for (int cx = -2; cx <= 2; ++cx) {
    for (int cz = -1; cz <= 3; ++cz) {
      netherLevel->chunkManager->setForced({cx, cz}, true);
    }
  }
  bool allLoaded = false;
  for (int iter = 0; iter < 500; ++iter) {
    netherLevel->chunkManager->pump();
    allLoaded = true;
    for (int cx = -2; cx <= 2; ++cx)
      for (int cz = -1; cz <= 3; ++cz)
        if (!netherLevel->world->isChunkLoaded(cx, cz))
          allLoaded = false;
    if (allLoaded)
      break;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  assert(allLoaded);

  World &ow = *owLevel->world;
  World &nether = *netherLevel->world;
  buildFloor(ow, 78, 83, 69, 158, 162, Blocks::STONE.defaultState());
  buildObsidianFrame(ow, {81, 70, 160}, PortalAxis::X, 2, 3, true);
  assert(ow.setBlock({81, 70, 160}, Blocks::FIRE.defaultState(), 3));

  buildFloor(nether, 5, 16, 69, 15, 25, Blocks::NETHERRACK.defaultState());

  auto item = std::make_shared<ItemEntity>(
      ow, Vec3{80.5, 70.1, 160.5}, itemStack("minecraft:gold_ingot", 4),
      Vec3{0.2, 0.0, 0.0});
  ow.addEntity(item);
  const auto uuid = item->uuid;
  assert((uuid != std::array<std::int32_t, 4>{}));

  WorldChunkManager *netherMgr = netherLevel->chunkManager.get();
  worlds.levels().push_back(std::move(owLevel));
  worlds.levels().push_back(std::move(netherLevel));

  // Tick 1: item overlaps Overworld portal -> marks insidePortalThisTick.
  worlds.tick();
  assert(ow.entities.size() == 1);
  assert(nether.entities.empty());

  // Tick 2: handlePortal sees insidePortalThisTick -> queues teleport -> creates
  // exit portal near Nether (10, 70, 20) via 1:8 coordinate scale!
  worlds.tick();
  assert(ow.entities.empty());
  assert(nether.entities.size() == 1);
  assert(nether.entities[0] == item);
  assert(!item->isRemoved());
  assert(item->uuid == uuid);
  // 26.1 NetherPortalBlock.createDimensionTransition preserves velocity (same X->X axis).
  assert(item->deltaMovement.x > 0.0);
  assert(item->portalCooldown == 300);

  // Expected Nether exit around (10, 70, 20) (inside 16 blocks of 80/8, 160/8).
  assert(std::abs(item->position.x - 10.0) <= 18.0);
  assert(std::abs(item->position.z - 20.0) <= 18.0);
  assert(std::abs(item->position.y - 70.0) <= 4.0);
  assert(nether.pois().countInRange({10, 70, 20}, 20,
                                    poiTypeMask(PoiTypeId::NetherPortal),
                                    PoiOccupancy::Any) == 6);

  // Verify Portal ticket was installed on Nether destination chunk.
  const ChunkTicketPos exitChunk{static_cast<int>(std::floor(item->position.x)) >> 4,
                                 static_cast<int>(std::floor(item->position.z)) >> 4};
  const auto demand = netherMgr->ticketSources().query(exitChunk);
  assert(demand.loadingLevel <= ticket_levels::FullChunkLevel - 3);

  // Standing inside the Nether portal resets cooldown instead of bouncing back!
  worlds.tick();
  assert(nether.entities.size() == 1);
  assert(ow.entities.empty());
  assert(item->portalCooldown == 300);

  // Manually move outside portal, cool down completely, then return to Overworld!
  const Pos portalPos{static_cast<int>(std::floor(item->position.x)),
                      static_cast<int>(std::floor(item->position.y)),
                      static_cast<int>(std::floor(item->position.z))};
  item->setPos(Vec3{portalPos.x + 0.5, portalPos.y + 0.1, portalPos.z + 3.0});
  item->deltaMovement = {};
  for (int t = 0; t < 305; ++t) {
    worlds.tick();
  }
  assert(item->portalCooldown == 0);
  assert(nether.entities.size() == 1);

  // Step back into the Nether portal -> links to existing Overworld portal (8:1)!
  item->setPos(Vec3{portalPos.x + 0.5, portalPos.y + 0.1, portalPos.z + 0.5});
  item->onGround = false;
  worlds.tick(); // enter
  worlds.tick(); // teleport back
  assert(nether.entities.empty());
  assert(ow.entities.size() == 1);
  assert(std::abs(item->position.x - 80.5) <= 2.0);
  assert(std::abs(item->position.z - 160.5) <= 2.0);
  assert(item->portalCooldown == 300);
}

void testPrimedTntCrossDimensionTeleport() {
  ServerWorldSet worlds;
  auto owLevel = std::make_unique<DimensionLevel>();
  owLevel->stem = {"minecraft:overworld", "minecraft:overworld",
                   overworldDimensionType()};
  owLevel->world = std::make_unique<World>();
  owLevel->world->setDimension(owLevel->stem.type, owLevel->stem.id);
  owLevel->world->loadChunk(0, 0);

  auto netherLevel = std::make_unique<DimensionLevel>();
  netherLevel->stem = {"minecraft:the_nether", "minecraft:the_nether",
                       netherDimensionType()};
  netherLevel->world = std::make_unique<World>(0, 256);
  netherLevel->world->setDimension(netherLevel->stem.type, netherLevel->stem.id);
  netherLevel->world->loadChunk(0, 0);

  World &ow = *owLevel->world;
  World &nether = *netherLevel->world;

  buildObsidianFrame(ow, {8, 70, 8}, PortalAxis::X, 2, 3, true);
  assert(ow.setBlock({8, 70, 8}, Blocks::FIRE.defaultState(), 3));

  buildObsidianFrame(nether, {2, 70, 2}, PortalAxis::Z, 2, 3, true);
  assert(nether.setBlock({2, 70, 2}, Blocks::FIRE.defaultState(), 3));

  auto tnt = std::make_shared<PrimedTnt>(ow, Vec3{7.5, 70.1, 8.5}, Vec3{});
  tnt->yaw = 15.0f;
  tnt->fuse = 40;
  ow.addEntity(tnt);

  worlds.levels().push_back(std::move(owLevel));
  worlds.levels().push_back(std::move(netherLevel));

  worlds.tick();
  worlds.tick();
  assert(ow.entities.empty());
  assert(nether.entities.size() == 1);
  assert(nether.entities[0] == tnt);
  // Source portal is axis=x, exit portal is axis=z -> 90 degree yaw rotation!
  assert(std::abs(tnt->yaw - 105.0f) < 1e-4f);
  assert(tnt->portalCooldown == 300);
}

struct PortalTestTempDir {
  std::filesystem::path path;
  explicit PortalTestTempDir(const char *tag) {
    const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
    path = std::filesystem::temp_directory_path() /
           (std::string("redstone-portal-") + tag + "-" + std::to_string(now));
    std::filesystem::remove_all(path);
    std::filesystem::create_directories(path);
  }
  ~PortalTestTempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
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

std::shared_ptr<Villager> makeVillagerAt(Vec3 pos) {
  auto v = std::make_shared<Villager>();
  v->setPos(pos);
  v->oldPosition = pos;
  return v;
}

void testColdChunkLoaderWakeupAndSafeRefusal() {
  // 1a. Cold disk-backed Nether chunks (0 loaded chunks initially) wake up via
  // chunk-loader item transfer, load existing portal + POIs from disk, and
  // install TicketType::Portal (radius 3) keeping the 3x3 area loaded.
  {
    PortalTestTempDir tmp("cold-wakeup");
    const std::filesystem::path netherRegionDir =
        tmp.path / "dimensions" / "minecraft" / "the_nether" / "region";
    std::filesystem::create_directories(netherRegionDir);

    // Seed a 3x3 chunk area (-1..1, -1..1) on disk and build an existing portal at (4, 70, 4).
    for (int cx = -1; cx <= 1; ++cx) {
      for (int cz = -1; cz <= 1; ++cz) {
        const auto nbt = makeFullAirChunkNbt({cx, cz});
        const auto wr = region::writeChunkNbt(netherRegionDir, cx, cz, nbt);
        assert(wr.wrote);
      }
    }
    {
      World seedWorld(0, 256);
      seedWorld.setDimension(netherDimensionType(), "minecraft:the_nether");
      WorldChunkManager seedMgr(seedWorld, netherRegionDir, 3, 10);
      for (int cx = -1; cx <= 1; ++cx)
        for (int cz = -1; cz <= 1; ++cz)
          seedMgr.setForced({cx, cz}, true);
      for (int iter = 0; iter < 500; ++iter) {
        seedMgr.pump();
        if (seedWorld.chunkMap().worldChunkCount() == 9)
          break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
      assert(seedWorld.chunkMap().worldChunkCount() == 9);
      buildFloor(seedWorld, 2, 7, 69, 2, 7, Blocks::NETHERRACK.defaultState());
      buildObsidianFrame(seedWorld, {5, 70, 4}, PortalAxis::X, 2, 3, true);
      assert(seedWorld.setBlock({5, 70, 4}, Blocks::FIRE.defaultState(), 3));
      assert(seedWorld.pois().countInRange({4, 70, 4}, 8,
                                           poiTypeMask(PoiTypeId::NetherPortal),
                                           PoiOccupancy::Any) == 6);
      const ChunkShutdownResult shutdown = seedMgr.close();
      assert(shutdown.complete);
    }

    // Fresh runtime ServerWorldSet with 0 loaded chunks in Nether (no worldgen, no forced tickets).
    ServerWorldSet worlds;
    auto owLevel = std::make_unique<DimensionLevel>();
    owLevel->stem = {"minecraft:overworld", "minecraft:overworld",
                     overworldDimensionType()};
    owLevel->world = std::make_unique<World>();
    owLevel->world->setDimension(owLevel->stem.type, owLevel->stem.id);
    for (int cx = 1; cx <= 3; ++cx)
      for (int cz = 1; cz <= 3; ++cz)
        owLevel->world->loadChunk(cx, cz);

    auto netherLevel = std::make_unique<DimensionLevel>();
    netherLevel->stem = {"minecraft:the_nether", "minecraft:the_nether",
                         netherDimensionType()};
    netherLevel->world = std::make_unique<World>(0, 256);
    netherLevel->world->setDimension(netherLevel->stem.type, netherLevel->stem.id);
    netherLevel->chunkManager =
        std::make_unique<WorldChunkManager>(*netherLevel->world, netherRegionDir, 3, 10);

    World &ow = *owLevel->world;
    World &nether = *netherLevel->world;
    WorldChunkManager *netherMgr = netherLevel->chunkManager.get();
    assert(nether.chunkMap().worldChunkCount() == 0);

    buildFloor(ow, 30, 36, 69, 30, 36, Blocks::STONE.defaultState());
    buildObsidianFrame(ow, {33, 70, 32}, PortalAxis::X, 2, 3, true);
    assert(ow.setBlock({33, 70, 32}, Blocks::FIRE.defaultState(), 3));

    auto item = std::make_shared<ItemEntity>(
        ow, Vec3{32.5, 70.1, 32.5}, itemStack("minecraft:iron_ingot", 1), Vec3{});
    ow.addEntity(item);

    worlds.levels().push_back(std::move(owLevel));
    worlds.levels().push_back(std::move(netherLevel));

    worlds.tick();
    assert(ow.entities.size() == 1);
    assert(nether.chunkMap().worldChunkCount() == 0);

    // Tick 2 triggers portal transfer -> wakes cold Nether chunks from disk.
    worlds.tick();
    assert(ow.entities.empty());
    assert(nether.entities.size() == 1);
    assert(nether.entities[0] == item);
    assert(nether.isChunkLoaded(0, 0));
    assert(nether.pois().countInRange({4, 70, 4}, 8,
                                      poiTypeMask(PoiTypeId::NetherPortal),
                                      PoiOccupancy::Any) == 6);
    assert(std::abs(item->position.x - 4.5) <= 2.0);
    assert(std::abs(item->position.z - 4.5) <= 2.0);
    assert(item->portalCooldown == 300);

    // Portal ticket (radius 3) keeps 3x3 EntityTicking area loaded across ticks.
    const ChunkTicketPos exitChunk{0, 0};
    assert(netherMgr->ticketSources().query(exitChunk).loadingLevel <=
           ticket_levels::FullChunkLevel - 3);
    bool hasPortalTicket = false;
    for (const Ticket &t :
         netherMgr->ticketSources().tickets().storage().getTickets(exitChunk)) {
      if (t.type() == ticket_types::Portal)
        hasPortalTicket = true;
    }
    assert(hasPortalTicket);

    for (int t = 0; t < 10; ++t) {
      netherMgr->serverTick();
    }
    for (int cx = -1; cx <= 1; ++cx) {
      for (int cz = -1; cz <= 1; ++cz) {
        assert(nether.isChunkLoaded(cx, cz));
      }
    }

    // 1b. Missing region on disk with !chunkGenerationEnabled() still safely refuses!
    auto farItem = std::make_shared<ItemEntity>(
        ow, Vec3{800.5, 70.1, 800.5}, itemStack("minecraft:coal", 1), Vec3{});
    ow.loadChunk(50, 50);
    buildObsidianFrame(ow, {801, 70, 800}, PortalAxis::X, 2, 3, true);
    assert(ow.setBlock({801, 70, 800}, Blocks::FIRE.defaultState(), 3));
    ow.addEntity(farItem);
    worlds.tick();
    worlds.tick();
    assert(ow.entities.size() == 1);
    assert(ow.entities[0] == farItem);
    assert(!nether.isChunkLoaded(6, 6));
  }

  // 1c. Worldgen-enabled WorldChunkManager generates missing destination chunks
  // on demand and cleanly creates the exit portal + Portal ticket.
  {
    PortalTestTempDir tmp("worldgen-wakeup");
    const std::filesystem::path netherRegionDir =
        tmp.path / "dimensions" / "minecraft" / "the_nether" / "region";
    std::filesystem::create_directories(netherRegionDir);

    ServerWorldSet worlds;
    auto owLevel = std::make_unique<DimensionLevel>();
    owLevel->stem = {"minecraft:overworld", "minecraft:overworld",
                     overworldDimensionType()};
    owLevel->world = std::make_unique<World>();
    owLevel->world->setDimension(owLevel->stem.type, owLevel->stem.id);
    owLevel->world->loadChunk(0, 0);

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

    World &ow = *owLevel->world;
    World &nether = *netherLevel->world;
    WorldChunkManager *netherMgr = netherLevel->chunkManager.get();
    assert(nether.chunkMap().worldChunkCount() == 0);

    buildObsidianFrame(ow, {5, 70, 5}, PortalAxis::X, 2, 3, true);
    assert(ow.setBlock({5, 70, 5}, Blocks::FIRE.defaultState(), 3));
    auto item = std::make_shared<ItemEntity>(
        ow, Vec3{4.5, 70.1, 5.5}, itemStack("minecraft:diamond", 1), Vec3{});
    ow.addEntity(item);

    worlds.levels().push_back(std::move(owLevel));
    worlds.levels().push_back(std::move(netherLevel));

    worlds.tick();
    worlds.tick();

    assert(ow.entities.empty());
    assert(nether.entities.size() == 1);
    assert(nether.entities[0] == item);
    assert(nether.isChunkLoaded(0, 0));
    assert(nether.pois().countInRange({0, 70, 0}, 24,
                                      poiTypeMask(PoiTypeId::NetherPortal),
                                      PoiOccupancy::Any) == 6);
    const ChunkTicketPos exitChunk{
        static_cast<int>(std::floor(item->position.x)) >> 4,
        static_cast<int>(std::floor(item->position.z)) >> 4};
    assert(netherMgr->ticketSources().query(exitChunk).loadingLevel <=
           ticket_levels::FullChunkLevel - 3);
  }
}

void testExitVelocityRotationAndPitchPreservation() {
  // 2a. Same-axis portal (X -> X): velocity & pitch preserved verbatim.
  {
    ServerWorldSet worlds;
    auto owLevel = std::make_unique<DimensionLevel>();
    owLevel->stem = {"minecraft:overworld", "minecraft:overworld",
                     overworldDimensionType()};
    owLevel->world = std::make_unique<World>();
    owLevel->world->setDimension(owLevel->stem.type, owLevel->stem.id);
    owLevel->world->loadChunk(0, 0);

    auto netherLevel = std::make_unique<DimensionLevel>();
    netherLevel->stem = {"minecraft:the_nether", "minecraft:the_nether",
                         netherDimensionType()};
    netherLevel->world = std::make_unique<World>(0, 256);
    netherLevel->world->setDimension(netherLevel->stem.type, netherLevel->stem.id);
    netherLevel->world->loadChunk(0, 0);

    World &ow = *owLevel->world;
    World &nether = *netherLevel->world;

    buildObsidianFrame(ow, {8, 70, 8}, PortalAxis::X, 2, 3, true);
    assert(ow.setBlock({8, 70, 8}, Blocks::FIRE.defaultState(), 3));
    buildObsidianFrame(nether, {2, 70, 2}, PortalAxis::X, 2, 3, true);
    assert(nether.setBlock({2, 70, 2}, Blocks::FIRE.defaultState(), 3));

    auto tnt = std::make_shared<PrimedTnt>(ow, Vec3{7.5, 70.1, 8.5},
                                           Vec3{0.25, -0.35, 0.75});
    tnt->yaw = 30.0f;
    tnt->pitch = -22.5f;
    tnt->fuse = 40;
    ow.addEntity(tnt);

    auto findWorld = [&](std::string_view id) -> World * {
      auto *lvl = worlds.find(id);
      return lvl ? lvl->world.get() : nullptr;
    };
    worlds.levels().push_back(std::move(owLevel));
    worlds.levels().push_back(std::move(netherLevel));

    assert(teleportEntityThroughPortal(ow, tnt, {7, 70, 8}, findWorld));
    assert(ow.entities.empty());
    assert(nether.entities.size() == 1);
    assert(std::abs(tnt->deltaMovement.x - 0.25) < 1e-6);
    assert(std::abs(tnt->deltaMovement.y - (-0.35)) < 1e-6);
    assert(std::abs(tnt->deltaMovement.z - 0.75) < 1e-6);
    assert(std::abs(tnt->yaw - 30.0f) < 1e-4f);
    assert(std::abs(tnt->pitch - (-22.5f)) < 1e-4f);

    // Two independent transfers, no ticking between them. The larger stack
    // must absorb the arriving item immediately, even on a non-merge tick.
    auto send = [&](int count, int delay, int age) {
      auto item = std::make_shared<ItemEntity>(
          ow, Vec3{7.5, 70.1, 8.5}, itemStack("minecraft:apple", count), Vec3{});
      item->pickupDelay = delay;
      item->age = age;
      assert(ow.addEntity(item));
      assert(teleportEntityThroughPortal(ow, item, {7, 70, 8}, findWorld));
      return item;
    };
    auto first = send(10, 2, 300);
    auto second = send(2, 40, 20);
    assert(!first->isRemoved() && second->isRemoved());
    assert(first->item.count == 12 && first->pickupDelay == 40 && first->age == 20);
    auto overLimit = send(60, 0, 0);
    assert(!overLimit->isRemoved() && first->item.count == 12);
  }

  // 2b. Perpendicular-axis portal (X -> Z): yaw += 90, velocity rotated by
  // Vec3.yRot(-90 deg) -> (-z, y, x), pitch preserved, and LivingEntity yHeadRot updated.
  {
    ServerWorldSet worlds;
    auto owLevel = std::make_unique<DimensionLevel>();
    owLevel->stem = {"minecraft:overworld", "minecraft:overworld",
                     overworldDimensionType()};
    owLevel->world = std::make_unique<World>();
    owLevel->world->setDimension(owLevel->stem.type, owLevel->stem.id);
    owLevel->world->loadChunk(0, 0);

    auto netherLevel = std::make_unique<DimensionLevel>();
    netherLevel->stem = {"minecraft:the_nether", "minecraft:the_nether",
                         netherDimensionType()};
    netherLevel->world = std::make_unique<World>(0, 256);
    netherLevel->world->setDimension(netherLevel->stem.type, netherLevel->stem.id);
    netherLevel->world->loadChunk(0, 0);

    World &ow = *owLevel->world;
    World &nether = *netherLevel->world;

    buildObsidianFrame(ow, {8, 70, 8}, PortalAxis::X, 2, 3, true);
    assert(ow.setBlock({8, 70, 8}, Blocks::FIRE.defaultState(), 3));
    buildObsidianFrame(nether, {2, 70, 2}, PortalAxis::Z, 2, 3, true);
    assert(nether.setBlock({2, 70, 2}, Blocks::FIRE.defaultState(), 3));

    auto villager = makeVillagerAt(Vec3{7.5, 70.0, 8.5});
    villager->deltaMovement = Vec3{0.25, -0.4, 0.8};
    villager->yaw = 15.0f;
    villager->pitch = 37.25f;
    villager->yHeadRot = 15.0f;
    villager->yHeadRotO = 15.0f;
    ow.addEntity(villager);

    auto findWorld = [&](std::string_view id) -> World * {
      auto *lvl = worlds.find(id);
      return lvl ? lvl->world.get() : nullptr;
    };
    worlds.levels().push_back(std::move(owLevel));
    worlds.levels().push_back(std::move(netherLevel));

    assert(teleportEntityThroughPortal(ow, villager, {7, 70, 8}, findWorld));
    assert(ow.entities.empty());
    assert(nether.entities.size() == 1);
    assert(std::abs(villager->deltaMovement.x - (-0.8)) < 1e-6);
    assert(std::abs(villager->deltaMovement.y - (-0.4)) < 1e-6);
    assert(std::abs(villager->deltaMovement.z - 0.25) < 1e-6);
    assert(std::abs(villager->yaw - 105.0f) < 1e-4f);
    assert(std::abs(villager->pitch - 37.25f) < 1e-4f);
    assert(std::abs(villager->yHeadRot - 105.0f) < 1e-4f);
    assert(std::abs(villager->yHeadRotO - 105.0f) < 1e-4f);

    // 2c. Reverse perpendicular-axis (Z -> X) also applies yawDelta = +90 and (-z, y, x).
    villager->portalCooldown = 0;
    villager->deltaMovement = Vec3{0.3, 0.1, -0.6};
    villager->yaw = 45.0f;
    villager->pitch = -10.0f;
    assert(teleportEntityThroughPortal(nether, villager, {2, 70, 2}, findWorld));
    assert(nether.entities.empty());
    assert(ow.entities.size() == 1);
    assert(std::abs(villager->deltaMovement.x - 0.6) < 1e-6);
    assert(std::abs(villager->deltaMovement.y - 0.1) < 1e-6);
    assert(std::abs(villager->deltaMovement.z - 0.3) < 1e-6);
    assert(std::abs(villager->yaw - 135.0f) < 1e-4f);
    assert(std::abs(villager->pitch - (-10.0f)) < 1e-4f);

    // A player remains in the source dimension. A later environmental kill
    // must still award XP in the destination (LivingEntity.dropExperience).
    auto player = std::make_shared<ServerPlayer>(ow, Vec3{5.5, 70, 8.5});
    auto victim = createMob(ow, "minecraft:zombie");
    assert(victim);
    victim->setPos({7.5, 70.0, 8.5});
    ow.addEntity(player);
    ow.addEntity(victim);
    assert(victim->hurtServer(ow, DamageSource::fromKind(
        DamageKind::PlayerAttack, player.get(), player.get()), 2.0f));
    victim->baseTick(ow);
    assert(victim->lastHurtByPlayerMemoryTime() == 99);
    assert(teleportEntityThroughPortal(ow, victim, {7, 70, 8}, findWorld));
    assert(victim->lastWorldPtr() == &nether);
    assert(victim->lastHurtByPlayer() == player);
    assert(victim->lastHurtByPlayerMemoryTime() == 99);
    assert(!victim->lastHurtByMob());
    assert(victim->hurtServer(
        nether, DamageSource::fromKind(DamageKind::GenericKill), 1000.0f));
    assert(std::any_of(nether.entities.begin(), nether.entities.end(),
                       [](const auto &e) {
                         return e->typeName() == "minecraft:experience_orb";
                       }));
  }
}

void testVehicleAndPassengerPortalRules() {
  // 3a. Entity::canUsePortal(bool allowVehicles) & isAlive() semantics.
  {
    World w;
    w.loadChunk(0, 0);
    auto cart = std::make_shared<Minecart>(w, Vec3{4.5, 70.0, 4.5});
    auto villager = makeVillagerAt(Vec3{4.5, 70.0, 4.5});
    w.addEntity(cart);
    w.addEntity(villager);

    assert(cart->canUsePortal(false));
    assert(cart->canUsePortal(true));
    assert(villager->canUsePortal(false));
    assert(villager->canUsePortal(true));

    assert(villager->startRiding(*cart, true));
    assert(cart->canUsePortal(false));
    assert(cart->canUsePortal(true));
    assert(!villager->canUsePortal(false));
    assert(villager->canUsePortal(true));

    // Dead LivingEntity cannot use portal even with allowVehicles=true.
    villager->setHealth(0.0f);
    assert(!villager->isAlive());
    assert(!villager->canUsePortal(true));
    villager->setHealth(villager->maxHealth());
    assert(villager->canUsePortal(true));
  }

  // 3b. Villager riding Minecart entering Nether portal transfers the entire
  // riding tree together, keeps them mounted, rotates both, and sets cooldown.
  {
    ServerWorldSet worlds;
    auto owLevel = std::make_unique<DimensionLevel>();
    owLevel->stem = {"minecraft:overworld", "minecraft:overworld",
                     overworldDimensionType()};
    owLevel->world = std::make_unique<World>();
    owLevel->world->setDimension(owLevel->stem.type, owLevel->stem.id);
    owLevel->world->loadChunk(0, 0);

    auto netherLevel = std::make_unique<DimensionLevel>();
    netherLevel->stem = {"minecraft:the_nether", "minecraft:the_nether",
                         netherDimensionType()};
    netherLevel->world = std::make_unique<World>(0, 256);
    netherLevel->world->setDimension(netherLevel->stem.type, netherLevel->stem.id);
    netherLevel->world->loadChunk(0, 0);

    World &ow = *owLevel->world;
    World &nether = *netherLevel->world;

    buildFloor(ow, 6, 10, 69, 6, 10, Blocks::OBSIDIAN.defaultState());
    buildObsidianFrame(ow, {8, 70, 8}, PortalAxis::X, 2, 3, true);
    assert(ow.setBlock({8, 70, 8}, Blocks::FIRE.defaultState(), 3));

    buildFloor(nether, 1, 5, 69, 1, 5, Blocks::OBSIDIAN.defaultState());
    buildObsidianFrame(nether, {2, 70, 2}, PortalAxis::Z, 2, 3, true);
    assert(nether.setBlock({2, 70, 2}, Blocks::FIRE.defaultState(), 3));

    auto cart = std::make_shared<Minecart>(ow, Vec3{7.5, 70.1, 8.5});
    cart->yaw = 10.0f;
    auto villager = makeVillagerAt(Vec3{7.5, 70.5, 8.5});
    villager->setNoAi(true);
    villager->yaw = 20.0f;
    villager->pitch = -15.0f;
    villager->yHeadRot = 20.0f;
    villager->yHeadRotO = 20.0f;
    ow.addEntity(cart);
    ow.addEntity(villager);
    assert(villager->startRiding(*cart, true));

    worlds.levels().push_back(std::move(owLevel));
    worlds.levels().push_back(std::move(netherLevel));

    // Tick 1: minecart enters portal; passenger must NOT enter portal independently.
    worlds.tick();
    assert(!villager->portalProcess().active);
    assert(cart->portalProcess().active);
    assert(ow.entities.size() == 2);
    assert(nether.entities.empty());

    // Tick 2: minecart + villager riding tree transfer together to Nether.
    worlds.tick();
    assert(ow.entities.empty());
    assert(nether.entities.size() == 2);
    assert(!cart->isRemoved() && !villager->isRemoved());
    assert(villager->isPassenger());
    assert(villager->getVehicle().get() == cart.get());
    assert(cart->isVehicle());
    assert(cart->getFirstPassenger().get() == villager.get());
    assert(cart->portalCooldown == 300);
    assert(villager->portalCooldown == 0);
    assert(std::abs(cart->yaw - 100.0f) < 1e-4f);
    assert(std::abs(villager->yaw - 110.0f) < 1e-4f);
    assert(std::abs(villager->pitch - (-15.0f)) < 1e-4f);
    assert(std::abs(villager->yHeadRot - 110.0f) < 1e-4f);

    // Further ticks in Nether must NOT bounce back or dismount.
    for (int i = 0; i < 5; ++i)
      worlds.tick();
    assert(ow.entities.empty());
    assert(nether.entities.size() == 2);
    assert(villager->isPassenger() && villager->getVehicle().get() == cart.get());
  }

  // 3c. Multi-passenger vehicle (Boat carrying 2 Villagers) transfers all riders.
  {
    ServerWorldSet worlds;
    auto owLevel = std::make_unique<DimensionLevel>();
    owLevel->stem = {"minecraft:overworld", "minecraft:overworld",
                     overworldDimensionType()};
    owLevel->world = std::make_unique<World>();
    owLevel->world->setDimension(owLevel->stem.type, owLevel->stem.id);
    owLevel->world->loadChunk(0, 0);

    auto netherLevel = std::make_unique<DimensionLevel>();
    netherLevel->stem = {"minecraft:the_nether", "minecraft:the_nether",
                         netherDimensionType()};
    netherLevel->world = std::make_unique<World>(0, 256);
    netherLevel->world->setDimension(netherLevel->stem.type, netherLevel->stem.id);
    netherLevel->world->loadChunk(0, 0);

    World &ow = *owLevel->world;
    World &nether = *netherLevel->world;

    buildFloor(ow, 6, 10, 69, 6, 10, Blocks::OBSIDIAN.defaultState());
    buildObsidianFrame(ow, {8, 70, 8}, PortalAxis::X, 2, 3, true);
    assert(ow.setBlock({8, 70, 8}, Blocks::FIRE.defaultState(), 3));

    buildFloor(nether, 1, 5, 69, 1, 5, Blocks::OBSIDIAN.defaultState());
    buildObsidianFrame(nether, {2, 70, 2}, PortalAxis::X, 2, 3, true);
    assert(nether.setBlock({2, 70, 2}, Blocks::FIRE.defaultState(), 3));

    auto boat = std::make_shared<Boat>(ow, Vec3{7.5, 70.1, 8.5});
    auto v1 = makeVillagerAt(Vec3{7.5, 70.4, 8.5});
    auto v2 = makeVillagerAt(Vec3{7.5, 70.4, 8.5});
    v2->setPortalCooldown(42);
    ow.addEntity(boat);
    ow.addEntity(v1);
    ow.addEntity(v2);
    assert(v1->startRiding(*boat, true));
    assert(v2->startRiding(*boat, true));

    worlds.levels().push_back(std::move(owLevel));
    worlds.levels().push_back(std::move(netherLevel));

    worlds.tick();
    worlds.tick();
    assert(ow.entities.empty());
    assert(nether.entities.size() == 3);
    assert(boat->getPassengers().size() == 2);
    assert(v1->getVehicle().get() == boat.get());
    assert(v2->getVehicle().get() == boat.get());
    assert(boat->portalCooldown == 300);
    assert(v1->portalCooldown == 0);
    // Two ticks elapsed before teleport (42 -> 41 -> 40); passenger skips setAsInsidePortal
    // because canUsePortal(false) is false, and teleportCrossDimension preserves cooldown.
    assert(v2->portalCooldown == 40);
  }
}

void testPlayerPortalTransitionDelayAndDecay() {
  auto makeTwoDimWorlds = [](int defaultDelay, int creativeDelay) {
    ServerWorldSet worlds;
    auto owLevel = std::make_unique<DimensionLevel>();
    owLevel->stem = {"minecraft:overworld", "minecraft:overworld",
                     overworldDimensionType()};
    owLevel->world = std::make_unique<World>();
    owLevel->world->setDimension(owLevel->stem.type, owLevel->stem.id);
    owLevel->world->rules.playersNetherPortalDefaultDelay = defaultDelay;
    owLevel->world->rules.playersNetherPortalCreativeDelay = creativeDelay;
    owLevel->world->loadChunk(0, 0);

    auto netherLevel = std::make_unique<DimensionLevel>();
    netherLevel->stem = {"minecraft:the_nether", "minecraft:the_nether",
                         netherDimensionType()};
    netherLevel->world = std::make_unique<World>(0, 256);
    netherLevel->world->setDimension(netherLevel->stem.type,
                                     netherLevel->stem.id);
    netherLevel->world->rules.playersNetherPortalDefaultDelay = defaultDelay;
    netherLevel->world->rules.playersNetherPortalCreativeDelay = creativeDelay;
    netherLevel->world->loadChunk(0, 0);

    World &ow = *owLevel->world;
    World &nether = *netherLevel->world;
    buildFloor(ow, 4, 12, 69, 4, 12, Blocks::OBSIDIAN.defaultState());
    buildObsidianFrame(ow, {8, 70, 8}, PortalAxis::X, 2, 3, true);
    assert(ow.setBlock({8, 70, 8}, Blocks::FIRE.defaultState(), 3));

    buildFloor(nether, 0, 5, 69, 0, 5, Blocks::OBSIDIAN.defaultState());
    buildObsidianFrame(nether, {2, 70, 2}, PortalAxis::Z, 2, 3, true);
    assert(nether.setBlock({2, 70, 2}, Blocks::FIRE.defaultState(), 3));

    worlds.levels().push_back(std::move(owLevel));
    worlds.levels().push_back(std::move(netherLevel));
    return worlds;
  };

  // 1. Survival player with default 26.1 delay (80): 80 ticks of accumulation
  // does not transfer yet (portalTime 0..79 -> 80); 81st handlePortal (80++ >= 80) transfers.
  {
    ServerWorldSet worlds = makeTwoDimWorlds(80, 0);
    World &ow = *worlds.levels()[0]->world;
    World &nether = *worlds.levels()[1]->world;
    auto player = std::make_shared<ServerPlayer>(ow, Vec3{5.5, 70.0, 5.5},
                                                 "SurvivalP");
    player->creative = false;
    ow.addEntity(player);
    assert(player->dimensionChangingDelay() == 10);
    assert(player->portalTransitionTime(ow) == 80);

    player->applyClientMovement(ow, {7.5, 70.0, 8.5}, 0.0f, 0.0f, true);
    assert(player->portalProcess().active);
    assert(player->portalProcess().portalTime == 0);

    for (int t = 1; t <= 80; ++t) {
      worlds.tick();
      assert(ow.entities.size() == 1);
      assert(nether.entities.empty());
      assert(player->portalProcess().portalTime == t);
    }
    worlds.tick();
    assert(ow.entities.empty());
    assert(nether.entities.size() == 1);
    assert(nether.entities[0].get() == player.get());
    assert(player->portalCooldown == 10);
    assert(!player->portalProcess().active);
  }

  // 2. Creative player with default 26.1 creative delay (0): transfers on tick 1.
  {
    ServerWorldSet worlds = makeTwoDimWorlds(80, 0);
    World &ow = *worlds.levels()[0]->world;
    World &nether = *worlds.levels()[1]->world;
    auto player = std::make_shared<ServerPlayer>(ow, Vec3{5.5, 70.0, 5.5},
                                                 "CreativeP");
    player->creative = true;
    ow.addEntity(player);
    assert(player->portalTransitionTime(ow) == 0);

    player->applyClientMovement(ow, {7.5, 70.0, 8.5}, 0.0f, 0.0f, true);
    worlds.tick();
    assert(ow.entities.empty());
    assert(nether.entities.size() == 1);
    assert(player->portalCooldown == 10);
    assert(!player->portalProcess().active);
  }

  // 3. Custom game rules override default/creative delays; stepping out decays -4/tick.
  {
    ServerWorldSet worlds = makeTwoDimWorlds(10, 3);
    World &ow = *worlds.levels()[0]->world;
    World &nether = *worlds.levels()[1]->world;
    auto survival = std::make_shared<ServerPlayer>(ow, Vec3{5.5, 70.0, 5.5},
                                                   "CustomSurv");
    survival->creative = false;
    ow.addEntity(survival);
    assert(survival->portalTransitionTime(ow) == 10);

    survival->applyClientMovement(ow, {7.5, 70.0, 8.5}, 0.0f, 0.0f, true);
    for (int t = 0; t < 7; ++t) {
      worlds.tick();
      assert(ow.entities.size() == 1);
    }
    assert(survival->portalProcess().portalTime == 7);
    survival->applyClientMovement(ow, {5.5, 70.0, 5.5}, 0.0f, 0.0f, true);
    worlds.tick(); // processes insidePortalThisTick=true -> 8; end-of-tick outside portal
    assert(survival->portalProcess().portalTime == 8);
    assert(!survival->portalProcess().insidePortalThisTick);
    worlds.tick(); // 8 - 4 = 4
    assert(survival->portalProcess().active);
    assert(survival->portalProcess().portalTime == 4);
    worlds.tick(); // 4 - 4 = 0 -> expires
    assert(!survival->portalProcess().active);
    assert(survival->portalProcess().portalTime == 0);

    // Creative delay override (3): 3 ticks do not transfer, 4th tick transfers.
    auto creative = std::make_shared<ServerPlayer>(ow, Vec3{5.5, 70.0, 5.5},
                                                   "CustomCreat");
    creative->creative = true;
    ow.addEntity(creative);
    assert(creative->portalTransitionTime(ow) == 3);
    creative->applyClientMovement(ow, {7.5, 70.0, 8.5}, 0.0f, 0.0f, true);
    for (int t = 0; t < 3; ++t) {
      worlds.tick();
      assert(nether.entities.empty());
    }
    worlds.tick();
    assert(nether.entities.size() == 1);
    assert(nether.entities[0].get() == creative.get());
  }

    // 4. Vehicle carrying ServerPlayer inherits ServerPlayer's dimensionChangingDelay (10).
  {
    ServerWorldSet worlds = makeTwoDimWorlds(80, 0);
    World &ow = *worlds.levels()[0]->world;
    World &nether = *worlds.levels()[1]->world;
    auto cart = std::make_shared<Minecart>(ow, Vec3{7.5, 70.1, 8.5});
    auto rider = std::make_shared<ServerPlayer>(ow, Vec3{7.5, 70.5, 8.5},
                                                "CartRider");
    rider->creative = false;
    ow.addEntity(cart);
    ow.addEntity(rider);
    assert(rider->startRiding(*cart, true));
    assert(cart->dimensionChangingDelay() == 10);

    worlds.tick(); // cart enters portal
    assert(ow.entities.size() == 2);
    worlds.tick(); // cart + rider transfer together
    assert(ow.entities.empty());
    assert(nether.entities.size() == 2);
    assert(rider->isPassenger() && rider->getVehicle().get() == cart.get());
    assert(cart->portalCooldown == 10);
    assert(rider->portalCooldown == 0);
  }
}

void testPortalSearchAfterEviction() {
  PortalTestTempDir tmp("portal-search-eviction");
  const auto dir = tmp.path / "region";
  std::filesystem::create_directories(dir);
  assert(region::writeChunkNbt(dir, 0, 0, makeFullAirChunkNbt({0, 0})).wrote);

  World world(0, 256);
  WorldChunkManager mgr(world, dir, 3, 10);
  PortalForcer forcer(world, &mgr);
  const Pos origin{8, 70, 8};
  const WorldBorderBounds border{0, 16, 0, 16};
  auto search = [&] {
    return forcer.findClosestPortalPosition(origin, false, border);
  };
  auto release = [&] {
    for (int n = 0; n < 500 && world.isChunkLoaded(0, 0); ++n) {
      mgr.serverTick();
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    assert(!world.isChunkLoaded(0, 0));
  };

  assert(!search());
  assert(world.isChunkLoaded(0, 0));
  release();
  assert(!search());
  assert(!world.isChunkLoaded(0, 0)); // No second temporary terrain ticket.

  // Terrain reads must still load the column. Build a real gateway there,
  // then evict it so a positive search has to reload and verify its blocks.
  forcer.ensureAreaLoaded(origin, 0, false);
  assert(world.isChunkLoaded(0, 0));
  buildObsidianFrame(world, origin, PortalAxis::X, 2, 3);
  assert(world.setBlock(origin, Blocks::FIRE.defaultState(), 3));
  assert(search() == origin);
  release();
  assert(search() == origin);
  assert(world.isChunkLoaded(0, 0));
  assert(world.setBlock(origin, Blocks::AIR.defaultState(), 3));
  assert(!search());
  release();

  // Re-establish the negative hint and change the POIs *before* eviction.
  // A cache cleared only on installation would now miss the new portal.
  assert(!search());
  assert(world.isChunkLoaded(0, 0));
  assert(world.setBlock(origin, Blocks::FIRE.defaultState(), 3));
  assert(search() == origin);
  release();
  assert(search() == origin);
  assert(mgr.close().complete);
}

void testPortalForcerEnsureAreaLoaded() {
  // 1. Direct PortalForcer::ensureAreaLoaded: loads only chunks within radius
  // and WorldBorderBounds (including negative chunk coordinates), without
  // generating missing chunks when allowGenerate=false.
  {
    PortalTestTempDir tmp("ensure-area-direct");
    const std::filesystem::path netherRegionDir =
        tmp.path / "dimensions" / "minecraft" / "the_nether" / "region";
    std::filesystem::create_directories(netherRegionDir);

    // Seed chunks (-2,-2)..(2,2) on disk with an existing Nether portal at (-8, 70, -8).
    for (int cx = -2; cx <= 2; ++cx) {
      for (int cz = -2; cz <= 2; ++cz) {
        const auto wr =
            region::writeChunkNbt(netherRegionDir, cx, cz, makeFullAirChunkNbt({cx, cz}));
        assert(wr.wrote);
      }
    }
    {
      World seedWorld(0, 256);
      seedWorld.setDimension(netherDimensionType(), "minecraft:the_nether");
      WorldChunkManager seedMgr(seedWorld, netherRegionDir, 3, 10);
      for (int cx = -2; cx <= 2; ++cx)
        for (int cz = -2; cz <= 2; ++cz)
          seedMgr.setForced({cx, cz}, true);
      for (int iter = 0; iter < 500; ++iter) {
        seedMgr.pump();
        if (seedWorld.chunkMap().worldChunkCount() == 25)
          break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
      assert(seedWorld.chunkMap().worldChunkCount() == 25);
      buildFloor(seedWorld, -10, -5, 69, -10, -5, Blocks::NETHERRACK.defaultState());
      buildObsidianFrame(seedWorld, {-7, 70, -8}, PortalAxis::X, 2, 3, true);
      assert(seedWorld.setBlock({-7, 70, -8}, Blocks::FIRE.defaultState(), 3));
      const ChunkShutdownResult shutdown = seedMgr.close();
      assert(shutdown.complete);
    }

    World targetWorld(0, 256);
    targetWorld.setDimension(netherDimensionType(), "minecraft:the_nether");
    auto flatGen = std::make_shared<FlatNetherTestGenerator>();
    WorldChunkManager mgr(targetWorld, netherRegionDir, 3, 10,
                          EntityChunkDataProbe{},
                          std::shared_ptr<RawEntityStore>{}, flatGen);
    mgr.setGenerationThreads(2);
    assert(targetWorld.chunkMap().worldChunkCount() == 0);

    PortalForcer forcer(targetWorld, &mgr);
    // Clamp border at maxX=0.0, maxZ=0.0 so only negative chunks (-1,-1) load.
    WorldBorderBounds negOnlyBorder{-32.0, 0.0, -32.0, 0.0};
    forcer.ensureAreaLoaded(Pos{-1, 70, -1}, 16, /*allowGenerate=*/false,
                            negOnlyBorder);
    assert(targetWorld.isChunkLoaded(-1, -1));
    assert(targetWorld.isChunkLoaded(-2, -2));
    assert(!targetWorld.isChunkLoaded(0, 0));
    assert(!targetWorld.isChunkLoaded(1, 1));

    // Unseeded chunk (5, 5) must NOT be generated when allowGenerate=false.
    forcer.ensureAreaLoaded(Pos{85, 70, 85}, 8, /*allowGenerate=*/false);
    assert(!targetWorld.isChunkLoaded(5, 5));

    // With allowGenerate=true, unseeded chunk (5, 5) IS generated synchronously.
    forcer.ensureAreaLoaded(Pos{85, 70, 85}, 8, /*allowGenerate=*/true);
    assert(targetWorld.isChunkLoaded(5, 5));
    assert(targetWorld.getBlock({85, 69, 85}).is(Blocks::NETHERRACK));

    // findClosestPortalPosition on cold chunks finds the persisted portal at (-8, 70, -8).
    auto found = forcer.findClosestPortalPosition(Pos{-5, 70, -5}, true);
    assert(found.has_value());
    assert(targetWorld.getBlock(*found).is(Blocks::NETHER_PORTAL));

    // createPortal on cold unseeded region (10, 10) calls ensureAreaLoaded(allowGenerate=true)
    // and builds a full Nether portal synchronously.
    assert(!targetWorld.isChunkLoaded(10, 10));
    auto created = forcer.createPortal(Pos{165, 70, 165}, PortalAxis::X);
    assert(created.has_value());
    assert(targetWorld.isChunkLoaded(10, 10));
    assert(targetWorld.getBlock(created->minCorner).is(Blocks::NETHER_PORTAL));

    const ChunkShutdownResult shutdown = mgr.close();
    assert(shutdown.complete);
  }

  // 2. End-to-end teleportEntityThroughPortal with cold generator-backed targetWorld
  // triggers PortalForcer::ensureAreaLoaded and completes transfer in one call.
  {
    PortalTestTempDir tmp("ensure-area-tp");
    const std::filesystem::path netherRegionDir =
        tmp.path / "dimensions" / "minecraft" / "the_nether" / "region";
    std::filesystem::create_directories(netherRegionDir);

    World ow;
    ow.setDimension(overworldDimensionType(), "minecraft:overworld");
    ow.loadChunk(5, 5);
    buildFloor(ow, 83, 88, 69, 83, 88, Blocks::OBSIDIAN.defaultState());
    buildObsidianFrame(ow, {86, 70, 85}, PortalAxis::X, 2, 3, true);
    assert(ow.setBlock({86, 70, 85}, Blocks::FIRE.defaultState(), 3));

    World nether(0, 256);
    nether.setDimension(netherDimensionType(), "minecraft:the_nether");
    auto flatGen = std::make_shared<FlatNetherTestGenerator>();
    WorldChunkManager netherMgr(nether, netherRegionDir, 3, 10,
                                EntityChunkDataProbe{},
                                std::shared_ptr<RawEntityStore>{}, flatGen);
    netherMgr.setGenerationThreads(2);
    assert(nether.chunkMap().worldChunkCount() == 0);

    auto item = std::make_shared<ItemEntity>(
        ow, Vec3{85.5, 70.1, 85.5}, itemStack("minecraft:diamond", 1), Vec3{});
    ow.addEntity(item);

    auto findWorld = [&](std::string_view id) -> World * {
      if (id == "minecraft:overworld")
        return &ow;
      if (id == "minecraft:the_nether")
        return &nether;
      return nullptr;
    };
    auto findMgr = [&](std::string_view id) -> WorldChunkManager * {
      return id == "minecraft:the_nether" ? &netherMgr : nullptr;
    };
    assert(teleportEntityThroughPortal(ow, item, {85, 70, 85}, findWorld,
                                       findMgr));
    assert(ow.entities.empty());
    assert(nether.entities.size() == 1);
    assert(nether.isChunkLoaded(0, 0));
    assert(nether.pois().countInRange({10, 70, 10}, 20,
                                      poiTypeMask(PoiTypeId::NetherPortal),
                                      PoiOccupancy::Any) == 6);
    const ChunkShutdownResult shutdown = netherMgr.close();
    assert(shutdown.complete);
  }
}

void testS5DP0NetherPortalUsesPoseDimensions() {
  // S5D-P0-8: computeNetherPortalTransition uses entity.getDimensions(entity.pose())
  // (e.g., crouching height 1.5 vs standing height 1.8) for both relative entry
  // offset and exit offset/clearance calculation.
  World ow;
  ow.setDimension(overworldDimensionType(), "minecraft:overworld");
  ow.loadChunk(0, 0);
  buildFloor(ow, 4, 12, 69, 4, 12, Blocks::OBSIDIAN.defaultState());
  buildObsidianFrame(ow, {8, 70, 8}, PortalAxis::X, 2, 3, true);
  assert(ow.setBlock({8, 70, 8}, Blocks::FIRE.defaultState(), 3));

  World nether(0, 256);
  nether.setDimension(netherDimensionType(), "minecraft:the_nether");
  nether.loadChunk(0, 0);
  buildFloor(nether, 0, 8, 69, 0, 8, Blocks::OBSIDIAN.defaultState());
  // Taller 2x4 exit portal so (exitHeight - entityHeight) * relOffset.y differs
  // clearly between standing (1.8) and crouching (1.5).
  buildObsidianFrame(nether, {2, 70, 2}, PortalAxis::X, 2, 4, true);
  assert(nether.setBlock({2, 70, 2}, Blocks::FIRE.defaultState(), 3));

  auto findWorld = [&](std::string_view id) -> World * {
    if (id == "minecraft:overworld")
      return &ow;
    if (id == "minecraft:the_nether")
      return &nether;
    return nullptr;
  };

  auto player = std::make_shared<ServerPlayer>(ow, Vec3{7.5, 70.75, 8.5}, "P");
  player->setPose(Pose::Standing);
  const auto standingRes = computeNetherPortalTransition(
      ow, *player, Pos{7, 70, 8}, findWorld, WorldBorderBounds{});
  assert(standingRes.has_value());

  player->setPose(Pose::Crouching);
  const auto crouchingRes = computeNetherPortalTransition(
      ow, *player, Pos{7, 70, 8}, findWorld, WorldBorderBounds{});
  assert(crouchingRes.has_value());

  // Standing: relY = 0.75 / (3.0 - 1.8) = 0.625 -> exitY = 70 + (4.0 - 1.8)*0.625 = 71.375
  // Crouching: relY = 0.75 / (3.0 - 1.5) = 0.5   -> exitY = 70 + (4.0 - 1.5)*0.5   = 71.25
  assert(std::abs(standingRes->position.y - 71.375) < 1e-4);
  assert(std::abs(crouchingRes->position.y - 71.25) < 1e-4);
}

void testS5DP0PortalIsEmptyRespectsFireTagOverrides() {
  // S5D-P0-9: PortalShape::isEmptyBlock checks #minecraft:fire dynamically
  // (respecting datapack removals and additions rather than hardcoding FIRE/SOUL_FIRE).
  World world;
  assert(PortalShape::isEmptyBlock(world, Blocks::AIR.defaultState()));
  assert(PortalShape::isEmptyBlock(world, Blocks::NETHER_PORTAL.defaultState()));
  assert(PortalShape::isEmptyBlock(world, Blocks::FIRE.defaultState()));
  assert(PortalShape::isEmptyBlock(world, Blocks::SOUL_FIRE.defaultState()));
  assert(!PortalShape::isEmptyBlock(world, Blocks::TORCH.defaultState()));

  PortalTestTempDir tmp("fire-tag-override");
  const std::filesystem::path tagPath =
      tmp.path / "data" / "minecraft" / "tags" / "block" / "fire.json";
  std::filesystem::create_directories(tagPath.parent_path());
  {
    std::ofstream out(tagPath);
    out << R"({"replace": true, "values": ["minecraft:torch"]})";
  }
  const TagReloadResult res = world.reloadTags({tmp.path});
  assert(res.applied);
  assert(PortalShape::isEmptyBlock(world, Blocks::AIR.defaultState()));
  assert(PortalShape::isEmptyBlock(world, Blocks::NETHER_PORTAL.defaultState()));
  assert(PortalShape::isEmptyBlock(world, Blocks::TORCH.defaultState()));
  assert(!PortalShape::isEmptyBlock(world, Blocks::FIRE.defaultState()));
  assert(!PortalShape::isEmptyBlock(world, Blocks::SOUL_FIRE.defaultState()));
}

} // namespace

int main() {
  testBlockPropertiesAndShapes();
  testPortalShapeBoundsAndIgnition();
  testPortalForcerSearchAndCreation();
  testUngeneratedDestinationAbortsWithoutPortalOrTeleport();
  testCrossDimensionTeleportScaleTicketAndCooldown();
  testPrimedTntCrossDimensionTeleport();
  testColdChunkLoaderWakeupAndSafeRefusal();
  testExitVelocityRotationAndPitchPreservation();
  testVehicleAndPassengerPortalRules();
  testPlayerPortalTransitionDelayAndDecay();
  testPortalSearchAfterEviction();
  testPortalForcerEnsureAreaLoaded();
  testS5DP0NetherPortalUsesPoseDimensions();
  testS5DP0PortalIsEmptyRespectsFireTagOverrides();
  std::cout << "All portal tests passed.\n";
  return 0;
}
