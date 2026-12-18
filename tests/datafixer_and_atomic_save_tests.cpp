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
#include "tuff/world/storage/world_layout.hpp"
#include "tuff/world/storage/world_upgrader.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>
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
  require(unpackedHm[0] == 72 + 64 && unpackedHm[255] == 81 + 64,
          "repacked Overworld heightmap column values shifted by +64 for minY=-64");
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
              decodedSword->components->damageOrZero() == 15 &&
              decodedSword->components->get<ComponentId::RepairCost>() && *decodedSword->components->get<ComponentId::RepairCost>() == 3 &&
              decodedSword->components->isUnbreakable() &&
              decodedSword->components->customNamePlain() == "Excalibur" &&
              decodedSword->components->get<ComponentId::Enchantments>() && decodedSword->components->get<ComponentId::Enchantments>()->at("minecraft:sharpness") == 5,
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
              decodedPotion->components->get<ComponentId::PotionContents>() &&
              decodedPotion->components->get<ComponentId::PotionContents>()->potionId == "minecraft:healing" &&
              decodedPotion->components->get<ComponentId::PotionContents>()->customColor == 0xFF00AA &&
              decodedPotion->components->get<ComponentId::PotionContents>()->customEffects.size() == 1 &&
              decodedPotion->components->get<ComponentId::PotionContents>()->customEffects[0].effect ==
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

  // 5. S4C-P0-7: Crash AFTER replacing level.dat but BEFORE journal cleanup ->
  // recover() must NOT overwrite level.dat_old with the already-applied level.dat!
  const auto replayBackupDir = scratch / "wal-replay-preserves-level-old";
  writeSeedState(replayBackupDir, "minecraft:stone", "minecraft:dirt", 100);
  // Advance once so level.dat=150 and level.dat_old=100.
  {
    const auto midMeta = makeModernWorldMetadata(150, 12345);
    saveWorldMetadata(replayBackupDir, midMeta);
  }
  {
    AtomicJournal j(replayBackupDir);
    const auto newMeta = makeModernWorldMetadata(250, 12345);
    j.stageFile("level.dat",
                nbt::compress(nbt::writeRoot(newMeta.levelRoot), 15 + 16),
                /*keepOldBackup=*/true);
    j.stageRegionChunk("region", 0, 0,
                       nbt::writeRoot(makeModernChunkRoot(
                           0, 0, "minecraft:redstone_block")),
                       35);
    AtomicJournalCommitOptions opts;
    opts.faultPoint = AtomicJournalFaultPoint::AfterPartialApply;
    opts.faultAfterApplyCount = 1;
    require(!j.commit(opts),
            "AfterPartialApply(1) halts right after replacing level.dat");
  }
  auto readGameTimeOf = [](const std::filesystem::path &datPath) -> std::int64_t {
    const auto doc = saved_data::readGzipNbt(datPath);
    require(doc.has_value() && doc->value.isCompound(),
            "read level dat file for gameTime check");
    return doc->value.get("Data")->get("Time")->asNumber();
  };
  require(readGameTimeOf(replayBackupDir / "level.dat") == 250 &&
              readGameTimeOf(replayBackupDir / "level.dat_old") == 150,
          "before replay: level.dat=250 and level.dat_old=150");
  const auto replayReport = AtomicJournal::recover(replayBackupDir);
  require(replayReport.action == AtomicJournalRecoveryAction::ReplayedCommitted,
          "recover() replays committed journal");
  require(readGameTimeOf(replayBackupDir / "level.dat") == 250 &&
              readGameTimeOf(replayBackupDir / "level.dat_old") == 150 &&
              readChunkSec4PaletteName(replayBackupDir / "region", 0, 0) ==
                  "minecraft:redstone_block",
          "S4C-P0-7: replay preserves pre-commit level.dat_old (150) intact");
}

void testHeightmapUpgradeDimensionsAndClamping() {
  auto packNonSpanning9 = [](const std::vector<std::int32_t> &vals) {
    std::vector<std::int64_t> out(37, 0);
    for (std::size_t i = 0; i < vals.size(); ++i) {
      const std::size_t word = i / 7;
      const unsigned int shift = static_cast<unsigned int>((i % 7) * 9);
      out[word] = static_cast<std::int64_t>(
          static_cast<std::uint64_t>(out[word]) |
          ((static_cast<std::uint64_t>(vals[i]) & 511ULL) << shift));
    }
    return out;
  };
  auto makePre2842Chunk = [&](std::size_t biomeCount) {
    std::vector<std::int32_t> hm(256, 65);
    hm[0] = 0;
    hm[1] = 65;
    hm[2] = 500;
    hm[255] = 255;

    nbt::Tag level = nbt::Tag::makeCompound();
    level.put("xPos", nbt::Tag::makeInt(0));
    level.put("zPos", nbt::Tag::makeInt(0));
    level.put("Status", nbt::Tag::makeString("full"));
    nbt::Tag heightmaps = nbt::Tag::makeCompound();
    heightmaps.put("WORLD_SURFACE", nbt::Tag::makeLongArray(packNonSpanning9(hm)));
    heightmaps.put("MOTION_BLOCKING", nbt::Tag::makeLongArray(packNonSpanning9(hm)));
    level.put("Heightmaps", std::move(heightmaps));
    level.put("Biomes",
              nbt::Tag::makeIntArray(std::vector<std::int32_t>(biomeCount, 1)));
    level.put("Sections", nbt::Tag::makeList(10));

    nbt::RootTag doc;
    doc.value = nbt::Tag::makeCompound();
    doc.value.put("DataVersion", nbt::Tag::makeInt(2730));
    doc.value.put("Level", std::move(level));
    return doc;
  };

  auto extractHm = [](const nbt::RootTag &doc, std::string_view key) {
    const auto &longs = doc.value.get("Heightmaps")->get(key)->asLongs();
    std::vector<std::uint64_t> words(longs.begin(), longs.end());
    return unpackNonSpanningForTest(words, 256, 9);
  };

  // 1. Overworld pre-2842 chunk: nonzero +64, 0 stays 0, 500 clamps to 511, yPos=-4.
  {
    auto ow = makePre2842Chunk(1024);
    require(DataFixer::upgradeChunkNbt(ow, "minecraft:overworld"),
            "Overworld pre-2842 chunk upgraded");
    require(ow.value.get("yPos")->asNumber() == -4,
            "Overworld upgraded chunk yPos == -4");
    const auto ws = extractHm(ow, "WORLD_SURFACE");
    const auto mb = extractHm(ow, "MOTION_BLOCKING");
    require(ws[0] == 0 && ws[1] == 129 && ws[2] == 511 && ws[255] == 319,
            "S4C-P0-3: Overworld WORLD_SURFACE shifted +64 with 0 kept and 511 clamped");
    require(mb[0] == 0 && mb[1] == 129 && mb[2] == 511 && mb[255] == 319,
            "S4C-P0-3: Overworld MOTION_BLOCKING shifted +64");
  }

  // 2. Nether pre-2842 chunk: heightmaps NOT shifted, yPos=0.
  {
    auto nether = makePre2842Chunk(1024);
    require(DataFixer::upgradeChunkNbt(nether, "minecraft:the_nether"),
            "Nether pre-2842 chunk upgraded");
    require(nether.value.get("yPos")->asNumber() == 0,
            "Nether upgraded chunk yPos == 0");
    const auto ws = extractHm(nether, "WORLD_SURFACE");
    require(ws[0] == 0 && ws[1] == 65 && ws[2] == 500 && ws[255] == 255,
            "S4C-P0-3: Nether heightmaps must NOT be shifted by +64");
  }

  // 3. Pre-2832 Overworld chunk already at increased height (1536 biomes): NOT shifted.
  {
    auto tallOw = makePre2842Chunk(1536);
    require(DataFixer::upgradeChunkNbt(tallOw, "minecraft:overworld"),
            "increased-height Overworld chunk upgraded");
    const auto ws = extractHm(tallOw, "WORLD_SURFACE");
    require(ws[0] == 0 && ws[1] == 65 && ws[2] == 500 && ws[255] == 255,
            "S4C-P0-3: already increased-height chunk heightmaps must NOT be double-shifted");
  }

  // 4. S4C-P0-3: Chunk saved at DV 2835 (between 2832 ChunkHeightAndBiomeFix
  //    and 2841 ChunkProtoTickListFix) lacks both Biomes and yPos, and MUST NOT
  //    be shifted a second time!
  {
    std::vector<std::int32_t> alreadyShiftedHm(256, 129);
    alreadyShiftedHm[0] = 0;
    alreadyShiftedHm[1] = 129;
    alreadyShiftedHm[255] = 319;

    nbt::Tag level = nbt::Tag::makeCompound();
    level.put("xPos", nbt::Tag::makeInt(0));
    level.put("zPos", nbt::Tag::makeInt(0));
    level.put("Status", nbt::Tag::makeString("full"));
    nbt::Tag heightmaps = nbt::Tag::makeCompound();
    heightmaps.put("WORLD_SURFACE",
                   nbt::Tag::makeLongArray(packNonSpanning9(alreadyShiftedHm)));
    level.put("Heightmaps", std::move(heightmaps));
    // Already 24 PostProcessing entries (padded at 2832).
    std::vector<nbt::Tag> post24;
    for (int i = 0; i < 24; ++i)
      post24.push_back(nbt::Tag::makeList(2));
    level.put("PostProcessing", nbt::Tag::makeList(9, std::move(post24)));
    level.put("Sections", nbt::Tag::makeList(10));

    nbt::RootTag doc;
    doc.value = nbt::Tag::makeCompound();
    doc.value.put("DataVersion", nbt::Tag::makeInt(2835));
    doc.value.put("Level", std::move(level));

    require(DataFixer::upgradeChunkNbt(doc, "minecraft:overworld"),
            "DV 2835 Overworld chunk upgraded");
    require(doc.value.get("yPos")->asNumber() == -4,
            "DV 2835 Overworld chunk gets yPos=-4");
    const auto ws = extractHm(doc, "WORLD_SURFACE");
    require(ws[0] == 0 && ws[1] == 129 && ws[255] == 319,
            "S4C-P0-3: DV 2835 Overworld heightmaps must NOT be double-shifted");
    require(doc.value.get("PostProcessing")->asList().size() == 24,
            "DV 2835 PostProcessing must remain 24 entries");
  }

  // 5. Legacy PostProcessing / ToBeTicked / LiquidsToBeTicked +64 shift at DV 2832.
  {
    auto ow = makePre2842Chunk(1024);
    nbt::Tag *lvl = ow.value.get("Level");
    auto make16ListsWithMarkerAt0 = [](std::int16_t marker) {
      std::vector<nbt::Tag> lists;
      lists.reserve(16);
      for (int i = 0; i < 16; ++i) {
        if (i == 0) {
          lists.push_back(nbt::Tag::makeList(
              2, std::vector<nbt::Tag>{nbt::Tag::makeShort(marker)}));
        } else {
          lists.push_back(nbt::Tag::makeList(2));
        }
      }
      return nbt::Tag::makeList(9, std::move(lists));
    };
    lvl->put("PostProcessing", make16ListsWithMarkerAt0(0x0123));
    lvl->put("ToBeTicked", make16ListsWithMarkerAt0(0x0456));
    lvl->put("LiquidsToBeTicked", make16ListsWithMarkerAt0(0x0789));

    require(DataFixer::upgradeChunkNbt(ow, "minecraft:overworld"),
            "pre-2832 Overworld chunk with PostProcessing upgraded");
    for (const auto &[key, expected] :
         std::array<std::pair<std::string_view, std::int16_t>, 3>{
             {{"PostProcessing", 0x0123},
              {"ToBeTicked", 0x0456},
              {"LiquidsToBeTicked", 0x0789}}}) {
      const nbt::Tag *lst = ow.value.get(key);
      require(lst && lst->isList() && lst->asList().size() == 24,
              std::string(key) + " padded from 16 to 24 sections");
      for (int i = 0; i < 4; ++i) {
        require(lst->asList()[static_cast<std::size_t>(i)].asList().empty(),
                std::string(key) + " prepended empty section list");
      }
      const auto &sec0List = lst->asList()[4].asList();
      require(sec0List.size() == 1 && sec0List[0].asNumber() == expected,
              std::string(key) + " section Y=0 shifted to index 4");
      for (int i = 20; i < 24; ++i) {
        require(lst->asList()[static_cast<std::size_t>(i)].asList().empty(),
                std::string(key) + " appended empty section list");
      }
    }

    // Nether must NOT pad PostProcessing.
    auto nether = makePre2842Chunk(1024);
    nether.value.get("Level")->put("PostProcessing",
                                   make16ListsWithMarkerAt0(0x0123));
    require(DataFixer::upgradeChunkNbt(nether, "minecraft:the_nether"),
            "Nether pre-2832 chunk with PostProcessing upgraded");
    const nbt::Tag *nPost = nether.value.get("PostProcessing");
    require(nPost && nPost->isList() && nPost->asList().size() == 16 &&
                nPost->asList()[0].asList().size() == 1 &&
                nPost->asList()[0].asList()[0].asNumber() == 0x0123,
            "Nether PostProcessing must NOT be shifted");
  }

  // 6. S4C-R-P0-1: below_zero_retrogen + blending_data + Status reset + isLightOn clear
  //    for pre-2832 Overworld chunks with Y=0 bedrock (noise generator vs flat).
  {
    auto packNonSpanning4 = [](const std::vector<std::int32_t> &vals) {
      std::vector<std::int64_t> out(256, 0);
      for (std::size_t i = 0; i < vals.size(); ++i) {
        const std::size_t word = i / 16;
        const unsigned int shift = static_cast<unsigned int>((i % 16) * 4);
        out[word] = static_cast<std::int64_t>(
            static_cast<std::uint64_t>(out[word]) |
            ((static_cast<std::uint64_t>(vals[i]) & 15ULL) << shift));
      }
      return out;
    };
    auto makeBedrockPre2832Chunk = [&]() {
      auto doc = makePre2842Chunk(1024);
      nbt::Tag *lvl = doc.value.get("Level");
      lvl->put("isLightOn", nbt::Tag::makeByte(1));

      nbt::Tag sec0 = nbt::Tag::makeCompound();
      sec0.put("Y", nbt::Tag::makeByte(0));
      std::vector<nbt::Tag> pal;
      pal.push_back(makePaletteEntry("minecraft:bedrock")); // 0
      pal.push_back(makePaletteEntry("minecraft:air"));     // 1
      pal.push_back(makePaletteEntry("minecraft:stone"));   // 2
      std::vector<std::int32_t> indices(4096, 2);
      // Y=0 layer (indices 0..255): bedrock everywhere except air at (x=1,z=0)
      // (bit 1) and (x=3,z=2) (bit 2*16+3 = 35).
      for (int i = 0; i < 256; ++i)
        indices[static_cast<std::size_t>(i)] = 0;
      indices[1] = 1;
      indices[2 * 16 + 3] = 1;
      sec0.put("Palette", nbt::Tag::makeList(10, std::move(pal)));
      sec0.put("BlockStates", nbt::Tag::makeLongArray(packNonSpanning4(indices)));
      std::vector<nbt::Tag> secs;
      secs.push_back(std::move(sec0));
      lvl->put("Sections", nbt::Tag::makeList(10, std::move(secs)));
      return doc;
    };

    // Noise Overworld chunk: creates below_zero_retrogen + blending_data + resets Status.
    auto noiseOw = makeBedrockPre2832Chunk();
    require(DataFixer::upgradeChunkNbt(noiseOw, "minecraft:overworld"),
            "pre-2832 Overworld bedrock chunk upgraded");
    require(noiseOw.value.get("Status")->asStringView() == "minecraft:empty",
            "S4C-R-P0-1: Status reset to minecraft:empty for below-zero retrogen");
    const nbt::Tag *blend = noiseOw.value.get("blending_data");
    require(blend && blend->isCompound() &&
                !blend->contains("old_noise") &&
                blend->get("min_section")->asNumber() == 0 &&
                blend->get("max_section")->asNumber() == 16,
            "S4C-R-P0-1 + DV 4295 BlendingDataFix: blending_data normalized to min_section=0 max_section=16 without old_noise");
    const nbt::Tag *bzr = noiseOw.value.get("below_zero_retrogen");
    require(bzr && bzr->isCompound() &&
                bzr->get("target_status")->asStringView() == "minecraft:spawn",
            "S4C-R-P0-1: below_zero_retrogen.target_status remapped full->heightmaps->minecraft:spawn");
    const nbt::Tag *mb = bzr->get("missing_bedrock");
    require(mb && mb->isLongArray() && mb->asLongs().size() == 1,
            "S4C-R-P0-1: missing_bedrock trimmed to 1 long");
    const std::uint64_t expectedMask = (1ULL << 1) | (1ULL << 35);
    require(static_cast<std::uint64_t>(mb->asLongs()[0]) == expectedMask,
            "S4C-R-P0-1: missing_bedrock bitmask encodes exact Y=0 air cells");
    require(!noiseOw.value.contains("isLightOn"),
            "S4C-R-P0-1 + ChunkDeleteLightFix: isLightOn removed");

    // Superflat Overworld chunk (__context.generator == "minecraft:flat"):
    // heightmaps still shift, but NO below_zero_retrogen and Status stays full.
    auto flatOw = makeBedrockPre2832Chunk();
    nbt::Tag ctxTag = nbt::Tag::makeCompound();
    ctxTag.put("dimension", nbt::Tag::makeString("minecraft:overworld"));
    ctxTag.put("generator", nbt::Tag::makeString("minecraft:flat"));
    flatOw.value.put("__context", std::move(ctxTag));
    require(DataFixer::upgradeChunkNbt(flatOw, "minecraft:overworld"),
            "superflat pre-2832 Overworld chunk upgraded");
    require(!flatOw.value.contains("below_zero_retrogen") &&
                !flatOw.value.contains("blending_data") &&
                flatOw.value.get("Status")->asStringView() == "minecraft:full",
            "S4C-R-P0-1: superflat Overworld must NOT generate below_zero_retrogen");

    // Tiny Polish: DV 4295 BlendingDataFix must erase legacy old_noise /
    // blending_data even when __context.generator == "minecraft:flat".
    nbt::RootTag flatOldNoise = makeModernChunkRoot(0, 0, "minecraft:stone");
    flatOldNoise.value.put("DataVersion", nbt::Tag::makeInt(4294));
    nbt::Tag flatCtx = nbt::Tag::makeCompound();
    flatCtx.put("dimension", nbt::Tag::makeString("minecraft:overworld"));
    flatCtx.put("generator", nbt::Tag::makeString("minecraft:flat"));
    flatOldNoise.value.put("__context", std::move(flatCtx));
    nbt::Tag legacyBlend = nbt::Tag::makeCompound();
    legacyBlend.put("min_section", nbt::Tag::makeInt(-4));
    legacyBlend.put("max_section", nbt::Tag::makeInt(20));
    legacyBlend.put("old_noise", nbt::Tag::makeByte(1));
    flatOldNoise.value.put("blending_data", std::move(legacyBlend));
    require(DataFixer::defaultFixer().upgrade(FixDomain::Chunk,
                                              flatOldNoise.value, 4295),
            "DV 4294 -> 4295 flat chunk upgrade");
    const nbt::Tag *flatBlendAfter = flatOldNoise.value.get("blending_data");
    require(flatBlendAfter == nullptr || !flatBlendAfter->contains("old_noise"),
            "DV 4295 BlendingDataFix strips legacy old_noise on flat generator chunks");
  }

  // 7. Versioned ChunkDeleteLightFix at DV 3451 and DV 4537.
  {
    auto makeLitChunkAtDv = [](std::int32_t dv) {
      nbt::RootTag doc = makeModernChunkRoot(0, 0, "minecraft:stone");
      doc.value.put("DataVersion", nbt::Tag::makeInt(dv));
      doc.value.put("isLightOn", nbt::Tag::makeByte(1));
      nbt::Tag &sec0 = doc.value.get("sections")->asList()[0];
      sec0.put("BlockLight",
               nbt::Tag::makeByteArray(std::vector<std::int8_t>(2048, 0x22)));
      sec0.put("SkyLight",
               nbt::Tag::makeByteArray(std::vector<std::int8_t>(2048, 0x55)));
      return doc;
    };

    // DV 3400 -> 3451: crosses 3451 -> light deleted.
    auto c3400 = makeLitChunkAtDv(3400);
    require(DataFixer::defaultFixer().upgrade(FixDomain::Chunk, c3400.value, 3451),
            "DV 3400 -> 3451 upgrade");
    require(!c3400.value.contains("isLightOn") &&
                !c3400.value.get("sections")->asList()[0].contains("BlockLight") &&
                !c3400.value.get("sections")->asList()[0].contains("SkyLight"),
            "ChunkDeleteLightFix v3451 strips isLightOn, BlockLight, SkyLight");

    // DV 3451 -> 4536: does NOT cross 3451 or 4537 -> light preserved.
    auto c3451Mid = makeLitChunkAtDv(3451);
    require(DataFixer::defaultFixer().upgrade(FixDomain::Chunk, c3451Mid.value, 4536),
            "DV 3451 -> 4536 upgrade");
    require(c3451Mid.value.contains("isLightOn") &&
                c3451Mid.value.get("sections")->asList()[0].contains("BlockLight") &&
                c3451Mid.value.get("sections")->asList()[0].contains("SkyLight"),
            "DV 3451 -> 4536 preserves light");

    // DV 3451 -> 4537: crosses 4537 -> light deleted.
    auto c3451To4537 = makeLitChunkAtDv(3451);
    require(DataFixer::defaultFixer().upgrade(FixDomain::Chunk, c3451To4537.value, 4537),
            "DV 3451 -> 4537 upgrade");
    require(!c3451To4537.value.contains("isLightOn") &&
                !c3451To4537.value.get("sections")->asList()[0].contains("BlockLight") &&
                !c3451To4537.value.get("sections")->asList()[0].contains("SkyLight"),
            "ChunkDeleteLightFix v4537 strips isLightOn, BlockLight, SkyLight");

    // DV 4537 -> 4786: does NOT cross 4537 -> light preserved.
    auto c4537 = makeLitChunkAtDv(4537);
    require(DataFixer::upgradeChunkNbt(c4537, "minecraft:overworld"),
            "DV 4537 -> 4786 upgrade");
    require(c4537.value.contains("isLightOn") &&
                c4537.value.get("sections")->asList()[0].contains("BlockLight") &&
                c4537.value.get("sections")->asList()[0].contains("SkyLight"),
            "DV 4537 -> 4786 preserves light");
  }
}

void testScheduledEventsCodecAndWorldUpgraderClockMigration(
    const std::filesystem::path &scratch) {
  // 1. Direct scheduled_events.dat codec round-trip (S4C-P0-2)
  const auto codecDir = scratch / "scheduled-events-codec";
  std::filesystem::create_directories(codecDir);
  {
    std::vector<ScheduledEventEntry> loaded;
    std::string err;
    require(loadScheduledEventsFile(codecDir, loaded, &err) && loaded.empty() &&
                err.empty(),
            "missing scheduled_events.dat returns true with empty list");

    const std::vector<ScheduledEventEntry> input{
        {"tick_fn", 1200, "minecraft:function", "test:run_step"},
        {"tick_tag", 2400, "minecraft:function_tag", "test:daily_hooks"},
    };
    require(saveScheduledEventsFile(codecDir, input, &err) && err.empty(),
            "saveScheduledEventsFile succeeds");

    // Verify exact 26.1 TimerQueue SavedData NBT schema on disk.
    const auto rawDoc = saved_data::readGzipNbt(
        codecDir / "data" / "minecraft" / "scheduled_events.dat");
    require(rawDoc.has_value() && rawDoc->value.isCompound() &&
                rawDoc->value.get("DataVersion")->asNumber() == 4786,
            "scheduled_events.dat DataVersion == 4786");
    const nbt::Tag *eventsList = rawDoc->value.get("data")->get("events");
    require(eventsList && eventsList->isList() && eventsList->asList().size() == 2,
            "scheduled_events.dat has data.events list of 2 entries");
    const nbt::Tag &ev0 = eventsList->asList()[0];
    require(ev0.get("id")->asStringView() == "tick_fn" &&
                ev0.get("trigger_time")->asNumber() == 1200 &&
                ev0.get("callback")->get("type")->asStringView() ==
                    "minecraft:function" &&
                ev0.get("callback")->get("id")->asStringView() == "test:run_step",
            "scheduled_events.dat uses exact 26.1 TimerQueue snake_case schema");

    require(loadScheduledEventsFile(codecDir, loaded, &err) && err.empty() &&
                loaded.size() == 2,
            "loadScheduledEventsFile round-trips");
    require(loaded[0].name == "tick_fn" && loaded[0].triggerTime == 1200 &&
                loaded[0].callbackType == "minecraft:function" &&
                loaded[0].callbackId == "test:run_step" &&
                loaded[1].name == "tick_tag" && loaded[1].triggerTime == 2400 &&
                loaded[1].callbackType == "minecraft:function_tag" &&
                loaded[1].callbackId == "test:daily_hooks",
            "scheduled events values match verbatim");
  }

  // 2. WorldUpgrader migrates legacy DayTime -> world_clocks.dat (S4C-P0-1)
  //    AND legacy ScheduledEvents TAG_List -> scheduled_events.dat (S4C-P0-2)
  auto makeLegacyWorld = [&](const std::filesystem::path &dir,
                             std::int64_t gameTime,
                             std::optional<std::int64_t> dayTime,
                             bool withScheduledEvents) {
    std::filesystem::create_directories(dir / "region");
    nbt::Tag data = nbt::Tag::makeCompound();
    data.put("DataVersion", nbt::Tag::makeInt(3953));
    data.put("version", nbt::Tag::makeInt(19133));
    data.put("LevelName", nbt::Tag::makeString("legacy_clock_test"));
    data.put("Time", nbt::Tag::makeLong(gameTime));
    if (dayTime.has_value())
      data.put("DayTime", nbt::Tag::makeLong(*dayTime));
    data.put("RandomSeed", nbt::Tag::makeLong(777));
    if (withScheduledEvents) {
      std::vector<nbt::Tag> legacyEvents;
      {
        nbt::Tag cb = nbt::Tag::makeCompound();
        cb.put("Type", nbt::Tag::makeString("function"));
        cb.put("Name", nbt::Tag::makeString("demo:step"));
        nbt::Tag ev = nbt::Tag::makeCompound();
        ev.put("Name", nbt::Tag::makeString("ev_one"));
        ev.put("TriggerTime", nbt::Tag::makeLong(50500));
        ev.put("Callback", std::move(cb));
        legacyEvents.push_back(std::move(ev));
      }
      {
        nbt::Tag cb = nbt::Tag::makeCompound();
        cb.put("Type", nbt::Tag::makeString("function_tag"));
        cb.put("Name", nbt::Tag::makeString("demo:batch"));
        nbt::Tag ev = nbt::Tag::makeCompound();
        ev.put("Name", nbt::Tag::makeString("ev_two"));
        ev.put("TriggerTime", nbt::Tag::makeLong(51000));
        ev.put("Callback", std::move(cb));
        legacyEvents.push_back(std::move(ev));
      }
      data.put("ScheduledEvents", nbt::Tag::makeList(10, std::move(legacyEvents)));
    }
    nbt::RootTag lvl;
    lvl.value = nbt::Tag::makeCompound();
    lvl.value.put("Data", std::move(data));
    saved_data::writeGzipNbtAtomic(dir / "level.dat", lvl, false);
  };

  {
    const auto w1 = scratch / "upgrade-daytime-and-events";
    makeLegacyWorld(w1, 50000, 18234, true);
    storage::WorldUpgradeOptions opts;
    opts.worldRoot = w1;
    opts.createBackup = false;
    const auto res = storage::WorldUpgrader::run(opts);
    require(res.ok && !res.rolledBack,
            "WorldUpgrader::run succeeded for legacy DayTime + ScheduledEvents: " +
                res.errorMessage);

    const auto clocksPath = w1 / "data" / "minecraft" / "world_clocks.dat";
    require(std::filesystem::exists(clocksPath),
            "S4C-P0-1: world_clocks.dat extracted from legacy DayTime");
    const auto clocks = WorldClocks::load(clocksPath);
    require(clocks.state(BuiltinWorldClock::Overworld).totalTicks == 18234 &&
                !clocks.state(BuiltinWorldClock::Overworld).paused,
            "S4C-P0-1: Overworld clock preserved exact legacy DayTime (18234)");
    const auto meta = loadWorldMetadata(w1);
    require(meta.worldClocks.state(BuiltinWorldClock::Overworld).totalTicks ==
                18234,
            "S4C-P0-1: loadWorldMetadata sees preserved Overworld clock");
    const nbt::Tag *lvlData = meta.levelRoot.value.get("Data");
    require(!lvlData->contains("DayTime") && !lvlData->contains("world_clocks") &&
                !lvlData->contains("ScheduledEvents") &&
                !lvlData->contains("scheduled_events"),
            "legacy DayTime and ScheduledEvents removed from upgraded level.dat");

    std::vector<ScheduledEventEntry> migratedEvents;
    std::string err;
    require(loadScheduledEventsFile(w1, migratedEvents, &err) && err.empty() &&
                migratedEvents.size() == 2,
            "S4C-P0-2: legacy ScheduledEvents list migrated to scheduled_events.dat");
    require(migratedEvents[0].name == "ev_one" &&
                migratedEvents[0].triggerTime == 50500 &&
                migratedEvents[0].callbackType == "minecraft:function" &&
                migratedEvents[0].callbackId == "demo:step" &&
                migratedEvents[1].name == "ev_two" &&
                migratedEvents[1].triggerTime == 51000 &&
                migratedEvents[1].callbackType == "minecraft:function_tag" &&
                migratedEvents[1].callbackId == "demo:batch",
            "S4C-P0-2: migrated scheduled events match original entries");
  }

  // 3. Legacy world without DayTime falls back to Time (Java DayTimeToClockFix.java:18-19)
  {
    const auto w2 = scratch / "upgrade-time-fallback";
    makeLegacyWorld(w2, 54321, std::nullopt, false);
    storage::WorldUpgradeOptions opts;
    opts.worldRoot = w2;
    opts.createBackup = false;
    const auto res = storage::WorldUpgrader::run(opts);
    require(res.ok && !res.rolledBack,
            "WorldUpgrader::run succeeded for Time fallback: " +
                res.errorMessage);
    const auto clocks =
        WorldClocks::load(w2 / "data" / "minecraft" / "world_clocks.dat");
    require(clocks.state(BuiltinWorldClock::Overworld).totalTicks == 54321,
            "S4C-P0-1: missing DayTime falls back to Time (54321)");
  }

  // 4. S4C-P0-2: scheduled_events.dat version-aware loading (DV 4772 from Java
  //    LevelDatToSavedDataFileFix, missing DV -> 1343, numeric DV, future DV
  //    rejection, corrupt recovery, and WorldUpgrader stamping DV 4772 -> 4786).
  {
    const auto seDir = scratch / "scheduled-events-dv4772";
    require(ensureWorldDirectory(seDir, 4242LL), "create fresh 26.1 world");
    const auto sePath =
        seDir / "data" / "minecraft" / "scheduled_events.dat";

    auto makeEventTag = [](std::string_view id, std::int64_t time,
                           std::string_view cbType, std::string_view cbId) {
      nbt::Tag cb = nbt::Tag::makeCompound();
      cb.put("type", nbt::Tag::makeString(cbType));
      cb.put("id", nbt::Tag::makeString(cbId));
      nbt::Tag ev = nbt::Tag::makeCompound();
      ev.put("id", nbt::Tag::makeString(id));
      ev.put("trigger_time", nbt::Tag::makeLong(time));
      ev.put("callback", std::move(cb));
      return ev;
    };

    // 4a) DV 4772 written by Java LevelDatToSavedDataFileFix
    {
      nbt::RootTag doc;
      doc.value = nbt::Tag::makeCompound();
      doc.value.put("DataVersion", nbt::Tag::makeInt(4772));
      nbt::Tag data = nbt::Tag::makeCompound();
      data.put("events",
               nbt::Tag::makeList(10, {makeEventTag("java_ev", 900,
                                                    "minecraft:function",
                                                    "demo:from_4772")}));
      doc.value.put("data", std::move(data));
      saved_data::writeGzipNbtAtomic(sePath, doc, false);

      std::vector<ScheduledEventEntry> loaded;
      std::string err;
      require(loadScheduledEventsFile(seDir, loaded, &err) && err.empty() &&
                  loaded.size() == 1 && loaded[0].name == "java_ev" &&
                  loaded[0].triggerTime == 900 &&
                  loaded[0].callbackId == "demo:from_4772",
              "S4C-P0-2: DV 4772 scheduled_events.dat loads cleanly");

      // WorldUpgrader::run upgrades existing DV 4772 scheduled_events.dat to 4786.
      storage::WorldUpgradeOptions opts;
      opts.worldRoot = seDir;
      opts.createBackup = false;
      const auto upRes = storage::WorldUpgrader::run(opts);
      require(upRes.ok && !upRes.rolledBack,
              "S4C-P0-2: WorldUpgrader stamps existing DV 4772 scheduled_events.dat: " +
                  upRes.errorMessage);
      const auto upgradedDoc = saved_data::readGzipNbt(sePath);
      require(upgradedDoc.has_value() &&
                  upgradedDoc->value.get("DataVersion")->asNumber() == 4786,
              "S4C-P0-2: scheduled_events.dat stamped to DataVersion 4786");
    }

    // 4b) Missing DataVersion (defaults to 1343) + legacy PascalCase fields
    {
      nbt::RootTag doc;
      doc.value = nbt::Tag::makeCompound();
      nbt::Tag cb = nbt::Tag::makeCompound();
      cb.put("Type", nbt::Tag::makeString("function_tag"));
      cb.put("Name", nbt::Tag::makeString("demo:legacy_tag"));
      nbt::Tag ev = nbt::Tag::makeCompound();
      ev.put("Name", nbt::Tag::makeString("legacy_ev"));
      ev.put("TriggerTime", nbt::Tag::makeLong(1234));
      ev.put("Callback", std::move(cb));
      nbt::Tag data = nbt::Tag::makeCompound();
      data.put("events", nbt::Tag::makeList(10, {std::move(ev)}));
      doc.value.put("data", std::move(data));
      saved_data::writeGzipNbtAtomic(sePath, doc, false);

      std::vector<ScheduledEventEntry> loaded;
      std::string err;
      require(loadScheduledEventsFile(seDir, loaded, &err) && err.empty() &&
                  loaded.size() == 1 && loaded[0].name == "legacy_ev" &&
                  loaded[0].callbackType == "minecraft:function_tag" &&
                  loaded[0].callbackId == "demo:legacy_tag",
              "S4C-P0-2: missing DataVersion scheduled_events.dat defaults to 1343 and loads");
    }

    // 4c) Numeric DataVersion (TAG_Short 4772)
    {
      nbt::RootTag doc;
      doc.value = nbt::Tag::makeCompound();
      doc.value.put("DataVersion", nbt::Tag::makeShort(4772));
      nbt::Tag data = nbt::Tag::makeCompound();
      data.put("events",
               nbt::Tag::makeList(10, {makeEventTag("short_ev", 55,
                                                    "minecraft:function",
                                                    "demo:short_dv")}));
      doc.value.put("data", std::move(data));
      saved_data::writeGzipNbtAtomic(sePath, doc, false);

      std::vector<ScheduledEventEntry> loaded;
      std::string err;
      require(loadScheduledEventsFile(seDir, loaded, &err) && err.empty() &&
                  loaded.size() == 1 && loaded[0].name == "short_ev",
              "S4C-P0-2: TAG_Short DataVersion loads cleanly");
    }

    // 4d) Future DV 4787 rejected & corrupt file recovers to empty queue without throwing
    {
      nbt::RootTag futureDoc;
      futureDoc.value = nbt::Tag::makeCompound();
      futureDoc.value.put("DataVersion", nbt::Tag::makeInt(4787));
      futureDoc.value.put("data", nbt::Tag::makeCompound());
      saved_data::writeGzipNbtAtomic(sePath, futureDoc, false);

      std::vector<ScheduledEventEntry> loaded{{"stale", 1, "minecraft:function", "x:y"}};
      std::string err;
      require(!loadScheduledEventsFile(seDir, loaded, &err) && loaded.empty() &&
                  !err.empty(),
              "S4C-P0-2: future DV 4787 rejected with empty queue");

      std::ofstream corrupt(sePath, std::ios::binary | std::ios::trunc);
      corrupt << "corrupt-scheduled-events";
      corrupt.close();
      loaded.push_back({"stale", 1, "minecraft:function", "x:y"});
      err.clear();
      require(!loadScheduledEventsFile(seDir, loaded, &err) && loaded.empty() &&
                  !err.empty(),
              "S4C-P0-2: corrupt scheduled_events.dat recovers to empty queue without throwing");
    }
  }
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
  testHeightmapUpgradeDimensionsAndClamping();
  testScheduledEventsCodecAndWorldUpgraderClockMigration(scratch);
  testEntityBlockEntityItemAndPassthrough(scratch);
  testAtomicJournalMultiRegionAndCrashes(scratch);
  testWorldChunkManagerRecoveryAndBatchCommit(scratch);

  std::filesystem::remove_all(scratch);
  std::cout << "datafixer_and_atomic_save_tests passed\n";
  return 0;
}
