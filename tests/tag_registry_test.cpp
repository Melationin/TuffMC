#include "tuff/core/tag_registry.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/block_tags.hpp"
#include "tuff/world/block/copper_family.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_tags.hpp"
#include "tuff/world/level/world.hpp"

#include <zlib.h>

#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <vector>

using namespace tuff;

namespace {

void writeFile(const std::filesystem::path &path, const std::string &content) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary);
  out.write(content.data(), static_cast<std::streamsize>(content.size()));
  assert(out.good());
}

void writeZipPack(
    const std::filesystem::path &path,
    const std::vector<std::pair<std::string, std::string>> &files,
    bool compressed) {
  std::vector<unsigned char> bytes;
  const auto u16 = [&](std::uint16_t x) {
    bytes.push_back(static_cast<unsigned char>(x & 0xFF));
    bytes.push_back(static_cast<unsigned char>((x >> 8) & 0xFF));
  };
  const auto u32 = [&](std::uint32_t x) {
    u16(static_cast<std::uint16_t>(x & 0xFFFF));
    u16(static_cast<std::uint16_t>((x >> 16) & 0xFFFF));
  };

  struct CentralEntry {
    std::string name;
    std::uint32_t crc;
    std::uint32_t compressedSize;
    std::uint32_t uncompressedSize;
    std::uint16_t method;
    std::uint32_t localOffset;
  };
  std::vector<CentralEntry> centralEntries;

  for (const auto &[name, contents] : files) {
    std::vector<unsigned char> payload(contents.begin(), contents.end());
    if (compressed) {
      z_stream z{};
      assert(deflateInit2(&z, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 8,
                          Z_DEFAULT_STRATEGY) == Z_OK);
      std::vector<unsigned char> encoded(
          compressBound(static_cast<uLong>(contents.size())) + 16);
      z.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(contents.data()));
      z.avail_in = static_cast<uInt>(contents.size());
      z.next_out = encoded.data();
      z.avail_out = static_cast<uInt>(encoded.size());
      assert(deflate(&z, Z_FINISH) == Z_STREAM_END);
      encoded.resize(z.total_out);
      deflateEnd(&z);
      payload = std::move(encoded);
    }
    const std::uint32_t checksum = static_cast<std::uint32_t>(
        crc32(0, reinterpret_cast<const Bytef *>(contents.data()),
              static_cast<uInt>(contents.size())));
    const std::uint16_t method = compressed ? 8 : 0;
    const std::uint32_t localOffset = static_cast<std::uint32_t>(bytes.size());

    u32(0x04034b50);
    u16(20);
    u16(0);
    u16(method);
    u16(0);
    u16(0);
    u32(checksum);
    u32(static_cast<std::uint32_t>(payload.size()));
    u32(static_cast<std::uint32_t>(contents.size()));
    u16(static_cast<std::uint16_t>(name.size()));
    u16(0);
    bytes.insert(bytes.end(), name.begin(), name.end());
    bytes.insert(bytes.end(), payload.begin(), payload.end());

    centralEntries.push_back(
        {name, checksum, static_cast<std::uint32_t>(payload.size()),
         static_cast<std::uint32_t>(contents.size()), method, localOffset});
  }

  const std::uint32_t centralOffset = static_cast<std::uint32_t>(bytes.size());
  for (const auto &ce : centralEntries) {
    u32(0x02014b50);
    u16(20);
    u16(20);
    u16(0);
    u16(ce.method);
    u16(0);
    u16(0);
    u32(ce.crc);
    u32(ce.compressedSize);
    u32(ce.uncompressedSize);
    u16(static_cast<std::uint16_t>(ce.name.size()));
    u16(0);
    u16(0);
    u16(0);
    u16(0);
    u32(0);
    u32(ce.localOffset);
    bytes.insert(bytes.end(), ce.name.begin(), ce.name.end());
  }
  const std::uint32_t directorySize =
      static_cast<std::uint32_t>(bytes.size()) - centralOffset;
  u32(0x06054b50);
  u16(0);
  u16(0);
  u16(static_cast<std::uint16_t>(centralEntries.size()));
  u16(static_cast<std::uint16_t>(centralEntries.size()));
  u32(directorySize);
  u32(centralOffset);
  u16(0);

  std::ofstream out(path, std::ios::binary);
  out.write(reinterpret_cast<const char *>(bytes.data()),
            static_cast<std::streamsize>(bytes.size()));
  assert(out.good());
}

void testVanillaCountsAndMembers() {
  const auto &vanilla = vanillaTagBundle();
  assert(vanilla != nullptr);
  assert(!vanilla->hasCustomAny);
  assert(!vanilla->hasCustomBlocks);

  // All 5 built-in tag counts match official 26.1 exports.
  assert(kBlockTagCount == 248);
  assert(kItemTagCount == 207);
  assert(kEntityTypeTagCount == 47);
  assert(kBiomeTagCount == 68);
  assert(kStructureTagCount == 20);
  assert(kEntityTypeCount == 157);

  assert(vanilla->blocks.builtinTagCount() == 248);
  assert(vanilla->blocks.entries().size() == 248);
  assert(vanilla->items.builtinTagCount() == 207);
  assert(vanilla->items.entries().size() == 207);
  assert(vanilla->entityTypes.builtinTagCount() == 47);
  assert(vanilla->entityTypes.entries().size() == 47);
  assert(vanilla->biomes.builtinTagCount() == 68);
  assert(vanilla->biomes.entries().size() == 68);
  assert(vanilla->structures.builtinTagCount() == 20);
  assert(vanilla->structures.entries().size() == 20);

  World world;
  assert(!world.hasCustomBlockTags());
  assert(world.customBlockTags() == nullptr);
  assert(&world.tagBundle() == vanilla.get());

  // Critical 26.1 block tags
  assert(world.hasTag(Blocks::BEETROOTS, BlockTag::BeeGrowables));
  assert(world.hasTag(Blocks::SWEET_BERRY_BUSH, BlockTag::BeeGrowables));
  assert(world.hasTag(Blocks::CAVE_VINES, BlockTag::BeeGrowables));
  assert(world.hasTag(Blocks::CAVE_VINES_PLANT, BlockTag::BeeGrowables));
  assert(!world.hasTag(Blocks::STONE, BlockTag::BeeGrowables));

  assert(world.hasTag(Blocks::OAK_DOOR, BlockTag::WoodenDoors));
  assert(world.hasTag(Blocks::OAK_DOOR, BlockTag::Doors));
  assert(!world.hasTag(Blocks::COPPER_DOOR, BlockTag::WoodenDoors));
  assert(!world.hasTag(Blocks::EXPOSED_COPPER_DOOR, BlockTag::WoodenDoors));
  assert(!world.hasTag(Blocks::WAXED_COPPER_DOOR, BlockTag::WoodenDoors));
  assert(world.hasTag(Blocks::COPPER_DOOR, BlockTag::Doors));

  assert(world.hasTag(Blocks::COPPER_GOLEM_STATUE, BlockTag::CopperGolemStatues));
  assert(world.hasTag(Blocks::WAXED_OXIDIZED_COPPER_GOLEM_STATUE,
                      BlockTag::CopperGolemStatues));
  assert(world.hasTag(Blocks::LIGHTNING_ROD, BlockTag::LightningRods));
  assert(world.hasTag(Blocks::WAXED_EXPOSED_LIGHTNING_ROD,
                      BlockTag::LightningRods));
  assert(world.hasTag(Blocks::COPPER_CHEST, BlockTag::CopperChests));

  // Critical 26.1 entity_type tags
  assert(world.hasTag(EntityTypeId::Parched, EntityTypeTag::Skeletons));
  assert(world.hasTag(EntityTypeId::Parched, EntityTypeTag::Undead));
  assert(!world.hasTag(EntityTypeId::Parched, EntityTypeTag::Zombies));

  assert(world.hasTag(EntityTypeId::CamelHusk, EntityTypeTag::Zombies));
  assert(world.hasTag(EntityTypeId::CamelHusk, EntityTypeTag::Undead));
  assert(!world.hasTag(EntityTypeId::CamelHusk, EntityTypeTag::Skeletons));

  assert(world.hasTag(EntityTypeId::ZombieNautilus, EntityTypeTag::Zombies));
  assert(world.hasTag(EntityTypeId::ZombieNautilus, EntityTypeTag::Undead));
  assert(!world.hasTag(EntityTypeId::ZombieNautilus, EntityTypeTag::Skeletons));

  assert(world.hasTag("parched", EntityTypeTag::Skeletons));
  assert(world.hasTag("minecraft:camel_husk", EntityTypeTag::Undead));
  assert(world.hasTag("zombie_nautilus", EntityTypeTag::CanBreatheUnderWater));

  assert(world.hasTag(EntityTypeId::Stray, EntityTypeTag::FreezeImmuneEntityTypes));
  assert(world.hasTag(EntityTypeId::PolarBear,
                      EntityTypeTag::FreezeImmuneEntityTypes));
  assert(world.hasTag(EntityTypeId::SnowGolem,
                      EntityTypeTag::FreezeImmuneEntityTypes));
  assert(world.hasTag(EntityTypeId::Wither, EntityTypeTag::FreezeImmuneEntityTypes));
  assert(!world.hasTag(EntityTypeId::Blaze, EntityTypeTag::FreezeImmuneEntityTypes));
  assert(world.hasTag(EntityTypeId::Blaze, EntityTypeTag::FreezeHurtsExtraTypes));

  // Critical 26.1 structure tags
  assert(world.hasTag("minecraft:swamp_hut", StructureTag::CatsSpawnIn));
  assert(world.hasTag("swamp_hut", StructureTag::CatsSpawnAsBlack));
  assert(!world.hasTag("minecraft:stronghold", StructureTag::CatsSpawnIn));
  assert(world.hasTag("minecraft:stronghold", StructureTag::EyeOfEnderLocated));
  assert(world.hasTag("minecraft:shipwreck", StructureTag::DolphinLocated));
  assert(world.hasTag("minecraft:ocean_ruin_cold", StructureTag::DolphinLocated));
  assert(world.hasTag("minecraft:village_plains", StructureTag::Village));

  // Critical 26.1 biome tags
  assert(world.hasTag("minecraft:swamp", BiomeTag::HasStructureSwampHut));
  assert(world.hasTag("swamp", BiomeTag::IsOverworld));
  assert(world.hasTag("minecraft:nether_wastes", BiomeTag::IsNether));
  assert(!world.hasTag("minecraft:nether_wastes", BiomeTag::IsOverworld));

  // Critical 26.1 item tags & zero-alloc string lookups (# and unnamespaced)
  assert(world.hasTag(Items::DIAMOND_AXE, ItemTag::Axes));
  assert(world.hasTag(Items::COPPER_INGOT, ItemTag::TrimMaterials));
  assert(itemHasTag("diamond_axe", "axes") == true);
  assert(itemHasTag("diamond_axe", "#minecraft:axes") == true);
  assert(itemHasTag(Items::DIAMOND_AXE, "#axes") == true);
  assert(itemHasTag("diamond_axe", "minecraft:nonexistent_tag") == std::nullopt);
  assert(world.hasItemTag(Items::DIAMOND_AXE, "#axes") == true);
  assert(world.hasEntityTypeTag("parched", "#undead") == true);
  assert(world.hasBiomeTag("swamp", "#is_overworld") == true);
  assert(world.hasStructureTag("swamp_hut", "#cats_spawn_in") == true);
  assert(world.hasStructureTag("swamp_hut", "unknown:tag") == std::nullopt);

  ItemTagRegistry itemReg;
  assert(itemReg.contains("#axes", "diamond_axe") == true);
  assert(itemReg.contains("axes", "minecraft:stone") == false);
  assert(itemReg.contains("missing:tag", "diamond_axe") == std::nullopt);
}

void testDatapackReloadAcrossAllFiveTypes() {
  const auto base = std::filesystem::temp_directory_path() /
      ("tuff-tag-registry-test-" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  const auto low = base / "low";
  const auto high = base / "high";

  // 1) Block tags: replace: true/false, #nested, required: false, custom tag
  writeFile(low / "data/minecraft/tags/block/dirt.json",
            R"({"values":["minecraft:stone"]})");
  writeFile(high / "data/minecraft/tags/block/dirt.json",
            R"({"replace":true,"values":["minecraft:glass"]})");
  writeFile(high / "data/test/tags/block/custom_blocks.json",
            R"({"values":["#minecraft:dirt",{"id":"minecraft:missing_blk","required":false},"minecraft:obsidian"]})");

  // 2) Item tags: replace: true/false, #nested, required: false
  writeFile(low / "data/minecraft/tags/item/axes.json",
            R"({"replace":false,"values":["minecraft:stick"]})");
  writeFile(high / "data/minecraft/tags/item/axes.json",
            R"({"replace":false,"values":[{"id":"minecraft:no_such_item","required":false},"minecraft:apple"]})");
  writeFile(high / "data/test/tags/item/custom_items.json",
            R"({"values":["#minecraft:axes"]})");

  // 3) EntityType tags: replace: true on skeletons propagates to #undead
  writeFile(low / "data/minecraft/tags/entity_type/skeletons.json",
            R"({"replace":true,"values":["minecraft:blaze"]})");
  writeFile(high / "data/test/tags/entity_type/custom_entities.json",
            R"({"values":["#minecraft:undead",{"id":"#minecraft:missing_ent_tag","required":false}]})");

  // 4) Biome tags: replace: false & custom nested
  writeFile(high / "data/minecraft/tags/worldgen/biome/is_nether.json",
            R"({"replace":false,"values":["minecraft:plains"]})");
  writeFile(high / "data/test/tags/worldgen/biome/custom_biomes.json",
            R"({"values":["#minecraft:is_nether",{"id":"minecraft:missing_biome","required":false}]})");

  // 5) Structure tags: replace: true on ocean_ruin propagates to #dolphin_located
  writeFile(high / "data/minecraft/tags/worldgen/structure/ocean_ruin.json",
            R"({"replace":true,"values":["minecraft:ancient_city"]})");
  writeFile(high / "data/test/tags/worldgen/structure/custom_structures.json",
            R"({"values":["#minecraft:dolphin_located",{"id":"minecraft:missing_struct","required":false}]})");

  World world;
  const auto res = world.reloadTags({low, high});
  assert(res.applied);
  assert(world.hasCustomBlockTags());
  assert(world.tagBundle().hasCustomAny);

  // Verify block reload + nested propagation
  assert(world.hasTag(Blocks::GLASS, BlockTag::Dirt));
  assert(!world.hasTag(Blocks::STONE, BlockTag::Dirt));
  assert(world.hasTag(Blocks::GLASS, BlockTag::SubstrateOverworld));
  assert(world.hasBlockTag(Blocks::GLASS.defaultState(), "test:custom_blocks") ==
         true);
  assert(world.hasBlockTag(Blocks::OBSIDIAN.defaultState(),
                           "#test:custom_blocks") == true);

  // Verify item reload (replace: false accumulates across low & high)
  assert(world.hasTag(Items::DIAMOND_AXE, ItemTag::Axes));
  assert(world.hasTag(Items::STICK, ItemTag::Axes));
  assert(world.hasTag(Items::APPLE, ItemTag::Axes));
  assert(world.hasItemTag(Items::APPLE, "test:custom_items") == true);

  // Verify entity_type reload (skeletons replaced -> undead updated!)
  assert(world.hasTag(EntityTypeId::Blaze, EntityTypeTag::Skeletons));
  assert(world.hasTag(EntityTypeId::Blaze, EntityTypeTag::Undead));
  assert(!world.hasTag(EntityTypeId::Parched, EntityTypeTag::Skeletons));
  assert(world.hasEntityTypeTag("blaze", "test:custom_entities") == true);

  // Verify biome reload
  assert(world.hasTag("minecraft:plains", BiomeTag::IsNether));
  assert(world.hasTag("minecraft:nether_wastes", BiomeTag::IsNether));
  assert(world.hasBiomeTag("plains", "test:custom_biomes") == true);

  // Verify structure reload (ocean_ruin replaced -> dolphin_located updated!)
  assert(world.hasTag("minecraft:ancient_city", StructureTag::OceanRuin));
  assert(!world.hasTag("minecraft:ocean_ruin_cold", StructureTag::OceanRuin));
  assert(world.hasTag("minecraft:ancient_city", StructureTag::DolphinLocated));
  assert(!world.hasTag("minecraft:ocean_ruin_cold",
                       StructureTag::DolphinLocated));
  assert(world.hasStructureTag("shipwreck", "test:custom_structures") == true);

  // Verify ZIP pack reload for non-block tag types too
  const auto zipPath = base / "overlay.zip";
  writeZipPack(
      zipPath,
      {
          {"data/minecraft/tags/item/axes.json",
           R"({"replace":true,"values":["minecraft:blaze_rod"]})"},
          {"data/minecraft/tags/worldgen/structure/cats_spawn_in.json",
           R"({"replace":true,"values":["minecraft:igloo"]})"},
      },
      true);
  const auto zipRes = world.reloadTags({zipPath});
  assert(zipRes.applied);
  assert(!world.hasCustomBlockTags());
  assert(world.tagBundle().hasCustomItems);
  assert(world.tagBundle().hasCustomStructures);
  assert(world.hasTag(Items::BLAZE_ROD, ItemTag::Axes));
  assert(!world.hasTag(Items::DIAMOND_AXE, ItemTag::Axes));
  assert(world.hasTag("minecraft:igloo", StructureTag::CatsSpawnIn));
  assert(!world.hasTag("minecraft:swamp_hut", StructureTag::CatsSpawnIn));

  // Verify cyclic dependency causes atomic rollback without mutating world!
  const auto cyclic = base / "cyclic";
  writeFile(cyclic / "data/test/tags/entity_type/cycle_a.json",
            R"({"values":["#test:cycle_b"]})");
  writeFile(cyclic / "data/test/tags/entity_type/cycle_b.json",
            R"({"values":["#test:cycle_a"]})");
  const auto prevRevision = world.blockTagRevision();
  const auto cycRes = world.reloadTags({cyclic});
  assert(!cycRes.applied);
  assert(!cycRes.diagnostics.empty());
  assert(world.blockTagRevision() == prevRevision);
  // Previous ZIP state must remain intact after rollback
  assert(world.hasTag(Items::BLAZE_ROD, ItemTag::Axes));
  assert(world.hasTag("minecraft:igloo", StructureTag::CatsSpawnIn));

  // Self-cycle in structure tags also rolls back atomically
  const auto selfCyclic = base / "self_cyclic";
  writeFile(selfCyclic / "data/test/tags/worldgen/structure/self.json",
            R"({"values":["#test:self"]})");
  const auto selfRes = world.reloadTags({selfCyclic});
  assert(!selfRes.applied);
  assert(!selfRes.diagnostics.empty());
  assert(world.hasTag("minecraft:igloo", StructureTag::CatsSpawnIn));

  // Reloading empty packs restores vanillaTagBundle()
  const auto resetRes = world.reloadTags({});
  assert(resetRes.applied);
  assert(!world.hasCustomBlockTags());
  assert(!world.tagBundle().hasCustomAny);
  assert(world.hasTag(Items::DIAMOND_AXE, ItemTag::Axes));
  assert(world.hasTag("minecraft:swamp_hut", StructureTag::CatsSpawnIn));

  std::filesystem::remove_all(base);
}

void testCopperFamilyCompleteness() {
  const auto entries = copperFamilyEntries();
  assert(entries.size() == 60);

  std::set<const Block *> seenUnwaxed;
  std::set<const Block *> seenWaxed;

  for (const auto &entry : entries) {
    assert(entry.unwaxed != nullptr);
    assert(entry.waxed != nullptr);
    assert(entry.unwaxed != entry.waxed);
    assert(seenUnwaxed.insert(entry.unwaxed).second);
    assert(seenWaxed.insert(entry.waxed).second);

    assert(isWeatheringCopper(*entry.unwaxed));
    assert(!isWaxedCopper(*entry.unwaxed));
    assert(isWaxedCopper(*entry.waxed));
    assert(!isWeatheringCopper(*entry.waxed));

    assert(copperWeatherStage(*entry.unwaxed) == entry.stage);
    assert(copperWeatherStage(*entry.waxed) == entry.stage);

    assert(copperWaxed(*entry.unwaxed) == entry.waxed);
    assert(copperWaxed(*entry.waxed) == nullptr);
    assert(copperUnwaxed(*entry.waxed) == entry.unwaxed);
    assert(copperUnwaxed(*entry.unwaxed) == nullptr);

    assert(copperNextOxidized(*entry.unwaxed) == entry.nextOxidized);
    assert(copperNextOxidized(*entry.waxed) == nullptr);
    assert(copperPrevScraped(*entry.unwaxed) == entry.prevScraped);
    assert(copperPrevScraped(*entry.waxed) == nullptr);

    if (entry.nextOxidized) {
      assert(copperPrevScraped(*entry.nextOxidized) == entry.unwaxed);
    }
    if (entry.prevScraped) {
      assert(copperNextOxidized(*entry.prevScraped) == entry.unwaxed);
    }

    assert(copperVariantForStage(*entry.unwaxed, entry.stage, false) ==
           entry.unwaxed);
    assert(copperVariantForStage(*entry.unwaxed, entry.stage, true) ==
           entry.waxed);
    assert(copperVariantForStage(*entry.waxed, entry.stage, false) ==
           entry.unwaxed);
    assert(copperVariantForStage(*entry.waxed, entry.stage, true) ==
           entry.waxed);
  }

  assert(seenUnwaxed.size() == 60);
  assert(seenWaxed.size() == 60);

  // Spot-check key families including 26.1 additions (chests, statues, lanterns,
  // bars, chains, lightning rods, doors, bulbs).
  assert(copperNextOxidized(Blocks::COPPER_DOOR) == &Blocks::EXPOSED_COPPER_DOOR);
  assert(copperNextOxidized(Blocks::EXPOSED_COPPER_DOOR) ==
         &Blocks::WEATHERED_COPPER_DOOR);
  assert(copperNextOxidized(Blocks::WEATHERED_COPPER_DOOR) ==
         &Blocks::OXIDIZED_COPPER_DOOR);
  assert(copperNextOxidized(Blocks::OXIDIZED_COPPER_DOOR) == nullptr);

  assert(copperWaxed(Blocks::COPPER_CHEST) == &Blocks::WAXED_COPPER_CHEST);
  assert(copperUnwaxed(Blocks::WAXED_OXIDIZED_COPPER_CHEST) ==
         &Blocks::OXIDIZED_COPPER_CHEST);
  assert(copperVariantForStage(Blocks::COPPER_GOLEM_STATUE,
                               CopperWeatherStage::Oxidized, true) ==
         &Blocks::WAXED_OXIDIZED_COPPER_GOLEM_STATUE);
  assert(copperVariantForStage(Blocks::WAXED_LIGHTNING_ROD,
                               CopperWeatherStage::Weathered, false) ==
         &Blocks::WEATHERED_LIGHTNING_ROD);
  assert(copperPrevScraped(Blocks::OXIDIZED_COPPER_LANTERN) ==
         &Blocks::WEATHERED_COPPER_LANTERN);
  assert(copperWaxed(Blocks::COPPER_CHAIN) == &Blocks::WAXED_COPPER_CHAIN);

  // Non-copper block checks
  assert(!isWeatheringCopper(Blocks::STONE));
  assert(!isWaxedCopper(Blocks::STONE));
  assert(copperWeatherStage(Blocks::STONE) == std::nullopt);
  assert(copperNextOxidized(Blocks::STONE) == nullptr);
  assert(copperPrevScraped(Blocks::STONE) == nullptr);
  assert(copperWaxed(Blocks::STONE) == nullptr);
  assert(copperUnwaxed(Blocks::STONE) == nullptr);
  assert(copperVariantForStage(Blocks::STONE, CopperWeatherStage::Exposed,
                               false) == nullptr);
}

} // namespace

int main() {
  testVanillaCountsAndMembers();
  testDatapackReloadAcrossAllFiveTypes();
  testCopperFamilyCompleteness();
  return 0;
}
