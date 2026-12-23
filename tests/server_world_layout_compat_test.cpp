#include "tuff/commands/command.hpp"
#include "tuff/core/asset_locator.hpp"
#include "tuff/core/nbt.hpp"
#include "tuff/world/chunk/data_fixer.hpp"
#include "tuff/world/chunk/region.hpp"
#include "tuff/world/chunk/storage.hpp"
#include "tuff/world/level/advancement_system.hpp"
#include "tuff/world/level/player_data_storage.hpp"
#include "tuff/world/level/saved_data.hpp"
#include "tuff/world/level/server_worlds.hpp"
#include "tuff/world/level/stats_counter.hpp"
#include "tuff/world/levelgen/generator_factory.hpp"
#include "tuff/world/scores/boss_bar.hpp"
#include "tuff/world/storage/world_compat.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/storage/world_layout.hpp"
#include "tuff/world/storage/world_upgrader.hpp"

#include "tuff/core/json.hpp"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace tuff;
using namespace tuff::storage;

void require(bool cond, const std::string &msg) {
  if (!cond)
    throw std::runtime_error("server_world_layout_compat_test FAILED: " + msg);
}

std::vector<std::uint8_t> readFileBytes(const std::filesystem::path &p) {
  std::ifstream in(p, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void writeTextFile(const std::filesystem::path &p, std::string_view text) {
  std::filesystem::create_directories(p.parent_path());
  std::ofstream out(p, std::ios::binary | std::ios::trunc);
  out.write(text.data(), static_cast<std::streamsize>(text.size()));
  require(static_cast<bool>(out), "writeTextFile failed: " + p.string());
}

using DiskSnapshot = std::map<std::string, std::vector<std::uint8_t>>;

DiskSnapshot captureTreeSnapshot(const std::filesystem::path &root) {
  DiskSnapshot snap;
  std::error_code ec;
  if (!std::filesystem::exists(root, ec))
    return snap;
  for (const auto &entry :
       std::filesystem::recursive_directory_iterator(root, ec)) {
    if (ec)
      break;
    const std::string rel = entry.path().lexically_relative(root).generic_string();
    if (entry.is_directory(ec)) {
      snap.emplace(rel + "/", std::vector<std::uint8_t>{});
    } else if (entry.is_regular_file(ec)) {
      snap.emplace(rel, readFileBytes(entry.path()));
    }
  }
  return snap;
}

void writeLevelDat(const std::filesystem::path &path,
                   std::int32_t dataVersion,
                   std::optional<std::int32_t> levelVersion,
                   std::vector<std::string> enabledPacks = {"vanilla"},
                   std::vector<std::string> enabledFeatures = {"minecraft:vanilla"}) {
  nbt::RootTag root;
  root.name = "";
  root.value = nbt::Tag::makeCompound();
  nbt::Tag data = nbt::Tag::makeCompound();
  data.put("DataVersion", nbt::Tag::makeInt(dataVersion));
  if (levelVersion.has_value())
    data.put("version", nbt::Tag::makeInt(*levelVersion));
  data.put("Time", nbt::Tag::makeLong(123));
  data.put("LevelName", nbt::Tag::makeString("CompatWorld"));

  nbt::Tag packs = nbt::Tag::makeCompound();
  std::vector<nbt::Tag> en;
  for (const auto &p : enabledPacks)
    en.push_back(nbt::Tag::makeString(p));
  packs.put("Enabled",
            nbt::Tag::makeList(en.empty() ? 0 : 8, std::move(en)));
  packs.put("Disabled", nbt::Tag::makeList(0));
  data.put("DataPacks", std::move(packs));

  std::vector<nbt::Tag> feats;
  for (const auto &f : enabledFeatures)
    feats.push_back(nbt::Tag::makeString(f));
  data.put("enabled_features",
           nbt::Tag::makeList(feats.empty() ? 0 : 8, std::move(feats)));

  root.value.put("Data", std::move(data));
  saved_data::writeGzipNbtAtomic(path, root, false);
}

nbt::RootTag makeChunkDoc(int cx, int cz, std::int32_t dv) {
  nbt::RootTag root;
  root.name = "";
  root.value = nbt::Tag::makeCompound();
  root.value.put("DataVersion", nbt::Tag::makeInt(dv));
  if (dv < 2842) {
    nbt::Tag level = nbt::Tag::makeCompound();
    level.put("xPos", nbt::Tag::makeInt(cx));
    level.put("zPos", nbt::Tag::makeInt(cz));
    level.put("Status", nbt::Tag::makeString("full"));
    nbt::Tag sec = nbt::Tag::makeCompound();
    sec.put("Y", nbt::Tag::makeByte(0));
    std::vector<nbt::Tag> pal;
    nbt::Tag pe = nbt::Tag::makeCompound();
    pe.put("Name", nbt::Tag::makeString("minecraft:stone"));
    pal.push_back(std::move(pe));
    sec.put("Palette", nbt::Tag::makeList(10, std::move(pal)));
    sec.put("BlockStates", nbt::Tag::makeLongArray(std::vector<std::int64_t>(256, 0)));
    std::vector<nbt::Tag> secs;
    secs.push_back(std::move(sec));
    level.put("Sections", nbt::Tag::makeList(10, std::move(secs)));
    root.value.put("Level", std::move(level));
  } else {
    root.value.put("xPos", nbt::Tag::makeInt(cx));
    root.value.put("zPos", nbt::Tag::makeInt(cz));
    root.value.put("yPos", nbt::Tag::makeInt(-4));
    root.value.put("Status", nbt::Tag::makeString("minecraft:full"));
    nbt::Tag sec = nbt::Tag::makeCompound();
    sec.put("Y", nbt::Tag::makeByte(0));
    nbt::Tag bs = nbt::Tag::makeCompound();
    std::vector<nbt::Tag> pal;
    nbt::Tag pe = nbt::Tag::makeCompound();
    pe.put("Name", nbt::Tag::makeString("minecraft:stone"));
    pal.push_back(std::move(pe));
    bs.put("palette", nbt::Tag::makeList(10, std::move(pal)));
    sec.put("block_states", std::move(bs));
    std::vector<nbt::Tag> secs;
    secs.push_back(std::move(sec));
    root.value.put("sections", nbt::Tag::makeList(10, std::move(secs)));
  }
  return root;
}

void writeRegionChunk(const std::filesystem::path &regionDir,
                      int cx,
                      int cz,
                      std::int32_t dv) {
  const auto bytes = nbt::writeRoot(makeChunkDoc(cx, cz, dv));
  const auto wr = region::writeChunkNbt(regionDir, cx, cz, bytes, 100);
  require(wr.wrote, "failed writing test chunk");
}

void makeValidAssetTree(const std::filesystem::path &root,
                        bool withManifest = true,
                        std::int32_t manifestDv = 4786) {
  std::filesystem::create_directories(root / "protocol775");
  std::filesystem::create_directories(root / "worldgen26_1");
  std::filesystem::create_directories(root / "loot26_1");
  if (withManifest) {
    writeTextFile(root / ".tuff-assets-manifest.json",
                  "{\"version\":\"26.1\",\"data_version\":" +
                      std::to_string(manifestDv) +
                      ",\"required\":[\"protocol775\",\"worldgen26_1\",\"loot26_1\"]}");
  }
}

void testWorldLayoutDetectionAndAccessors(const std::filesystem::path &scratch) {
  // 1. Empty (must not create directory or files!)
  const auto missingDir = scratch / "layout_nonexistent";
  const WorldLayout emptyMissing = WorldLayout::detect(missingDir);
  require(emptyMissing.kind() == LayoutKind::Empty,
          "nonexistent world dir must detect as Empty");
  require(!std::filesystem::exists(missingDir),
          "WorldLayout::detect must NEVER create nonexistent world dir");

  const auto emptyDir = scratch / "layout_empty";
  std::filesystem::create_directories(emptyDir);
  const DiskSnapshot emptySnap = captureTreeSnapshot(emptyDir);
  const WorldLayout emptyLayout = WorldLayout::detect(emptyDir);
  require(emptyLayout.kind() == LayoutKind::Empty, "empty dir -> Empty");
  require(captureTreeSnapshot(emptyDir) == emptySnap,
          "WorldLayout::detect must not touch disk");

  // 2. Canonical 26.1 path accessors
  const std::string uuid = "12345678-1234-5678-9abc-1234567890ab";
  require(emptyLayout.levelDat() == emptyDir / "level.dat", "levelDat path");
  require(emptyLayout.levelDatOld() == emptyDir / "level.dat_old",
          "levelDatOld path");
  require(emptyLayout.sessionLock() == emptyDir / "session.lock",
          "sessionLock path");
  require(emptyLayout.playerData(uuid) ==
              emptyDir / "players" / "data" / (uuid + ".dat"),
          "playerData path");
  require(emptyLayout.playerDataOld(uuid) ==
              emptyDir / "players" / "data" / (uuid + ".dat_old"),
          "playerDataOld path");
  require(emptyLayout.playerStats(uuid) ==
              emptyDir / "players" / "stats" / (uuid + ".json"),
          "playerStats path");
  require(emptyLayout.playerAdvancements(uuid) ==
              emptyDir / "players" / "advancements" / (uuid + ".json"),
          "playerAdvancements path");
  require(emptyLayout.globalSavedData("minecraft", "weather") ==
              emptyDir / "data" / "minecraft" / "weather.dat",
          "globalSavedData path");
  require(emptyLayout.dimensionRoot("minecraft:overworld") ==
              emptyDir / "dimensions" / "minecraft" / "overworld",
          "dimensionRoot overworld");
  require(emptyLayout.regionDir("minecraft:the_nether") ==
              emptyDir / "dimensions" / "minecraft" / "the_nether" / "region",
          "regionDir nether");
  require(emptyLayout.entitiesDir("minecraft:the_end") ==
              emptyDir / "dimensions" / "minecraft" / "the_end" / "entities",
          "entitiesDir end");
  require(emptyLayout.poiDir("custom:sky/island") ==
              emptyDir / "dimensions" / "custom" / "sky" / "island" / "poi",
          "poiDir custom");
  require(emptyLayout.dimensionSavedData("minecraft:the_end",
                                         "ender_dragon_fight") ==
              emptyDir / "dimensions" / "minecraft" / "the_end" / "data" /
                  "minecraft" / "ender_dragon_fight.dat",
          "dimensionSavedData path");
  require(emptyLayout.datapacksDir() == emptyDir / "datapacks",
          "datapacksDir path");
  require(emptyLayout.generatedDir() == emptyDir / "generated",
          "generatedDir path");

  // 3. Modern26_1 (even if an empty legacy dir exists with no .mca/.dat files)
  const auto modernDir = scratch / "layout_modern";
  std::filesystem::create_directories(modernDir / "playerdata");
  writeLevelDat(modernDir / "level.dat", 4786, 19133);
  const WorldLayout modernLayout = WorldLayout::detect(modernDir);
  require(modernLayout.kind() == LayoutKind::Modern26_1,
          "DV>=4772 with empty legacy dir -> Modern26_1");

  // 4. LegacyPre4772
  const auto legacyDir = scratch / "layout_legacy";
  std::filesystem::create_directories(legacyDir / "region");
  writeLevelDat(legacyDir / "level.dat", 3953, 19133);
  const WorldLayout legacyLayout = WorldLayout::detect(legacyDir);
  require(legacyLayout.kind() == LayoutKind::LegacyPre4772,
          "DV<4772 -> LegacyPre4772");

  // 5. Mixed (DV >= 4772 + non-empty legacy dir containing .mca or .dat)
  const auto mixedDir = scratch / "layout_mixed";
  writeLevelDat(mixedDir / "level.dat", 4786, 19133);
  writeTextFile(mixedDir / "playerdata" / (uuid + ".dat"), "stub");
  const WorldLayout mixedLayout = WorldLayout::detect(mixedDir);
  require(mixedLayout.kind() == LayoutKind::Mixed,
          "DV>=4772 + playerdata/*.dat -> Mixed");
  require(!mixedLayout.legacyArtifacts().empty(),
          "Mixed must record legacyArtifacts");

  const auto mixedMcaDir = scratch / "layout_mixed_mca";
  writeLevelDat(mixedMcaDir / "level.dat", 4786, 19133);
  writeRegionChunk(mixedMcaDir / "DIM-1" / "region", 0, 0, 4786);
  require(WorldLayout::detect(mixedMcaDir).kind() == LayoutKind::Mixed,
          "DV>=4772 + DIM-1/region/*.mca -> Mixed");

  // 6. PlayerDataStorage / ServerStatsCounter / PlayerAdvancements paths
  const PlayerDataStorage pds(modernDir);
  require(pds.playerDataDirectory() == modernDir / "players" / "data",
          "PlayerDataStorage uses players/data");
  require(pds.playerFilePath(uuid) ==
              modernDir / "players" / "data" / (uuid + ".dat"),
          "PlayerDataStorage::playerFilePath uses players/data/<uuid>.dat");
  require(ServerStatsCounter::statsFilePath(modernDir, uuid) ==
              modernDir / "players" / "stats" / (uuid + ".json"),
          "ServerStatsCounter::statsFilePath uses players/stats/<uuid>.json");
  require(adv::PlayerAdvancements::advancementFilePath(modernDir, uuid) ==
              modernDir / "players" / "advancements" / (uuid + ".json"),
          "PlayerAdvancements::advancementFilePath uses players/advancements/<uuid>.json");
}

void testWorldCompatReportGates(const std::filesystem::path &scratch) {
  const auto assetsDir = scratch / "compat_assets";
  makeValidAssetTree(assetsDir, true, 4786);
  const AssetLocatorResult goodAssets =
      AssetLocator::validateRoot(assetsDir, AssetSource::Cli);
  require(goodAssets.ok, "goodAssets must validate");

  AssetLocatorResult badAssets;
  badAssets.ok = false;
  badAssets.errorMessage = "missing loot26_1";

  // 1. Tier A (A_ReadWrite, exit 0)
  {
    const auto dir = scratch / "compat_entities";
    require(ensureWorldDirectory(dir, 4242), "create entity test world");
    const auto layout = WorldLayout::detect(dir);
    auto root = entity_codec::emptyEntityRoot(0, 0);
    auto cart = nbt::Tag::makeCompound();
    cart.put("id", nbt::Tag::makeString("minecraft:minecart"));
    cart.put("UUID", nbt::Tag::makeIntArray({1, 2, 3, 4}));
    cart.put("Pos", nbt::Tag::makeList(6, {nbt::Tag::makeDouble(1),
        nbt::Tag::makeDouble(64), nbt::Tag::makeDouble(1)}));
    auto child = cart;
    child.put("id", nbt::Tag::makeString("minecraft:pig"));
    child.put("UUID", nbt::Tag::makeIntArray({5, 6, 7, 8}));
    child.put("variant", nbt::Tag::makeString("minecraft:temperate"));
    child.put("sound_variant", nbt::Tag::makeString("minecraft:classic"));
    for (bool bad : {false, true}) {
      if (bad)
        child.put("unmodeled_test_key", nbt::Tag::makeString("retain me"));
      cart.put("Passengers", nbt::Tag::makeList(10, {child}));
      root.value.put("Entities", nbt::Tag::makeList(10, {cart}));
      const auto bytes = nbt::writeRoot(root);
      const auto path = layout.entitiesDir("minecraft:overworld");
      require(region::writeChunkNbt(path, 0, 0, bytes, 100).wrote, "write entities");
      for (bool full : {false, true}) {
        auto rep = assessWorld(layout, &goodAssets, AccessIntent::CheckOnly, full);
        require(rep.sampledEntityChunks == 1, "entity-only region was not checked");
        require(rep.tier == (bad ? CompatTier::D_Refuse : CompatTier::A_ReadWrite),
                "entity preflight: " + rep.formatText());
        if (bad)
          require(rep.formatText().find("unmodeled_test_key") != std::string::npos,
                  "report the rejected passenger field");
        require(region::readChunkNbt(path, 0, 0).nbt == bytes, "preflight wrote data");
      }
    }
  }
  const auto dirA = scratch / "compat_A";
  require(ensureWorldDirectory(dirA, 4242), "ensureWorldDirectory dirA");
  writeRegionChunk(WorldLayout(dirA).regionDir("minecraft:overworld"), 0, 0,
                   4786);
  const WorldLayout layoutA = WorldLayout::detect(dirA);
  const WorldCompatReport repA =
      assessWorld(layoutA, &goodAssets, AccessIntent::ReadWrite, false, false);
  require(repA.tier == CompatTier::A_ReadWrite && repA.exitCode() == 0,
          "26.1 world must assess as Tier A (exit 0)");
  require(repA.levelVersion == 19133 && repA.dataVersion == 4786,
          "Tier A reports version 19133 and DV 4786");
  require(repA.chunkDvMin == 4786 && repA.chunkDvMax == 4786 &&
              repA.sampledChunks == 1,
          "Tier A reports sampled chunk DV 4786");
  require(!repA.formatText().empty(), "formatText non-empty");
  {
    std::string err;
    const std::string rawJson = repA.formatJson();
    JsonDoc doc = JsonDoc::parse(rawJson, &err);
    require(doc && doc.root().isObject() &&
                doc.root()["tier"].asStringView() == "A_ReadWrite",
            "formatJson produces valid JSON");
  }

  // 2. Tier B (B_ReadOnly, exit 10): unknown datapack, unknown feature, custom dim, explicit ReadOnly
  const auto dirBPack = scratch / "compat_B_pack";
  writeLevelDat(dirBPack / "level.dat", 4786, 19133,
                {"vanilla", "custom:unknown_pack"}, {"minecraft:vanilla"});
  const WorldCompatReport repBPack = assessWorld(
      WorldLayout::detect(dirBPack), &goodAssets, AccessIntent::ReadWrite);
  require(repBPack.tier == CompatTier::B_ReadOnly &&
              repBPack.exitCode() == 10 &&
              !repBPack.unknownDataPacks.empty(),
          "unknown DataPacks.Enabled must trigger Tier B");

  const auto dirBFeat = scratch / "compat_B_feat";
  writeLevelDat(dirBFeat / "level.dat", 4786, 19133, {"vanilla"},
                {"minecraft:vanilla", "minecraft:experimental_magic"});
  const WorldCompatReport repBFeat = assessWorld(
      WorldLayout::detect(dirBFeat), &goodAssets, AccessIntent::ReadWrite);
  require(repBFeat.tier == CompatTier::B_ReadOnly &&
              !repBFeat.unknownFeatures.empty(),
          "unknown enabled_features must trigger Tier B");

  const auto dirBDim = scratch / "compat_B_dim";
  writeLevelDat(dirBDim / "level.dat", 4786, 19133);
  writeRegionChunk(WorldLayout(dirBDim).regionDir("custom:moon"), 0, 0, 4786);
  const WorldCompatReport repBDim = assessWorld(
      WorldLayout::detect(dirBDim), &goodAssets, AccessIntent::ReadWrite);
  require(repBDim.tier == CompatTier::B_ReadOnly &&
              !repBDim.unmodeledDimensions.empty(),
          "unmodeled custom dimension must trigger Tier B");

  const WorldCompatReport repBExplicit =
      assessWorld(layoutA, &goodAssets, AccessIntent::ReadOnly, false, true);
  require(repBExplicit.tier == CompatTier::B_ReadOnly &&
              repBExplicit.lockConflict && !repBExplicit.warnings.empty(),
          "explicit ReadOnly with lock held warns and returns Tier B");

  // 3. Tier C (C_NeedsUpgrade, exit 20) + disk byte immutability check
  const auto dirC = scratch / "compat_C";
  writeLevelDat(dirC / "level.dat", 3953, 19133);
  writeRegionChunk(dirC / "region", 0, 0, 3953);
  const DiskSnapshot snapCBefore = captureTreeSnapshot(dirC);
  const WorldCompatReport repC = assessWorld(
      WorldLayout::detect(dirC), &goodAssets, AccessIntent::ReadWrite, true);
  require(repC.tier == CompatTier::C_NeedsUpgrade && repC.exitCode() == 20,
          "DV 3953 legacy world must assess as Tier C (exit 20)");
  require(captureTreeSnapshot(dirC) == snapCBefore,
          "Tier C assessWorld must NEVER modify disk bytes");

  // Mixed chunk DV in Modern26_1 world -> Tier C
  const auto dirCMixedChunks = scratch / "compat_C_chunks";
  require(ensureWorldDirectory(dirCMixedChunks, 7), "ensure dirCMixedChunks");
  writeRegionChunk(WorldLayout(dirCMixedChunks).regionDir("minecraft:overworld"),
                   0, 0, 4786);
  writeRegionChunk(WorldLayout(dirCMixedChunks).regionDir("minecraft:overworld"),
                   1, 0, 2230);
  const DiskSnapshot snapCMixedBefore = captureTreeSnapshot(dirCMixedChunks);
  const WorldCompatReport repCMixed =
      assessWorld(WorldLayout::detect(dirCMixedChunks), &goodAssets,
                  AccessIntent::CheckOnly, true);
  require(repCMixed.tier == CompatTier::C_NeedsUpgrade &&
              repCMixed.chunkDvMin == 2230 && repCMixed.chunkDvMax == 4786,
          "mixed chunk DVs must trigger Tier C with accurate min/max");
  require(captureTreeSnapshot(dirCMixedChunks) == snapCMixedBefore,
          "Tier C mixed-chunk assessWorld must NEVER modify disk bytes");

  // 4. Tier D (D_Refuse, exit 30) + disk byte immutability check
  // 4a. Future DataVersion 4900
  const auto dirDFuture = scratch / "compat_D_future";
  writeLevelDat(dirDFuture / "level.dat", 4900, 19133);
  const DiskSnapshot snapDFutureBefore = captureTreeSnapshot(dirDFuture);
  const WorldCompatReport repDFuture =
      assessWorld(WorldLayout::detect(dirDFuture), &goodAssets,
                  AccessIntent::ReadWrite);
  require(repDFuture.tier == CompatTier::D_Refuse && repDFuture.exitCode() == 30,
          "DV 4900 must trigger Tier D (exit 30)");
  require(captureTreeSnapshot(dirDFuture) == snapDFutureBefore,
          "Tier D future DV must NEVER modify disk bytes");

  // 4b. Invalid/missing level.dat version
  const auto dirDBadVer = scratch / "compat_D_badver";
  writeLevelDat(dirDBadVer / "level.dat", 4786, std::nullopt);
  const DiskSnapshot snapDBadVerBefore = captureTreeSnapshot(dirDBadVer);
  const WorldCompatReport repDBadVer =
      assessWorld(WorldLayout::detect(dirDBadVer), &goodAssets,
                  AccessIntent::ReadWrite);
  require(repDBadVer.tier == CompatTier::D_Refuse,
          "missing level.dat version must trigger Tier D");
  require(captureTreeSnapshot(dirDBadVer) == snapDBadVerBefore,
          "Tier D bad version must NEVER modify disk bytes");

  // 4c. Mixed layout
  const auto dirDMixed = scratch / "compat_D_mixed";
  writeLevelDat(dirDMixed / "level.dat", 4786, 19133);
  writeRegionChunk(dirDMixed / "region", 0, 0, 4786);
  const DiskSnapshot snapDMixedBefore = captureTreeSnapshot(dirDMixed);
  const WorldCompatReport repDMixed =
      assessWorld(WorldLayout::detect(dirDMixed), &goodAssets,
                  AccessIntent::ReadWrite);
  require(repDMixed.tier == CompatTier::D_Refuse,
          "Mixed layout must trigger Tier D");
  require(captureTreeSnapshot(dirDMixed) == snapDMixedBefore,
          "Tier D mixed layout must NEVER modify disk bytes");

  // 4d. Below DataFixer floor (< 100)
  const auto dirDLowDv = scratch / "compat_D_lowdv";
  writeLevelDat(dirDLowDv / "level.dat", 50, 19133);
  require(assessWorld(WorldLayout::detect(dirDLowDv), &goodAssets,
                      AccessIntent::CheckOnly)
                  .tier == CompatTier::D_Refuse,
          "DV < 100 must trigger Tier D");

  // 4e. Missing assets / lock conflict
  require(assessWorld(layoutA, &badAssets, AccessIntent::ReadWrite).tier ==
              CompatTier::D_Refuse,
          "invalid assets must trigger Tier D");
  require(assessWorld(layoutA, &goodAssets, AccessIntent::ReadWrite, false,
                      true)
                  .tier == CompatTier::D_Refuse,
          "lockHeldByOther with ReadWrite must trigger Tier D");

  // 4f. level.dat_old fallback
  const auto dirOldFallback = scratch / "compat_old_fallback";
  writeLevelDat(dirOldFallback / "level.dat_old", 4786, 19133);
  const WorldCompatReport repOld =
      assessWorld(WorldLayout::detect(dirOldFallback), &goodAssets,
                  AccessIntent::CheckOnly);
  require(repOld.tier == CompatTier::A_ReadWrite && repOld.usedLevelDatOld,
          "missing level.dat falls back to level.dat_old");
}

void buildLegacyWorldFixture(const std::filesystem::path &worldDir,
                             std::string_view uuid) {
  std::filesystem::remove_all(worldDir);
  std::filesystem::create_directories(worldDir);

  // Legacy playerdata / stats / advancements
  {
    nbt::RootTag playerDoc;
    playerDoc.name = "";
    playerDoc.value = nbt::Tag::makeCompound();
    playerDoc.value.put("DataVersion", nbt::Tag::makeInt(2230));
    playerDoc.value.put("UUIDMost", nbt::Tag::makeLong(0x1234567812345678LL));
    playerDoc.value.put("UUIDLeast",
                        nbt::Tag::makeLong(static_cast<std::int64_t>(0x9abc1234567890abULL)));
    saved_data::writeGzipNbtAtomic(
        worldDir / "playerdata" / (std::string(uuid) + ".dat"), playerDoc,
        false);
    writeTextFile(worldDir / "stats" / (std::string(uuid) + ".json"),
                  "{\"stats\":{},\"DataVersion\":2230}");
    writeTextFile(worldDir / "advancements" / (std::string(uuid) + ".json"),
                  "{\"DataVersion\":2230}");
  }

  // Legacy region dirs (Overworld, Nether DIM-1, End DIM1) with DV 2230 chunks
  writeRegionChunk(worldDir / "region", 0, 0, 2230);
  writeRegionChunk(worldDir / "DIM-1" / "region", 0, 0, 2230);
  writeRegionChunk(worldDir / "DIM1" / "region", 0, 0, 2230);

  // Legacy level.dat (DV 2230, version 19133) with embedded weather/border/dragon/boss/wgs/gamerules
  nbt::RootTag lvl;
  lvl.name = "";
  lvl.value = nbt::Tag::makeCompound();
  nbt::Tag data = nbt::Tag::makeCompound();
  data.put("DataVersion", nbt::Tag::makeInt(2230));
  data.put("version", nbt::Tag::makeInt(19133));
  data.put("Time", nbt::Tag::makeLong(999));
  data.put("LevelName", nbt::Tag::makeString("LegacyFixture"));
  data.put("Difficulty", nbt::Tag::makeByte(3));
  data.put("SpawnX", nbt::Tag::makeInt(4));
  data.put("SpawnY", nbt::Tag::makeInt(64));
  data.put("SpawnZ", nbt::Tag::makeInt(-4));
  data.put("clearWeatherTime", nbt::Tag::makeInt(0));
  data.put("rainTime", nbt::Tag::makeInt(321));
  data.put("thunderTime", nbt::Tag::makeInt(123));
  data.put("raining", nbt::Tag::makeByte(1));
  data.put("thundering", nbt::Tag::makeByte(0));
  data.put("BorderCenterX", nbt::Tag::makeDouble(80.0));
  data.put("BorderCenterZ", nbt::Tag::makeDouble(-160.0));
  data.put("BorderSize", nbt::Tag::makeDouble(500.0));

  nbt::Tag df = nbt::Tag::makeCompound();
  df.put("DragonKilled", nbt::Tag::makeByte(1));
  data.put("DragonFight", std::move(df));

  nbt::Tag wgs = nbt::Tag::makeCompound();
  wgs.put("seed", nbt::Tag::makeLong(777888999LL));
  wgs.put("generate_features", nbt::Tag::makeByte(0));
  wgs.put("custom_wgs_unknown", nbt::Tag::makeString("keep_me"));
  data.put("WorldGenSettings", std::move(wgs));

  nbt::Tag rules = nbt::Tag::makeCompound();
  rules.put("keepInventory", nbt::Tag::makeString("true"));
  data.put("GameRules", std::move(rules));

  lvl.value.put("Data", std::move(data));
  saved_data::writeGzipNbtAtomic(worldDir / "level.dat", lvl, false);
}

void testWorldUpgraderAndRollback(const std::filesystem::path &scratch) {
  const std::string uuid = "12345678-1234-5678-9abc-1234567890ab";
  const auto backupsDir = scratch / "backups";

  // 1. Rollback safety on fault injection during directory migration, chunk upgrade, and before level.dat
  for (UpgradeFaultPoint fault : {UpgradeFaultPoint::DuringDirMigration,
                                  UpgradeFaultPoint::DuringChunkUpgrade,
                                  UpgradeFaultPoint::BeforeWriteLevelDat}) {
    const auto failWorld =
        scratch / ("upgrade_fault_" + std::to_string(static_cast<int>(fault)));
    buildLegacyWorldFixture(failWorld, uuid);
    const DiskSnapshot before = captureTreeSnapshot(failWorld);

    WorldUpgradeOptions opts;
    opts.worldRoot = failWorld;
    opts.backupsDir = backupsDir;
    opts.testFaultPoint = fault;
    const WorldUpgradeResult res = WorldUpgrader::run(opts);
    require(!res.ok && res.rolledBack,
            "fault-injected upgrade must fail and roll back");
    require(!res.backupArchivePath.empty() &&
                std::filesystem::exists(res.backupArchivePath),
            "backup zip must remain present after rollback");
    require(WorldLayout::detect(failWorld).kind() == LayoutKind::LegacyPre4772,
            "rolled-back world must remain LegacyPre4772 (never Mixed)");
    require(captureTreeSnapshot(failWorld) == before,
            "rolled-back world disk bytes must match pre-upgrade snapshot");
  }

  // 2. Full successful --forceUpgrade
  const auto upWorld = scratch / "upgrade_success";
  buildLegacyWorldFixture(upWorld, uuid);
  std::size_t progressCalls = 0;
  WorldUpgradeOptions opts;
  opts.worldRoot = upWorld;
  opts.backupsDir = backupsDir;
  opts.progressCallback = [&](const UpgradeProgress &) { ++progressCalls; };
  const WorldUpgradeResult res = WorldUpgrader::run(opts);
  require(res.ok && !res.rolledBack, "WorldUpgrader::run must succeed");
  require(progressCalls > 0, "progressCallback must fire");
  require(res.upgradedChunks == 3, "must upgrade 3 chunks across 3 dimensions");
  require(std::filesystem::exists(res.backupArchivePath) &&
              res.backupArchivePath.extension() == ".zip",
          "backup zip created");

  const WorldLayout postLayout = WorldLayout::detect(upWorld);
  require(postLayout.kind() == LayoutKind::Modern26_1,
          "upgraded world must be Modern26_1");
  require(!std::filesystem::exists(upWorld / "playerdata") &&
              !std::filesystem::exists(upWorld / "stats") &&
              !std::filesystem::exists(upWorld / "advancements") &&
              !std::filesystem::exists(upWorld / "region") &&
              !std::filesystem::exists(upWorld / "DIM-1") &&
              !std::filesystem::exists(upWorld / "DIM1"),
          "legacy directories must be removed after upgrade");
  require(std::filesystem::exists(postLayout.playerData(uuid)) &&
              std::filesystem::exists(postLayout.playerStats(uuid)) &&
              std::filesystem::exists(postLayout.playerAdvancements(uuid)),
          "player files migrated to players/{data,stats,advancements}");
  require(std::filesystem::exists(
              postLayout.globalSavedData("minecraft", "weather")) &&
              std::filesystem::exists(
                  postLayout.globalSavedData("minecraft", "game_rules")) &&
              std::filesystem::exists(
                  postLayout.globalSavedData("minecraft", "world_gen_settings")),
          "SavedData files extracted from legacy level.dat");

  // Verify Nether world_border center divided by 8
  const auto netherWb = saved_data::readGzipNbt(postLayout.dimensionSavedData(
      "minecraft:the_nether", "minecraft", "world_border"));
  require(netherWb.has_value() &&
              netherWb->value.get("data")->get("center_x")->asReal() == 10.0 &&
              netherWb->value.get("data")->get("center_z")->asReal() == -20.0,
          "Nether world_border center coordinates divided by 8");

  // Verify world_gen_settings.dat migrated generate_features -> generate_structures and preserved unknown field
  const auto wgsDoc = saved_data::readGzipNbt(
      postLayout.globalSavedData("minecraft", "world_gen_settings"));
  require(wgsDoc.has_value(), "world_gen_settings.dat exists");
  const nbt::Tag *wgsData = wgsDoc->value.get("data");
  require(wgsData && wgsData->get("generate_structures") &&
              wgsData->get("generate_structures")->asNumber() == 0 &&
              !wgsData->get("generate_features"),
          "generate_features migrated to generate_structures");
  require(wgsData->get("custom_wgs_unknown") &&
              wgsData->get("custom_wgs_unknown")->asStringView() == "keep_me",
          "unknown world_gen_settings field preserved");

  // Verify upgraded world passes Tier A gate!
  const WorldCompatReport postReport =
      assessWorld(postLayout, nullptr, AccessIntent::ReadWrite, true, false);
  require(postReport.tier == CompatTier::A_ReadWrite &&
              postReport.chunkDvMin == 4786 && postReport.chunkDvMax == 4786,
          "upgraded world passes Tier A gate with all chunks at DV 4786");
}

void testAssetLocatorChain(const std::filesystem::path &scratch) {
  const auto cliDir = scratch / "assets_cli";
  const auto envDir = scratch / "assets_env";
  const auto tomlDir = scratch / "assets_toml";
  const auto exeDir = scratch / "fake_bin";
  const auto exeAssetsDir = exeDir / "assets";
  const auto shareAssetsDir = scratch / "share" / "tuffmc" / "assets";
  const auto cwdDir = scratch / "fake_cwd";
  const auto cwdAssetsDir = cwdDir / "assets";
  const auto compiledDir = scratch / "assets_compiled";

  makeValidAssetTree(cliDir);
  makeValidAssetTree(envDir);
  makeValidAssetTree(tomlDir);
  makeValidAssetTree(exeAssetsDir);
  makeValidAssetTree(shareAssetsDir);
  makeValidAssetTree(cwdAssetsDir);
  makeValidAssetTree(compiledDir);

  // Precedence 1..7
  auto makeBaseOpts = [&]() {
    AssetLocateOptions opts;
    opts.disableProcessEnv = true;
    opts.disableCompiledInDefault = true;
    opts.executableDir = exeDir;
    opts.cwd = cwdDir;
    opts.compiledInDefault = compiledDir;
    return opts;
  };

  {
    auto opts = makeBaseOpts();
    opts.cliAssetsDir = cliDir;
    opts.envAssetsDir = envDir;
    opts.tomlAssetsDir = tomlDir;
    const auto r = AssetLocator::locate(opts);
    require(r.ok && r.source == AssetSource::Cli && r.rootPath == cliDir,
            "step 1 CLI --assets wins");
  }
  {
    auto opts = makeBaseOpts();
    opts.envAssetsDir = envDir;
    opts.tomlAssetsDir = tomlDir;
    const auto r = AssetLocator::locate(opts);
    require(r.ok && r.source == AssetSource::Env && r.rootPath == envDir,
            "step 2 env TUFF_ASSETS_DIR wins");
  }
  {
    auto opts = makeBaseOpts();
    opts.tomlAssetsDir = tomlDir;
    const auto r = AssetLocator::locate(opts);
    require(r.ok && r.source == AssetSource::Toml && r.rootPath == tomlDir,
            "step 3 tuff.toml wins");
  }
  {
    auto opts = makeBaseOpts();
    const auto r = AssetLocator::locate(opts);
    require(r.ok && r.source == AssetSource::ExeDir &&
                r.rootPath == exeAssetsDir.lexically_normal(),
            "step 4 <exe_dir>/assets wins");
  }
  {
    std::filesystem::remove_all(exeAssetsDir);
    auto opts = makeBaseOpts();
    const auto r = AssetLocator::locate(opts);
    require(r.ok && r.source == AssetSource::InstallShare &&
                r.rootPath == shareAssetsDir.lexically_normal(),
            "step 5 <exe_dir>/../share/tuffmc/assets wins");
  }
  {
    std::filesystem::remove_all(shareAssetsDir);
    auto opts = makeBaseOpts();
    const auto r = AssetLocator::locate(opts);
    require(r.ok && r.source == AssetSource::Cwd &&
                r.rootPath == cwdAssetsDir.lexically_normal(),
            "step 6 <cwd>/assets wins");
  }
  {
    std::filesystem::remove_all(cwdAssetsDir);
    auto opts = makeBaseOpts();
    const auto r = AssetLocator::locate(opts);
    require(r.ok && r.source == AssetSource::CompiledIn &&
                r.rootPath == compiledDir,
            "step 7 compiled-in default wins");
  }

  // Manifest data_version mismatch skipped + missing-assets explicit diagnostics
  {
    const auto badManifestDir = scratch / "assets_bad_manifest";
    makeValidAssetTree(badManifestDir, true, 4700);
    AssetLocateOptions opts;
    opts.disableProcessEnv = true;
    opts.disableCompiledInDefault = true;
    opts.cliAssetsDir = badManifestDir;
    opts.envAssetsDir = scratch / "does_not_exist";
    opts.executableDir = scratch / "no_bin";
    opts.cwd = scratch / "no_cwd";
    const auto r = AssetLocator::locate(opts);
    require(!r.ok && r.attempts.size() == 7,
            "all 7 attempts recorded on missing assets");
    require(r.errorMessage.find("data_version mismatch") != std::string::npos &&
                r.errorMessage.find("does_not_exist") != std::string::npos &&
                r.errorMessage.find("not set") != std::string::npos,
            "errorMessage lists searched paths and failure reasons");
  }
}

void testBidirectionalSaveParity(const std::filesystem::path &scratch) {
  const auto worldDir = scratch / "parity_world";
  std::filesystem::remove_all(worldDir);
  require(ensureWorldDirectory(worldDir, 987654321LL),
          "ensureWorldDirectory succeeds");

  // 1. level.dat has version=19133 and NO legacy weather keys
  const WorldLayout layout(worldDir);
  const auto lvlDoc = saved_data::readGzipNbt(layout.levelDat());
  require(lvlDoc.has_value(), "level.dat readable");
  const nbt::Tag *lvlData = lvlDoc->value.get("Data");
  require(lvlData && lvlData->get("version") &&
              lvlData->get("version")->isInt() &&
              lvlData->get("version")->asNumber() == 19133,
          "ensureWorldDirectory writes int version=19133");
  require(!lvlData->get("clearWeatherTime") && !lvlData->get("rainTime") &&
              !lvlData->get("thunderTime") && !lvlData->get("raining") &&
              !lvlData->get("thundering"),
          "fresh 26.1 level.dat must NOT contain legacy weather keys");

  // 2. world_gen_settings.dat has generate_structures + complete biome_source for all 3 dims
  const auto wgsDoc = saved_data::readGzipNbt(
      layout.globalSavedData("minecraft", "world_gen_settings"));
  require(wgsDoc.has_value(), "world_gen_settings.dat exists");
  const nbt::Tag *wgsData = wgsDoc->value.get("data");
  require(wgsData && wgsData->get("generate_structures") &&
              wgsData->get("generate_structures")->asNumber() == 1 &&
              !wgsData->get("generate_features"),
          "world_gen_settings.dat writes generate_structures (not generate_features)");
  const nbt::Tag *dims = wgsData->get("dimensions");
  require(dims && dims->isCompound(), "dimensions compound present");

  auto checkGen = [&](std::string_view dimId,
                      std::string_view expectedSettings,
                      std::string_view expectedBsType,
                      std::string_view expectedPreset) {
    const nbt::Tag *dim = dims->get(dimId);
    require(dim && dim->isCompound(), "missing dimension in world_gen_settings");
    const nbt::Tag *gen = dim->get("generator");
    require(gen && gen->isCompound(), "missing generator");
    require(gen->get("settings") &&
                gen->get("settings")->asStringView() == expectedSettings,
            "generator settings mismatch");
    const nbt::Tag *bs = gen->get("biome_source");
    require(bs && bs->isCompound() && bs->get("type") &&
                bs->get("type")->asStringView() == expectedBsType,
            "biome_source type mismatch");
    if (!expectedPreset.empty()) {
      require(bs->get("preset") &&
                  bs->get("preset")->asStringView() == expectedPreset,
              "biome_source preset mismatch");
    }
    const auto parsed = worldgen::parseGeneratorCompound(*gen);
    require(parsed.has_value() && parsed->biomeSource.has_value(),
            "generator_factory parses written biome_source");
  };
  checkGen("minecraft:overworld", "minecraft:overworld",
           "minecraft:multi_noise", "minecraft:overworld");
  checkGen("minecraft:the_nether", "minecraft:nether",
           "minecraft:multi_noise", "minecraft:nether");
  checkGen("minecraft:the_end", "minecraft:end", "minecraft:the_end", "");

  // Unknown fields preserved on normalizeWorldGenSettingsDocument
  {
    nbt::RootTag customWgs = *wgsDoc;
    customWgs.value.put("extra_root", nbt::Tag::makeInt(42));
    customWgs.value.get("data")->put("extra_data", nbt::Tag::makeString("abc"));
    customWgs.value.get("data")
        ->get("dimensions")
        ->get("minecraft:overworld")
        ->get("generator")
        ->put("extra_gen", nbt::Tag::makeByte(1));
    normalizeWorldGenSettingsDocument(customWgs, 1);
    require(customWgs.value.get("extra_root")->asNumber() == 42 &&
                customWgs.value.get("data")->get("extra_data")->asStringView() ==
                    "abc" &&
                customWgs.value.get("data")
                        ->get("dimensions")
                        ->get("minecraft:overworld")
                        ->get("generator")
                        ->get("extra_gen")
                        ->asNumber() == 1,
            "unknown fields in world_gen_settings preserved");
  }

  // 3. ServerWorldSet weather.dat, custom_boss_events.dat, stopwatches.dat round-trip
  {
    ServerWorldOptions opts;
    opts.withChunkManagers = false;
    ServerWorldSet worlds = ServerWorldSet::open(worldDir, opts);
    DimensionLevel *ow = worlds.overworld();
    require(ow && ow->world, "overworld opened");

    ow->world->setWeatherParameters(0, 600, true, true);
    auto &bars = BossBarManager::forWorld(*ow->world);
    CustomBossBar *bar = bars.create(
        "custom:raid_boss", nbt::Tag::makeString("Guardian"), "Guardian");
    require(bar != nullptr, "bossbar created");
    bar->color = BossBarColor::Red;
    bar->overlay = BossBarOverlay::Notched10;
    bar->value = 75;
    bar->max = 150;
    bar->visible = true;
    bar->darkenScreen = true;
    bar->players.insert("12345678-1234-5678-9abc-1234567890ab");

    auto &sw = stopwatchesForWorld(*ow->world);
    sw.clockMs = []() -> std::int64_t { return 5000; };
    require(sw.create("minecraft:speedrun"), "stopwatch created");
    sw.clockMs = []() -> std::int64_t { return 9500; };

    worlds.saveMetadataAndTickets();
  }

  // Confirm level.dat STILL has version=19133 and NO legacy weather keys injected
  {
    const auto savedLvl = saved_data::readGzipNbt(layout.levelDat());
    require(savedLvl.has_value(), "saved level.dat readable");
    const nbt::Tag *d = savedLvl->value.get("Data");
    require(d && d->get("version") && d->get("version")->asNumber() == 19133,
            "saveWorldMetadata preserves/writes version=19133");
    require(!d->get("clearWeatherTime") && !d->get("rainTime") &&
                !d->get("thunderTime") && !d->get("raining") &&
                !d->get("thundering"),
            "ServerWorldSet::saveMetadataAndTickets must NOT inject legacy weather into level.dat");
    require(std::filesystem::exists(
                layout.globalSavedData("minecraft", "weather")),
            "weather.dat created");
    require(std::filesystem::exists(
                layout.globalSavedData("minecraft", "custom_boss_events")),
            "custom_boss_events.dat created");
    require(std::filesystem::exists(
                layout.globalSavedData("minecraft", "stopwatches")),
            "stopwatches.dat created");
  }

  // Reopen ServerWorldSet and verify weather, bossbars, and stopwatches restored!
  {
    ServerWorldOptions opts;
    opts.withChunkManagers = false;
    ServerWorldSet reopened = ServerWorldSet::open(worldDir, opts);
    DimensionLevel *ow = reopened.overworld();
    require(ow && ow->world, "reopened overworld");
    require(ow->world->weather().raining && ow->world->weather().thundering &&
                ow->world->weather().rainTime == 600,
            "weather.dat round-trip restored");
    const CustomBossBar *bar =
        BossBarManager::forWorld(*ow->world).get("custom:raid_boss");
    require(bar != nullptr && bar->color == BossBarColor::Red &&
                bar->overlay == BossBarOverlay::Notched10 && bar->value == 75 &&
                bar->max == 150 && bar->visible && bar->darkenScreen &&
                bar->players.contains("12345678-1234-5678-9abc-1234567890ab"),
            "custom_boss_events.dat round-trip restored");
    const auto *swEntry =
        stopwatchesForWorld(*ow->world).get("minecraft:speedrun");
    require(swEntry != nullptr && swEntry->accumulatedElapsedMs == 4500,
            "stopwatches.dat round-trip restored");
  }
}

} // namespace

int main(int argc, char **argv) {
  const std::filesystem::path scratch =
      argc > 1 ? std::filesystem::path(argv[1])
               : (std::filesystem::temp_directory_path() /
                  "tuff-server-world-layout-compat-test");
  std::error_code ec;
  std::filesystem::remove_all(scratch, ec);
  std::filesystem::create_directories(scratch);

  testWorldLayoutDetectionAndAccessors(scratch);
  testWorldCompatReportGates(scratch);
  testWorldUpgraderAndRollback(scratch);
  testAssetLocatorChain(scratch);
  testBidirectionalSaveParity(scratch);

  std::filesystem::remove_all(scratch, ec);
  std::cout << "server_world_layout_compat_test: ALL PASSED\n";
  return 0;
}
