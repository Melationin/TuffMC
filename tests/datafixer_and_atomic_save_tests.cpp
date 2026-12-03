#include "tuff/world/chunk/atomic_journal.hpp"
#include "tuff/world/chunk/data_fixer.hpp"
#include "tuff/world/chunk/region.hpp"
#include "tuff/world/chunk/storage.hpp"
#include "tuff/world/chunk/terrain_codec.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/saved_data.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_chunk_manager.hpp"

#include <cstdint>
#include <filesystem>
#include <fstream>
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

std::vector<std::int64_t> packSpanningForTest(
    const std::vector<std::int32_t> &vals, int bits) {
  const std::size_t numLongs =
      (vals.size() * static_cast<std::size_t>(bits) + 63) / 64;
  std::vector<std::int64_t> out(numLongs, 0);
  const std::uint64_t mask = (std::uint64_t{1} << bits) - 1U;
  for (std::size_t i = 0; i < vals.size(); ++i) {
    const std::size_t bitIndex = i * static_cast<std::size_t>(bits);
    const std::size_t wordIndex = bitIndex / 64;
    const unsigned int bitOffset = static_cast<unsigned int>(bitIndex % 64);
    const std::uint64_t v = static_cast<std::uint64_t>(vals[i]) & mask;
    out[wordIndex] = static_cast<std::int64_t>(
        static_cast<std::uint64_t>(out[wordIndex]) | (v << bitOffset));
    if (bitOffset + static_cast<unsigned int>(bits) > 64) {
      out[wordIndex + 1] = static_cast<std::int64_t>(
          static_cast<std::uint64_t>(out[wordIndex + 1]) |
          (v >> (64U - bitOffset)));
    }
  }
  return out;
}

std::vector<std::int32_t> unpackNonSpanningForTest(
    std::span<const std::uint64_t> longs, std::size_t count, int bits) {
  std::vector<std::int32_t> out(count, 0);
  const std::size_t perLong = static_cast<std::size_t>(64 / bits);
  const std::uint64_t mask = (std::uint64_t{1} << bits) - 1U;
  for (std::size_t i = 0; i < count; ++i) {
    const std::size_t word = i / perLong;
    if (word >= longs.size())
      break;
    const unsigned int off =
        static_cast<unsigned int>((i % perLong) * static_cast<std::size_t>(bits));
    out[i] = static_cast<std::int32_t>((longs[word] >> off) & mask);
  }
  return out;
}

nbt::Tag makePaletteEntry(std::string_view name) {
  nbt::Tag entry = nbt::Tag::makeCompound();
  entry.put("Name", nbt::Tag::makeString(name));
  return entry;
}

nbt::RootTag makeModernChunkRoot(int cx, int cz, std::string_view sec0Block) {
  nbt::RootTag root;
  root.name = "";
  root.value = nbt::Tag::makeCompound();
  root.value.put("DataVersion", nbt::Tag::makeInt(4786));
  root.value.put("xPos", nbt::Tag::makeInt(cx));
  root.value.put("zPos", nbt::Tag::makeInt(cz));
  root.value.put("yPos", nbt::Tag::makeInt(-4));
  root.value.put("Status", nbt::Tag::makeString("minecraft:full"));
  root.value.put("LastUpdate", nbt::Tag::makeLong(10));
  root.value.put("InhabitedTime", nbt::Tag::makeLong(20));
  root.value.put("isLightOn", nbt::Tag::makeByte(1));

  nbt::Tag sec = nbt::Tag::makeCompound();
  sec.put("Y", nbt::Tag::makeByte(0));
  nbt::Tag states = nbt::Tag::makeCompound();
  std::vector<nbt::Tag> pal;
  pal.push_back(makePaletteEntry(sec0Block));
  states.put("palette", nbt::Tag::makeList(10, std::move(pal)));
  sec.put("block_states", std::move(states));

  nbt::Tag biomes = nbt::Tag::makeCompound();
  std::vector<nbt::Tag> biomePal;
  biomePal.push_back(nbt::Tag::makeString("minecraft:plains"));
  biomes.put("palette", nbt::Tag::makeList(8, std::move(biomePal)));
  sec.put("biomes", std::move(biomes));

  std::vector<nbt::Tag> sections;
  sections.push_back(std::move(sec));
  root.value.put("sections", nbt::Tag::makeList(10, std::move(sections)));
  return root;
}

WorldMetadata makeModernWorldMetadata(std::int64_t gameTime,
                                      std::int64_t seed) {
  WorldMetadata meta;
  meta.gameTime = gameTime;
  meta.seed = seed;
  meta.levelRoot.name = "";
  meta.levelRoot.value = nbt::Tag::makeCompound();
  nbt::Tag data = nbt::Tag::makeCompound();
  data.put("DataVersion", nbt::Tag::makeInt(4786));
  data.put("Time", nbt::Tag::makeLong(gameTime));
  data.put("LevelName", nbt::Tag::makeString("AtomicTest"));
  nbt::Tag wgs = nbt::Tag::makeCompound();
  wgs.put("DataVersion", nbt::Tag::makeInt(4786));
  wgs.put("seed", nbt::Tag::makeLong(seed));
  data.put("WorldGenSettings", std::move(wgs));
  meta.levelRoot.value.put("Data", std::move(data));
  return meta;
}

nbt::RootTag buildPre118LegacyChunk() {
  // DataVersion 2230 (1.15.2): pre-1.16 spanning BitStorage + pre-1.18 Level wrapper.
  nbt::RootTag root;
  root.name = "";
  root.value = nbt::Tag::makeCompound();
  root.value.put("DataVersion", nbt::Tag::makeInt(2230));

  nbt::Tag level = nbt::Tag::makeCompound();
  level.put("xPos", nbt::Tag::makeInt(0));
  level.put("zPos", nbt::Tag::makeInt(0));
  level.put("Status", nbt::Tag::makeString("full"));
  level.put("LastUpdate", nbt::Tag::makeLong(1234));
  level.put("InhabitedTime", nbt::Tag::makeLong(567));
  level.put("LightPopulated", nbt::Tag::makeByte(1));

  // Heightmaps: legacy LIQUID + RAIN with pre-1.16 spanning 9-bit packing (36 longs).
  std::vector<std::int32_t> hmVals(256, 64);
  hmVals[0] = 72;
  hmVals[255] = 81;
  nbt::Tag heightmaps = nbt::Tag::makeCompound();
  heightmaps.put("LIQUID", nbt::Tag::makeLongArray(packSpanningForTest(hmVals, 9)));
  heightmaps.put("RAIN", nbt::Tag::makeLongArray(packSpanningForTest(hmVals, 9)));
  level.put("Heightmaps", std::move(heightmaps));

  // Legacy 3D biomes: 1024 ints covering sections Y=0..15.
  std::vector<std::int32_t> biomes(1024, 1); // plains
  biomes[0] = 2;                              // desert at q=(0,0,0) in section 0
  biomes[1] = 4;                              // forest at q=(1,0,0) in section 0
  level.put("Biomes", nbt::Tag::makeIntArray(std::move(biomes)));

  // Section Y=0: 17-entry palette (bits=5) using spanning pre-2529 packing (320 longs).
  nbt::Tag sec0 = nbt::Tag::makeCompound();
  sec0.put("Y", nbt::Tag::makeByte(0));
  std::vector<nbt::Tag> palette;
  palette.push_back(makePaletteEntry("air"));
  palette.push_back(makePaletteEntry("minecraft:stone"));
  palette.push_back(makePaletteEntry("minecraft:chest"));
  for (int i = 0; i < 14; ++i)
    palette.push_back(makePaletteEntry("minecraft:oak_planks"));
  std::vector<std::int32_t> blockIndices(4096, 0);
  // (x=1, y=0, z=2) -> YZX index = 0*256 + 2*16 + 1 = 33
  blockIndices[33] = 1;
  // (x=3, y=0, z=4) -> 4*16 + 3 = 67
  blockIndices[67] = 2;
  const auto spanningBlockStates = packSpanningForTest(blockIndices, 5);
  require(spanningBlockStates.size() == 320,
          "expected pre-1.16 spanning 5-bit array length 320");
  sec0.put("Palette", nbt::Tag::makeList(10, std::move(palette)));
  sec0.put("BlockStates", nbt::Tag::makeLongArray(spanningBlockStates));

  std::vector<nbt::Tag> sections;
  sections.push_back(std::move(sec0));
  level.put("Sections", nbt::Tag::makeList(10, std::move(sections)));

  // Legacy TileTicks & LiquidTicks
  nbt::Tag blockTick = nbt::Tag::makeCompound();
  blockTick.put("i", nbt::Tag::makeString("stone"));
  blockTick.put("x", nbt::Tag::makeInt(1));
  blockTick.put("y", nbt::Tag::makeInt(0));
  blockTick.put("z", nbt::Tag::makeInt(2));
  blockTick.put("t", nbt::Tag::makeInt(5));
  blockTick.put("p", nbt::Tag::makeInt(1));
  std::vector<nbt::Tag> bTicks;
  bTicks.push_back(std::move(blockTick));
  level.put("TileTicks", nbt::Tag::makeList(10, std::move(bTicks)));

  nbt::Tag fluidTick = nbt::Tag::makeCompound();
  fluidTick.put("i", nbt::Tag::makeString("minecraft:water"));
  fluidTick.put("x", nbt::Tag::makeInt(4));
  fluidTick.put("y", nbt::Tag::makeInt(0));
  fluidTick.put("z", nbt::Tag::makeInt(4));
  fluidTick.put("t", nbt::Tag::makeInt(3));
  fluidTick.put("p", nbt::Tag::makeInt(0));
  std::vector<nbt::Tag> fTicks;
  fTicks.push_back(std::move(fluidTick));
  level.put("LiquidTicks", nbt::Tag::makeList(10, std::move(fTicks)));

  // Legacy Chest BlockEntity with Lock string, JSON CustomName, and legacy `tag` item.
  nbt::Tag chest = nbt::Tag::makeCompound();
  chest.put("id", nbt::Tag::makeString("Chest"));
  chest.put("x", nbt::Tag::makeInt(3));
  chest.put("y", nbt::Tag::makeInt(0));
  chest.put("z", nbt::Tag::makeInt(4));
  chest.put("Lock", nbt::Tag::makeString("vault_key"));
  chest.put("CustomName", nbt::Tag::makeString("{\"text\":\"Ancient Stash\"}"));

  nbt::Tag sword = nbt::Tag::makeCompound();
  sword.put("id", nbt::Tag::makeString("diamond_sword"));
  sword.put("Count", nbt::Tag::makeByte(1));
  sword.put("Slot", nbt::Tag::makeByte(0));
  nbt::Tag swordTag = nbt::Tag::makeCompound();
  swordTag.put("Damage", nbt::Tag::makeInt(15));
  swordTag.put("RepairCost", nbt::Tag::makeInt(3));
  swordTag.put("Unbreakable", nbt::Tag::makeByte(1));
  nbt::Tag ench = nbt::Tag::makeCompound();
  ench.put("id", nbt::Tag::makeString("sharpness"));
  ench.put("lvl", nbt::Tag::makeShort(5));
  std::vector<nbt::Tag> enchs;
  enchs.push_back(std::move(ench));
  swordTag.put("Enchantments", nbt::Tag::makeList(10, std::move(enchs)));
  nbt::Tag disp = nbt::Tag::makeCompound();
  disp.put("Name", nbt::Tag::makeString("Excalibur"));
  swordTag.put("display", std::move(disp));
  sword.put("tag", std::move(swordTag));

  std::vector<nbt::Tag> chestItems;
  chestItems.push_back(std::move(sword));
  chest.put("Items", nbt::Tag::makeList(10, std::move(chestItems)));
  std::vector<nbt::Tag> tileEntities;
  tileEntities.push_back(std::move(chest));
  level.put("TileEntities", nbt::Tag::makeList(10, std::move(tileEntities)));

  // Legacy Entity inside Level.Entities with UUIDMost/UUIDLeast & CustomName.
  nbt::Tag cow = nbt::Tag::makeCompound();
  cow.put("id", nbt::Tag::makeString("cow"));
  cow.put("UUIDMost", nbt::Tag::makeLong(0x0102030405060708LL));
  cow.put("UUIDLeast", nbt::Tag::makeLong(static_cast<std::int64_t>(0x1112131415161718ULL)));
  cow.put("CustomName", nbt::Tag::makeString("Bessie"));
  std::vector<nbt::Tag> pos{nbt::Tag::makeDouble(1.5), nbt::Tag::makeDouble(1.0),
                            nbt::Tag::makeDouble(1.5)};
  cow.put("Pos", nbt::Tag::makeList(6, std::move(pos)));
  std::vector<nbt::Tag> ents;
  ents.push_back(std::move(cow));
  level.put("Entities", nbt::Tag::makeList(10, std::move(ents)));

  root.value.put("Level", std::move(level));
  return root;
}

void testPre118ChunkUpgradeAndDecode(const std::filesystem::path &scratch) {
  nbt::RootTag legacy = buildPre118LegacyChunk();
  const auto legacyBytes = nbt::writeRoot(legacy);

  // 1. Direct terrain::decodeChunkNbt automatically runs DataFixer (< 4786) and decodes!
  terrain::DecodedChunk decoded = terrain::decodeChunkNbt(legacyBytes);
  require(decoded.status == terrain::DecodeStatus::Ok,
          "legacy pre-1.18 Level-wrapped chunk must upgrade and decode cleanly: " +
              decoded.detail);
  require(decoded.chunkX == 0 && decoded.chunkZ == 0,
          "upgraded chunk coordinates must match");
  require(decoded.statusName == "minecraft:full",
          "upgraded Status must be minecraft:full");
  require(decoded.root.value.get("DataVersion") &&
              decoded.root.value.get("DataVersion")->asNumber() == 4786,
          "upgraded chunk root must update DataVersion to 4786");
  require(!decoded.root.value.contains("Level"),
          "Level wrapper must be unwrapped and removed");
  require(decoded.sections.size() == 1 && decoded.sections[0].y == 0 &&
              decoded.sections[0].blockStates.has_value(),
          "upgraded chunk must contain section Y=0 blockStates");
  require(decoded.sections[0].blockStates->palette.size() == 17,
          "section palette preserved with 17 entries");
  require(decoded.sections[0].blockStates->data.size() == 342,
          "pre-1.16 spanning 5-bit BlockStates (320 longs) repacked to non-spanning 342 longs");
  const auto unpackedBlocks = unpackNonSpanningForTest(
      decoded.sections[0].blockStates->data, 4096, 5);
  require(unpackedBlocks[33] == 1 && unpackedBlocks[67] == 2,
          "repacked block indices preserve exact coordinates");
  require(decoded.sections[0].biomes.has_value() &&
              decoded.sections[0].biomes->palette.size() >= 2,
          "legacy Biomes array migrated to section 0 biomes palette");
  require(decoded.heightmaps.contains(HeightmapType::WorldSurfaceWG) &&
              decoded.heightmaps.contains(HeightmapType::MotionBlocking),
          "legacy LIQUID/RAIN heightmaps renamed to WORLD_SURFACE_WG/MOTION_BLOCKING");
  require(decoded.heightmaps.at(HeightmapType::WorldSurfaceWG).size() == 37,
          "pre-1.16 heightmap repacked from 36 longs to 37 longs");
  const auto unpackedHm = unpackNonSpanningForTest(
      decoded.heightmaps.at(HeightmapType::WorldSurfaceWG), 256, 9);
  require(unpackedHm[0] == 72 && unpackedHm[255] == 81,
          "repacked heightmap column values preserved");
  require(decoded.blockTicks.size() == 1 &&
              decoded.blockTicks[0].id == "minecraft:stone" &&
              decoded.fluidTicks.size() == 1 &&
              decoded.fluidTicks[0].id == "minecraft:water",
          "TileTicks/LiquidTicks migrated to block_ticks/fluid_ticks");

  // Validate nested BlockEntity & Item & Entity upgrades inside the upgraded chunk root:
  const nbt::Tag *bes = decoded.root.value.get("block_entities");
  require(bes && bes->isList() && bes->asList().size() == 1,
          "TileEntities migrated to block_entities");
  const nbt::Tag &chest = bes->asList()[0];
  require(chest.get("id")->asStringView() == "minecraft:chest",
          "BlockEntity Chest ID normalized");
  require(!chest.contains("Lock") && chest.get("lock") &&
              chest.get("lock")->isCompound(),
          "BlockEntity Lock migrated to 26.1 lock predicate compound");
  require(chest.get("lock")
                  ->get("components")
                  ->get("minecraft:custom_name")
                  ->asStringView() == "\"vault_key\"",
          "Lock predicate custom_name matches 26.1 schema");
  require(chest.get("CustomName") && chest.get("CustomName")->isCompound() &&
              chest.get("CustomName")->get("text")->asStringView() ==
                  "Ancient Stash",
          "BlockEntity CustomName JSON migrated to component tag");
  const nbt::Tag &sword = chest.get("Items")->asList()[0];
  require(!sword.contains("tag") && !sword.contains("Count") &&
              sword.get("count")->asNumber() == 1 &&
              sword.get("id")->asStringView() == "minecraft:diamond_sword",
          "nested chest ItemStack migrated tag/Count to components/count");
  const auto decodedSword = decodeItemStackNbt(sword);
  require(decodedSword.has_value() && decodedSword->components != nullptr &&
              decodedSword->components->damage == 15 &&
              decodedSword->components->repairCost == 3 &&
              decodedSword->components->unbreakable &&
              decodedSword->components->customName == "Excalibur" &&
              decodedSword->components->enchantments.at("minecraft:sharpness") == 5,
          "upgraded ItemStack decodes cleanly via item_nbt_codec");

  const nbt::Tag *ents = decoded.root.value.get("entities");
  require(ents && ents->isList() && ents->asList().size() == 1,
          "Level.Entities migrated to top-level entities");
  const nbt::Tag &cow = ents->asList()[0];
  require(cow.get("UUID") && cow.get("UUID")->isIntArray() &&
              cow.get("UUID")->asInts().size() == 4 &&
              !cow.contains("UUIDMost") && !cow.contains("UUIDLeast"),
          "Entity UUIDMost/UUIDLeast converted to 4-int UUID array");
  require(cow.get("CustomName") && cow.get("CustomName")->isCompound() &&
              cow.get("CustomName")->get("text")->asStringView() == "Bessie",
          "Entity plain CustomName upgraded to component tag");

  // 2. Also test legacy chunk + legacy level.dat loaded via loadAnvilWorld & loadWorldMetadata!
  const auto legacyWorldDir = scratch / "legacy-world";
  const auto regionDir = legacyWorldDir / "region";
  std::filesystem::create_directories(regionDir);
  const auto wr = region::writeChunkNbt(regionDir, 0, 0, legacyBytes, 100);
  require(wr.wrote, "failed to write legacy test chunk");

  nbt::RootTag legacyLevel;
  legacyLevel.name = "";
  legacyLevel.value = nbt::Tag::makeCompound();
  nbt::Tag lvlData = nbt::Tag::makeCompound();
  lvlData.put("DataVersion", nbt::Tag::makeInt(2230));
  lvlData.put("Time", nbt::Tag::makeLong(777));
  lvlData.put("LevelName", nbt::Tag::makeString("LegacyTestWorld"));
  lvlData.put("Difficulty", nbt::Tag::makeByte(3)); // Hard
  lvlData.put("DifficultyLocked", nbt::Tag::makeByte(1));
  lvlData.put("SpawnX", nbt::Tag::makeInt(12));
  lvlData.put("SpawnY", nbt::Tag::makeInt(70));
  lvlData.put("SpawnZ", nbt::Tag::makeInt(-8));
  nbt::Tag wgs = nbt::Tag::makeCompound();
  wgs.put("seed", nbt::Tag::makeLong(998877));
  lvlData.put("WorldGenSettings", std::move(wgs));
  legacyLevel.value.put("Data", std::move(lvlData));
  saved_data::writeGzipNbtAtomic(legacyWorldDir / "level.dat", legacyLevel);

  const WorldMetadata meta = loadWorldMetadata(legacyWorldDir);
  require(meta.gameTime == 777 && meta.difficulty == Difficulty::Hard &&
              meta.difficultyLocked && meta.spawnPos == Pos{12, 70, -8},
          "loadWorldMetadata upgrades legacy level.dat cleanly");
  require(meta.levelRoot.value.get("Data")->get("DataVersion")->asNumber() ==
              4786,
          "upgraded levelRoot updates DataVersion to 4786");

  const LoadedWorld loaded = loadAnvilWorld(legacyWorldDir, regionDir);
  require(loaded.chunks.size() == 1 && loaded.chunks[0] == std::pair{0, 0},
          "loadAnvilWorld decodes upgraded legacy region chunk");
  require(loaded.blocks.at({1, 0, 2}) == Blocks::STONE.defaultState() &&
              loaded.blocks.at({3, 0, 4}) == Blocks::CHEST.defaultState(),
          "loadAnvilWorld reads upgraded blocks accurately");
}

void testEntityBlockEntityItemAndPassthrough(const std::filesystem::path &scratch) {
  (void)scratch;
  // 1. AreaEffectCloud potion_contents + UUIDMost/Least + Entity decodeEntityNbt
  nbt::Tag aec = nbt::Tag::makeCompound();
  aec.put("DataVersion", nbt::Tag::makeInt(2230));
  aec.put("id", nbt::Tag::makeString("area_effect_cloud"));
  aec.put("UUIDMost", nbt::Tag::makeLong(0x123456789ABCDEF0LL));
  aec.put("UUIDLeast", nbt::Tag::makeLong(0x0FEDCBA987654321LL));
  aec.put("Potion", nbt::Tag::makeString("swiftness"));
  aec.put("Color", nbt::Tag::makeInt(0x112233));
  nbt::Tag eff = nbt::Tag::makeCompound();
  eff.put("Id", nbt::Tag::makeByte(1)); // minecraft:speed
  eff.put("Amplifier", nbt::Tag::makeByte(1));
  eff.put("Duration", nbt::Tag::makeInt(200));
  std::vector<nbt::Tag> effs;
  effs.push_back(std::move(eff));
  aec.put("effects", nbt::Tag::makeList(10, std::move(effs)));
  aec.put("CustomName", nbt::Tag::makeString("Speed Cloud"));
  aec.put("Pos", nbt::Tag::makeList(6, {nbt::Tag::makeDouble(0.0),
                                        nbt::Tag::makeDouble(64.0),
                                        nbt::Tag::makeDouble(0.0)}));

  require(DataFixer::upgradeEntityNbt(aec), "AreaEffectCloud should upgrade");
  require(aec.get("DataVersion")->asNumber() == 4786,
          "AreaEffectCloud DataVersion updated to 4786");
  require(aec.get("UUID")->isIntArray() && aec.get("UUID")->asInts().size() == 4,
          "AreaEffectCloud UUID converted to 4-int IntArray");
  const nbt::Tag *pc = aec.get("potion_contents");
  require(pc && pc->isCompound() &&
              pc->get("potion")->asStringView() == "minecraft:swiftness" &&
              pc->get("custom_color")->asNumber() == 0x112233 &&
              pc->get("custom_effects")->asList()[0].get("id")->asStringView() ==
                  "minecraft:speed",
          "AreaEffectCloud Potion/Color/effects migrated to potion_contents");

  World w;
  const auto decodedAec = entity_codec::decodeEntityNbt(w, aec);
  require(decodedAec.status == entity_codec::DecodeStatus::Ok &&
              decodedAec.entity &&
              decodedAec.entity->customName() == "Speed Cloud",
          "upgraded AreaEffectCloud decodes cleanly via decodeEntityNbt");

  // 2. Legacy Potion ItemStack (`tag.Potion`, `tag.CustomPotionEffects`) -> `components`
  nbt::Tag potionItem = nbt::Tag::makeCompound();
  potionItem.put("DataVersion", nbt::Tag::makeInt(3465));
  potionItem.put("id", nbt::Tag::makeString("minecraft:potion"));
  potionItem.put("Count", nbt::Tag::makeByte(1));
  nbt::Tag ptag = nbt::Tag::makeCompound();
  ptag.put("Potion", nbt::Tag::makeString("minecraft:healing"));
  ptag.put("CustomPotionColor", nbt::Tag::makeInt(0xFF00AA));
  nbt::Tag peff = nbt::Tag::makeCompound();
  peff.put("Id", nbt::Tag::makeByte(10)); // minecraft:regeneration
  peff.put("Amplifier", nbt::Tag::makeByte(0));
  peff.put("Duration", nbt::Tag::makeInt(120));
  ptag.put("CustomPotionEffects",
           nbt::Tag::makeList(10, std::vector<nbt::Tag>{std::move(peff)}));
  potionItem.put("tag", std::move(ptag));
  require(DataFixer::upgradeItemStackNbt(potionItem),
          "legacy potion item should upgrade");
  require(potionItem.get("DataVersion")->asNumber() == 4786,
          "upgraded item updates DataVersion to 4786");
  const auto decodedPotion = decodeItemStackNbt(potionItem);
  require(decodedPotion.has_value() && decodedPotion->components != nullptr &&
              decodedPotion->components->potionId == "minecraft:healing" &&
              decodedPotion->components->potionCustomColor == 0xFF00AA &&
              decodedPotion->components->potionCustomEffects.size() == 1 &&
              decodedPotion->components->potionCustomEffects[0].effect ==
                  MobEffectId::Regeneration,
          "upgraded potion ItemStack round-trips through decodeItemStackNbt");

  // 3. Extensible custom DataFixer ordering
  DataFixer custom;
  std::string order;
  custom.registerFix({300, FixDomain::ItemStack, "stepB",
                      [&](nbt::Tag &, const FixContext &) { order += "B"; }});
  custom.registerFix({100, FixDomain::ItemStack, "stepA",
                      [&](nbt::Tag &, const FixContext &) { order += "A"; }});
  custom.registerFix({200, FixDomain::ItemStack, "stepM",
                      [&](nbt::Tag &, const FixContext &) { order += "M"; }});
  nbt::Tag customItem = nbt::Tag::makeCompound();
  customItem.put("DataVersion", nbt::Tag::makeInt(150));
  require(custom.upgrade(FixDomain::ItemStack, customItem, 400),
          "custom DataFixer runs fixes in (source, target]");
  require(order == "MB" && customItem.get("DataVersion")->asNumber() == 400,
          "custom DataFixer runs ordered steps > sourceVersion only");

  // 4. Native 26.1 (DataVersion 4786) byte-identical pass-through + future 4787 untouched
  nbt::RootTag modernChunk = makeModernChunkRoot(0, 0, "minecraft:stone");
  const auto beforeChunkBytes = nbt::writeRoot(modernChunk);
  require(!DataFixer::upgradeChunkNbt(modernChunk),
          "26.1 chunk must pass through DataFixer untouched");
  require(nbt::writeRoot(modernChunk) == beforeChunkBytes,
          "26.1 chunk must remain 100% byte-identical");

  nbt::RootTag modernLevel = makeModernWorldMetadata(42, 7).levelRoot;
  const auto beforeLevelBytes = nbt::writeRoot(modernLevel);
  require(!DataFixer::upgradeLevelDatNbt(modernLevel),
          "26.1 level.dat must pass through DataFixer untouched");
  require(nbt::writeRoot(modernLevel) == beforeLevelBytes,
          "26.1 level.dat must remain 100% byte-identical");

  nbt::RootTag futureChunk = makeModernChunkRoot(0, 0, "minecraft:stone");
  futureChunk.value.put("DataVersion", nbt::Tag::makeInt(4787));
  require(!DataFixer::upgradeChunkNbt(futureChunk),
          "future DataVersion 4787 must not be downgraded");
  require(terrain::decodeChunkNbt(nbt::writeRoot(futureChunk)).status ==
              terrain::DecodeStatus::Unsupported,
          "future DataVersion 4787 stays rejected");
}

void writeSeedState(const std::filesystem::path &dir,
                    std::string_view blockInR00,
                    std::string_view blockInR10,
                    std::int64_t gameTime) {
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir / "region");
  const auto c00 =
      nbt::writeRoot(makeModernChunkRoot(0, 0, blockInR00));
  const auto c320 =
      nbt::writeRoot(makeModernChunkRoot(32, 0, blockInR10));
  require(region::writeChunkNbt(dir / "region", 0, 0, c00, 10).wrote,
          "seed chunk (0,0)");
  require(region::writeChunkNbt(dir / "region", 32, 0, c320, 10).wrote,
          "seed chunk (32,0)");
  saveWorldMetadata(dir, makeModernWorldMetadata(gameTime, 12345));
}

std::string readChunkSec4PaletteName(const std::filesystem::path &regionDir,
                                     int cx, int cz) {
  const auto rr = region::readChunkNbt(regionDir, cx, cz);
  require(rr.status == region::ReadStatus::Found,
          "expected chunk in region");
  const auto root = nbt::parseRoot(rr.nbt);
  return std::string(root.value.get("sections")
                         ->asList()[0]
                         .get("block_states")
                         ->get("palette")
                         ->asList()[0]
                         .get("Name")
                         ->asStringView());
}

void testAtomicJournalMultiRegionAndCrashes(const std::filesystem::path &scratch) {
  // 1. Happy-path multi-region + metadata atomic commit
  const auto happyDir = scratch / "wal-happy";
  writeSeedState(happyDir, "minecraft:stone", "minecraft:dirt", 100);

  AtomicWorldSaveBatch batch;
  batch.metadata = makeModernWorldMetadata(200, 12345);
  batch.clocks.emplace();
  batch.clocks->setClock(BuiltinWorldClock::Overworld,
                         WorldClockState{200, 0.25f, 1.0f, false});
  batch.chunkWrites.push_back({"region", 0, 0, 20, std::nullopt,
                               nbt::writeRoot(makeModernChunkRoot(
                                   0, 0, "minecraft:redstone_block"))});
  batch.chunkWrites.push_back({"region", 32, 0, 20, std::nullopt,
                               nbt::writeRoot(makeModernChunkRoot(
                                   32, 0, "minecraft:obsidian"))});
  require(commitWorldSaveBatchAtomic(happyDir, batch),
          "multi-region atomic commit must succeed");
  require(!std::filesystem::exists(happyDir / AtomicJournal::kWalFilename) &&
              !std::filesystem::exists(happyDir / AtomicJournal::kCommitFilename),
          "WAL and commit marker must be cleaned up after commit");
  require(std::filesystem::exists(happyDir / "level.dat_old"),
          "level.dat_old preserved on atomic metadata replace");
  require(readChunkSec4PaletteName(happyDir / "region", 0, 0) ==
              "minecraft:redstone_block" &&
              readChunkSec4PaletteName(happyDir / "region", 32, 0) ==
                  "minecraft:obsidian",
          "both regions updated to committed blocks");
  require(loadWorldMetadata(happyDir).gameTime == 200,
          "level.dat gameTime updated atomically");
  require(WorldClocks::load(happyDir / "data" / "minecraft" / "world_clocks.dat")
                  .state(BuiltinWorldClock::Overworld)
                  .totalTicks == 200,
          "world_clocks.dat updated atomically");

  // 2. Simulated crash BEFORE .commit -> recover() discards .wal, old state intact!
  const auto crashPreCommit = scratch / "wal-crash-pre-commit";
  writeSeedState(crashPreCommit, "minecraft:stone", "minecraft:dirt", 100);
  {
    AtomicJournalCommitOptions opts;
    opts.faultPoint = AtomicJournalFaultPoint::BeforeCommitMarker;
    require(!commitWorldSaveBatchAtomic(crashPreCommit, batch, opts),
            "fault injection BeforeCommitMarker returns false");
  }
  require(std::filesystem::exists(crashPreCommit / AtomicJournal::kWalFilename) &&
              !std::filesystem::exists(crashPreCommit /
                                       AtomicJournal::kCommitFilename),
          "crash before commit leaves .wal without .commit");
  require(readChunkSec4PaletteName(crashPreCommit / "region", 0, 0) ==
              "minecraft:stone" &&
              readChunkSec4PaletteName(crashPreCommit / "region", 32, 0) ==
                  "minecraft:dirt" &&
              loadWorldMetadata(crashPreCommit).gameTime == 100,
          "old state intact before recovery");
  const auto preReport = recoverWorldStorage(crashPreCommit);
  require(preReport.action == AtomicJournalRecoveryAction::DiscardedIncomplete,
          "recover() discards incomplete pre-commit WAL");
  require(!std::filesystem::exists(crashPreCommit / AtomicJournal::kWalFilename),
          "incomplete WAL removed after recovery");
  require(readChunkSec4PaletteName(crashPreCommit / "region", 0, 0) ==
              "minecraft:stone" &&
              readChunkSec4PaletteName(crashPreCommit / "region", 32, 0) ==
                  "minecraft:dirt" &&
              loadWorldMetadata(crashPreCommit).gameTime == 100,
          "old multi-region state untouched after discarding uncommitted WAL");

  // 3. Simulated crash AFTER .commit mid-apply (only r.0.0.mca written; r.1.0.mca & level.dat old!)
  const auto crashMidApply = scratch / "wal-crash-mid-apply";
  writeSeedState(crashMidApply, "minecraft:stone", "minecraft:dirt", 100);
  // Note: metadata is staged first (index 0) if using batch.metadata; let's order
  // chunk (0,0) first, chunk (32,0) second, level.dat third via direct AtomicJournal
  // so partial apply stops right after updating r.0.0.mca alone!
  {
    AtomicJournal j(crashMidApply);
    j.stageRegionChunk("region", 0, 0,
                       nbt::writeRoot(makeModernChunkRoot(
                           0, 0, "minecraft:redstone_block")),
                       25);
    j.stageRegionChunk("region", 32, 0,
                       nbt::writeRoot(makeModernChunkRoot(
                           32, 0, "minecraft:obsidian")),
                       25);
    const auto newMeta = makeModernWorldMetadata(250, 12345);
    j.stageFile("level.dat",
                nbt::compress(nbt::writeRoot(newMeta.levelRoot), 15 + 16), true);

    AtomicJournalCommitOptions opts;
    opts.faultPoint = AtomicJournalFaultPoint::AfterPartialApply;
    opts.faultAfterApplyCount = 1;
    require(!j.commit(opts),
            "fault injection AfterPartialApply(1) halts mid-apply");
  }
  require(std::filesystem::exists(crashMidApply / AtomicJournal::kWalFilename) &&
              std::filesystem::exists(crashMidApply /
                                      AtomicJournal::kCommitFilename),
          "both .wal and .commit exist after mid-apply crash");
  require(readChunkSec4PaletteName(crashMidApply / "region", 0, 0) ==
              "minecraft:redstone_block" &&
              readChunkSec4PaletteName(crashMidApply / "region", 32, 0) ==
                  "minecraft:dirt" &&
              loadWorldMetadata(crashMidApply).gameTime == 100,
          "split mid-apply disk state: r.0.0 updated, r.1.0 & level.dat still old");
  const auto midReport = AtomicJournal::recover(crashMidApply);
  require(midReport.action == AtomicJournalRecoveryAction::ReplayedCommitted &&
              midReport.entryCount == 3,
          "recover() deterministically replays committed WAL");
  require(!std::filesystem::exists(crashMidApply / AtomicJournal::kWalFilename) &&
              !std::filesystem::exists(crashMidApply /
                                       AtomicJournal::kCommitFilename),
          ".commit and .wal cleaned up after replay");
  require(readChunkSec4PaletteName(crashMidApply / "region", 0, 0) ==
              "minecraft:redstone_block" &&
              readChunkSec4PaletteName(crashMidApply / "region", 32, 0) ==
                  "minecraft:obsidian" &&
              loadWorldMetadata(crashMidApply).gameTime == 250,
          "ALL regions and level.dat reach exact committed state after recovery");

  // 4. Corrupted CRC32 journal rejected explicitly without touching region files!
  const auto corruptDir = scratch / "wal-corrupt-crc";
  writeSeedState(corruptDir, "minecraft:stone", "minecraft:dirt", 100);
  {
    AtomicJournalCommitOptions opts;
    opts.faultPoint = AtomicJournalFaultPoint::AfterCommitMarker;
    require(!commitWorldSaveBatchAtomic(corruptDir, batch, opts),
            "fault injection AfterCommitMarker");
  }
  {
    const auto walFile = corruptDir / AtomicJournal::kWalFilename;
    std::fstream f(walFile, std::ios::binary | std::ios::in | std::ios::out);
    require(f.is_open(), "open wal for corruption");
    f.seekg(-1, std::ios::end);
    char lastByte = 0;
    f.get(lastByte);
    f.seekp(-1, std::ios::end);
    f.put(static_cast<char>(lastByte ^ 0x5A));
  }
  bool threwCrc = false;
  try {
    (void)AtomicJournal::recover(corruptDir);
  } catch (const AtomicJournalError &) {
    threwCrc = true;
  }
  require(threwCrc, "corrupted CRC32 WAL must throw AtomicJournalError");
  require(readChunkSec4PaletteName(corruptDir / "region", 0, 0) ==
              "minecraft:stone" &&
              readChunkSec4PaletteName(corruptDir / "region", 32, 0) ==
                  "minecraft:dirt" &&
              loadWorldMetadata(corruptDir).gameTime == 100,
          "corrupted WAL replay rejection must never corrupt region files");
}

void testWorldChunkManagerRecoveryAndBatchCommit(
    const std::filesystem::path &scratch) {
  // 1. Startup recovery via WorldChunkManager constructor on partial multi-region crash
  const auto wcmCrashDir = scratch / "wcm-recover";
  writeSeedState(wcmCrashDir, "minecraft:stone", "minecraft:dirt", 100);
  {
    AtomicJournal j(wcmCrashDir);
    j.stageRegionChunk("region", 0, 0,
                       nbt::writeRoot(makeModernChunkRoot(
                           0, 0, "minecraft:cobblestone")),
                       30);
    j.stageRegionChunk("region", 32, 0,
                       nbt::writeRoot(makeModernChunkRoot(
                           32, 0, "minecraft:redstone_block")),
                       30);
    AtomicJournalCommitOptions opts;
    opts.faultPoint = AtomicJournalFaultPoint::AfterPartialApply;
    opts.faultAfterApplyCount = 1;
    require(!j.commit(opts), "stage partial crash for WCM");
  }
  {
    World world;
    WorldChunkManager mgr(world, wcmCrashDir / "region");
    mgr.setForced({0, 0}, true);
    mgr.setForced({32, 0}, true);
    const std::vector<ChunkTicketPos> positions{{0, 0}, {32, 0}};
    mgr.ensureChunksLoadedSync(positions, false);
    require(world.getBlock({2, 0, 2}) == Blocks::COBBLESTONE.defaultState() &&
                world.getBlock({514, 0, 2}) ==
                    Blocks::REDSTONE_BLOCK.defaultState(),
            "WorldChunkManager startup automatically recovered both regions");
    (void)mgr.close();
  }

  // 2. Startup rejection on corrupt WAL in WorldChunkManager
  const auto wcmCorruptDir = scratch / "wcm-corrupt";
  writeSeedState(wcmCorruptDir, "minecraft:stone", "minecraft:dirt", 100);
  {
    AtomicJournal j(wcmCorruptDir);
    j.stageRegionChunk("region", 0, 0,
                       nbt::writeRoot(makeModernChunkRoot(
                           0, 0, "minecraft:cobblestone")),
                       30);
    AtomicJournalCommitOptions opts;
    opts.faultPoint = AtomicJournalFaultPoint::AfterCommitMarker;
    (void)j.commit(opts);
    const auto walFile = wcmCorruptDir / AtomicJournal::kWalFilename;
    std::fstream f(walFile, std::ios::binary | std::ios::in | std::ios::out);
    f.seekp(-2, std::ios::end);
    f.put('X');
  }
  bool wcmRejected = false;
  try {
    World world;
    WorldChunkManager mgr(world, wcmCorruptDir / "region");
  } catch (const AtomicJournalError &) {
    wcmRejected = true;
  }
  require(wcmRejected,
          "WorldChunkManager startup must reject corrupt WAL explicitly");

  // 3. Normal multi-region runtime edit + close() save + reopen round-trip
  const auto wcmSaveDir = scratch / "wcm-runtime";
  writeSeedState(wcmSaveDir, "minecraft:stone", "minecraft:stone", 100);
  {
    World world;
    WorldChunkManager mgr(world, wcmSaveDir / "region");
    mgr.setForced({0, 0}, true);
    mgr.setForced({32, 0}, true);
    const std::vector<ChunkTicketPos> positions{{0, 0}, {32, 0}};
    mgr.ensureChunksLoadedSync(positions, false);
    require(world.setBlock({1, 0, 1}, Blocks::REDSTONE_BLOCK.defaultState(), 3) &&
                world.setBlock({513, 0, 1}, Blocks::OBSIDIAN.defaultState(), 3),
            "edit blocks across two regions");
    const auto shutdown = mgr.close();
    require(shutdown.complete && shutdown.unsavedChunks.empty(),
            "WorldChunkManager close() flushed multi-region WAL cleanly");
  }
  require(!std::filesystem::exists(wcmSaveDir / AtomicJournal::kWalFilename) &&
              !std::filesystem::exists(wcmSaveDir /
                                       AtomicJournal::kCommitFilename),
          "no leftover journal files after clean shutdown");
  {
    World world;
    WorldChunkManager mgr(world, wcmSaveDir / "region");
    mgr.setForced({0, 0}, true);
    mgr.setForced({32, 0}, true);
    const std::vector<ChunkTicketPos> positions{{0, 0}, {32, 0}};
    mgr.ensureChunksLoadedSync(positions, false);
    require(world.getBlock({1, 0, 1}) == Blocks::REDSTONE_BLOCK.defaultState() &&
                world.getBlock({513, 0, 1}) == Blocks::OBSIDIAN.defaultState(),
            "multi-region edits survived reopen via AtomicJournal");
    (void)mgr.close();
  }
}

} // namespace

int main(int argc, char **argv) {
  std::filesystem::path scratch =
      argc >= 2
          ? std::filesystem::path(argv[1])
          : (std::filesystem::temp_directory_path() /
             "tuff-datafixer-atomic-save-test");
  std::filesystem::remove_all(scratch);
  std::filesystem::create_directories(scratch);

  testPre118ChunkUpgradeAndDecode(scratch);
  testEntityBlockEntityItemAndPassthrough(scratch);
  testAtomicJournalMultiRegionAndCrashes(scratch);
  testWorldChunkManagerRecoveryAndBatchCommit(scratch);

  std::filesystem::remove_all(scratch);
  std::cout << "datafixer_and_atomic_save_tests passed\n";
  return 0;
}
