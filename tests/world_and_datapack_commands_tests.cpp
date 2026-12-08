#include "tuff/commands/builtin_commands.hpp"
#include "tuff/commands/command.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/chunk/storage.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/level/datapack_state.hpp"
#include "tuff/world/level/dimension.hpp"
#include "tuff/world/level/poi.hpp"
#include "tuff/world/level/server_worlds.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_border.hpp"
#include "tuff/world/levelgen/biome_source.hpp"
#include "tuff/world/levelgen/generator_factory.hpp"
#include "tuff/world/levelgen/noise_chunk_generator.hpp"
#include "tuff/world/levelgen/noise_router.hpp"
#include "tuff/world/levelgen/structure.hpp"

#if TUFF_HAVE_PROTOCOL
#include "tuff/network/wire.hpp"
#endif

#include <cmath>
#include <filesystem>
#include <iostream>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

using namespace tuff;
using namespace tuff::command;

namespace {

void require(bool cond, const char *msg) {
  if (!cond)
    throw std::runtime_error(msg);
}

bool hasMsg(const Source &src, std::string_view key) {
  for (const auto &m : src.messages) {
    if (m.key == key)
      return true;
  }
  return false;
}

const Message &findMsg(const Source &src, std::string_view key) {
  for (const auto &m : src.messages) {
    if (m.key == key)
      return m;
  }
  throw std::runtime_error(std::string("missing message: ") + std::string(key));
}

Source opSource(World &world, Vec3 pos = {0.0, 64.0, 0.0}) {
  Source s;
  s.permissionLevel = 2;
  s.name = "Tester";
  s.world = &world;
  s.position = pos;
  return s;
}

int runCmd(const Dispatcher &d, Source &src, const Context &ctx,
           std::string_view line) {
  src.messages.clear();
  return d.run(line, src, ctx);
}

void testWorldBorderAndCommand(const std::filesystem::path &scratchRoot) {
  Dispatcher dispatcher;
  registerVanillaCommands(dispatcher);

  World world;
  world.loadChunk(0, 0);
  Context ctx;
  ctx.world = &world;
  Source src = opSource(world);

  // Default state check
  WorldBorder &border = world.worldBorder();
  require(std::abs(border.centerX()) < 1e-9 && std::abs(border.centerZ()) < 1e-9,
          "default border center is (0, 0)");
  require(std::abs(border.size() - WorldBorder::kMaxSize) < 1.0,
          "default border size is kMaxSize");
  require(border.warningTime() == 300 && border.warningBlocks() == 5,
          "default border warning defaults match 26.1");
  require(border.status() == BorderStatus::Stationary,
          "default border is stationary");

  // /worldborder get
  require(runCmd(dispatcher, src, ctx, "worldborder get") > 0 &&
              hasMsg(src, "commands.worldborder.get"),
          "/worldborder get returns default size");

  // /worldborder center
  require(runCmd(dispatcher, src, ctx, "worldborder center 10 20") == 0 &&
              hasMsg(src, "commands.worldborder.center.success") &&
              std::abs(border.centerX() - 10.5) < 1e-9 &&
              std::abs(border.centerZ() - 20.5) < 1e-9,
          "/worldborder center integer coordinates center to +0.5");
  require(runCmd(dispatcher, src, ctx, "worldborder center 10.5 20.5") == 0 &&
              findMsg(src, "commands.worldborder.center.failed").failure,
          "/worldborder center fails when unchanged");
  require(runCmd(dispatcher, src, ctx, "worldborder center 30000000 0") == 0 &&
              findMsg(src, "commands.worldborder.set.failed.far").failure,
          "/worldborder center rejects > MAX_CENTER_COORDINATE");
  require(runCmd(dispatcher, src, ctx, "worldborder center 10.0 -5.0") == 0 &&
              std::abs(border.centerX() - 10.0) < 1e-9 &&
              std::abs(border.centerZ() + 5.0) < 1e-9,
          "/worldborder center decimal coordinates exact");

  // /worldborder set immediate + isWithinBounds
  require(runCmd(dispatcher, src, ctx, "worldborder set 20") < 0 &&
              hasMsg(src, "commands.worldborder.set.immediate") &&
              std::abs(border.size() - 20.0) < 1e-9,
          "/worldborder set 20 sets size immediately");
  // Center (10, -5), size 20 => x in [0, 20), z in [-15, 5)
  require(border.isWithinBounds(Pos{0, 64, -15}), "min corner is within bounds");
  require(!border.isWithinBounds(Pos{20, 64, 0}), "maxX edge is exclusive");
  require(!border.isWithinBounds(Vec3{-0.1, 64.0, 0.0}),
          "outside minX is out of bounds");
  require(border.isWithinBounds(-0.5, 0.0, 1.0),
          "within bounds with margin");

  // /worldborder set validation
  require(runCmd(dispatcher, src, ctx, "worldborder set 20") == 0 &&
              findMsg(src, "commands.worldborder.set.failed.nochange").failure,
          "/worldborder set same size fails");
  require(runCmd(dispatcher, src, ctx, "worldborder set 0.5") == 0 &&
              findMsg(src, "commands.worldborder.set.failed.small").failure,
          "/worldborder set < 1 fails");

  // /worldborder set with time lerp + World::tick interpolation
  require(runCmd(dispatcher, src, ctx, "worldborder set 40 1s") == 20 &&
              hasMsg(src, "commands.worldborder.set.grow") &&
              border.status() == BorderStatus::Growing &&
              border.lerpTime() == 20 &&
              std::abs(border.lerpTarget() - 40.0) < 1e-9 &&
              std::abs(border.size() - 20.0) < 1e-9,
          "/worldborder set 40 1s starts 20-tick grow lerp");

  world.tick(false); // frozen tick must not advance lerp
  require(border.lerpTime() == 20 && std::abs(border.size() - 20.0) < 1e-9,
          "frozen tick does not advance worldborder lerp");

  for (int i = 0; i < 10; ++i)
    world.tick(true);
  require(border.lerpTime() == 10 && std::abs(border.size() - 30.0) < 1e-6,
          "10 normal ticks interpolate border halfway to 30");

  for (int i = 0; i < 10; ++i)
    world.tick(true);
  require(border.lerpTime() == 0 &&
              border.status() == BorderStatus::Stationary &&
              std::abs(border.size() - 40.0) < 1e-6,
          "20 normal ticks finish border lerp at 40");

  // /worldborder add negative over 10 ticks
  require(runCmd(dispatcher, src, ctx, "worldborder add -10 10t") == -10 &&
              hasMsg(src, "commands.worldborder.set.shrink") &&
              border.status() == BorderStatus::Shrinking &&
              border.lerpTime() == 10 &&
              std::abs(border.lerpTarget() - 30.0) < 1e-9,
          "/worldborder add -10 10t starts 10-tick shrink lerp");
  for (int i = 0; i < 10; ++i)
    world.tick(true);
  require(std::abs(border.size() - 30.0) < 1e-6 &&
              border.status() == BorderStatus::Stationary,
          "shrink lerp completes at 30");

  // /worldborder damage & warning
  require(runCmd(dispatcher, src, ctx, "worldborder damage amount 1.5") == 1 &&
              hasMsg(src, "commands.worldborder.damage.amount.success") &&
              std::abs(border.damagePerBlock() - 1.5) < 1e-6,
          "/worldborder damage amount");
  require(runCmd(dispatcher, src, ctx, "worldborder damage buffer 3.25") == 3 &&
              hasMsg(src, "commands.worldborder.damage.buffer.success") &&
              std::abs(border.safeZone() - 3.25) < 1e-6,
          "/worldborder damage buffer");
  require(runCmd(dispatcher, src, ctx, "worldborder warning distance 14") == 14 &&
              hasMsg(src, "commands.worldborder.warning.distance.success") &&
              border.warningBlocks() == 14,
          "/worldborder warning distance");
  require(runCmd(dispatcher, src, ctx, "worldborder warning time 10s") == 200 &&
              hasMsg(src, "commands.worldborder.warning.time.success") &&
              border.warningTime() == 200,
          "/worldborder warning time");

  // Direct level.dat NBT tag round-trip
  {
    nbt::Tag levelData = nbt::Tag::makeCompound();
    border.lerpSizeBetween(30.0, 50.0, 40, world.gameTime());
    border.saveToLevelData(levelData);
    WorldBorder restored;
    restored.loadFromLevelData(levelData);
    require(std::abs(restored.centerX() - 10.0) < 1e-9 &&
                std::abs(restored.centerZ() + 5.0) < 1e-9 &&
                std::abs(restored.size() - 30.0) < 1e-9 &&
                std::abs(restored.lerpTarget() - 50.0) < 1e-9 &&
                restored.lerpTime() == 40 &&
                std::abs(restored.damagePerBlock() - 1.5) < 1e-6 &&
                std::abs(restored.safeZone() - 3.25) < 1e-6 &&
                restored.warningBlocks() == 14 &&
                restored.warningTime() == 200,
            "WorldBorder level.dat NBT round-trip preserves all fields");
  }

  // Full world directory save/reload round-trip (level.dat + world_border.dat)
  {
    std::error_code ec;
    std::filesystem::remove_all(scratchRoot, ec);
    const std::filesystem::path worldDir = scratchRoot / "border_world";
    require(ensureWorldDirectory(worldDir, 42), "created test world dir");
    {
      ServerWorldOptions opts;
      opts.withChunkManagers = false;
      ServerWorldSet set = ServerWorldSet::open(worldDir, opts);
      World &ow = *set.overworld()->world;
      ow.worldBorder().setCenter(12.5, -34.5);
      ow.worldBorder().setSize(128.0);
      ow.worldBorder().setDamagePerBlock(0.75);
      ow.worldBorder().setSafeZone(8.0);
      ow.worldBorder().setWarningBlocks(9);
      ow.worldBorder().setWarningTime(240);
      set.saveMetadataAndTickets();
    }
    const WorldMetadata reloadedMeta = loadWorldMetadata(worldDir);
    require(reloadedMeta.worldBorder.has_value(),
            "loadWorldMetadata reads Border* fields from level.dat");
    ServerWorldOptions opts;
    opts.withChunkManagers = false;
    ServerWorldSet reopened = ServerWorldSet::open(worldDir, opts);
    const WorldBorder &loadedBorder = reopened.overworld()->world->worldBorder();
    require(std::abs(loadedBorder.centerX() - 12.5) < 1e-9 &&
                std::abs(loadedBorder.centerZ() + 34.5) < 1e-9 &&
                std::abs(loadedBorder.size() - 128.0) < 1e-9 &&
                std::abs(loadedBorder.damagePerBlock() - 0.75) < 1e-9 &&
                std::abs(loadedBorder.safeZone() - 8.0) < 1e-9 &&
                loadedBorder.warningBlocks() == 9 &&
                loadedBorder.warningTime() == 240,
            "ServerWorldSet reopen preserves WorldBorder via world_border.dat & level.dat");
    std::filesystem::remove_all(scratchRoot, ec);
  }
}

void testLocateAndPlaceCommands(const std::filesystem::path &worldgenDir) {
  Dispatcher dispatcher;
  registerVanillaCommands(dispatcher);

  // 1. /locate poi & standalone /locate biome + structure fallbacks
  {
    World world;
    world.loadChunk(0, 0);
    world.loadChunk(1, 2);
    world.pois().add(PoiPos{30, 64, 40}, PoiTypeId::Beehive);
    world.pois().add(PoiPos{10, 64, 10}, PoiTypeId::Home);

    Context ctx;
    ctx.world = &world;
    Source src = opSource(world, {0.0, 64.0, 0.0});

    require(runCmd(dispatcher, src, ctx, "locate poi minecraft:beehive") == 50 &&
                hasMsg(src, "commands.locate.poi.success") &&
                findMsg(src, "commands.locate.poi.success").args[1] ==
                    "[30, ~, 40]",
            "/locate poi finds beehive at exact horizontal distance");
    require(runCmd(dispatcher, src, ctx, "locate poi #minecraft:bee_home") == 50 &&
                hasMsg(src, "commands.locate.poi.success"),
            "/locate poi #minecraft:bee_home matches beehive");
    require(runCmd(dispatcher, src, ctx, "locate poi #minecraft:village") == 14 &&
                hasMsg(src, "commands.locate.poi.success"),
            "/locate poi #minecraft:village finds home POI");
    require(runCmd(dispatcher, src, ctx, "locate poi minecraft:lodestone") == 0 &&
                findMsg(src, "commands.locate.poi.not_found").failure,
            "/locate poi missing returns not_found");

    // Standalone biome fallback
    world.setSectionBiomes(1, 4, 2,
                           makeUniformSectionBiomes("minecraft:desert"));
    require(runCmd(dispatcher, src, ctx, "locate biome minecraft:desert") > 0 &&
                hasMsg(src, "commands.locate.biome.success"),
            "/locate biome finds biome in loaded chunk section");

    // /place template using World::savedStructureTemplates + rotation/mirror/void
    SavedStructureTemplate tpl;
    tpl.size = {3, 2, 2};
    tpl.blocks.push_back(SavedStructureBlock{
        Pos{0, 0, 0}, BlockState("minecraft:stone")});
    tpl.blocks.push_back(SavedStructureBlock{
        Pos{2, 0, 0},
        BlockState("minecraft:oak_stairs",
                   {{"facing", "north"}, {"half", "bottom"}, {"shape", "straight"},
                    {"waterlogged", "false"}})});
    tpl.blocks.push_back(SavedStructureBlock{
        Pos{1, 0, 0}, BlockState("minecraft:structure_void")});
    world.savedStructureTemplates["test:arch"] = tpl;

    world.setBlock({10, 64, 11}, BlockState("minecraft:gold_block"), 2);
    require(runCmd(dispatcher, src, ctx,
                   "place template test:arch 10 64 10 clockwise_90 none 1.0 0") == 1 &&
                hasMsg(src, "commands.place.template.success"),
            "/place template succeeds");
    // (0,0,0) -> (10,64,10) = stone
    require(world.getBlock({10, 64, 10}).is(Blocks::STONE),
            "/place template placed origin block");
    // (2,0,0) rotated Clockwise90 around (0,0,0) -> (0,0,2) => (10,64,12);
    // north rotated Clockwise90 -> east
    const BlockState placedStair = world.getBlock({10, 64, 12});
    require(placedStair.is(Blocks::OAK_STAIRS) &&
                placedStair.getView("facing") == "east",
            "/place template rotates coordinates and block properties");
    // (1,0,0) rotated Clockwise90 -> (0,0,1) => (10,64,11) was structure_void,
    // so existing gold_block must remain intact.
    require(world.getBlock({10, 64, 11}).is(Blocks::GOLD_BLOCK),
            "/place template skips structure_void");

    require(runCmd(dispatcher, src, ctx, "place template test:missing 0 64 0") == 0 &&
                findMsg(src, "commands.place.template.invalid").failure,
            "/place template rejects unknown template");
    require(runCmd(dispatcher, src, ctx, "place template test:arch 1000 64 1000") == 0 &&
                findMsg(src, "argument.pos.unloaded").failure,
            "/place template rejects unloaded chunk");

    // /place jigsaw fallback using savedStructureTemplates
    world.savedStructureTemplates["test:jigsaw_room"] = tpl;
    require(runCmd(dispatcher, src, ctx,
                   "place jigsaw test:jigsaw_room minecraft:empty 3 0 70 0") == 1 &&
                hasMsg(src, "commands.place.jigsaw.success") &&
                world.getBlock({0, 70, 0}).is(Blocks::STONE),
            "/place jigsaw places saved template");
    require(runCmd(dispatcher, src, ctx,
                   "place jigsaw test:no_such_pool minecraft:empty 3 0 70 0") == 0 &&
                findMsg(src, "commands.place.jigsaw.failed").failure,
            "/place jigsaw reports failure when pool absent");
  }

  // 2. Real WorldgenRegistries + NoiseBasedChunkGenerator (/locate biome,
  //    /locate structure, /place feature, /place structure)
  {
    const auto registries = std::make_shared<worldgen::WorldgenRegistries>(
        worldgen::WorldgenRegistries::loadFromDirectory(worldgenDir));
    auto gen = worldgen::createVanillaChunkGenerator(
        *registries, "minecraft:overworld", overworldDimensionType());
    require(gen != nullptr, "created vanilla Overworld generator");

    World world;
    world.setSeed(12345);
    world.spawnRegistries = registries.get();
    world.chunkGenerator = gen.get();
    for (int cx = -1; cx <= 1; ++cx)
      for (int cz = -1; cz <= 1; ++cz)
        world.loadChunk(cx, cz);

    Context ctx;
    ctx.world = &world;
    ctx.worldSeed = 12345;
    Source src = opSource(world, {0.0, 64.0, 0.0});

    // /locate biome with real NoiseBasedChunkGenerator
    require(runCmd(dispatcher, src, ctx,
                   "locate biome #minecraft:is_overworld") >= 0 &&
                hasMsg(src, "commands.locate.biome.success"),
            "/locate biome #minecraft:is_overworld succeeds");
    require(runCmd(dispatcher, src, ctx,
                   "locate biome minecraft:nether_wastes") == 0 &&
                findMsg(src, "commands.locate.biome.not_found").failure,
            "/locate biome rejects nether biome in overworld immediately");

    // /locate structure with real ChunkGeneratorStructureState
    require(runCmd(dispatcher, src, ctx, "locate structure #minecraft:village") > 0 &&
                hasMsg(src, "commands.locate.structure.success"),
            "/locate structure #minecraft:village finds nearest village");
    require(runCmd(dispatcher, src, ctx,
                   "locate structure minecraft:end_city") == 0 &&
                findMsg(src, "commands.locate.structure.not_found").failure,
            "/locate structure end_city not found in overworld");

    // /place feature (minecraft:oak tree on dirt/grass)
    world.setBlock({0, 63, 0}, BlockState("minecraft:grass_block"), 2);
    require(runCmd(dispatcher, src, ctx, "place feature minecraft:oak 0 64 0") == 1 &&
                hasMsg(src, "commands.place.feature.success"),
            "/place feature minecraft:oak succeeds");
    require(world.getBlock({0, 64, 0}).is(Blocks::OAK_LOG),
            "/place feature minecraft:oak placed oak log at origin");

    // /place feature non-tree (minecraft:ore_diamond_large) via TempRegionWorldBridge
    for (int x = -5; x <= 5; ++x)
      for (int z = -5; z <= 5; ++z)
        for (int y = -22; y <= -10; ++y)
          world.setBlock({x, y, z}, BlockState("minecraft:deepslate"), 2);
    require(runCmd(dispatcher, src, ctx,
                   "place feature minecraft:ore_diamond_large 0 -16 0") == 1 &&
                hasMsg(src, "commands.place.feature.success"),
            "/place feature minecraft:ore_diamond_large succeeds via TempRegionWorldBridge");
    bool placedOre = false;
    for (int x = -6; x <= 6 && !placedOre; ++x)
      for (int z = -6; z <= 6 && !placedOre; ++z)
        for (int y = -24; y <= -8 && !placedOre; ++y)
          if (world.getBlock({x, y, z}).is(Blocks::DEEPSLATE_DIAMOND_ORE))
            placedOre = true;
    require(placedOre,
            "/place feature minecraft:ore_diamond_large placed deepslate_diamond_ore");
  }

  // 3. /place structure (minecraft:swamp_hut with FixedBiomeSource)
  {
    const auto registries = std::make_shared<worldgen::WorldgenRegistries>(
        worldgen::WorldgenRegistries::loadFromDirectory(worldgenDir));
    const auto *ns = registries->findNoiseSettings("minecraft:overworld");
    require(ns != nullptr, "loaded overworld noise settings");
    auto swampGen = std::make_unique<worldgen::NoiseBasedChunkGenerator>(
        *registries, *ns,
        std::make_shared<worldgen::FixedBiomeSource>("minecraft:swamp"),
        -64, 384);

    World swampWorld;
    swampWorld.setSeed(777);
    swampWorld.spawnRegistries = registries.get();
    swampWorld.chunkGenerator = swampGen.get();
    for (int cx = -2; cx <= 2; ++cx)
      for (int cz = -2; cz <= 2; ++cz)
        swampWorld.loadChunk(cx, cz);
    for (int x = -16; x <= 31; ++x)
      for (int z = -16; z <= 31; ++z)
        swampWorld.setBlock({x, 63, z}, BlockState("minecraft:grass_block"), 2);

    Context sctx;
    sctx.world = &swampWorld;
    sctx.worldSeed = 777;
    Source ssrc = opSource(swampWorld, {0.0, 64.0, 0.0});

    require(runCmd(dispatcher, ssrc, sctx,
                   "place structure minecraft:swamp_hut 0 64 0") == 1 &&
                hasMsg(ssrc, "commands.place.structure.success"),
            "/place structure minecraft:swamp_hut succeeds");
    bool placedHutBlock = false;
    for (int x = -16; x <= 31 && !placedHutBlock; ++x)
      for (int z = -16; z <= 31 && !placedHutBlock; ++z)
        for (int y = 0; y <= 160 && !placedHutBlock; ++y)
          if (swampWorld.getBlock({x, y, z}).is(Blocks::SPRUCE_PLANKS))
            placedHutBlock = true;
    require(placedHutBlock, "/place structure swamp_hut placed spruce planks");
    require(runCmd(dispatcher, ssrc, sctx,
                   "place structure minecraft:no_such_structure 0 64 0") == 0 &&
                findMsg(ssrc, "commands.place.structure.failed").failure,
            "/place structure rejects invalid structure id");
  }
}

void testReloadDataPackAndTrigger() {
  Dispatcher dispatcher;
  registerVanillaCommands(dispatcher);

  World world;
  world.loadChunk(0, 0);
  Context ctx;
  ctx.world = &world;

  // --- /reload ---
  int reloadCalls = 0;
  std::vector<std::string> lastReloadedPacks;
  bool shouldFailReload = false;
  world.dataPacks().discoverPacks = []() {
    return std::vector<std::string>{"vanilla", "file/auto_discovered"};
  };
  ctx.reloadCallback = [&](const std::vector<std::string> &packs,
                           std::string *outErr) -> bool {
    ++reloadCalls;
    lastReloadedPacks = packs;
    if (shouldFailReload) {
      if (outErr)
        *outErr = "simulated reload error";
      return false;
    }
    return true;
  };

  Source playerZero = opSource(world);
  playerZero.permissionLevel = 0;
  require(runCmd(dispatcher, playerZero, ctx, "reload") == -1,
          "/reload requires permission level 2");

  Source admin = opSource(world);
  require(runCmd(dispatcher, admin, ctx, "reload") == 0 &&
              hasMsg(admin, "commands.reload.success") &&
              findMsg(admin, "commands.reload.success").broadcast &&
              reloadCalls == 1 &&
              lastReloadedPacks.size() == 2 &&
              lastReloadedPacks[1] == "file/auto_discovered",
          "/reload discovers new packs and runs reloadCallback");

  shouldFailReload = true;
  require(runCmd(dispatcher, admin, ctx, "reload") == 0 &&
              findMsg(admin, "commands.reload.failure").failure,
          "/reload reports failure when callback returns false");
  shouldFailReload = false;

  // --- /datapack ---
  world.dataPacks().discoverPacks = {};
  world.dataPacks().enabledPacks = {"vanilla"};
  world.dataPacks().disabledPacks = {"file/alpha", "file/beta"};

  require(runCmd(dispatcher, admin, ctx, "datapack list enabled") == 1 &&
              hasMsg(admin, "commands.datapack.list.enabled.success"),
          "/datapack list enabled reports 1 pack");
  require(runCmd(dispatcher, admin, ctx, "datapack list available") == 2 &&
              hasMsg(admin, "commands.datapack.list.available.success"),
          "/datapack list available reports 2 packs");
  require(runCmd(dispatcher, admin, ctx, "datapack list") == 3 &&
              hasMsg(admin, "commands.datapack.list.enabled.success") &&
              hasMsg(admin, "commands.datapack.list.available.success"),
          "/datapack list reports enabled + available");

  const int prevReloads = reloadCalls;
  require(runCmd(dispatcher, admin, ctx,
                 "datapack enable \"file/alpha\" first") == 2 &&
              hasMsg(admin, "commands.datapack.modify.enable") &&
              reloadCalls == prevReloads + 1 &&
              world.dataPacks().enabledPacks ==
                  std::vector<std::string>({"file/alpha", "vanilla"}),
          "/datapack enable first inserts at index 0 and triggers reload");
  require(runCmd(dispatcher, admin, ctx,
                 "datapack enable \"file/beta\" after \"file/alpha\"") == 3 &&
              world.dataPacks().enabledPacks ==
                  std::vector<std::string>(
                      {"file/alpha", "file/beta", "vanilla"}),
          "/datapack enable after places beta right after alpha");
  require(runCmd(dispatcher, admin, ctx, "datapack disable \"file/beta\"") == 2 &&
              hasMsg(admin, "commands.datapack.modify.disable") &&
              world.dataPacks().enabledPacks ==
                  std::vector<std::string>({"file/alpha", "vanilla"}) &&
              world.dataPacks().disabledPacks ==
                  std::vector<std::string>({"file/beta"}),
          "/datapack disable moves pack back to disabledPacks and reloads");
  require(runCmd(dispatcher, admin, ctx, "datapack enable \"file/alpha\"") == 0 &&
              findMsg(admin, "commands.datapack.enable.failed").failure,
          "/datapack enable fails if already enabled");
  require(runCmd(dispatcher, admin, ctx, "datapack disable \"file/beta\"") == 0 &&
              findMsg(admin, "commands.datapack.disable.failed").failure,
          "/datapack disable fails if already disabled");
  require(runCmd(dispatcher, admin, ctx, "datapack enable \"file/missing\"") == 0 &&
              findMsg(admin, "commands.datapack.unknown").failure,
          "/datapack enable fails on unknown pack");

  // --- /trigger ---
  auto alice =
      std::make_shared<ServerPlayer>(world, Vec3{0.0, 64.0, 0.0}, "Alice");
  world.addEntity(alice);

  Source consoleSrc = opSource(world);
  consoleSrc.entity = nullptr;
  require(runCmd(dispatcher, consoleSrc, ctx, "trigger quest") == 0 &&
              findMsg(consoleSrc, "permissions.requires.player").failure,
          "/trigger requires player entity");

  Source aliceSrc;
  aliceSrc.permissionLevel = 0; // non-op!
  aliceSrc.name = "Alice";
  aliceSrc.world = &world;
  aliceSrc.entity = alice.get();

  require(runCmd(dispatcher, aliceSrc, ctx, "trigger quest") == 0 &&
              findMsg(aliceSrc, "commands.trigger.failed.invalid").failure,
          "/trigger rejects undefined objective");

  world.triggers().defineObjective("quest");
  require(runCmd(dispatcher, aliceSrc, ctx, "trigger quest") == 0 &&
              findMsg(aliceSrc, "commands.trigger.failed.unprimed").failure,
          "/trigger rejects unprimed objective");

  require(world.triggers().enableForPlayer("Alice", "quest"),
          "primed quest for Alice");
  const Completion sugg = dispatcher.suggestions("trigger ", aliceSrc);
  require(sugg.texts.size() == 1 && sugg.texts[0] == "quest",
          "/trigger suggests primed objective");

  require(runCmd(dispatcher, aliceSrc, ctx, "trigger quest") == 1 &&
              hasMsg(aliceSrc, "commands.trigger.simple.success") &&
              world.triggers().getScore("Alice", "quest") == 1 &&
              !world.triggers().isPrimed("Alice", "quest"),
          "/trigger simple increments by 1 and locks");
  require(runCmd(dispatcher, aliceSrc, ctx, "trigger quest add 5") == 0 &&
              findMsg(aliceSrc, "commands.trigger.failed.unprimed").failure,
          "/trigger cannot be reused until re-primed");

  world.triggers().enableForPlayer("Alice", "quest");
  require(runCmd(dispatcher, aliceSrc, ctx, "trigger quest add 5") == 6 &&
              hasMsg(aliceSrc, "commands.trigger.add.success") &&
              world.triggers().getScore("Alice", "quest") == 6,
          "/trigger add increments score and locks");

  world.triggers().enableForPlayer("Alice", "quest");
  require(runCmd(dispatcher, aliceSrc, ctx, "trigger quest set 42") == 42 &&
              hasMsg(aliceSrc, "commands.trigger.set.success") &&
              world.triggers().getScore("Alice", "quest") == 42,
          "/trigger set assigns exact score and locks");
}

void testScheduleCommandMultiDimensionAndDedup() {
  // S4C-P0-2: /schedule function (replace/append/dedup) & /schedule clear
  // share a single server-wide queue across dimensions when ServerWorldSet is bound.
  Dispatcher dispatcher;
  registerVanillaCommands(dispatcher);

  // Standalone single-world dedup, append, replace, and clear.
  {
    World world;
    world.setGameTime(10);
    world.registerFunction("test:tick_fn", {});
    world.registerFunctionTag("test:tick_tag", {"test:tick_fn"});
    Context ctx;
    ctx.world = &world;
    ctx.dispatcher = &dispatcher;
    Source src = opSource(world);

    require(runCmd(dispatcher, src, ctx, "schedule function test:tick_fn 3t") == 13,
            "/schedule function returns target tick");
    require(world.activeScheduledFunctions().size() == 1,
            "/schedule function schedules 1 entry");

    require(runCmd(dispatcher, src, ctx,
                   "schedule function test:tick_fn 3t append") == 13,
            "/schedule append same tick succeeds");
    require(world.activeScheduledFunctions().size() == 1,
            "/schedule append deduplicates identical (id, triggerTime)");

    require(runCmd(dispatcher, src, ctx,
                   "schedule function test:tick_fn 5t append") == 15,
            "/schedule append different tick succeeds");
    require(world.activeScheduledFunctions().size() == 2,
            "/schedule append keeps both distinct trigger ticks");

    require(runCmd(dispatcher, src, ctx,
                   "schedule function test:tick_fn 4t replace") == 14,
            "/schedule replace succeeds");
    require(world.activeScheduledFunctions().size() == 1 &&
                world.activeScheduledFunctions()[0].triggerTime == 14,
            "/schedule replace collapses prior entries for same id");

    require(runCmd(dispatcher, src, ctx, "schedule clear test:tick_fn") == 1 &&
                world.activeScheduledFunctions().empty(),
            "/schedule clear removes scheduled entry");
  }

  // Multi-dimension ServerWorldSet: schedule in Nether, clear in Overworld.
  {
    ServerWorldSet worldSet;
    auto owLevel = std::make_unique<DimensionLevel>();
    owLevel->stem.id = "minecraft:overworld";
    owLevel->stem.type = overworldDimensionType();
    owLevel->world = std::make_unique<World>(overworldDimensionType(), 100000,
                                             "minecraft:overworld");
    owLevel->world->setGameTime(20);
    owLevel->world->registerFunction("test:cross_dim", {});

    auto netherLevel = std::make_unique<DimensionLevel>();
    netherLevel->stem.id = "minecraft:the_nether";
    netherLevel->stem.type = netherDimensionType();
    netherLevel->world = std::make_unique<World>(netherDimensionType(), 100000,
                                                 "minecraft:the_nether");
    netherLevel->world->setGameTime(20);
    netherLevel->world->registerFunction("test:cross_dim", {});

    World *owWorld = owLevel->world.get();
    World *netherWorld = netherLevel->world.get();
    worldSet.levels().push_back(std::move(owLevel));
    worldSet.levels().push_back(std::move(netherLevel));
    worldSet.bindScheduledFunctions();

    Context ctx;
    ctx.world = owWorld;
    ctx.worlds = &worldSet;
    ctx.dispatcher = &dispatcher;

    Source netherSrc = opSource(*netherWorld);
    Source owSrc = opSource(*owWorld);

    require(runCmd(dispatcher, netherSrc, ctx,
                   "schedule function test:cross_dim 5t") == 25,
            "S4C-P0-2: /schedule function from Nether targets shared queue");
    require(worldSet.scheduledFunctions().events.size() == 1,
            "S4C-P0-2: shared ServerWorldSet queue holds Nether-scheduled event");
    require(runCmd(dispatcher, owSrc, ctx,
                   "schedule clear test:cross_dim") == 1,
            "S4C-P0-2: /schedule clear from Overworld removes Nether-scheduled event");
    require(worldSet.scheduledFunctions().events.empty(),
            "S4C-P0-2: shared ServerWorldSet queue is empty after clear");
  }
}

#if TUFF_HAVE_PROTOCOL
void testProtocolCommandTreeEncoding() {
  Dispatcher dispatcher;
  registerVanillaCommands(dispatcher);
  const net::Bytes encoded = net::encodeCommandTree(dispatcher.root());
  require(!encoded.empty(), "command tree encodes cleanly to protocol 775");

  std::set<std::string> topLevel;
  for (const auto &child : dispatcher.root().children) {
    if (child && child->kind == tuff::command::Node::Kind::Literal)
      topLevel.insert(child->name);
  }
  for (const char *expected :
       {"worldborder", "locate", "place", "reload", "datapack", "trigger"}) {
    require(topLevel.contains(expected),
            "command tree contains newly registered command");
  }
}
#endif

} // namespace

int main(int argc, char **argv) {
  try {
    const std::filesystem::path worldgenDir =
        argc > 1 ? std::filesystem::path(argv[1])
                 : std::filesystem::path("assets/worldgen26_1");
    const std::filesystem::path scratch =
        argc > 2 ? std::filesystem::path(argv[2])
                 : std::filesystem::temp_directory_path() /
                       "tuff-world-datapack-commands-scratch";

    testWorldBorderAndCommand(scratch);
    testLocateAndPlaceCommands(worldgenDir);
    testReloadDataPackAndTrigger();
    testScheduleCommandMultiDimensionAndDedup();
#if TUFF_HAVE_PROTOCOL
    testProtocolCommandTreeEncoding();
#endif
    std::cout << "world and datapack commands tests passed\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << "world_and_datapack_commands test failed: " << e.what()
              << '\n';
    return 1;
  }
}
