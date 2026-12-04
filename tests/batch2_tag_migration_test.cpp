#include "tuff/commands/builtin_commands.hpp"
#include "tuff/commands/command.hpp"
#include "tuff/core/nbt.hpp"
#include "tuff/core/tag_registry.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/block_eyeblossom.hpp"
#include "tuff/world/block/copper_family.hpp"
#include "tuff/world/chunk/storage.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/mob/golems.hpp"
#include "tuff/world/entity/mob/nether_mobs.hpp"
#include "tuff/world/entity/mob/tadpole_and_nautilus.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/dimension.hpp"
#include "tuff/world/level/spawning/custom_spawners.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/levelgen/structure.hpp"

#include <cassert>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

using namespace tuff;

namespace {

void require(bool cond, const std::string &msg) {
  if (!cond)
    throw std::runtime_error("batch2_tag_migration_test failed: " + msg);
}

struct TempDir {
  std::filesystem::path path;
  explicit TempDir(const std::string &suffix) {
    const auto stamp =
        std::chrono::steady_clock::now().time_since_epoch().count();
    path = std::filesystem::temp_directory_path() /
           ("tuff_batch2_" + suffix + "_" + std::to_string(stamp));
    std::filesystem::remove_all(path);
    std::filesystem::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
};

void writeTextFile(const std::filesystem::path &path, const std::string &text) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(text.data(), static_cast<std::streamsize>(text.size()));
  require(out.good(), "failed to write " + path.string());
}

void writeGzipNbt(const std::filesystem::path &path, const nbt::RootTag &root) {
  std::filesystem::create_directories(path.parent_path());
  const std::vector<std::uint8_t> raw = nbt::writeRoot(root);
  const std::vector<std::uint8_t> gz = nbt::compress(raw, 31);
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(reinterpret_cast<const char *>(gz.data()),
            static_cast<std::streamsize>(gz.size()));
  require(out.good(), "failed to write gzip NBT " + path.string());
}

nbt::Tag byteTag(std::int8_t v) { return nbt::Tag::makeByte(v); }
nbt::Tag intTag(std::int32_t v) { return nbt::Tag::makeInt(v); }
nbt::Tag longTag(std::int64_t v) { return nbt::Tag::makeLong(v); }
nbt::Tag floatTag(float v) { return nbt::Tag::makeFloat(v); }
nbt::Tag doubleTag(double v) { return nbt::Tag::makeDouble(v); }
nbt::Tag strTag(std::string s) { return nbt::Tag::makeString(std::move(s)); }

nbt::Tag compoundTag(std::map<std::string, nbt::Tag> entries) {
  nbt::Tag t = nbt::Tag::makeCompound();
  for (auto &[k, v] : entries)
    t.put(k, std::move(v));
  return t;
}

void setChunkBiome(World &world, int cx, int cz, std::string_view biomeId) {
  for (int sectionY = world.minY() >> 4; sectionY <= (world.maxY() - 1) >> 4;
       ++sectionY) {
    auto biomes = std::make_shared<SectionBiomes>();
    biomes->palette = {std::string(biomeId)};
    biomes->indices.fill(0);
    world.setSectionBiomes(cx, sectionY, cz, std::move(biomes));
  }
}

void writeMinimalLevelDat(const std::filesystem::path &worldDir) {
  nbt::Tag root = compoundTag({
      {"Data",
       compoundTag({
           {"DataVersion", intTag(4786)},
           {"Time", longTag(100)},
           {"SpawnX", intTag(0)},
           {"SpawnY", intTag(64)},
           {"SpawnZ", intTag(0)},
       })},
  });
  writeGzipNbt(worldDir / "level.dat", nbt::RootTag{"", root});
}

void testEnvironmentAttributesDefaultsAndParsing() {
  const auto &ow = overworldDimensionType();
  const auto &caves = overworldCavesDimensionType();
  const auto &nether = netherDimensionType();
  const auto &end = endDimensionType();

  // Vanilla 26.1 DimensionTypes & EnvironmentAttributes defaults.
  require(!ow.snowGolemMelts && ow.piglinsZombify && !ow.increasedFireBurnout &&
              !ow.eyeblossomOpen.has_value() && !ow.respawnAnchorWorks &&
              ow.canStartRaid && std::abs(ow.skyLightFactor - 1.0f) < 1e-6f &&
              ow.bedWorks && ow.bedRule == BedRuleSpec::canSleepWhenDark(),
          "Overworld environment attribute defaults");
  require(!caves.snowGolemMelts && caves.piglinsZombify &&
              !caves.increasedFireBurnout && !caves.eyeblossomOpen.has_value() &&
              !caves.respawnAnchorWorks && caves.canStartRaid &&
              std::abs(caves.skyLightFactor - 1.0f) < 1e-6f && caves.bedWorks,
          "Overworld caves environment attribute defaults");
  require(nether.snowGolemMelts && !nether.piglinsZombify &&
              !nether.increasedFireBurnout &&
              !nether.eyeblossomOpen.has_value() &&
              nether.respawnAnchorWorks && !nether.canStartRaid &&
              std::abs(nether.skyLightFactor - 0.0f) < 1e-6f &&
              !nether.bedWorks && nether.bedRule == BedRuleSpec::explodeRule(),
          "Nether environment attribute defaults");
  require(!end.snowGolemMelts && end.piglinsZombify &&
              !end.increasedFireBurnout && !end.eyeblossomOpen.has_value() &&
              !end.respawnAnchorWorks && end.canStartRaid &&
              std::abs(end.skyLightFactor - 0.0f) < 1e-6f && !end.bedWorks &&
              end.bedRule == BedRuleSpec::explodeRule(),
          "End environment attribute defaults");

  // Biome attribute overrides & timeline queries.
  require(EnvironmentAttributes::increasedFireBurnout(ow, "minecraft:jungle") &&
              EnvironmentAttributes::increasedFireBurnout(
                  ow, "minecraft:swamp") &&
              EnvironmentAttributes::increasedFireBurnout(
                  ow, "minecraft:frozen_peaks") &&
              !EnvironmentAttributes::increasedFireBurnout(
                  ow, "minecraft:plains") &&
              !EnvironmentAttributes::increasedFireBurnout(
                  ow, "minecraft:sparse_jungle"),
          "INCREASED_FIRE_BURNOUT biome overrides");
  require(EnvironmentAttributes::snowGolemMelts(ow, "minecraft:desert") &&
              EnvironmentAttributes::snowGolemMelts(ow, "minecraft:savanna") &&
              EnvironmentAttributes::snowGolemMelts(ow, "minecraft:badlands") &&
              !EnvironmentAttributes::snowGolemMelts(ow, "minecraft:plains") &&
              EnvironmentAttributes::snowGolemMelts(nether,
                                                    "minecraft:plains") &&
              !EnvironmentAttributes::snowGolemMelts(end, "minecraft:the_end"),
          "SNOW_GOLEM_MELTS dimension and biome overrides");
  require(EnvironmentAttributes::eyeblossomOpen(ow, 6000) == false &&
              EnvironmentAttributes::eyeblossomOpen(ow, 18000) == true &&
              !EnvironmentAttributes::eyeblossomOpen(nether, 18000).has_value() &&
              !EnvironmentAttributes::eyeblossomOpen(end, 18000).has_value(),
          "EYEBLOSSOM_OPEN clock vs TriState.DEFAULT");

  // Custom dimension_type NBT attribute parsing in storage.cpp.
  TempDir tmp("env_attrs_nbt");
  writeMinimalLevelDat(tmp.path);
  nbt::Tag customType = compoundTag({
      {"has_fixed_time", byteTag(1)},
      {"has_skylight", byteTag(1)},
      {"has_ceiling", byteTag(0)},
      {"has_ender_dragon_fight", byteTag(0)},
      {"coordinate_scale", doubleTag(1.0)},
      {"min_y", intTag(0)},
      {"height", intTag(256)},
      {"logical_height", intTag(256)},
      {"infiniburn", strTag("#minecraft:infiniburn_nether")},
      {"ambient_light", floatTag(0.1f)},
      {"attributes",
       compoundTag({
           {"minecraft:gameplay/bed_rule",
            compoundTag({{"can_sleep", strTag("never")},
                         {"can_set_spawn", strTag("never")},
                         {"explodes", byteTag(1)}})},
           {"minecraft:gameplay/respawn_anchor_works", byteTag(1)},
           {"minecraft:gameplay/can_start_raid", byteTag(0)},
           {"minecraft:visual/sky_light_factor", floatTag(0.25f)},
           {"minecraft:gameplay/snow_golem_melts", byteTag(1)},
           {"minecraft:gameplay/piglins_zombify", byteTag(0)},
           {"minecraft:gameplay/increased_fire_burnout", byteTag(1)},
           {"minecraft:gameplay/eyeblossom_open", strTag("true")},
       })},
  });
  nbt::Tag wgs = compoundTag({
      {"DataVersion", intTag(4786)},
      {"data",
       compoundTag({
           {"seed", longTag(42LL)},
           {"dimensions",
            compoundTag({
                {"minecraft:overworld",
                 compoundTag({{"type", strTag("minecraft:overworld")}})},
                {"custom:infernal_garden",
                 compoundTag({{"type", std::move(customType)}})},
            })},
       })},
  });
  writeGzipNbt(tmp.path / "data" / "minecraft" / "world_gen_settings.dat",
               nbt::RootTag{"", wgs});

  const WorldMetadata meta = loadWorldMetadata(tmp.path);
  const DimensionStem *custom = meta.findDimension("custom:infernal_garden");
  require(custom != nullptr, "custom dimension parsed from world_gen_settings");
  require(!custom->type.bedWorks &&
              custom->type.bedRule == BedRuleSpec::explodeRule(),
          "parsed bed_rule");
  require(custom->type.respawnAnchorWorks, "parsed respawn_anchor_works");
  require(!custom->type.canStartRaid, "parsed can_start_raid");
  require(std::abs(custom->type.skyLightFactor - 0.25f) < 1e-6f,
          "parsed sky_light_factor");
  require(custom->type.snowGolemMelts, "parsed snow_golem_melts");
  require(!custom->type.piglinsZombify, "parsed piglins_zombify");
  require(custom->type.increasedFireBurnout, "parsed increased_fire_burnout");
  require(custom->type.eyeblossomOpen == true, "parsed eyeblossom_open");

  // Eyeblossom honors explicit dimension override even with fixed time.
  World customWorld(custom->type, 100000, "custom:infernal_garden");
  customWorld.setDayTime(6000);
  require(eyeblossomOpenIn(customWorld) == true,
          "eyeblossomOpenIn honors custom eyeblossom_open override");

  // SnowGolem melts in Nether and in Overworld desert, survives in plains.
  {
    World owWorld(overworldDimensionType(), 100000, "minecraft:overworld");
    owWorld.loadChunk(0, 0);
    setChunkBiome(owWorld, 0, 0, "minecraft:desert");
    auto golem = std::make_shared<SnowGolem>();
    golem->setPos(8.5, 64.0, 8.5);
    const float hpBefore = golem->health();
    golem->aiStep(owWorld);
    require(golem->health() < hpBefore,
            "SnowGolem melts in Overworld desert via SNOW_GOLEM_MELTS");
  }
  {
    World owWorld(overworldDimensionType(), 100000, "minecraft:overworld");
    owWorld.loadChunk(0, 0);
    setChunkBiome(owWorld, 0, 0, "minecraft:plains");
    auto golem = std::make_shared<SnowGolem>();
    golem->setPos(8.5, 64.0, 8.5);
    const float hpBefore = golem->health();
    golem->aiStep(owWorld);
    require(golem->health() == hpBefore,
            "SnowGolem does not melt in Overworld plains");
  }
  {
    World netherWorld(netherDimensionType(), 100000, "minecraft:the_nether");
    netherWorld.loadChunk(0, 0);
    setChunkBiome(netherWorld, 0, 0, "minecraft:plains");
    auto golem = std::make_shared<SnowGolem>();
    golem->setPos(8.5, 64.0, 8.5);
    const float hpBefore = golem->health();
    golem->aiStep(netherWorld);
    require(golem->health() < hpBefore,
            "SnowGolem melts in Nether via dimension snowGolemMelts");
  }

  // Copper helpers in golems.cpp backed by copper_family.hpp + BlockTag::Copper.
  require(copperWeatherStateFromCopperBlock(Blocks::WAXED_WEATHERED_COPPER) ==
              CopperWeatherState::Weathered,
          "copperWeatherStateFromCopperBlock matches waxed copper");
  require(!copperWeatherStateFromCopperBlock(Blocks::CUT_COPPER).has_value(),
          "copperWeatherStateFromCopperBlock rejects non-BlockTag::Copper");
  require(weatherStateForCopperGolemStatueBlock(
              Blocks::EXPOSED_COPPER_GOLEM_STATUE) ==
              CopperWeatherState::Exposed,
          "weatherStateForCopperGolemStatueBlock matches statue");
  require(&copperChestBlockForWeatherState(CopperWeatherState::Oxidized) ==
              &Blocks::OXIDIZED_COPPER_CHEST,
          "copperChestBlockForWeatherState matches oxidized chest");
  require(&copperGolemStatueBlockForWeatherState(
              CopperWeatherState::Unaffected) == &Blocks::COPPER_GOLEM_STATUE,
          "copperGolemStatueBlockForWeatherState matches unaffected statue");
}

void testFrogVariantAndFoodTags() {
  World world(overworldDimensionType(), 100000, "minecraft:overworld");
  world.loadChunk(0, 0);

  auto spawnFrogInBiome = [&](std::string_view biomeId) -> std::string {
    setChunkBiome(world, 0, 0, biomeId);
    Frog frog;
    frog.setPos(8.5, 64.0, 8.5);
    frog.finalizeSpawn(world, SpawnGroupData{}, EntitySpawnReason::Natural);
    return std::string(frog.variantName());
  };

  require(spawnFrogInBiome("minecraft:snowy_plains") == "minecraft:cold",
          "vanilla cold frog biome");
  require(spawnFrogInBiome("minecraft:deep_dark") == "minecraft:cold",
          "vanilla deep_dark cold frog biome via BiomeTag");
  require(spawnFrogInBiome("minecraft:desert") == "minecraft:warm",
          "vanilla warm frog biome");
  require(spawnFrogInBiome("minecraft:plains") == "minecraft:temperate",
          "vanilla temperate frog biome");

  // Datapack override: move minecraft:plains into #spawns_warm_variant_frogs,
  // and override #minecraft:frog_food to minecraft:apple (removing slime_ball).
  TempDir pack("frog_tags");
  writeTextFile(
      pack.path / "data" / "minecraft" / "tags" / "worldgen" / "biome" /
          "spawns_warm_variant_frogs.json",
      R"({"replace":true,"values":["minecraft:plains"]})");
  writeTextFile(
      pack.path / "data" / "minecraft" / "tags" / "item" / "frog_food.json",
      R"({"replace":true,"values":["minecraft:apple"]})");

  const auto reload = world.reloadTags({pack.path});
  require(reload.applied, "reloadTags applied frog datapack");

  require(spawnFrogInBiome("minecraft:plains") == "minecraft:warm",
          "datapack BiomeTag override controls Frog::finalizeSpawn variant");
  require(spawnFrogInBiome("minecraft:desert") == "minecraft:temperate",
          "desert falls back to temperate when replaced out of warm tag");

  // Tadpole growing into Frog also honors datapack BiomeTag override.
  setChunkBiome(world, 0, 0, "minecraft:plains");
  auto tadpole = std::make_shared<Tadpole>();
  tadpole->setPos(8.5, 64.0, 8.5);
  tadpole->setTadpoleAge(&world, Tadpole::kTicksToBeFrog);
  bool foundWarmFrog = false;
  for (const auto &ent : world.entities) {
    if (auto *f = dynamic_cast<Frog *>(ent.get())) {
      if (f->variantName() == "minecraft:warm")
        foundWarmFrog = true;
    }
  }
  require(foundWarmFrog,
          "Tadpole::growIntoFrog honors datapack BiomeTag override");

  // Tadpole & Frog food honor ItemTag::FrogFood without redundant SLIME_BALL fallback.
  auto frog = std::make_shared<Frog>();
  frog->setPos(8.5, 64.0, 8.5);
  world.addEntity(frog);
  frog->aiStep(world);
  require(!frog->isFood(ItemStack(Items::SLIME_BALL, 1)),
          "Frog rejects slime_ball when removed from #frog_food");
  require(frog->isFood(ItemStack(Items::APPLE, 1)),
          "Frog accepts apple when added to #frog_food");

  auto tadpole2 = std::make_shared<Tadpole>();
  tadpole2->setPos(8.5, 64.0, 8.5);
  tadpole2->aiStep(world);
  require(!tadpole2->isFood(ItemStack(Items::SLIME_BALL, 1)),
          "Tadpole rejects slime_ball when removed from #frog_food");
  require(tadpole2->isFood(ItemStack(Items::APPLE, 1)),
          "Tadpole accepts apple when added to #frog_food");
}

void testCatSpawnerAndLocateStructureTag() {
  World world(overworldDimensionType(), 100000, "minecraft:overworld");
  for (int cx = -3; cx <= 3; ++cx) {
    for (int cz = -3; cz <= 3; ++cz) {
      world.loadChunk(cx, cz);
      for (int lx = 0; lx < 16; ++lx) {
        for (int lz = 0; lz < 16; ++lz) {
          world.rawSetBlock({cx * 16 + lx, 63, cz * 16 + lz},
                            Blocks::STONE.defaultState());
        }
      }
      world.primeHeightmaps(cx, cz);
    }
  }

  auto player = std::make_shared<ServerPlayer>(world, Vec3{0.5, 64.0, 0.5});
  world.addEntity(player);

  // Attach an igloo structure covering [-48..48] around y=64.
  WorldChunk *centerChunk = world.chunkMap().findWorldChunk(0, 0);
  require(centerChunk != nullptr, "center chunk loaded");
  worldgen::StructureStart iglooStart;
  iglooStart.structureId = "minecraft:igloo";
  iglooStart.chunkPos = {0, 0};
  worldgen::StructurePiece iglooPiece;
  iglooPiece.boundingBox = {-48, 60, -48, 48, 72, 48};
  iglooStart.pieces.push_back(iglooPiece);
  require(worldgen::setStructureStart(*centerChunk, std::move(iglooStart)),
          "set igloo structure start");
  for (int cx = -3; cx <= 3; ++cx) {
    for (int cz = -3; cz <= 3; ++cz) {
      WorldChunk *wc = world.chunkMap().findWorldChunk(cx, cz);
      require(wc != nullptr, "neighbor chunk loaded");
      worldgen::addStructureReference(*wc, "minecraft:igloo",
                                      ChunkTicketPos{0, 0});
    }
  }

  // Before datapack reload: igloo is NOT in #minecraft:cats_spawn_in.
  worldgen::CustomSpawnerStats stats;
  worldgen::CatSpawner spawner;
  spawner.setNextTickForTesting(1);
  spawner.tick(world, true, stats);
  require(stats.catSpawned == 0 && stats.catNotVillageOrHut == 1,
          "CatSpawner skips igloo before datapack override");

  // Reload datapack to put minecraft:igloo into #minecraft:cats_spawn_in.
  TempDir pack("cats_spawn_in");
  writeTextFile(
      pack.path / "data" / "minecraft" / "tags" / "worldgen" / "structure" /
          "cats_spawn_in.json",
      R"({"replace":true,"values":["minecraft:igloo"]})");
  const auto reload = world.reloadTags({pack.path});
  require(reload.applied, "reloadTags applied StructureTag::CatsSpawnIn");

  spawner.setNextTickForTesting(1);
  spawner.tick(world, true, stats);
  require(stats.catSpawned == 1,
          "CatSpawner spawns cat inside structure matching StructureTag::CatsSpawnIn");

  // /locate structure #cats_spawn_in resolves via world.tagBundle().structures.
  command::Dispatcher dispatcher;
  command::registerVanillaCommands(dispatcher);
  command::Context ctx;
  ctx.world = &world;
  command::Source src;
  src.permissionLevel = 2;
  src.name = "Tester";
  src.world = &world;
  src.position = {16.0, 64.0, 0.0};

  const int dist = dispatcher.run("locate structure #cats_spawn_in", src, ctx);
  require(dist == 16 && !src.messages.empty() &&
              src.messages.back().key == "commands.locate.structure.success" &&
              !src.messages.back().args.empty() &&
              src.messages.back().args.front().find("minecraft:igloo") !=
                  std::string::npos,
          "/locate structure #cats_spawn_in locates datapack-overridden igloo");
}

void testHoglinFoodAndZombification() {
  World overworld(overworldDimensionType(), 100000, "minecraft:overworld");
  World nether(netherDimensionType(), 100000, "minecraft:the_nether");
  World end(endDimensionType(), 100000, "minecraft:the_end");

  DimensionTypeSpec customNoZombify = overworldDimensionType();
  customNoZombify.id = "custom:safe_overworld";
  customNoZombify.piglinsZombify = false;
  World safeOverworld(customNoZombify, 100000, "custom:safe_overworld");

  auto hoglin = std::make_shared<Hoglin>();
  overworld.loadChunk(0, 0);
  hoglin->setPos(8.5, 64.0, 8.5);
  overworld.addEntity(hoglin);
  hoglin->aiStep(overworld);

  // Zombification driven by piglinsZombify (Overworld & End = true, Nether & custom false = false).
  require(hoglin->isConverting(overworld),
          "Hoglin converts in Overworld (piglinsZombify=true)");
  require(hoglin->isConverting(end),
          "Hoglin converts in End (piglinsZombify=true)");
  require(!hoglin->isConverting(nether),
          "Hoglin does not convert in Nether (piglinsZombify=false)");
  require(!hoglin->isConverting(safeOverworld),
          "Hoglin does not convert in custom dimension with piglinsZombify=false");

  // Default #minecraft:hoglin_food accepts crimson_fungus, rejects golden_apple.
  require(hoglin->isFood(ItemStack(Items::CRIMSON_FUNGUS, 1)),
          "Hoglin accepts crimson_fungus by default");
  require(!hoglin->isFood(ItemStack(Items::GOLDEN_APPLE, 1)),
          "Hoglin rejects golden_apple by default");

  // Datapack reload overrides #minecraft:hoglin_food.
  TempDir pack("hoglin_food");
  writeTextFile(
      pack.path / "data" / "minecraft" / "tags" / "item" / "hoglin_food.json",
      R"({"replace":true,"values":["minecraft:golden_apple"]})");
  const auto reload = overworld.reloadTags({pack.path});
  require(reload.applied, "reloadTags applied hoglin_food datapack");

  require(!hoglin->isFood(ItemStack(Items::CRIMSON_FUNGUS, 1)),
          "Hoglin rejects crimson_fungus after #hoglin_food datapack override");
  require(hoglin->isFood(ItemStack(Items::GOLDEN_APPLE, 1)),
          "Hoglin accepts golden_apple after #hoglin_food datapack override");
}

} // namespace

int main() {
  testEnvironmentAttributesDefaultsAndParsing();
  testFrogVariantAndFoodTags();
  testCatSpawnerAndLocateStructureTag();
  testHoglinFoodAndZombification();
  return 0;
}
