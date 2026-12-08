#include "tuff/world/level/poi.hpp"

#include "tuff/world/block/block.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/core/nbt.hpp"
#include "tuff/world/chunk/region.hpp"
#include "tuff/world/chunk/storage.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/level/raid.hpp"
#include "tuff/world/level/world_chunk_manager.hpp"

#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <thread>
#include <vector>

namespace {

using namespace tuff;

BlockState stateWithProp(const Block &block, std::string_view key,
                         std::string_view value) {
  for (std::uint16_t i = 0; i < block.stateCount(); ++i) {
    const BlockState st = BlockState::fromId(block.firstState() + i);
    if (st.getView(key) == value)
      return st;
  }
  assert(false && "missing property value");
  return block.defaultState();
}

void testAllVanillaPoiTypesAndMasks() {
  ensurePoiStateTable();

  // Workstations & special POIs
  assert(poiTypeForState(Blocks::BLAST_FURNACE.defaultState()) ==
         PoiTypeId::Armorer);
  assert(poiTypeForState(Blocks::SMOKER.defaultState()) == PoiTypeId::Butcher);
  assert(poiTypeForState(Blocks::CARTOGRAPHY_TABLE.defaultState()) ==
         PoiTypeId::Cartographer);
  assert(poiTypeForState(Blocks::BREWING_STAND.defaultState()) ==
         PoiTypeId::Cleric);
  assert(poiTypeForState(Blocks::COMPOSTER.defaultState()) ==
         PoiTypeId::Farmer);
  assert(poiTypeForState(Blocks::BARREL.defaultState()) ==
         PoiTypeId::Fisherman);
  assert(poiTypeForState(Blocks::FLETCHING_TABLE.defaultState()) ==
         PoiTypeId::Fletcher);

  // All 4 cauldron blocks -> Leatherworker
  assert(poiTypeForState(Blocks::CAULDRON.defaultState()) ==
         PoiTypeId::Leatherworker);
  assert(poiTypeForState(Blocks::WATER_CAULDRON.defaultState()) ==
         PoiTypeId::Leatherworker);
  assert(poiTypeForState(Blocks::LAVA_CAULDRON.defaultState()) ==
         PoiTypeId::Leatherworker);
  assert(poiTypeForState(Blocks::POWDER_SNOW_CAULDRON.defaultState()) ==
         PoiTypeId::Leatherworker);

  assert(poiTypeForState(Blocks::LECTERN.defaultState()) ==
         PoiTypeId::Librarian);
  assert(poiTypeForState(Blocks::STONECUTTER.defaultState()) ==
         PoiTypeId::Mason);
  assert(poiTypeForState(Blocks::LOOM.defaultState()) == PoiTypeId::Shepherd);
  assert(poiTypeForState(Blocks::SMITHING_TABLE.defaultState()) ==
         PoiTypeId::Toolsmith);
  assert(poiTypeForState(Blocks::GRINDSTONE.defaultState()) ==
         PoiTypeId::Weaponsmith);

  // Bell: maxTickets = 32
  assert(poiTypeForState(Blocks::BELL.defaultState()) == PoiTypeId::Meeting);
  assert(poiTypeSpec(PoiTypeId::Meeting).maxTickets == 32);

  // Bee homes
  assert(poiTypeForState(Blocks::BEEHIVE.defaultState()) ==
         PoiTypeId::Beehive);
  assert(poiTypeForState(Blocks::BEE_NEST.defaultState()) ==
         PoiTypeId::BeeNest);

  // Nether portal, lodestone, test_instance_block
  assert(poiTypeForState(Blocks::NETHER_PORTAL.defaultState()) ==
         PoiTypeId::NetherPortal);
  assert(poiTypeForState(Blocks::LODESTONE.defaultState()) ==
         PoiTypeId::Lodestone);
  assert(poiTypeForState(Blocks::TEST_INSTANCE_BLOCK.defaultState()) ==
         PoiTypeId::TestInstance);

  // All 8 lightning rod variants -> LightningRod
  const Block *rods[] = {
      &Blocks::LIGHTNING_ROD,
      &Blocks::EXPOSED_LIGHTNING_ROD,
      &Blocks::WEATHERED_LIGHTNING_ROD,
      &Blocks::OXIDIZED_LIGHTNING_ROD,
      &Blocks::WAXED_LIGHTNING_ROD,
      &Blocks::WAXED_EXPOSED_LIGHTNING_ROD,
      &Blocks::WAXED_WEATHERED_LIGHTNING_ROD,
      &Blocks::WAXED_OXIDIZED_LIGHTNING_ROD,
  };
  for (const Block *rod : rods) {
    for (std::uint16_t i = 0; i < rod->stateCount(); ++i) {
      const BlockState st = BlockState::fromId(rod->firstState() + i);
      assert(poiTypeForState(st) == PoiTypeId::LightningRod);
    }
  }

  // All 16 bed colors: only part=head counts as Home; part=foot must be None.
  const Block *beds[] = {
      &Blocks::WHITE_BED,      &Blocks::ORANGE_BED, &Blocks::MAGENTA_BED,
      &Blocks::LIGHT_BLUE_BED, &Blocks::YELLOW_BED, &Blocks::LIME_BED,
      &Blocks::PINK_BED,       &Blocks::GRAY_BED,   &Blocks::LIGHT_GRAY_BED,
      &Blocks::CYAN_BED,       &Blocks::PURPLE_BED, &Blocks::BLUE_BED,
      &Blocks::BROWN_BED,      &Blocks::GREEN_BED,  &Blocks::RED_BED,
      &Blocks::BLACK_BED,
  };
  for (const Block *bed : beds) {
    assert(poiTypeForState(stateWithProp(*bed, "part", "head")) ==
           PoiTypeId::Home);
    assert(poiTypeForState(stateWithProp(*bed, "part", "foot")) ==
           PoiTypeId::None);
  }

  // Non-POI states
  assert(poiTypeForState(Blocks::AIR.defaultState()) == PoiTypeId::None);
  assert(poiTypeForState(Blocks::STONE.defaultState()) == PoiTypeId::None);

  // Tag bitmask helpers & names
  assert((kAcquirableJobSitePoiMask & poiTypeMask(PoiTypeId::Armorer)) != 0);
  assert((kAcquirableJobSitePoiMask & poiTypeMask(PoiTypeId::Home)) == 0);
  assert((kVillagePoiMask & poiTypeMask(PoiTypeId::Meeting)) != 0);
  assert((kBeeHomePoiMask & poiTypeMask(PoiTypeId::Beehive)) != 0);
  assert(poiTypeFromName("minecraft:nether_portal") == PoiTypeId::NetherPortal);
  assert(poiTypeFromName("minecraft:meeting") == PoiTypeId::Meeting);
}

void testDenseSectionUpgradeAndTypeMasks() {
  PoiStorage pois(-64, 320);

  // Add 64 POIs in chunk (0, 0) section y=0..15 -> crosses kLinearScanLimit=32.
  for (int i = 0; i < 64; ++i) {
    const int x = i & 15;
    const int z = (i >> 4) & 15;
    const PoiTypeId type =
        (i % 2 == 0) ? PoiTypeId::Librarian : PoiTypeId::Cartographer;
    assert(pois.add(PoiPos{x, 0, z}, type));
  }

  const PoiChunkColumn *col = pois.findColumn(0, 0);
  assert(col != nullptr);
  const int si = (0 - (-64)) >> 4;
  assert(col->sections[si] != nullptr);
  assert(col->sections[si]->entries.size() == 64);
  assert(!col->sections[si]->indexByLocal.empty());
  assert((col->typeMask & poiTypeMask(PoiTypeId::Librarian)) != 0);
  assert((col->typeMask & poiTypeMask(PoiTypeId::Cartographer)) != 0);

  // Remove every Cartographer via swap-and-pop.
  for (int i = 1; i < 64; i += 2) {
    const int x = i & 15;
    const int z = (i >> 4) & 15;
    assert(pois.remove(PoiPos{x, 0, z}));
  }

  assert(col->sections[si]->entries.size() == 32);
  assert((col->typeMask & poiTypeMask(PoiTypeId::Cartographer)) == 0);
  assert((col->typeMask & poiTypeMask(PoiTypeId::Librarian)) != 0);
  assert(col->candidateSections(poiTypeMask(PoiTypeId::Cartographer)) == 0);
  assert(col->candidateSections(poiTypeMask(PoiTypeId::Librarian)) != 0);

  // Verify remaining Librarian entries still resolve cleanly.
  for (int i = 0; i < 64; ++i) {
    const int x = i & 15;
    const int z = (i >> 4) & 15;
    if (i % 2 == 0) {
      assert(pois.getType(PoiPos{x, 0, z}) == PoiTypeId::Librarian);
    } else {
      assert(pois.getType(PoiPos{x, 0, z}) == PoiTypeId::None);
    }
  }
}

void testTicketsAndSpatialQueries() {
  PoiStorage pois(-64, 320);

  const PoiPos bellPos{10, 64, 10};
  const PoiPos composterNear{12, 74, 10}; // distSq from (10,64,10) = 4 + 100 = 104
  const PoiPos composterFar{18, 64, 10};  // distSq from (10,64,10) = 64
  const PoiPos farOutside{60, 64, 60};

  assert(pois.add(bellPos, PoiTypeId::Meeting));
  assert(pois.add(composterNear, PoiTypeId::Farmer));
  assert(pois.add(composterFar, PoiTypeId::Farmer));
  assert(pois.add(farOutside, PoiTypeId::Farmer));

  // Bell supports 32 concurrent tickets.
  assert(pois.freeTickets(bellPos) == 32);
  for (int i = 0; i < 32; ++i)
    assert(pois.acquireTicket(bellPos));
  assert(pois.freeTickets(bellPos) == 0);
  assert(!pois.acquireTicket(bellPos));
  assert(pois.exists(bellPos, poiTypeMask(PoiTypeId::Meeting)));
  assert(pois.countInRange(bellPos, 1, poiTypeMask(PoiTypeId::Meeting),
                           PoiOccupancy::HasSpace) == 0);
  assert(pois.releaseTicket(bellPos));
  assert(pois.freeTickets(bellPos) == 1);

  // Composter has maxTickets = 1.
  // Between composterNear (dx=2, dy=10 -> d2=104) and composterFar (dx=8, dy=0 -> d2=64),
  // even though composterFar is in chunk (1,0) and composterNear is in chunk (0,0),
  // findClosest MUST return composterFar because 64 < 104!
  const auto closestFarmer = pois.findClosest(
      bellPos, 16, poiTypeMask(PoiTypeId::Farmer), PoiOccupancy::HasSpace);
  assert(closestFarmer.has_value());
  assert(*closestFarmer == composterFar);

  // take follows getInRange chunk order (chunk (0,0) before chunk (1,0)).
  const auto taken = pois.take(bellPos, 16, poiTypeMask(PoiTypeId::Farmer));
  assert(taken.has_value() && *taken == composterNear);
  assert(pois.freeTickets(composterNear) == 0);

  // Next HasSpace query skips occupied composterNear and finds composterFar.
  const auto nextClosest = pois.findClosest(
      bellPos, 16, poiTypeMask(PoiTypeId::Farmer), PoiOccupancy::HasSpace);
  assert(nextClosest.has_value() && *nextClosest == composterFar);

  // IsOccupied only sees composterFar within radius 16.
  assert(pois.countInRange(bellPos, 16, poiTypeMask(PoiTypeId::Farmer),
                           PoiOccupancy::IsOccupied) == 1);
  assert(pois.countInRange(bellPos, 16, poiTypeMask(PoiTypeId::Farmer),
                           PoiOccupancy::Any) == 2);

  // Out of vertical bounds is rejected cleanly.
  assert(!pois.add(PoiPos{0, -65, 0}, PoiTypeId::Farmer));
  assert(!pois.add(PoiPos{0, 320, 0}, PoiTypeId::Farmer));
}

void testFindClosestPortalSemantics() {
  PoiStorage pois(-64, 320);

  // Portal 1: dx=20, dz=0, y=70 -> 3D distSq=400, rejected by filter
  // Portal 2: dx=0, dz=25, y=80 (dy=+10) -> 3D distSq=100+625=725
  // Portal 3: dx=0, dz=-25, y=60 (dy=-10) -> 3D distSq=100+625=725 (must beat Portal 2 via Y ASC)
  const PoiPos center{0, 70, 0};
  const PoiPos blockedClosest{20, 70, 0};
  const PoiPos tiedHigh{0, 80, 25};
  const PoiPos tiedLow{0, 60, -25};
  // Outside square radius 32: dx=33, dz=0 (ignored even if closer than something)
  const PoiPos outOfSquare{33, 70, 0};

  assert(pois.add(blockedClosest, PoiTypeId::NetherPortal));
  assert(pois.add(tiedHigh, PoiTypeId::NetherPortal));
  assert(pois.add(tiedLow, PoiTypeId::NetherPortal));
  assert(pois.add(outOfSquare, PoiTypeId::NetherPortal));

  const auto found = pois.findClosestPortal(
      center, 32, [&](const PoiMatch &m) { return m.pos != blockedClosest; });
  assert(found.has_value());
  assert(*found == tiedLow);

  // Also test near +/- 30,000,000 world border so int64 distSq never overflows.
  PoiStorage borderPois(0, 128);
  const PoiPos borderCenter{29'999'900, 64, -29'999'900};
  const PoiPos borderNear{29'999'910, 100, -29'999'910}; // distSq = 200
  const PoiPos borderFar{29'999'940, 10, -29'999'940};   // distSq = 3200
  assert(borderPois.add(borderNear, PoiTypeId::NetherPortal));
  assert(borderPois.add(borderFar, PoiTypeId::NetherPortal));
  const auto borderFound = borderPois.findClosestPortal(borderCenter, 128);
  assert(borderFound.has_value());
  assert(*borderFound == borderNear);
}

void testRegionCodecAndValidZeroReconciliation(const std::filesystem::path &dir) {
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  std::filesystem::create_directories(dir, ec);

  PoiStorage writer(-64, 320);
  const PoiPos bellPos{-12, 65, -20};
  const PoiPos portalPos{-11, -40, -19};
  assert(writer.add(bellPos, PoiTypeId::Meeting));
  for (int i = 0; i < 5; ++i)
    assert(writer.acquireTicket(bellPos)); // freeTickets = 27
  assert(writer.add(portalPos, PoiTypeId::NetherPortal));

  const PoiChunkColumn *col = writer.findColumn(-1, -2);
  assert(col != nullptr);
  savePoiChunkToRegion(dir, -1, -2, -4, 24, *col);

  const DecodedPoiChunk loaded = loadPoiChunkFromRegion(dir, -1, -2, -4, 19);
  assert(loaded.status == DecodedPoiChunk::Status::Ok);
  assert(loaded.dataVersion == 4786);

  // Loading decoded Valid=0 sections into fresh PoiStorage, then reconciling
  // against actual terrain scan keeps valid freeTickets and drops stale POIs.
  PoiStorage reader(-64, 320);
  DecodedPoiChunk unverified = loaded;
  for (DecodedPoiSection &sec : unverified.sections)
    sec.valid = false;
  reader.applyDecodedChunk(-1, -2, unverified);

  // Bell still exists in terrain scan, portal was removed offline.
  const int bellSection = (bellPos.y - (-64)) >> 4;
  const std::uint16_t bellLocal = static_cast<std::uint16_t>(
      ((bellPos.y - (-64 + bellSection * 16)) << 8) | ((bellPos.z & 15) << 4) |
      (bellPos.x & 15));
  const std::pair<std::uint16_t, PoiTypeId> bellScan[] = {
      {bellLocal, PoiTypeId::Meeting}};
  reader.reconcileSectionFromScan(-1, -2, bellSection, bellScan, true);
  reader.markSectionValidEmpty(-1, -2, (portalPos.y - (-64)) >> 4);

  assert(reader.freeTickets(bellPos) == 27);
  assert(!reader.exists(portalPos));
  assert(reader.isSectionValid(-1, -2, bellSection));

  // Verify wrong DataVersion is rejected cleanly.
  const std::vector<std::uint8_t> encoded =
      encodePoiChunk(-1, -2, -4, 24, *col);
  nbt::RootTag root = nbt::parseRoot(encoded);
  root.value.asCompound()["DataVersion"].numberRef() = 9999;
  const std::vector<std::uint8_t> badVersion = nbt::writeRoot(root);
  const DecodedPoiChunk rejected = decodePoiChunk(badVersion, -4, 19);
  assert(rejected.status == DecodedPoiChunk::Status::Unsupported);

  std::filesystem::remove_all(dir, ec);
}

nbt::Tag makeIntTag(std::int32_t v) { return nbt::Tag::makeInt(v); }

nbt::Tag makeByteTag(std::int8_t v) { return nbt::Tag::makeByte(v); }

nbt::Tag makeStringTag(std::string s) { return nbt::Tag::makeString(s); }

std::vector<std::uint8_t> makePortalChunkNbt(int chunkX, int chunkZ) {
  nbt::RootTag root;
  root.value = nbt::Tag::makeCompound();
  root.value.put("DataVersion", makeIntTag(4786));
  root.value.put("xPos", makeIntTag(chunkX));
  root.value.put("zPos", makeIntTag(chunkZ));
  root.value.put("Status", makeStringTag("minecraft:full"));
  root.value.put("isLightOn", makeByteTag(1));

  nbt::Tag airEntry = nbt::Tag::makeCompound();
  airEntry.put("Name", makeStringTag("minecraft:air"));
  nbt::Tag composterEntry = nbt::Tag::makeCompound();
  composterEntry.put("Name", makeStringTag("minecraft:composter"));
  nbt::Tag props = nbt::Tag::makeCompound();
  props.put("level", makeStringTag("0"));
  composterEntry.put("Properties", std::move(props));

  nbt::Tag palette = nbt::Tag::makeList(10);
  palette.asList().push_back(std::move(airEntry));
  palette.asList().push_back(std::move(composterEntry));

  // Index (y=64 -> ly=0, z=3, x=4) => (0 << 8) | (3 << 4) | 4 = 52; 4 bits per entry
  // 16 entries per long => 256 longs; entry 52 is word 3, slot 4 (bits 16..19).
  nbt::Tag dataTag = nbt::Tag::makeLongArray(std::vector<std::int64_t>(256, 0));
  dataTag.asLongs()[52 / 16] = std::int64_t{1} << ((52 % 16) * 4);

  nbt::Tag blockStates = nbt::Tag::makeCompound();
  blockStates.put("palette", std::move(palette));
  blockStates.put("data", std::move(dataTag));

  nbt::Tag section = nbt::Tag::makeCompound();
  section.put("Y", makeByteTag(4)); // section y=64..79
  section.put("block_states", std::move(blockStates));

  nbt::Tag sections = nbt::Tag::makeList(10);
  sections.asList().push_back(std::move(section));
  root.value.put("sections", std::move(sections));
  return nbt::writeRoot(root);
}

void testWorldIntegrationAndDimensionIsolation(
    const std::filesystem::path &managedDir) {
  // Overworld bounds [-64, 320), Nether bounds [0, 128).
  World overworld(-64, 320);
  World nether(netherDimensionType(), 10000, "minecraft:the_nether");

  overworld.loadChunk(0, 0);
  overworld.loadChunk(1, 0);

  // Importing an all-stone / all-air section MUST NOT allocate in PoiStorage.
  std::vector<BlockState::Id> stonePalette{Blocks::STONE.defaultState().id()};
  std::array<std::uint16_t, kLightVolume> zeroIndices{};
  overworld.importSectionBlocks(1, 0, 0, stonePalette, zeroIndices);
  assert(overworld.pois().chunkCount() == 0);

  // Importing a mixed palette containing 1 bell indexes it in chunk (0, 0).
  std::vector<BlockState::Id> mixedPalette{Blocks::AIR.defaultState().id(),
                                           Blocks::BELL.defaultState().id()};
  std::array<std::uint16_t, kLightVolume> bellIndices{};
  bellIndices[(4 << 8) | (5 << 4) | 6] = 1; // y = 64+4=68, z=5, x=6
  overworld.importSectionBlocks(0, 0, 4, mixedPalette, bellIndices);
  assert(overworld.pois().chunkCount() == 1);
  assert(overworld.pois().getType(PoiPos{6, 68, 5}) == PoiTypeId::Meeting);

  // setBlock updates PoiStorage when placing / removing a bed head vs foot.
  const BlockState head = stateWithProp(Blocks::RED_BED, "part", "head");
  const BlockState foot = stateWithProp(Blocks::RED_BED, "part", "foot");
  assert(overworld.setBlock(Pos{10, 64, 10}, head, 2));
  assert(overworld.setBlock(Pos{10, 64, 11}, foot, 2));
  assert(overworld.pois().getType(PoiPos{10, 64, 10}) == PoiTypeId::Home);
  assert(overworld.pois().getType(PoiPos{10, 64, 11}) == PoiTypeId::None);
  assert(overworld.setBlock(Pos{10, 64, 10}, Blocks::AIR.defaultState(), 2));
  assert(overworld.pois().getType(PoiPos{10, 64, 10}) == PoiTypeId::None);

  // Managed chunk install + eviction through WorldChunkManager reconciles and removes POIs.
  std::error_code ec;
  std::filesystem::remove_all(managedDir, ec);
  std::filesystem::create_directories(managedDir / "region", ec);
  const std::vector<std::uint8_t> portalNbt = makePortalChunkNbt(2, 0);
  const region::WriteResult wr =
      region::writeChunkNbt(managedDir / "region", 2, 0, portalNbt);
  assert(wr.wrote);
  {
    WorldChunkManager manager(overworld, managedDir / "region", 2);
    (void)manager.setForced(ChunkTicketPos{2, 0}, true);
    for (int i = 0; i < 500; ++i) {
      manager.pump();
      if (overworld.pois().getType(PoiPos{36, 64, 3}) == PoiTypeId::Farmer)
        break;
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    assert(overworld.pois().getType(PoiPos{36, 64, 3}) == PoiTypeId::Farmer);

    (void)manager.setForced(ChunkTicketPos{2, 0}, false);
    for (int i = 0; i < 500; ++i) {
      manager.pump();
      if (!overworld.isChunkLoaded(2, 0))
        break;
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    assert(!overworld.isChunkLoaded(2, 0));
    // S4D-P1-7: Unloading terrain persists POIs to poi/ and allows on-demand
    // POI lookups without reloading terrain.
    assert(overworld.pois().getType(PoiPos{36, 64, 3}) == PoiTypeId::Farmer);
  }
  std::filesystem::remove_all(managedDir, ec);

  // Separate World dimension owns independent PoiStorage.
  nether.loadChunk(0, 0);
  nether.rawSetBlock(Pos{6, 68, 5}, Blocks::LODESTONE.defaultState());
  assert(nether.pois().getType(PoiPos{6, 68, 5}) == PoiTypeId::Lodestone);
  assert(overworld.pois().getType(PoiPos{6, 68, 5}) == PoiTypeId::Meeting);
}

std::vector<std::uint8_t> makeEditableChunkNbt(int chunkX, int chunkZ,
                                               int minSecY = -4,
                                               int secCount = 24) {
  nbt::RootTag root;
  root.value = nbt::Tag::makeCompound();
  root.value.put("DataVersion", makeIntTag(4786));
  root.value.put("xPos", makeIntTag(chunkX));
  root.value.put("zPos", makeIntTag(chunkZ));
  root.value.put("Status", makeStringTag("minecraft:full"));
  root.value.put("isLightOn", makeByteTag(1));

  nbt::Tag sections = nbt::Tag::makeList(10);
  for (int i = 0; i < secCount; ++i) {
    nbt::Tag airEntry = nbt::Tag::makeCompound();
    airEntry.put("Name", makeStringTag("minecraft:air"));
    nbt::Tag palette = nbt::Tag::makeList(10);
    palette.asList().push_back(std::move(airEntry));

    nbt::Tag blockStates = nbt::Tag::makeCompound();
    blockStates.put("palette", std::move(palette));

    nbt::Tag section = nbt::Tag::makeCompound();
    section.put("Y", makeByteTag(static_cast<std::int8_t>(minSecY + i)));
    section.put("block_states", std::move(blockStates));
    sections.asList().push_back(std::move(section));
  }
  root.value.put("sections", std::move(sections));
  return nbt::writeRoot(root);
}

bool waitForChunkLoaded(WorldChunkManager &mgr, const World &world, int cx,
                        int cz) {
  for (int i = 0; i < 1000; ++i) {
    mgr.pump();
    if (world.isChunkLoaded(cx, cz))
      return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return world.isChunkLoaded(cx, cz);
}

bool waitForChunkEvicted(WorldChunkManager &mgr, const World &world, int cx,
                         int cz) {
  for (int i = 0; i < 1000; ++i) {
    mgr.pump();
    if (!world.isChunkLoaded(cx, cz) && !mgr.isManaged(ChunkTicketPos{cx, cz}))
      return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return !world.isChunkLoaded(cx, cz) && !mgr.isManaged(ChunkTicketPos{cx, cz});
}

void testAsyncPoiMcaPersistenceAndTicketPreservation(
    const std::filesystem::path &dir) {
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  const auto regionDir = dir / "region";
  const auto poiDir = dir / "poi";
  std::filesystem::create_directories(regionDir, ec);
  assert(region::writeChunkNbt(regionDir, 0, 0, makeEditableChunkNbt(0, 0))
             .wrote);
  assert(!std::filesystem::exists(poiDir));

  const Pos bedPos{4, 64, 5};
  const Pos lecternPos{6, 64, 5};
  const Pos portalPos{8, 64, 5};

  // Phase 1: Load chunk, place bed/workstation/portal, claim tickets, unload -> writes poi/r.0.0.mca.
  {
    World world(-64, 320);
    WorldChunkManager mgr(world, regionDir, 2);
    (void)mgr.setForced(ChunkTicketPos{0, 0}, true);
    assert(waitForChunkLoaded(mgr, world, 0, 0));

    const BlockState bedHead = stateWithProp(Blocks::RED_BED, "part", "head");
    assert(mgr.setBlock(bedPos, bedHead, 2));
    assert(mgr.setBlock(lecternPos, Blocks::LECTERN.defaultState(), 2));
    assert(mgr.setBlock(portalPos, Blocks::NETHER_PORTAL.defaultState(), 2));

    assert(world.pois().getType({bedPos.x, bedPos.y, bedPos.z}) ==
           PoiTypeId::Home);
    assert(world.pois().getType({lecternPos.x, lecternPos.y, lecternPos.z}) ==
           PoiTypeId::Librarian);
    assert(world.pois().getType({portalPos.x, portalPos.y, portalPos.z}) ==
           PoiTypeId::NetherPortal);
    assert(world.pois().acquireTicket({bedPos.x, bedPos.y, bedPos.z}));
    assert(world.pois().acquireTicket({lecternPos.x, lecternPos.y, lecternPos.z}));
    assert(world.pois().freeTickets({bedPos.x, bedPos.y, bedPos.z}) == 0);
    assert(world.pois().freeTickets({lecternPos.x, lecternPos.y, lecternPos.z}) ==
           0);

    (void)mgr.setForced(ChunkTicketPos{0, 0}, false);
    assert(waitForChunkEvicted(mgr, world, 0, 0));
    assert(mgr.close().complete);
  }

  // Verify real poi/r.0.0.mca was created with Valid=true and claimed freeTickets==0.
  assert(std::filesystem::is_regular_file(poiDir / "r.0.0.mca"));
  const DecodedPoiChunk onDisk = loadPoiChunkFromRegion(poiDir, 0, 0, -4, 19);
  assert(onDisk.status == DecodedPoiChunk::Status::Ok);
  assert(onDisk.sections.size() == 1);
  assert(onDisk.sections[0].sectionY == 4);
  assert(onDisk.sections[0].valid);
  assert(onDisk.sections[0].entries.size() == 3);

  // Phase 2: Fresh World + WorldChunkManager reloads asynchronously and preserves freeTickets==0.
  {
    World world2(-64, 320);
    WorldChunkManager mgr2(world2, regionDir, 2);
    (void)mgr2.setForced(ChunkTicketPos{0, 0}, true);
    assert(waitForChunkLoaded(mgr2, world2, 0, 0));

    assert(world2.pois().getType({bedPos.x, bedPos.y, bedPos.z}) ==
           PoiTypeId::Home);
    assert(world2.pois().freeTickets({bedPos.x, bedPos.y, bedPos.z}) == 0);
    assert(world2.pois().getType({lecternPos.x, lecternPos.y, lecternPos.z}) ==
           PoiTypeId::Librarian);
    assert(world2.pois().freeTickets({lecternPos.x, lecternPos.y, lecternPos.z}) ==
           0);
    assert(world2.pois().getType({portalPos.x, portalPos.y, portalPos.z}) ==
           PoiTypeId::NetherPortal);
    // Clean reload of Valid=true sections must not mark POI dirty.
    assert(!world2.pois().hasDirtyChunks());
    assert(mgr2.close().complete);
  }

  std::filesystem::remove_all(dir, ec);
}

void testTicketOnlyMutationSavesAndSurvivesReload(
    const std::filesystem::path &dir) {
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  const auto regionDir = dir / "region";
  const auto poiDir = dir / "poi";
  std::filesystem::create_directories(regionDir, ec);
  assert(region::writeChunkNbt(regionDir, 0, 0, makeEditableChunkNbt(0, 0))
             .wrote);

  const Pos composterPos{3, 64, 3};
  const Pos bellPos{7, 64, 7};

  // Seed chunk with composter & bell, save cleanly with full free tickets.
  {
    World seed(-64, 320);
    WorldChunkManager mgr(seed, regionDir, 2);
    (void)mgr.setForced(ChunkTicketPos{0, 0}, true);
    assert(waitForChunkLoaded(mgr, seed, 0, 0));
    assert(mgr.setBlock(composterPos, Blocks::COMPOSTER.defaultState(), 2));
    assert(mgr.setBlock(bellPos, Blocks::BELL.defaultState(), 2));
    assert(mgr.close().complete);
  }

  // Reload and perform ticket-only mutations (NO block edits!), then unload.
  {
    World world(-64, 320);
    WorldChunkManager mgr(world, regionDir, 2);
    (void)mgr.setForced(ChunkTicketPos{0, 0}, true);
    assert(waitForChunkLoaded(mgr, world, 0, 0));

    assert(world.pois().freeTickets({composterPos.x, composterPos.y,
                                     composterPos.z}) == 1);
    assert(world.pois().freeTickets({bellPos.x, bellPos.y, bellPos.z}) == 32);

    const auto taken = world.pois().take(
        PoiPos{composterPos.x, composterPos.y, composterPos.z}, 4,
        poiTypeMask(PoiTypeId::Farmer));
    assert(taken.has_value());
    assert((*taken == PoiPos{composterPos.x, composterPos.y, composterPos.z}));
    assert(world.pois().acquireTicket({bellPos.x, bellPos.y, bellPos.z}));
    assert(world.pois().acquireTicket({bellPos.x, bellPos.y, bellPos.z}));
    assert(world.pois().releaseTicket({bellPos.x, bellPos.y, bellPos.z}));
    assert(world.pois().freeTickets({bellPos.x, bellPos.y, bellPos.z}) == 31);

    (void)mgr.setForced(ChunkTicketPos{0, 0}, false);
    assert(waitForChunkEvicted(mgr, world, 0, 0));
    assert(mgr.close().complete);
  }

  // Reload and verify ticket-only mutations survived on disk, then release on close().
  {
    World world2(-64, 320);
    WorldChunkManager mgr2(world2, regionDir, 2);
    (void)mgr2.setForced(ChunkTicketPos{0, 0}, true);
    assert(waitForChunkLoaded(mgr2, world2, 0, 0));

    assert(world2.pois().freeTickets({composterPos.x, composterPos.y,
                                      composterPos.z}) == 0);
    assert(world2.pois().freeTickets({bellPos.x, bellPos.y, bellPos.z}) == 31);

    // Release ticket without block edit and persist via close() shutdown path.
    assert(world2.pois().releaseTicket(
        {composterPos.x, composterPos.y, composterPos.z}));
    assert(mgr2.close().complete);
  }

  // Final reload confirms releaseTicket persisted through close().
  {
    World world3(-64, 320);
    WorldChunkManager mgr3(world3, regionDir, 2);
    (void)mgr3.setForced(ChunkTicketPos{0, 0}, true);
    assert(waitForChunkLoaded(mgr3, world3, 0, 0));
    assert(world3.pois().freeTickets({composterPos.x, composterPos.y,
                                      composterPos.z}) == 1);
    assert(world3.pois().freeTickets({bellPos.x, bellPos.y, bellPos.z}) == 31);
    assert(mgr3.close().complete);
  }

  std::filesystem::remove_all(dir, ec);
}

void testValidFalseReconciliationOnAsyncLoad(
    const std::filesystem::path &dir) {
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  const auto regionDir = dir / "region";
  const auto poiDir = dir / "poi";
  std::filesystem::create_directories(regionDir, ec);
  assert(region::writeChunkNbt(regionDir, 0, 0, makeEditableChunkNbt(0, 0))
             .wrote);

  const Pos composterPos{4, 64, 3};
  const Pos bellPos{5, 64, 3};
  const Pos staleLodestone{8, 64, 8};
  const Pos stalePortal{2, 82, 2};

  // Seed terrain with composter + bell (no lodestone, no portal).
  {
    World seed(-64, 320);
    WorldChunkManager mgr(seed, regionDir, 2);
    (void)mgr.setForced(ChunkTicketPos{0, 0}, true);
    assert(waitForChunkLoaded(mgr, seed, 0, 0));
    assert(mgr.setBlock(composterPos, Blocks::COMPOSTER.defaultState(), 2));
    assert(mgr.setBlock(bellPos, Blocks::BELL.defaultState(), 2));
    assert(mgr.close().complete);
  }

  // Overwrite poi/r.0.0.mca with Valid=false sections:
  // - Section 4 (y=64..79): bell with freeTickets=25, stale lodestone, missing composter.
  // - Section 5 (y=80..95): stale nether_portal in an all-air terrain section.
  {
    PoiStorage bad(-64, 320);
    assert(bad.addWithTickets({bellPos.x, bellPos.y, bellPos.z},
                              PoiTypeId::Meeting, 25));
    assert(bad.add({staleLodestone.x, staleLodestone.y, staleLodestone.z},
                   PoiTypeId::Lodestone));
    assert(bad.add({stalePortal.x, stalePortal.y, stalePortal.z},
                   PoiTypeId::NetherPortal));
    const PoiChunkColumn *col = bad.findColumn(0, 0);
    assert(col != nullptr);
    const std::vector<std::uint8_t> encoded = encodePoiChunk(0, 0, -4, 24, *col);
    nbt::RootTag root = nbt::parseRoot(encoded);
    nbt::Tag *secs = root.value.get("Sections");
    assert(secs != nullptr && secs->isCompound());
    for (auto &[key, secTag] : secs->asCompound()) {
      (void)key;
      secTag.put("Valid", makeByteTag(0));
    }
    const std::vector<std::uint8_t> invalidBytes = nbt::writeRoot(root);
    assert(region::writeChunkNbt(poiDir, 0, 0, invalidBytes).wrote);
  }

  // Async load must reconcile Valid=false against terrain blocks and write back Valid=true.
  {
    World world(-64, 320);
    WorldChunkManager mgr(world, regionDir, 2);
    (void)mgr.setForced(ChunkTicketPos{0, 0}, true);
    assert(waitForChunkLoaded(mgr, world, 0, 0));

    assert(world.pois().getType({composterPos.x, composterPos.y,
                                 composterPos.z}) == PoiTypeId::Farmer);
    assert(world.pois().freeTickets({composterPos.x, composterPos.y,
                                     composterPos.z}) == 1);
    assert(world.pois().getType({bellPos.x, bellPos.y, bellPos.z}) ==
           PoiTypeId::Meeting);
    assert(world.pois().freeTickets({bellPos.x, bellPos.y, bellPos.z}) == 25);
    assert(!world.pois().exists({staleLodestone.x, staleLodestone.y,
                                 staleLodestone.z}));
    assert(!world.pois().exists({stalePortal.x, stalePortal.y, stalePortal.z}));
    assert(world.pois().isSectionValid(0, 0, (64 - (-64)) >> 4));
    assert(world.pois().isSectionValid(0, 0, (80 - (-64)) >> 4));

    (void)mgr.setForced(ChunkTicketPos{0, 0}, false);
    assert(waitForChunkEvicted(mgr, world, 0, 0));
    assert(mgr.close().complete);
  }

  const DecodedPoiChunk healed = loadPoiChunkFromRegion(poiDir, 0, 0, -4, 19);
  assert(healed.status == DecodedPoiChunk::Status::Ok);
  assert(healed.sections.size() == 1);
  assert(healed.sections[0].sectionY == 4);
  assert(healed.sections[0].valid);
  assert(healed.sections[0].entries.size() == 2);

  // Confirm healed Valid=true file preserves bell freeTickets=25 & discovered composter.
  {
    World verify(-64, 320);
    verify.pois().applyDecodedChunk(0, 0, healed);
    assert(verify.pois().freeTickets({bellPos.x, bellPos.y, bellPos.z}) == 25);
    assert(verify.pois().getType({composterPos.x, composterPos.y,
                                  composterPos.z}) == PoiTypeId::Farmer);
    assert(!verify.pois().exists({staleLodestone.x, staleLodestone.y,
                                  staleLodestone.z}));
    assert(!verify.pois().exists({stalePortal.x, stalePortal.y, stalePortal.z}));
  }

  std::filesystem::remove_all(dir, ec);
}

void testMultiDimensionAndMissingPoiDirInteraction(
    const std::filesystem::path &dir) {
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);

  const auto owRegion = dir / "region";
  const auto netherRegion = dir / "DIM-1" / "region";
  const auto endRegion = dir / "DIM1" / "region";
  std::filesystem::create_directories(owRegion, ec);
  std::filesystem::create_directories(netherRegion, ec);
  std::filesystem::create_directories(endRegion, ec);

  assert(region::writeChunkNbt(owRegion, 0, 0,
                               makeEditableChunkNbt(0, 0, -4, 24))
             .wrote);
  assert(region::writeChunkNbt(netherRegion, 0, 0,
                               makeEditableChunkNbt(0, 0, 0, 8))
             .wrote);
  assert(region::writeChunkNbt(endRegion, 0, 0,
                               makeEditableChunkNbt(0, 0, 0, 16))
             .wrote);

  // 1. Loading & unloading an Overworld chunk with no POIs when poi/ doesn't exist
  // succeeds cleanly without creating a spurious poi/ directory.
  {
    World ow(-64, 320);
    WorldChunkManager owMgr(ow, owRegion, 2);
    (void)owMgr.setForced(ChunkTicketPos{0, 0}, true);
    assert(waitForChunkLoaded(owMgr, ow, 0, 0));
    assert(ow.pois().chunkCount() == 0);
    assert(owMgr.close().complete);
    assert(!std::filesystem::exists(dir / "poi"));
  }

  // 2. Nether (minY=0, maxY=128 -> DIM-1/poi) and End (minY=0, maxY=256 -> DIM1/poi)
  // persist independent poi/r.0.0.mca files matching their dimension height bounds.
  const Pos netherPortalPos{2, 64, 2};
  const Pos endLodestonePos{9, 70, 9};
  {
    World nether(netherDimensionType(), 10000, "minecraft:the_nether");
    WorldChunkManager netherMgr(nether, netherRegion, 2);
    (void)netherMgr.setForced(ChunkTicketPos{0, 0}, true);
    assert(waitForChunkLoaded(netherMgr, nether, 0, 0));
    assert(netherMgr.setBlock(netherPortalPos,
                              Blocks::NETHER_PORTAL.defaultState(), 2));
    assert(netherMgr.close().complete);

    World end(endDimensionType(), 10000, "minecraft:the_end");
    WorldChunkManager endMgr(end, endRegion, 2);
    (void)endMgr.setForced(ChunkTicketPos{0, 0}, true);
    assert(waitForChunkLoaded(endMgr, end, 0, 0));
    assert(endMgr.setBlock(endLodestonePos, Blocks::LODESTONE.defaultState(),
                           2));
    assert(endMgr.close().complete);
  }

  assert(std::filesystem::is_regular_file(dir / "DIM-1" / "poi" / "r.0.0.mca"));
  assert(std::filesystem::is_regular_file(dir / "DIM1" / "poi" / "r.0.0.mca"));

  {
    World nether2(netherDimensionType(), 10000, "minecraft:the_nether");
    WorldChunkManager netherMgr2(nether2, netherRegion, 2);
    (void)netherMgr2.setForced(ChunkTicketPos{0, 0}, true);
    assert(waitForChunkLoaded(netherMgr2, nether2, 0, 0));
    assert(nether2.pois().getType(
               {netherPortalPos.x, netherPortalPos.y, netherPortalPos.z}) ==
           PoiTypeId::NetherPortal);
    assert(netherMgr2.close().complete);

    // Also test store-based constructor with explicit poiStore.
    World end2(endDimensionType(), 10000, "minecraft:the_end");
    auto endTerrainStore = std::make_shared<RegionFileStore>(endRegion);
    auto endEntityStore =
        std::make_shared<RegionEntityStore>(dir / "DIM1" / "entities");
    auto endPoiStore = std::make_shared<RegionFileStore>(dir / "DIM1" / "poi");
    WorldChunkManager endMgr2(end2, endTerrainStore, 2, 10,
                              EntityChunkDataProbe{}, endEntityStore, {},
                              endPoiStore);
    (void)endMgr2.setForced(ChunkTicketPos{0, 0}, true);
    assert(waitForChunkLoaded(endMgr2, end2, 0, 0));
    assert(end2.pois().getType(
               {endLodestonePos.x, endLodestonePos.y, endLodestonePos.z}) ==
           PoiTypeId::Lodestone);
    assert(endMgr2.close().complete);
  }

  std::filesystem::remove_all(dir, ec);
}

void testPoiOlderDataVersionUpgradesAndOccupancyPreservation(
    const std::filesystem::path &baseDir) {
  std::error_code ec;
  std::filesystem::remove_all(baseDir, ec);
  const std::filesystem::path dir = baseDir / "poi-upgrade";
  const std::filesystem::path regionDir = dir / "region";
  const std::filesystem::path poiDir = dir / "poi";
  std::filesystem::create_directories(regionDir);
  std::filesystem::create_directories(poiDir);

  // 1) Pre-ReorganizePoi (v1945 / missing DataVersion): top-level "4" list.
  {
    nbt::RootTag root{"", nbt::Tag::makeCompound()};
    nbt::Tag rec = nbt::Tag::makeCompound();
    rec.put("pos", nbt::Tag::makeIntArray({4, 64, 3}));
    rec.put("type", makeStringTag("minecraft:bee_hive"));
    rec.put("free_tickets", makeIntTag(1));
    nbt::Tag recList = nbt::Tag::makeList(10);
    recList.asList().push_back(std::move(rec));
    root.value.put("4", std::move(recList));
    const DecodedPoiChunk decoded =
        decodePoiChunk(nbt::writeRoot(root), -4, 19);
    assert(decoded.status == DecodedPoiChunk::Status::Ok);
    assert(decoded.upgraded);
    assert(decoded.sourceDataVersion == 1945);
    assert(decoded.dataVersion == 4786);
    assert(decoded.sections.size() == 1);
    assert(decoded.sections[0].sectionY == 4);
    assert(!decoded.sections[0].valid);
    assert(decoded.sections[0].entries.size() == 1);
    assert(decoded.sections[0].entries[0].type() == PoiTypeId::Beehive);
    assert(decoded.sections[0].entries[0].freeTickets() == 1);
  }

  // 2) v2975 (between 2218 and 3097): drops unemployed/nitwit, keeps Valid=1 and
  //    free_tickets for surviving records, and upgrades cleanly to 4786 on save.
  {
    const std::vector<std::uint8_t> chunkNbt = makePortalChunkNbt(0, 0);
    region::writeChunkNbt(regionDir, 0, 0, chunkNbt);

    nbt::RootTag poiRoot{"", nbt::Tag::makeCompound()};
    poiRoot.value.put("DataVersion", makeIntTag(2975));
    nbt::Tag sec4 = nbt::Tag::makeCompound();
    sec4.put("Valid", makeByteTag(1));
    nbt::Tag recs = nbt::Tag::makeList(10);
    {
      nbt::Tag composter = nbt::Tag::makeCompound();
      composter.put("pos", nbt::Tag::makeIntArray({4, 64, 3}));
      composter.put("type", makeStringTag("minecraft:farmer"));
      composter.put("free_tickets", makeIntTag(0)); // claimed by a villager!
      recs.asList().push_back(std::move(composter));
    }
    {
      nbt::Tag nitwit = nbt::Tag::makeCompound();
      nitwit.put("pos", nbt::Tag::makeIntArray({5, 64, 3}));
      nitwit.put("type", makeStringTag("minecraft:nitwit"));
      nitwit.put("free_tickets", makeIntTag(1));
      recs.asList().push_back(std::move(nitwit));
    }
    sec4.put("Records", std::move(recs));
    nbt::Tag sections = nbt::Tag::makeCompound();
    sections.put("4", std::move(sec4));
    poiRoot.value.put("Sections", std::move(sections));
    region::writeChunkNbt(poiDir, 0, 0, nbt::writeRoot(poiRoot));

    World world(-64, 320);
    WorldChunkManager manager(world, regionDir, 2);
    (void)manager.setForced(ChunkTicketPos{0, 0}, true);
    assert(waitForChunkLoaded(manager, world, 0, 0));

    // Occupancy preserved (free_tickets == 0, NOT reset to maxTickets == 1)!
    assert(world.pois().getType({4, 64, 3}) == PoiTypeId::Farmer);
    assert(world.pois().freeTickets({4, 64, 3}) == 0);
    assert(!world.pois().exists({5, 64, 3}));
    assert(manager.close().complete);

    // Saved POI file is now upgraded to DataVersion 4786 with occupancy intact.
    const DecodedPoiChunk upgraded = loadPoiChunkFromRegion(poiDir, 0, 0, -4, 19);
    assert(upgraded.status == DecodedPoiChunk::Status::Ok);
    assert(!upgraded.upgraded);
    assert(upgraded.sourceDataVersion == 4786);
    assert(upgraded.sections.size() == 1);
    assert(upgraded.sections[0].entries.size() == 1);
    assert(upgraded.sections[0].entries[0].type() == PoiTypeId::Farmer);
    assert(upgraded.sections[0].entries[0].freeTickets() == 0);
  }

  // 3) v2200 (< 2218 ForcePoiRebuild): Valid=1 forced to Valid=0, reconciliation
  //    runs against terrain blocks and STILL preserves free_tickets!
  {
    nbt::RootTag poiRoot{"", nbt::Tag::makeCompound()};
    poiRoot.value.put("DataVersion", makeIntTag(2200));
    nbt::Tag sec4 = nbt::Tag::makeCompound();
    sec4.put("Valid", makeByteTag(1));
    nbt::Tag recs = nbt::Tag::makeList(10);
    {
      nbt::Tag composter = nbt::Tag::makeCompound();
      composter.put("pos", nbt::Tag::makeIntArray({4, 64, 3}));
      composter.put("type", makeStringTag("minecraft:farmer"));
      composter.put("free_tickets", makeIntTag(0));
      recs.asList().push_back(std::move(composter));
    }
    sec4.put("Records", std::move(recs));
    nbt::Tag sections = nbt::Tag::makeCompound();
    sections.put("4", std::move(sec4));
    poiRoot.value.put("Sections", std::move(sections));
    region::writeChunkNbt(poiDir, 0, 0, nbt::writeRoot(poiRoot));

    World world(-64, 320);
    WorldChunkManager manager(world, regionDir, 2);
    (void)manager.setForced(ChunkTicketPos{0, 0}, true);
    assert(waitForChunkLoaded(manager, world, 0, 0));
    assert(world.pois().getType({4, 64, 3}) == PoiTypeId::Farmer);
    assert(world.pois().freeTickets({4, 64, 3}) == 0);
    assert(world.pois().isSectionValid(0, 0, (64 - (-64)) >> 4));
    assert(manager.close().complete);
  }

  std::filesystem::remove_all(baseDir, ec);
}

void testPoiOnDemandDiskQueriesAndReleaseAcrossUnloadedTerrain(
    const std::filesystem::path &baseDir) {
  std::error_code ec;
  std::filesystem::remove_all(baseDir, ec);
  const std::filesystem::path dir = baseDir / "poi-off-terrain";
  const std::filesystem::path regionDir = dir / "region";
  std::filesystem::create_directories(regionDir);

  region::writeChunkNbt(regionDir, 0, 0, makePortalChunkNbt(0, 0));
  const PoiPos jobPos{4, 64, 3};

  // Phase 1: Load chunk (0, 0), claim the farmer composter POI, then unload
  // terrain completely while keeping WorldChunkManager alive.
  {
    World world(-64, 320);
    WorldChunkManager manager(world, regionDir, 2);
    (void)manager.setForced(ChunkTicketPos{0, 0}, true);
    assert(waitForChunkLoaded(manager, world, 0, 0));
    assert(world.pois().getType(jobPos) == PoiTypeId::Farmer);
    assert(world.pois().acquireTicket(jobPos));
    assert(world.pois().freeTickets(jobPos) == 0);

    // Unload terrain chunk (0, 0) completely.
    (void)manager.setForced(ChunkTicketPos{0, 0}, false);
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < deadline &&
           world.isChunkLoaded(0, 0)) {
      manager.pump();
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    assert(!world.isChunkLoaded(0, 0));
    // Track 4-D Village Retention: PoiStorage retains loaded POI columns and
    // village section distances across terrain unloading when backed by disk.
    assert(world.pois().findColumn(0, 0) != nullptr);
    assert(world.isVillage(Pos{jobPos.x, jobPos.y, jobPos.z}));

    // While terrain is unloaded, range query & lookup see the retained POI.
    std::vector<PoiMatch> found;
    world.pois().collectInRange(PoiPos{8, 64, 8}, 16,
                                poiTypeMask(PoiTypeId::Farmer),
                                PoiOccupancy::IsOccupied, found);
    assert(found.size() == 1);
    assert(found[0].pos == jobPos);
    assert(found[0].freeTickets == 0);
    assert(world.pois().findClosest(PoiPos{8, 64, 8}, 16,
                                    poiTypeMask(PoiTypeId::Farmer),
                                    PoiOccupancy::Any) == jobPos);

    // Villager releases claimed POI while its terrain chunk is unloaded!
    assert(world.pois().releaseTicket(jobPos));
    assert(world.pois().freeTickets(jobPos) == 1);
    manager.pump();
    assert(manager.close().complete);
  }

  // Phase 1b: Cold on-demand disk load when terrain chunk (0, 0) was NEVER
  // loaded in this World instance.
  {
    World coldWorld(-64, 320);
    WorldChunkManager coldMgr(coldWorld, regionDir, 2);
    assert(!coldWorld.isChunkLoaded(0, 0));
    assert(coldWorld.pois().findColumn(0, 0) == nullptr);
    assert(coldWorld.pois().getType(jobPos) == PoiTypeId::Farmer);
    assert(coldWorld.pois().freeTickets(jobPos) == 1);
    assert(coldWorld.pois().acquireTicket(jobPos));
    assert(coldWorld.pois().freeTickets(jobPos) == 0);
    // Keep off-terrain POI flush active even under /save-off!
    coldMgr.setAutoSaveEnabled(false);
    assert(coldWorld.pois().releaseTicket(jobPos));
    coldMgr.pump();
    const DecodedPoiChunk onDiskDuringSaveOff =
        loadPoiChunkFromRegion(dir / "poi", 0, 0, -4, 19);
    assert(onDiskDuringSaveOff.status == DecodedPoiChunk::Status::Ok);
    assert(onDiskDuringSaveOff.sections.size() == 1);
    assert(onDiskDuringSaveOff.sections[0].entries.size() == 1);
    assert(onDiskDuringSaveOff.sections[0].entries[0].freeTickets() == 1);
    assert(coldMgr.close().complete);
  }

  // Phase 2: Fresh World verifies off-terrain releaseTicket persisted to poi/.
  {
    World world2(-64, 320);
    WorldChunkManager manager2(world2, regionDir, 2);
    (void)manager2.setForced(ChunkTicketPos{0, 0}, true);
    assert(waitForChunkLoaded(manager2, world2, 0, 0));
    assert(world2.pois().getType(jobPos) == PoiTypeId::Farmer);
    assert(world2.pois().freeTickets(jobPos) == 1);
    assert(manager2.close().complete);
  }

  std::filesystem::remove_all(baseDir, ec);
}

void testPoiPre1945UpgradeAndInstallRaceAndVillageRetention(
    const std::filesystem::path &baseDir) {
  std::error_code ec;
  std::filesystem::remove_all(baseDir, ec);
  const std::filesystem::path dir = baseDir / "poi-batch-r1";
  const std::filesystem::path regionDir = dir / "region";
  const std::filesystem::path poiDir = dir / "poi";
  std::filesystem::create_directories(regionDir);
  std::filesystem::create_directories(poiDir);

  // 1) S4D-P1-8: Explicit DataVersion < 1945 (e.g. 1631) is accepted and runs
  //    ReorganizePoi + PoiTypeRenameFix + ForcePoiRebuild + PoiTypeRemoveFix.
  {
    nbt::RootTag root{"", nbt::Tag::makeCompound()};
    root.value.put("DataVersion", makeIntTag(1631));
    nbt::Tag rec1 = nbt::Tag::makeCompound();
    rec1.put("pos", nbt::Tag::makeIntArray({4, 64, 3}));
    rec1.put("type", makeStringTag("minecraft:bee_hive"));
    rec1.put("free_tickets", makeIntTag(1));
    nbt::Tag rec2 = nbt::Tag::makeCompound();
    rec2.put("pos", nbt::Tag::makeIntArray({5, 64, 3}));
    rec2.put("type", makeStringTag("minecraft:unemployed"));
    rec2.put("free_tickets", makeIntTag(1));
    nbt::Tag recList = nbt::Tag::makeList(10);
    recList.asList().push_back(std::move(rec1));
    recList.asList().push_back(std::move(rec2));
    root.value.put("4", std::move(recList));
    const DecodedPoiChunk decoded =
        decodePoiChunk(nbt::writeRoot(root), -4, 19);
    assert(decoded.status == DecodedPoiChunk::Status::Ok);
    assert(decoded.sourceDataVersion == 1631);
    assert(decoded.upgraded);
    assert(decoded.dataVersion == 4786);
    assert(decoded.sections.size() == 1);
    assert(!decoded.sections[0].valid);
    assert(decoded.sections[0].entries.size() == 1);
    assert(decoded.sections[0].entries[0].type() == PoiTypeId::Beehive);
    assert(decoded.sections[0].entries[0].freeTickets() == 1);

    // Negative and future DataVersions remain rejected as Unsupported.
    nbt::RootTag neg{"", nbt::Tag::makeCompound()};
    neg.value.put("DataVersion", makeIntTag(-1));
    assert(decodePoiChunk(nbt::writeRoot(neg), -4, 19).status ==
           DecodedPoiChunk::Status::Unsupported);
    nbt::RootTag future{"", nbt::Tag::makeCompound()};
    future.value.put("DataVersion", makeIntTag(9999));
    assert(decodePoiChunk(nbt::writeRoot(future), -4, 19).status ==
           DecodedPoiChunk::Status::Unsupported);
  }

  // 2) Track 4-D POI Install Race: an already-loaded live POI column (even
  //    after being cleanly flushed with dirty == false) MUST NOT be overwritten
  //    by a stale worker-decoded DecodedPoiChunk during async chunk install!
  {
    const PoiPos jobPos{4, 64, 3};
    assert(region::writeChunkNbt(regionDir, 0, 0, makePortalChunkNbt(0, 0)).wrote);
    {
      PoiStorage seedPoi(-64, 320);
      assert(seedPoi.addWithTickets(jobPos, PoiTypeId::Farmer, 0));
      const PoiChunkColumn *col = seedPoi.findColumn(0, 0);
      assert(col != nullptr);
      assert(region::writeChunkNbt(
                 poiDir, 0, 0, encodePoiChunk(0, 0, -4, 24, *col))
                 .wrote);
    }

    class GatedPoiStore final : public RawChunkStore {
    public:
      explicit GatedPoiStore(std::shared_ptr<RawChunkStore> inner)
          : inner_(std::move(inner)) {}
      StoreReadResult readChunk(const ChunkTicketPos &position) override {
        StoreReadResult res;
        {
          std::lock_guard lock(ioMutex_);
          res = inner_->readChunk(position);
        }
        bool shouldBlock = false;
        {
          std::lock_guard lock(gateMutex_);
          if (!firstReadGated_) {
            firstReadGated_ = true;
            shouldBlock = true;
            firstReadCaptured_ = true;
          }
        }
        if (shouldBlock) {
          cv_.notify_all();
          std::unique_lock lock(gateMutex_);
          cv_.wait(lock, [&] { return releaseFirstRead_; });
        }
        return res;
      }
      StoreWriteResult writeChunk(const ChunkTicketPos &position,
                                  std::span<const std::uint8_t> nbt,
                                  int timestampSeconds) override {
        std::lock_guard lock(ioMutex_);
        return inner_->writeChunk(position, nbt, timestampSeconds);
      }
      bool syncAll(std::string *errorOut = nullptr) override {
        std::lock_guard lock(ioMutex_);
        return inner_->syncAll(errorOut);
      }
      void waitForFirstRead() {
        std::unique_lock lock(gateMutex_);
        cv_.wait(lock, [&] { return firstReadCaptured_; });
      }
      void releaseFirstRead() {
        {
          std::lock_guard lock(gateMutex_);
          releaseFirstRead_ = true;
        }
        cv_.notify_all();
      }

    private:
      std::shared_ptr<RawChunkStore> inner_;
      std::mutex ioMutex_;
      std::mutex gateMutex_;
      std::condition_variable cv_;
      bool firstReadGated_ = false;
      bool firstReadCaptured_ = false;
      bool releaseFirstRead_ = false;
    };

    auto terrainStore = std::make_shared<RegionFileStore>(regionDir);
    auto entityStore = std::make_shared<RegionEntityStore>(dir / "entities");
    auto gatedPoiStore = std::make_shared<GatedPoiStore>(
        std::make_shared<RegionFileStore>(poiDir));
    World world(-64, 320);
    WorldChunkManager mgr(world, terrainStore, 2, 10, EntityChunkDataProbe{},
                          entityStore, {}, gatedPoiStore);
    (void)mgr.setForced(ChunkTicketPos{0, 0}, true);

    // Wait until the I/O worker has already read the stale free_tickets=0 bytes.
    gatedPoiStore->waitForFirstRead();

    // While terrain load is still paused in-flight, mutate the off-terrain POI
    // on the main thread AND flush it cleanly so col->dirty becomes false!
    assert(world.pois().releaseTicket(jobPos));
    assert(world.pois().freeTickets(jobPos) == 1);
    mgr.pump();
    const PoiChunkColumn *liveCol = world.pois().findColumn(0, 0);
    assert(liveCol != nullptr && !liveCol->dirty);

    // Release the worker's stale read and let terrain chunk (0, 0) install.
    gatedPoiStore->releaseFirstRead();
    assert(waitForChunkLoaded(mgr, world, 0, 0));
    assert(world.pois().getType(jobPos) == PoiTypeId::Farmer);
    assert(world.pois().freeTickets(jobPos) == 1);
    assert(mgr.close().complete);
  }

  // 3) Track 4-D Village Retention on Terrain Eviction: evicting terrain chunk
  //    (0, 0) keeps its occupied village POI retained in PoiStorage so an active
  //    Raid centered in adjacent loaded chunk (1, 0) stays valid and ongoing!
  {
    assert(region::writeChunkNbt(regionDir, 0, 0, makePortalChunkNbt(0, 0)).wrote);
    assert(region::writeChunkNbt(regionDir, 1, 0, makeEditableChunkNbt(1, 0)).wrote);
    assert(region::writeChunkNbt(regionDir, 2, 0, makeEditableChunkNbt(2, 0)).wrote);
    assert(region::writeChunkNbt(regionDir, 3, 0, makeEditableChunkNbt(3, 0)).wrote);

    World world(-64, 320);
    world.setDifficulty(Difficulty::Normal);
    WorldChunkManager mgr(world, regionDir, 2);
    // Forced ticket at (3, 0) propagates level 31 -> 32 at (2, 0) -> 33 (Full) at (1, 0),
    // while leaving (0, 0) at level 34 once (0, 0) itself is unforced so (0, 0) evicts!
    (void)mgr.setForced(ChunkTicketPos{0, 0}, true);
    (void)mgr.setForced(ChunkTicketPos{3, 0}, true);
    assert(waitForChunkLoaded(mgr, world, 0, 0));
    assert(waitForChunkLoaded(mgr, world, 1, 0));

    // Occupy the Farmer composter in chunk (0, 0) at (4, 64, 3) -> section (0, 4, 0)
    // is a village center (dist 0); adjacent section (1, 4, 0) has dist 1 (isVillage).
    assert(world.pois().acquireTicket(PoiPos{4, 64, 3}));
    const Pos raidCenter{20, 64, 4}; // in chunk (1, 0), section (1, 4, 0)
    assert(world.pois().sectionsToVillage(PoiPos{raidCenter.x, raidCenter.y, raidCenter.z}) == 1);
    assert(world.isVillage(raidCenter));

    auto player = std::make_shared<ServerPlayer>(
        world, Vec3{20.5, 64.0, 4.5}, "VillageRetainTester");
    player->spectator = false;
    player->creative = false;
    world.addEntity(player);
    Raid *raid = world.raids().createOrExtendRaid(world, *player, raidCenter);
    assert(raid != nullptr && raid->status() == RaidStatus::Ongoing);

    // Evict terrain chunk (0, 0) while keeping chunk (1, 0) loaded!
    (void)mgr.setForced(ChunkTicketPos{0, 0}, false);
    assert(waitForChunkEvicted(mgr, world, 0, 0));
    assert(!world.isChunkLoaded(0, 0));
    assert(world.isChunkLoaded(1, 0));

    // Village distance and Raid remain valid across terrain eviction!
    assert(world.pois().sectionsToVillage(PoiPos{raidCenter.x, raidCenter.y, raidCenter.z}) == 1);
    assert(world.isVillage(raidCenter));
    raid->tick(world);
    assert(raid->status() == RaidStatus::Ongoing && !raid->isStopped());
    assert(mgr.close().complete);
  }

  std::filesystem::remove_all(baseDir, ec);
}

} // namespace

int main(int argc, char **argv) {
  const std::filesystem::path scratch =
      (argc > 1)
          ? std::filesystem::path(argv[1])
          : (std::filesystem::temp_directory_path() / "redstone-poi-test");

  testAllVanillaPoiTypesAndMasks();
  testDenseSectionUpgradeAndTypeMasks();
  testTicketsAndSpatialQueries();
  testFindClosestPortalSemantics();
  testRegionCodecAndValidZeroReconciliation(scratch);
  testWorldIntegrationAndDimensionIsolation(scratch / "managed");
  testAsyncPoiMcaPersistenceAndTicketPreservation(scratch / "async-persist");
  testTicketOnlyMutationSavesAndSurvivesReload(scratch / "ticket-only");
  testValidFalseReconciliationOnAsyncLoad(scratch / "reconcile-valid-false");
  testMultiDimensionAndMissingPoiDirInteraction(scratch / "multi-dim");
  testPoiOlderDataVersionUpgradesAndOccupancyPreservation(scratch / "upgrade");
  testPoiOnDemandDiskQueriesAndReleaseAcrossUnloadedTerrain(
      scratch / "off-terrain");
  testPoiPre1945UpgradeAndInstallRaceAndVillageRetention(scratch / "batch-r1");

  std::cout << "poi tests passed\n";
  return 0;
}
