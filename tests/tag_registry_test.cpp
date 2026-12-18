#include "tuff/core/tag_registry.hpp"
#include "tuff/commands/command.hpp"
#include "tuff/commands/command_arguments.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/block_tags.hpp"
#include "tuff/world/block/copper_family.hpp"
#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/entity/ai/pathfinder/node_evaluator.hpp"
#include "tuff/world/entity/ai/pathfinder/walk_node_evaluator.hpp"
#include "tuff/world/entity/mob/piglin_bartering.hpp"
#include "tuff/world/entity/projectile/thrown_potion.hpp"
#include "tuff/world/levelgen/chunk_generator.hpp"
#include "tuff/world/levelgen/chunk_status.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/mob/breeze.hpp"
#include "tuff/world/entity/mob/wither.hpp"
#include "tuff/world/item/bundle.hpp"
#include "tuff/world/item/enchantment.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_tags.hpp"
#include "tuff/world/item/potion.hpp"
#include "tuff/world/level/world.hpp"

#include <zlib.h>

#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace tuff;

namespace {

CompiledTagRegistry makeTestRegistry() {
  constexpr std::string_view builtin[] = {"minecraft:test"};
  auto resolve = [](std::string_view name) noexcept -> std::optional<std::uint32_t> {
    if (name == "minecraft:stone")
      return 65u;
    return std::nullopt;
  };
  return CompiledTagRegistry(builtin,
                             {{"minecraft:test", {"minecraft:stone"}},
                              {"custom:long_tag_name", {"custom:member"}}},
                             128u, resolve);
}

void checkTestRegistry(const CompiledTagRegistry &registry) {
  assert(registry.tagCount() == 2 && registry.builtinTagCount() == 1);
  assert(registry.maxElemIndex() == 128 && registry.wordsPerTag() == 2);
  assert(registry.containsByName("#test", "minecraft:stone") == true);
  assert(registry.contains(std::uint16_t{0}, 65));
  assert(registry.members(std::uint16_t{0}) ==
         std::vector<std::string_view>{"minecraft:stone"});
  assert(registry.members("custom:long_tag_name") ==
         std::vector<std::string_view>{"custom:member"});
}

void checkEmptyRegistry(const CompiledTagRegistry &registry) {
  assert(registry.entries().empty() && registry.tagCount() == 0);
  assert(registry.builtinTagCount() == 0 && registry.maxElemIndex() == 0);
  assert(registry.wordsPerTag() == 0 && !registry.hasTag("test"));
  assert(registry.members(std::uint16_t{0}).empty());
  assert(!registry.contains(std::uint16_t{0}, 65));
  assert(!registry.containsByName("test", "minecraft:stone").has_value());
}

void testTagRegistryCopyAfterSourceDestroyed() {
  std::optional<CompiledTagRegistry> copy;
  CompiledTagRegistry assigned;
  {
    const auto source = makeTestRegistry();
    copy.emplace(source);
    assigned = source;
    assert(copy->members("test").front().data() !=
           source.members("test").front().data());
  }
  checkTestRegistry(*copy);
  copy.reset();
  checkTestRegistry(assigned);
}

void testTagRegistryMoveAndReuseSource() {
  auto source = makeTestRegistry();
  {
    CompiledTagRegistry moved(std::move(source));
    checkEmptyRegistry(source);
    checkTestRegistry(moved);
    source = moved;
    auto target = makeTestRegistry();
    target = std::move(moved);
    checkEmptyRegistry(moved);
    checkTestRegistry(target);
    moved = makeTestRegistry();
    checkTestRegistry(moved);
  }
  checkTestRegistry(source);
}

void testTagRegistrySelfAssignment() {
  auto registry = makeTestRegistry();
  auto &alias = registry;
  registry = alias;
  checkTestRegistry(registry);
  registry = std::move(alias);
  checkTestRegistry(registry);
}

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

  // S5D-P1-6: Cyclic tag dependencies match Java 26.1 DependencySorter +
  // TagLoader (skip cycle-closing edge with diagnostic, omit unresolvable
  // cyclic tags, and still build all other valid tags & optional cycles).
  const auto cyclic = base / "cyclic";
  writeFile(cyclic / "data/test/tags/entity_type/cycle_a.json",
            R"({"values":["#test:cycle_b"]})");
  writeFile(cyclic / "data/test/tags/entity_type/cycle_b.json",
            R"({"values":["#test:cycle_a"]})");
  writeFile(cyclic / "data/test/tags/entity_type/good_mobs.json",
            R"({"values":["minecraft:zombie"]})");
  writeFile(cyclic / "data/test/tags/block/opt_cycle_a.json",
            R"({"values":["minecraft:stone",{"id":"#test:opt_cycle_b","required":false}]})");
  writeFile(cyclic / "data/test/tags/block/opt_cycle_b.json",
            R"({"values":["minecraft:dirt",{"id":"#test:opt_cycle_a","required":false}]})");
  const auto cycRes = world.reloadTags({cyclic});
  assert(cycRes.applied);
  assert(!cycRes.diagnostics.empty());
  // Required cycle tags fail individually and are omitted, while non-cyclic
  // tags and optional cycles resolve cleanly!
  assert(!world.tagBundle().entityTypes.hasTag("test:cycle_a"));
  assert(!world.tagBundle().entityTypes.hasTag("test:cycle_b"));
  assert(world.hasEntityTypeTag("zombie", "test:good_mobs") == true);
  assert(world.tagBundle().blocks.hasTag("test:opt_cycle_a"));
  assert(world.tagBundle().blocks.hasTag("test:opt_cycle_b"));
  assert(world.hasBlockTag(Blocks::STONE.defaultState(), "test:opt_cycle_a") ==
         true);
  assert(world.hasBlockTag(Blocks::DIRT.defaultState(), "test:opt_cycle_b") ==
         true);

  // Self-cycle in structure tags: omits cyclic tag with warning, keeps reload applied.
  const auto selfCyclic = base / "self_cyclic";
  writeFile(selfCyclic / "data/test/tags/worldgen/structure/self.json",
            R"({"values":["#test:self"]})");
  writeFile(selfCyclic / "data/test/tags/worldgen/structure/valid_struct.json",
            R"({"values":["minecraft:igloo"]})");
  const auto selfRes = world.reloadTags({selfCyclic});
  assert(selfRes.applied);
  assert(!selfRes.diagnostics.empty());
  assert(!world.tagBundle().structures.hasTag("test:self"));
  assert(world.hasStructureTag("igloo", "test:valid_struct") == true);

  // S5D-P1-7: Preserve first-occurrence declaration order (LinkedHashSet)
  // rather than sorting tag members alphabetically.
  const auto ordered = base / "ordered";
  writeFile(ordered / "data/test/tags/item/sub_order.json",
            R"({"values":["minecraft:gold_ingot","minecraft:apple","minecraft:emerald"]})");
  writeFile(ordered / "data/test/tags/item/loot_order.json",
            R"({"values":["minecraft:diamond","minecraft:apple","minecraft:diamond","#test:sub_order"]})");
  const auto ordRes = world.reloadTags({ordered});
  assert(ordRes.applied);
  const auto members = world.tagBundle().items.members("test:loot_order");
  assert(members.size() == 4);
  assert(members[0] == "minecraft:diamond");
  assert(members[1] == "minecraft:apple");
  assert(members[2] == "minecraft:gold_ingot");
  assert(members[3] == "minecraft:emerald");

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

void testWave2bItemAndEntityTags() {
  World world;

  // 1) Entity::canFreeze & LivingEntity::canFreeze (FreezeImmuneEntityTypes + FreezeImmuneWearables)
  auto stray = std::dynamic_pointer_cast<LivingEntity>(
      createEntityById(world, "minecraft:stray"));
  auto snowGolem = std::dynamic_pointer_cast<LivingEntity>(
      createEntityById(world, "minecraft:snow_golem"));
  auto polarBear = std::dynamic_pointer_cast<LivingEntity>(
      createEntityById(world, "minecraft:polar_bear"));
  auto wither = std::make_shared<WitherBoss>();
  auto blaze = std::dynamic_pointer_cast<LivingEntity>(
      createEntityById(world, "minecraft:blaze"));
  auto pig = std::dynamic_pointer_cast<LivingEntity>(
      createEntityById(world, "minecraft:pig"));
  auto strider = std::dynamic_pointer_cast<Strider>(
      createEntityById(world, "minecraft:strider"));
  auto happyGhast = std::dynamic_pointer_cast<HappyGhast>(
      createEntityById(world, "minecraft:happy_ghast"));
  assert(stray && snowGolem && polarBear && wither && blaze && pig && strider &&
         happyGhast);

  world.addEntity(stray);
  world.addEntity(snowGolem);
  world.addEntity(polarBear);
  world.addEntity(wither);
  world.addEntity(blaze);
  world.addEntity(pig);
  world.addEntity(strider);
  world.addEntity(happyGhast);

  assert(!stray->canFreeze());
  assert(!snowGolem->canFreeze());
  assert(!polarBear->canFreeze());
  assert(!wither->canFreeze());
  assert(blaze->canFreeze());
  assert(pig->canFreeze());
  pig->setItemSlot(EquipmentSlot::Feet, itemStack(Items::LEATHER_BOOTS, 1));
  assert(!pig->canFreeze());
  pig->setItemSlot(EquipmentSlot::Feet, ItemStack{});
  assert(pig->canFreeze());

  // 2) LivingEntity::canBeAffected & FreezeHurtsExtraTypes
  auto silverfish = std::dynamic_pointer_cast<LivingEntity>(
      createEntityById(world, "minecraft:silverfish"));
  auto slime = std::dynamic_pointer_cast<LivingEntity>(
      createEntityById(world, "minecraft:slime"));
  auto magmaCube = std::dynamic_pointer_cast<LivingEntity>(
      createEntityById(world, "minecraft:magma_cube"));
  auto parched = std::dynamic_pointer_cast<LivingEntity>(
      createEntityById(world, "minecraft:parched"));
  auto camelHusk = std::dynamic_pointer_cast<LivingEntity>(
      createEntityById(world, "minecraft:camel_husk"));
  auto zombieNautilus = std::dynamic_pointer_cast<LivingEntity>(
      createEntityById(world, "minecraft:zombie_nautilus"));
  auto spider = std::dynamic_pointer_cast<LivingEntity>(
      createEntityById(world, "minecraft:spider"));
  assert(silverfish && slime && magmaCube && parched && camelHusk &&
         zombieNautilus && spider);
  world.addEntity(silverfish);
  world.addEntity(slime);
  world.addEntity(magmaCube);
  world.addEntity(parched);
  world.addEntity(camelHusk);
  world.addEntity(zombieNautilus);
  world.addEntity(spider);

  assert(!silverfish->canBeAffected(MobEffectId::Infested));
  assert(silverfish->canBeAffected(MobEffectId::Poison));
  assert(!slime->canBeAffected(MobEffectId::Oozing));
  assert(magmaCube->canBeAffected(MobEffectId::Oozing));
  assert(!parched->canBeAffected(MobEffectId::Poison));
  assert(!parched->canBeAffected(MobEffectId::Regeneration));
  assert(!camelHusk->canBeAffected(MobEffectId::Poison));
  assert(!zombieNautilus->canBeAffected(MobEffectId::Poison));
  assert(!spider->canBeAffected(MobEffectId::Poison));
  assert(!wither->canBeAffected(MobEffectId::Wither));
  assert(!wither->canBeAffected(MobEffectId::Poison));
  assert(!wither->canBeAffected(MobEffectId::Regeneration));

  assert(blaze->isFreezeHurtsExtraType());
  assert(strider->isFreezeHurtsExtraType());
  assert(magmaCube->isFreezeHurtsExtraType());
  assert(!pig->isFreezeHurtsExtraType());

  // 3) Enchantment Smite & Potion InvertedHealingAndHarm on 26.1 undead additions
  ItemComponentData smiteComp;
  smiteComp.getOrEmplace<ComponentId::Enchantments>()["minecraft:smite"] = 2;
  ItemStack smiteSword =
      withItemComponents(itemStack(Items::IRON_SWORD, 1), std::move(smiteComp));
  const DamageSource melee = DamageSource::fromKind(DamageKind::PlayerAttack);
  assert(EnchantmentHelper::modifyDamage(smiteSword, *parched, melee, 1.0f) == 6.0f);
  assert(EnchantmentHelper::modifyDamage(smiteSword, *camelHusk, melee, 1.0f) == 6.0f);
  assert(EnchantmentHelper::modifyDamage(smiteSword, *pig, melee, 1.0f) == 1.0f);

  parched->setHealth(10.0f);
  const std::array<MobEffectInstance, 1> instantHeal{
      {MobEffectInstance{MobEffectId::InstantHealth, 1, 0}}};
  applyPotionEffects(world, *parched, instantHeal);
  assert(parched->health() < 10.0f);
  const std::array<MobEffectInstance, 1> instantHarm{
      {MobEffectInstance{MobEffectId::InstantDamage, 1, 0}}};
  const float hpBeforeHarm = parched->health();
  applyPotionEffects(world, *parched, instantHarm);
  assert(parched->health() > hpBeforeHarm);

  // 4) Command EntityTypeTags & BlockPredicateInput::matches(state, be, &world)
  assert(command::isKnownEntityTypeTag("minecraft:skeletons", "minecraft:parched"));
  assert(command::isKnownEntityTypeTag("minecraft:zombies", "minecraft:camel_husk"));
  assert(command::isKnownEntityTypeTag("minecraft:zombies", "minecraft:zombie_nautilus"));
  assert(command::isKnownEntityTypeTag("minecraft:undead", "minecraft:parched"));

  command::StringReader selReader("@e[type=#minecraft:undead]");
  auto sel = command::parseEntitySelector(selReader, false, false);
  assert(sel.has_value());
  command::Context cmdCtx{};
  command::Source cmdSrc{};
  cmdSrc.permissionLevel = 2;
  cmdSrc.name = "server";
  cmdSrc.world = &world;
  const auto undeadMatches = sel->findEntities(cmdCtx, cmdSrc);
  auto hasEntity = [&](const LivingEntity *target) {
    return std::find_if(undeadMatches.begin(), undeadMatches.end(),
                        [&](const Entity *e) { return e == target; }) !=
           undeadMatches.end();
  };
  assert(hasEntity(parched.get()));
  assert(hasEntity(camelHusk.get()));
  assert(hasEntity(zombieNautilus.get()));
  assert(!hasEntity(pig.get()));

  // 5) Breeze deflection & Projectile::isPickable (DeflectsProjectiles / RedirectableProjectile)
  auto breeze = std::make_shared<Breeze>();
  auto arrow = std::make_shared<Arrow>();
  auto windCharge = std::make_shared<WindCharge>();
  auto breezeCharge = std::make_shared<BreezeWindCharge>();
  world.addEntity(breeze);
  world.addEntity(arrow);
  world.addEntity(windCharge);
  world.addEntity(breezeCharge);
  assert(!arrow->isPickable());
  assert(windCharge->isPickable());
  assert(breezeCharge->isPickable());
  assert(breeze->deflection(*arrow) == ProjectileDeflection::Reverse);
  assert(breeze->deflection(*windCharge) == ProjectileDeflection::None);

  // 6) Bundle ShulkerBoxes check
  assert(!bundleCanInsertItem(itemStack(Items::SHULKER_BOX, 1)));
  assert(!bundleCanInsertItem(itemStack(Items::RED_SHULKER_BOX, 1)));
  assert(bundleCanInsertItem(itemStack(Items::STONE, 1)));

  // 7) Datapack reload removes fallback items / changes immunities & predicates
  assert(strider->isFood(itemStack(Items::WARPED_FUNGUS, 1)));
  assert(happyGhast->isFood(itemStack(Items::SNOWBALL, 1)));
  const auto base = std::filesystem::temp_directory_path() /
      ("tuff-wave2b-test-" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  writeFile(base / "data/minecraft/tags/item/strider_food.json",
            R"({"replace":true,"values":["minecraft:apple"]})");
  writeFile(base / "data/minecraft/tags/item/happy_ghast_food.json",
            R"({"replace":true,"values":["minecraft:apple"]})");
  writeFile(base / "data/minecraft/tags/entity_type/freeze_immune_entity_types.json",
            R"({"replace":true,"values":["minecraft:pig"]})");
  writeFile(base / "data/minecraft/tags/entity_type/immune_to_oozing.json",
            R"({"replace":true,"values":["minecraft:pig"]})");
  writeFile(base / "data/minecraft/tags/block/dirt.json",
            R"({"replace":true,"values":["minecraft:glass"]})");

  const auto reloadRes = world.reloadTags({base});
  assert(reloadRes.applied);
  assert(!strider->isFood(itemStack(Items::WARPED_FUNGUS, 1)));
  assert(strider->isFood(itemStack(Items::APPLE, 1)));
  assert(!happyGhast->isFood(itemStack(Items::SNOWBALL, 1)));
  assert(happyGhast->isFood(itemStack(Items::APPLE, 1)));
  assert(!pig->canFreeze());
  assert(!pig->canBeAffected(MobEffectId::Oozing));

  command::StringReader bpReader("#minecraft:dirt");
  auto bp = command::parseBlockPredicateInput(bpReader);
  assert(bp.has_value());
  assert(bp->matches(Blocks::GLASS.defaultState(), nullptr, &world));
  assert(!bp->matches(Blocks::DIRT.defaultState(), nullptr, &world));

  world.reloadTags({});
  std::filesystem::remove_all(base);
}

void testWave2BlockTagMigrations() {
  // 1) SIOF-safe vanillaBlockTagContainsName parity with vanillaTagBundle().
  const auto &vanilla = vanillaTagBundle();
  for (BlockTag tag : {BlockTag::Lanterns, BlockTag::CopperChests,
                       BlockTag::CopperGolemStatues, BlockTag::LightningRods,
                       BlockTag::WallHangingSigns, BlockTag::CeilingHangingSigns,
                       BlockTag::WallSigns, BlockTag::StandingSigns}) {
    for (const Block *b :
         {&Blocks::LANTERN, &Blocks::COPPER_LANTERN, &Blocks::COPPER_CHEST,
          &Blocks::WAXED_OXIDIZED_COPPER_CHEST, &Blocks::COPPER_GOLEM_STATUE,
          &Blocks::WAXED_COPPER_GOLEM_STATUE, &Blocks::LIGHTNING_ROD,
          &Blocks::OXIDIZED_LIGHTNING_ROD, &Blocks::OAK_SIGN,
          &Blocks::OAK_WALL_SIGN, &Blocks::OAK_HANGING_SIGN,
          &Blocks::OAK_WALL_HANGING_SIGN, &Blocks::STONE}) {
      assert(vanillaBlockTagContainsName(tag, b->name()) ==
             vanilla->hasTag(*b, tag));
    }
  }

  // 2) WalkNodeEvaluator 26.1 copper door classification + datapack override.
  World world;
  world.loadChunk(0, 0);
  world.loadChunk(1, 0);
  world.setBlock(Pos{0, 64, 0},
                 Blocks::COPPER_DOOR.defaultState().with("open", "false"), 18);
  world.setBlock(Pos{1, 64, 0},
                 Blocks::WAXED_OXIDIZED_COPPER_DOOR.defaultState().with("open",
                                                                        "false"),
                 18);
  world.setBlock(Pos{2, 64, 0},
                 Blocks::OAK_DOOR.defaultState().with("open", "false"), 18);
  world.setBlock(Pos{3, 64, 0},
                 Blocks::IRON_DOOR.defaultState().with("open", "false"), 18);
  assert(WalkNodeEvaluator::getPathTypeStatic(world, Pos{0, 64, 0}) ==
         PathType::DOOR_WOOD_CLOSED);
  assert(WalkNodeEvaluator::getPathTypeStatic(world, Pos{1, 64, 0}) ==
         PathType::DOOR_WOOD_CLOSED);
  assert(WalkNodeEvaluator::getPathTypeStatic(world, Pos{2, 64, 0}) ==
         PathType::DOOR_WOOD_CLOSED);
  assert(WalkNodeEvaluator::getPathTypeStatic(world, Pos{3, 64, 0}) ==
         PathType::DOOR_IRON_CLOSED);

  // 3) BeeGrowables coverage.
  for (const Block *b : {&Blocks::WHEAT, &Blocks::CARROTS, &Blocks::POTATOES,
                         &Blocks::BEETROOTS, &Blocks::PUMPKIN_STEM,
                         &Blocks::MELON_STEM, &Blocks::SWEET_BERRY_BUSH,
                         &Blocks::CAVE_VINES, &Blocks::CAVE_VINES_PLANT,
                         &Blocks::TORCHFLOWER_CROP, &Blocks::PITCHER_CROP}) {
    assert(world.hasTag(*b, BlockTag::BeeGrowables));
  }

  // 4) Copper chest double-chest connection + BlockEntityType::Chest.
  world.setBlock(Pos{10, 64, 0},
                 Blocks::COPPER_CHEST.defaultState()
                     .with("facing", "north")
                     .with("type", "left"),
                 18);
  world.setBlock(Pos{11, 64, 0},
                 Blocks::EXPOSED_COPPER_CHEST.defaultState()
                     .with("facing", "north")
                     .with("type", "right"),
                 18);
  assert(canChestsConnect(world, world.getBlock(Pos{10, 64, 0}),
                          world.getBlock(Pos{11, 64, 0})));
  assert(blockEntityTypeForBlock(Blocks::WAXED_OXIDIZED_COPPER_CHEST.defaultState()) ==
         BlockEntityType::Chest);

  // 5) Datapack override verification across runtime systems.
  const auto base =
      std::filesystem::temp_directory_path() /
      ("tuff_wave2a_test_" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  writeFile(base / "data/minecraft/tags/block/mob_interactable_doors.json",
            R"({"replace":true,"values":["minecraft:iron_door"]})");
  writeFile(base / "data/minecraft/tags/block/candles.json",
            R"({"replace":true,"values":["minecraft:white_candle"]})");
  writeFile(base / "data/minecraft/tags/block/mineable/shovel.json",
            R"({"replace":false,"values":["minecraft:obsidian"]})");
  writeFile(base / "data/minecraft/tags/block/needs_diamond_tool.json",
            R"({"replace":true,"values":[]})");
  writeFile(base / "data/minecraft/tags/block/piglin_repellents.json",
            R"({"replace":false,"values":["minecraft:stone"]})");
  writeFile(base / "data/minecraft/tags/block/guarded_by_piglins.json",
            R"({"replace":false,"values":["minecraft:stone"]})");
  writeFile(base / "data/minecraft/tags/block/fire.json",
            R"({"replace":false,"values":["minecraft:stone"]})");
  writeFile(base / "data/minecraft/tags/block/dirt.json",
            R"({"replace":true,"values":["minecraft:glass"]})");

  const auto reloadRes = world.reloadTags({base});
  assert(reloadRes.applied);

  // Door path type responds to datapack mob_interactable_doors override.
  assert(WalkNodeEvaluator::getPathTypeStatic(world, Pos{2, 64, 0}) ==
         PathType::DOOR_IRON_CLOSED);
  assert(WalkNodeEvaluator::getPathTypeStatic(world, Pos{3, 64, 0}) ==
         PathType::DOOR_WOOD_CLOSED);

  // ThrownPotion::dowseFire respects BlockTag::Candles override.
  world.setBlock(Pos{20, 63, 0}, Blocks::STONE.defaultState(), 18);
  world.setBlock(Pos{25, 63, 0}, Blocks::STONE.defaultState(), 18);
  world.setBlock(Pos{20, 64, 0},
                 Blocks::WHITE_CANDLE.defaultState().with("lit", "true"), 18);
  world.setBlock(Pos{25, 64, 0},
                 Blocks::RED_CANDLE.defaultState().with("lit", "true"), 18);
  {
    auto potionWhite = std::make_shared<ThrownPotion>();
    potionWhite->setWater(true);
    potionWhite->setPos(Vec3{20.1, 64.2, 0.1});
    potionWhite->setDeltaMovement(Vec3{0.0, -0.5, 0.0});
    potionWhite->tick(world);

    auto potionRed = std::make_shared<ThrownPotion>();
    potionRed->setWater(true);
    potionRed->setPos(Vec3{25.1, 64.2, 0.1});
    potionRed->setDeltaMovement(Vec3{0.0, -0.5, 0.0});
    potionRed->tick(world);
  }
  assert(world.getBlock(Pos{20, 64, 0}).getView("lit") == "false");
  assert(world.getBlock(Pos{25, 64, 0}).getView("lit") == "true");

  // Item::destroySpeed & isCorrectToolForDrops respect WorldTagBundle.
  assert(Items::DIAMOND_SHOVEL.destroySpeed(Blocks::OBSIDIAN.defaultState()) ==
         1.0f);
  assert(!Items::DIAMOND_SHOVEL.isCorrectToolForDrops(
      Blocks::OBSIDIAN.defaultState()));
  assert(Items::DIAMOND_SHOVEL.destroySpeed(Blocks::OBSIDIAN.defaultState(),
                                            &world.tagBundle()) > 1.0f);
  assert(Items::DIAMOND_SHOVEL.isCorrectToolForDrops(
      Blocks::OBSIDIAN.defaultState(), &world.tagBundle()));

  // Piglin & NodeEvaluator runtime helpers respect World tag bundle.
  assert(!isPiglinRepellent(Blocks::STONE.defaultState()));
  assert(isPiglinRepellent(world, Blocks::STONE.defaultState()));
  assert(!isGuardedByPiglins(Blocks::STONE.defaultState()));
  assert(isGuardedByPiglins(world, Blocks::STONE.defaultState()));
  assert(!NodeEvaluator::isBurningBlock(Blocks::STONE.defaultState()));
  assert(NodeEvaluator::isBurningBlock(world, Blocks::STONE.defaultState()));

  // WorldGenRegion tag snapshot honors world.tagBundlePtr().
  const auto &step =
      worldgen::ChunkPyramid::generationPyramid().getStepTo(
          worldgen::ChunkStatusId::Features);
  worldgen::ProtoChunk proto(ChunkTicketPos{0, 0}, -64, 384);
  const int r = step.directDependencies().getRadius();
  const int stride = r * 2 + 1;
  std::vector<BaseChunk *> cache(
      static_cast<std::size_t>(stride) * stride, nullptr);
  cache[static_cast<std::size_t>(r) * stride + static_cast<std::size_t>(r)] =
      &proto;
  worldgen::WorldGenRegion region(step, proto, std::move(cache), r, 12345LL,
                                  {}, true, nullptr, world.tagBundlePtr());
  assert(region.hasTag(Blocks::GLASS, BlockTag::Dirt));
  assert(!region.hasTag(Blocks::DIRT, BlockTag::Dirt));

  std::filesystem::remove_all(base);
}

} // namespace

int main() {
  testTagRegistryCopyAfterSourceDestroyed();
  testTagRegistryMoveAndReuseSource();
  testTagRegistrySelfAssignment();
  testVanillaCountsAndMembers();
  testDatapackReloadAcrossAllFiveTypes();
  testCopperFamilyCompleteness();
  testWave2bItemAndEntityTags();
  testWave2BlockTagMigrations();
  return 0;
}
