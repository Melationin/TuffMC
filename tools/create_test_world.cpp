#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/chunk/region.hpp"
#include "tuff/world/chunk/storage.hpp"
#include "tuff/world/chunk/terrain_codec.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/potion.hpp"
#include "tuff/world/level/server_worlds.hpp"
#include "tuff/world/levelgen/proto_chunk.hpp"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

using namespace tuff;

constexpr std::int64_t kWorldSeed = 261261;
constexpr int kMinChunk = -3;
constexpr int kMaxChunk = 3;
constexpr int kMinBlockX = kMinChunk * 16;     // -48
constexpr int kMaxBlockX = kMaxChunk * 16 + 15; // 63
constexpr int kMinBlockZ = kMinChunk * 16;     // -48
constexpr int kMaxBlockZ = kMaxChunk * 16 + 15; // 63

struct BuildStats {
  std::size_t blocksPlaced = 0;
  std::size_t chestsCreated = 0;
  std::size_t dispensersCreated = 0;
  std::size_t blockEntitiesPopulated = 0;
  std::size_t entitiesSpawned = 0;
  std::map<std::string, std::size_t> skippedUnsupportedBlocks;
  std::vector<std::string> notes;
};

constexpr std::string_view kWorldOwnershipMarker = ".tuff_test_world";

bool isSafeOutputPath(const std::filesystem::path &path) {
  if (path.empty())
    return false;
  const std::filesystem::path norm = path.lexically_normal();
  const std::string s = norm.generic_string();
  if (s.empty() || s == "/" || s == "." || s == "..")
    return false;
  if (norm == norm.root_path())
    return false;
  for (const auto &part : norm) {
    if (part == "..")
      return false;
  }
  std::error_code ec;
  const std::filesystem::path abs = std::filesystem::weakly_canonical(norm, ec);
  if (!ec && (abs.empty() || abs == abs.root_path()))
    return false;
  return true;
}

void writeOwnershipMarker(const std::filesystem::path &outputDir) {
  const std::filesystem::path markerPath = outputDir / kWorldOwnershipMarker;
  std::ofstream out(markerPath, std::ios::binary | std::ios::trunc);
  if (!out) {
    throw std::runtime_error("failed to write test world ownership marker: " +
                             markerPath.string());
  }
  out << "created_by=tuff_create_test_world\nseed=" << kWorldSeed << '\n';
  out.flush();
  if (!out) {
    throw std::runtime_error("failed to flush test world ownership marker: " +
                             markerPath.string());
  }
}

void preseedEmptyChunks(const std::filesystem::path &regionDir) {
  for (int cx = kMinChunk; cx <= kMaxChunk; ++cx) {
    for (int cz = kMinChunk; cz <= kMaxChunk; ++cz) {
      worldgen::ProtoChunk proto(ChunkTicketPos{cx, cz}, -64, 384,
                                 "minecraft:plains");
      proto.setPersistedStatus(worldgen::ChunkStatusId::Full);
      const nbt::RootTag root = worldgen::encodeProtoChunkToNbt(proto, 0);
      const std::vector<std::uint8_t> bytes = terrain::encodeChunkNbt(root);
      const region::WriteResult wr =
          region::writeChunkNbt(regionDir, cx, cz, bytes, 0);
      if (!wr.wrote) {
        throw std::runtime_error("failed to preseed chunk (" +
                                 std::to_string(cx) + ", " +
                                 std::to_string(cz) + ")");
      }
    }
  }
}

void placeRawSupported(World &world, Pos pos, const BlockState &state,
                       BuildStats &stats) {
  if (!state.block().supported()) {
    ++stats.skippedUnsupportedBlocks[state.name()];
    return;
  }
  world.rawSetBlock(pos, state);
  ++stats.blocksPlaced;
}

void placeSetSupported(World &world, Pos pos, const BlockState &state,
                       BuildStats &stats) {
  if (!state.block().supported()) {
    ++stats.skippedUnsupportedBlocks[state.name()];
    return;
  }
  world.setBlock(pos, state, 3);
  ++stats.blocksPlaced;
}

void placeWithFallback(World &world, Pos pos, const Block &preferred,
                       const Block &fallback, BuildStats &stats,
                       bool useSetBlock = false) {
  if (preferred.supported()) {
    if (useSetBlock)
      placeSetSupported(world, pos, preferred.defaultState(), stats);
    else
      placeRawSupported(world, pos, preferred.defaultState(), stats);
    return;
  }
  ++stats.skippedUnsupportedBlocks[preferred.name()];
  if (useSetBlock)
    placeSetSupported(world, pos, fallback.defaultState(), stats);
  else
    placeRawSupported(world, pos, fallback.defaultState(), stats);
}

ItemStack makeItem(std::string_view id, int count = 1) {
  const std::string fullId =
      id.find(':') == std::string_view::npos
          ? std::string("minecraft:") + std::string(id)
          : std::string(id);
  const Item *item = itemByName(fullId);
  if (!item) {
    throw std::runtime_error("unknown item id: " + fullId);
  }
  return itemStack(*item, count);
}

std::shared_ptr<ChestBlockEntity>
placeSingleChest(World &world, Pos pos, std::string_view facing,
                 const std::vector<ItemStack> &contents, BuildStats &stats) {
  const BlockState state = Blocks::CHEST.defaultState()
                               .with("facing", facing)
                               .with("type", "single")
                               .with("waterlogged", "false");
  placeSetSupported(world, pos, state, stats);
  ensureContainerBlockEntity(world, pos, state);
  auto chest = chestEntityAt(world, pos);
  if (!chest) {
    throw std::runtime_error("failed to create ChestBlockEntity at (" +
                             std::to_string(pos.x) + ", " +
                             std::to_string(pos.y) + ", " +
                             std::to_string(pos.z) + ")");
  }
  if (contents.size() > static_cast<std::size_t>(chest->containerSize())) {
    throw std::runtime_error("too many items (" +
                             std::to_string(contents.size()) +
                             ") for single chest at x=" + std::to_string(pos.x));
  }
  for (std::size_t i = 0; i < contents.size(); ++i) {
    chest->setItem(static_cast<int>(i), contents[i]);
  }
  chest->setChanged(world);
  ++stats.chestsCreated;
  ++stats.blockEntitiesPopulated;
  return chest;
}

void placeButtonDispenser(World &world, Pos pos, std::string_view facing,
                          const std::vector<ItemStack> &contents,
                          BuildStats &stats) {
  const BlockState dispenserState = Blocks::DISPENSER.defaultState()
                                        .with("facing", facing)
                                        .with("triggered", "false");
  placeSetSupported(world, pos, dispenserState, stats);
  ensureContainerBlockEntity(world, pos, dispenserState);
  auto dispenser = dispenserEntityAt(world, pos);
  if (!dispenser) {
    throw std::runtime_error("failed to create DispenserBlockEntity");
  }
  for (std::size_t i = 0;
       i < contents.size() && i < static_cast<std::size_t>(dispenser->containerSize());
       ++i) {
    dispenser->setItem(static_cast<int>(i), contents[i]);
  }
  dispenser->setChanged(world);

  const BlockState buttonState = Blocks::STONE_BUTTON.defaultState()
                                     .with("face", "floor")
                                     .with("facing", facing)
                                     .with("powered", "false");
  placeSetSupported(world, pos.relative(Direction::Up), buttonState, stats);
  ++stats.dispensersCreated;
  ++stats.blockEntitiesPopulated;
}

template <class MobT>
std::shared_ptr<MobT> spawnPersistentMob(World &world, Vec3 pos,
                                         std::string_view typeId,
                                         BuildStats &stats,
                                         bool forceAdult = true) {
  auto mob = std::make_shared<MobT>(typeId);
  mob->setPos(pos);
  mob->oldPosition = pos;
  mob->finalizeSpawn(world, SpawnGroupData{}, EntitySpawnReason::Structure);
  if constexpr (std::is_base_of_v<AgeableMob, MobT>) {
    if (forceAdult)
      mob->setAge(0);
  }
  mob->setPersistenceRequired();
  world.addEntity(mob);
  ++stats.entitiesSpawned;
  return mob;
}

void buildBaseTerrain(World &world, BuildStats &stats) {
  const BlockState bedrock = Blocks::BEDROCK.defaultState();
  const BlockState stone = Blocks::STONE.defaultState();
  const BlockState dirt = Blocks::DIRT.defaultState();
  const BlockState grass = Blocks::GRASS_BLOCK.defaultState();
  const BlockState smoothStone = Blocks::SMOOTH_STONE.defaultState();
  const BlockState polishedAndesite = Blocks::POLISHED_ANDESITE.defaultState();
  const BlockState seaLantern = Blocks::SEA_LANTERN.defaultState();

  for (int x = kMinBlockX; x <= kMaxBlockX; ++x) {
    for (int z = kMinBlockZ; z <= kMaxBlockZ; ++z) {
      placeRawSupported(world, {x, -64, z}, bedrock, stats);
      for (int y = -63; y <= 60; ++y)
        placeRawSupported(world, {x, y, z}, stone, stats);
      for (int y = 61; y <= 64; ++y)
        placeRawSupported(world, {x, y, z}, dirt, stats);

      const bool inHub = (x >= -6 && x <= 22 && z >= -4 && z <= 20);
      if (!inHub) {
        placeRawSupported(world, {x, 65, z}, grass, stats);
      } else if (x == -6 || x == 22 || z == -4 || z == 20) {
        placeRawSupported(world, {x, 65, z}, polishedAndesite, stats);
      } else if (x % 4 == 0 && z % 4 == 0) {
        placeRawSupported(world, {x, 65, z}, seaLantern, stats);
      } else {
        placeRawSupported(world, {x, 65, z}, smoothStone, stats);
      }
    }
  }
}

void buildSupplyChests(World &world, BuildStats &stats) {
  // Chest 1 (x = 2): Overworld Passive, Pets & Aquatic Spawn Eggs (26)
  {
    std::vector<ItemStack> items;
    for (std::string_view id : {
             "pig_spawn_egg",          "cow_spawn_egg",
             "sheep_spawn_egg",        "chicken_spawn_egg",
             "wolf_spawn_egg",         "cat_spawn_egg",
             "ocelot_spawn_egg",       "rabbit_spawn_egg",
             "mooshroom_spawn_egg",    "horse_spawn_egg",
             "fox_spawn_egg",          "frog_spawn_egg",
             "axolotl_spawn_egg",      "turtle_spawn_egg",
             "villager_spawn_egg",     "wandering_trader_spawn_egg",
             "iron_golem_spawn_egg",   "snow_golem_spawn_egg",
             "bat_spawn_egg",          "squid_spawn_egg",
             "glow_squid_spawn_egg",   "cod_spawn_egg",
             "salmon_spawn_egg",       "tropical_fish_spawn_egg",
             "pufferfish_spawn_egg",   "guardian_spawn_egg",
         }) {
      items.push_back(makeItem(id, 64));
    }
    placeSingleChest(world, {2, 66, 2}, "south", items, stats);
  }

  // Chest 2 (x = 4): Hostile, Nether & End Spawn Eggs (26)
  {
    std::vector<ItemStack> items;
    for (std::string_view id : {
             "zombie_spawn_egg",          "zombie_villager_spawn_egg",
             "husk_spawn_egg",            "drowned_spawn_egg",
             "skeleton_spawn_egg",        "stray_spawn_egg",
             "bogged_spawn_egg",          "parched_spawn_egg",
             "spider_spawn_egg",          "cave_spider_spawn_egg",
             "creeper_spawn_egg",         "witch_spawn_egg",
             "slime_spawn_egg",           "phantom_spawn_egg",
             "piglin_spawn_egg",          "piglin_brute_spawn_egg",
             "zombified_piglin_spawn_egg","blaze_spawn_egg",
             "ghast_spawn_egg",           "wither_skeleton_spawn_egg",
             "hoglin_spawn_egg",          "strider_spawn_egg",
             "magma_cube_spawn_egg",      "enderman_spawn_egg",
             "shulker_spawn_egg",         "endermite_spawn_egg",
         }) {
      items.push_back(makeItem(id, 64));
    }
    placeSingleChest(world, {4, 66, 2}, "south", items, stats);
  }

  // Chest 3 (x = 6): Buckets, Mob Buckets, Vehicles & Fluid Tools (25)
  {
    std::vector<ItemStack> items{
        makeItem("bucket", 16),
        makeItem("water_bucket", 1),
        makeItem("lava_bucket", 1),
        makeItem("powder_snow_bucket", 1),
        makeItem("milk_bucket", 1),
        makeItem("cod_bucket", 1),
        makeItem("salmon_bucket", 1),
        makeItem("tropical_fish_bucket", 1),
        makeItem("pufferfish_bucket", 1),
        makeItem("axolotl_bucket", 1),
        makeItem("glass_bottle", 64),
        makeItem("honey_bottle", 16),
        makeItem("bowl", 64),
        makeItem("sponge", 64),
        makeItem("oak_boat", 1),
        makeItem("oak_chest_boat", 1),
        makeItem("bamboo_raft", 1),
        makeItem("minecart", 1),
        makeItem("chest_minecart", 1),
        makeItem("hopper_minecart", 1),
        makeItem("tnt_minecart", 1),
        makeItem("rail", 64),
        makeItem("powered_rail", 64),
        makeItem("lily_pad", 64),
        makeItem("frogspawn", 64),
    };
    placeSingleChest(world, {6, 66, 2}, "south", items, stats);
  }

  // Chest 4 (x = 8): Potions & Splash Potions (13 + 14 = 27)
  {
    std::vector<ItemStack> items;
    for (std::string_view p : {
             "water", "healing", "strong_healing", "regeneration", "swiftness",
             "fire_resistance", "strength", "night_vision", "invisibility",
             "water_breathing", "slow_falling", "leaping", "turtle_master",
         }) {
      items.push_back(makePotionStack("minecraft:potion", p, 1));
    }
    for (std::string_view p : {
             "water", "healing", "harming", "weakness", "poison", "slowness",
             "swiftness", "fire_resistance", "strength", "regeneration",
             "wind_charged", "oozing", "weaving", "infested",
         }) {
      items.push_back(makePotionStack("minecraft:splash_potion", p, 1));
    }
    placeSingleChest(world, {8, 66, 2}, "south", items, stats);
  }

  // Chest 5 (x = 10): Weapons, Ranged, Armor & Totems (27)
  {
    std::vector<ItemStack> items{
        makeItem("bow", 1),
        makeItem("crossbow", 1),
        makeItem("trident", 1),
        makeItem("arrow", 64),
        makeItem("spectral_arrow", 64),
        makeItem("diamond_sword", 1),
        makeItem("iron_axe", 1),
        makeItem("iron_shovel", 1),
        makeItem("iron_hoe", 1),
        makeItem("shears", 1),
        makeItem("flint_and_steel", 1),
        makeItem("fire_charge", 64),
        makeItem("snowball", 16),
        makeItem("egg", 16),
        makeItem("ender_pearl", 16),
        makeItem("experience_bottle", 64),
        makeItem("wind_charge", 64),
        makeItem("golden_helmet", 1),
        makeItem("golden_chestplate", 1),
        makeItem("golden_leggings", 1),
        makeItem("golden_boots", 1),
        makeItem("iron_helmet", 1),
        makeItem("diamond_chestplate", 1),
        makeItem("netherite_boots", 1),
        makeItem("turtle_helmet", 1),
        makeItem("carved_pumpkin", 64),
        makeItem("totem_of_undying", 1),
    };
    placeSingleChest(world, {10, 66, 2}, "south", items, stats);
  }

  // Chest 6 (x = 12): Dyes, Named Name Tags, Trading, Taming & Deco (27)
  // Note: 28 items were listed for Chest 6; end_crystal (x64) is placed in Chest 7 slot 19.
  {
    std::vector<ItemStack> items;
    items.push_back(withItemCustomName(makeItem("name_tag", 1), "Dinnerbone"));
    items.push_back(withItemCustomName(makeItem("name_tag", 1), "Champion"));
    items.push_back(withItemCustomName(makeItem("name_tag", 1), "Buddy"));
    for (std::string_view id : {
             "white_dye",   "red_dye",     "blue_dye",   "yellow_dye",
             "lime_dye",    "pink_dye",    "purple_dye", "cyan_dye",
             "black_dye",   "gold_ingot",  "emerald",    "wheat",
             "carrot",      "wheat_seeds", "bone",       "cod",
             "salmon",      "beef",        "iron_ingot", "honeycomb",
             "bone_meal",
         }) {
      items.push_back(makeItem(id, 64));
    }
    items.push_back(makeItem("armor_stand", 16));
    items.push_back(makeItem("item_frame", 64));
    items.push_back(makeItem("glow_item_frame", 64));
    placeSingleChest(world, {12, 66, 2}, "south", items, stats);
  }

  // Chest 7 (x = 14): Special Foods & Block Interaction Materials (20)
  {
    std::vector<ItemStack> items{
        makeItem("golden_apple", 64),
        makeItem("enchanted_golden_apple", 16),
        makeItem("chorus_fruit", 64),
        makeItem("bread", 64),
        makeItem("cooked_beef", 64),
        makeItem("rotten_flesh", 64),
        makeItem("spider_eye", 64),
        makeItem("pufferfish", 64),
        makeItem("poisonous_potato", 64),
        makeItem("chicken", 64),
        makeItem("mushroom_stew", 1),
        makeItem("pumpkin", 64),
        makeItem("snow_block", 64),
        makeItem("iron_block", 64),
        makeItem("copper_block", 64),
        makeItem("oak_log", 64),
        makeItem("campfire", 16),
        makeItem("tnt", 64),
        makeItem("obsidian", 64),
        makeItem("end_crystal", 64),
    };
    placeSingleChest(world, {14, 66, 2}, "south", items, stats);
    stats.notes.push_back(
        "Chest 6 listed 28 items for 27 slots; moved end_crystal (x64) to Chest 7 slot 19 (next to obsidian).");
  }
}

void buildZoneADispensers(World &world, BuildStats &stats) {
  // x = 1: pig_spawn_egg + villager_spawn_egg
  placeButtonDispenser(
      world, {1, 66, 14}, "north",
      {makeItem("pig_spawn_egg", 32), makeItem("villager_spawn_egg", 32)},
      stats);

  // x = 3: fire_charge
  placeButtonDispenser(world, {3, 66, 14}, "north",
                       {makeItem("fire_charge", 64)}, stats);

  // x = 5: splash_potion (healing & weakness)
  placeButtonDispenser(
      world, {5, 66, 14}, "north",
      {makePotionStack("minecraft:splash_potion", "healing", 1),
       makePotionStack("minecraft:splash_potion", "weakness", 1)},
      stats);

  // x = 7: cod_bucket + water_bucket with recessed 1-block catch pool at (7, 65, 13)
  placeRawSupported(world, {7, 64, 13}, Blocks::SMOOTH_STONE.defaultState(),
                    stats);
  placeRawSupported(world, {7, 65, 13}, Blocks::AIR.defaultState(), stats);
  placeButtonDispenser(
      world, {7, 66, 14}, "north",
      {makeItem("cod_bucket", 1), makeItem("water_bucket", 1)}, stats);

  // x = 9: shears + fenced Sheep at (9.5, 66.0, 13.5) right in front of dispenser
  const BlockState fence = Blocks::OAK_FENCE.defaultState();
  for (const Pos p : {Pos{8, 66, 13}, Pos{10, 66, 13}, Pos{8, 66, 12},
                      Pos{9, 66, 12}, Pos{10, 66, 12}}) {
    placeSetSupported(world, p, fence, stats);
  }
  auto sheep =
      spawnPersistentMob<Sheep>(world, {9.5, 66.0, 13.5}, "minecraft:sheep",
                                stats);
  sheep->setColor(0);
  placeButtonDispenser(world, {9, 66, 14}, "north", {makeItem("shears", 1)},
                       stats);

  // x = 11: armor dispenser (golden_helmet, iron_chestplate, diamond_boots)
  // Note: ArmorStand blocks WorldChunkManager persistence (canSerialize() == false),
  // so place a polished_andesite pad at (11, 65, 13) instead of pre-spawning ArmorStand.
  placeRawSupported(world, {11, 65, 13},
                    Blocks::POLISHED_ANDESITE.defaultState(), stats);
  placeButtonDispenser(
      world, {11, 66, 14}, "north",
      {makeItem("golden_helmet", 1), makeItem("iron_chestplate", 1),
       makeItem("diamond_boots", 1)},
      stats);
  stats.notes.push_back(
      "Zone A x=11: ArmorStand entity omitted because ArmorStand::canSerialize() is false and blocks WorldChunkManager persistence (armor_stand x16 is in Chest 6).");

  // x = 13: carved_pumpkin dispenser + Snow Golem base (SNOW_BLOCK guarded by supported())
  placeWithFallback(world, {13, 64, 13}, Blocks::SNOW_BLOCK, Blocks::WHITE_WOOL,
                    stats);
  placeWithFallback(world, {13, 65, 13}, Blocks::SNOW_BLOCK, Blocks::WHITE_WOOL,
                    stats);
  placeButtonDispenser(world, {13, 66, 14}, "north",
                       {makeItem("carved_pumpkin", 16)}, stats);
  if (!Blocks::SNOW_BLOCK.supported()) {
    stats.notes.push_back(
        "Zone A x=13: Blocks::SNOW_BLOCK.supported() is false; used WHITE_WOOL at (13,64..65,13).");
  }

  // x = 15: glass_bottle facing WATER source at (15, 66, 13) enclosed by glass
  const BlockState glass = Blocks::GLASS.defaultState();
  for (const Pos p :
       {Pos{14, 66, 13}, Pos{16, 66, 13}, Pos{15, 66, 12}}) {
    placeRawSupported(world, p, glass, stats);
  }
  placeRawSupported(world, {15, 66, 13}, Blocks::WATER.defaultState(), stats);
  placeButtonDispenser(world, {15, 66, 14}, "north",
                       {makeItem("glass_bottle", 64)}, stats);
}

void buildZoneBVillage(World &world, BuildStats &stats) {
  // Fenced yard: x in [24..40], z in [-6..8]
  const BlockState fence = Blocks::OAK_FENCE.defaultState();
  const BlockState smoothStone = Blocks::SMOOTH_STONE.defaultState();
  const BlockState seaLantern = Blocks::SEA_LANTERN.defaultState();
  const BlockState planks = Blocks::OAK_PLANKS.defaultState();
  const BlockState carpet = Blocks::RED_CARPET.defaultState();

  for (int x = 25; x <= 39; ++x) {
    for (int z = -5; z <= 7; ++z) {
      if (z == 1 || x == 32) {
        placeRawSupported(world, {x, 65, z}, smoothStone, stats);
      }
    }
  }
  // Lighting along the village yard
  for (const Pos p : {Pos{27, 65, 1}, Pos{32, 65, 1}, Pos{37, 65, 1},
                      Pos{32, 65, -3}, Pos{32, 65, 5}}) {
    placeRawSupported(world, p, seaLantern, stats);
  }

  for (int x = 24; x <= 40; ++x) {
    placeSetSupported(world, {x, 66, -6}, fence, stats);
    placeSetSupported(world, {x, 66, 8}, fence, stats);
  }
  for (int z = -5; z <= 7; ++z) {
    if (z == 1) {
      placeSetSupported(
          world, {24, 66, z},
          Blocks::OAK_FENCE_GATE.defaultState().with("facing", "east"), stats);
    } else {
      placeSetSupported(world, {24, 66, z}, fence, stats);
    }
    placeSetSupported(world, {40, 66, z}, fence, stats);
  }

  // Supported workstations: COMPOSTER + BARREL (lectern/smithing_table/fletching_table/bell are unsupported)
  placeSetSupported(world, {27, 66, -3}, Blocks::COMPOSTER.defaultState(),
                    stats);
  placeSetSupported(world, {29, 66, -3}, Blocks::COMPOSTER.defaultState(),
                    stats);
  placeSetSupported(
      world, {31, 66, -3},
      Blocks::BARREL.defaultState().with("facing", "up").with("open", "false"),
      stats);
  ensureContainerBlockEntity(
      world, {31, 66, -3},
      Blocks::BARREL.defaultState().with("facing", "up").with("open", "false"));
  placeSetSupported(
      world, {33, 66, -3},
      Blocks::BARREL.defaultState().with("facing", "up").with("open", "false"),
      stats);
  ensureContainerBlockEntity(
      world, {33, 66, -3},
      Blocks::BARREL.defaultState().with("facing", "up").with("open", "false"));

  // Check unsupported workstations/beds/crops cleanly
  for (const Block *b :
       {&Blocks::LECTERN, &Blocks::SMITHING_TABLE, &Blocks::FLETCHING_TABLE,
        &Blocks::BELL, &Blocks::FARMLAND, &Blocks::WHEAT, &Blocks::WHITE_BED}) {
    if (!b->supported())
      ++stats.skippedUnsupportedBlocks[b->name()];
  }
  stats.notes.push_back(
      "Zone B: lectern, smithing_table, fletching_table, bell, farmland, wheat, white_bed have Block::supported()==false; placed supported workstations (composter x2, barrel x2), water garden, and plank+carpet lounge pads.");

  // Irrigated garden feature (5x5 water center at (29, 65, 5) with smooth stone curb)
  placeRawSupported(world, {29, 64, 5}, Blocks::DIRT.defaultState(), stats);
  placeRawSupported(world, {29, 65, 5}, Blocks::WATER.defaultState(), stats);

  // 4 resting pads (or white beds if ever supported)
  for (int i = 0; i < 4; ++i) {
    const int bx = 34 + i;
    if (Blocks::WHITE_BED.supported()) {
      placeRawSupported(world, {bx, 66, 5},
                        Blocks::WHITE_BED.defaultState()
                            .with("facing", "south")
                            .with("part", "foot"),
                        stats);
      placeRawSupported(world, {bx, 66, 6},
                        Blocks::WHITE_BED.defaultState()
                            .with("facing", "south")
                            .with("part", "head"),
                        stats);
    } else {
      placeRawSupported(world, {bx, 66, 5}, planks, stats);
      placeRawSupported(world, {bx, 66, 6}, carpet, stats);
    }
  }

  // 4 persistent Villagers
  const std::array<VillagerProfessionId, 4> profs{
      VillagerProfessionId::Farmer,
      VillagerProfessionId::Fisherman,
      VillagerProfessionId::Farmer,
      VillagerProfessionId::Fisherman,
  };
  for (int i = 0; i < 4; ++i) {
    auto v = spawnPersistentMob<Villager>(
        world, {27.5 + i * 3.0, 66.0, 2.5}, "minecraft:villager", stats);
    v->setVillagerType(VillagerTypeId::Plains);
    v->setProfession(profs[static_cast<std::size_t>(i)]);
    v->setVillagerLevel(1);
  }

  // Adjacent roofed glass curing booth: x in [36..41], z in [10..15]
  const BlockState glass = Blocks::GLASS.defaultState();
  for (int x = 36; x <= 41; ++x) {
    for (int z = 10; z <= 15; ++z) {
      placeRawSupported(world, {x, 65, z}, smoothStone, stats);
      placeRawSupported(world, {x, 69, z}, smoothStone, stats); // opaque sun roof
      const bool border = (x == 36 || x == 41 || z == 10 || z == 15);
      if (border) {
        for (int y = 66; y <= 68; ++y) {
          if (x == 36 && z == 12 && y == 66) {
            placeSetSupported(
                world, {x, y, z},
                Blocks::OAK_FENCE_GATE.defaultState().with("facing", "west"),
                stats);
          } else {
            placeRawSupported(world, {x, y, z}, glass, stats);
          }
        }
      }
    }
  }
  placeRawSupported(world, {38, 65, 12}, seaLantern, stats);
  spawnPersistentMob<ZombieVillager>(world, {38.5, 66.0, 12.5},
                                     "minecraft:zombie_villager", stats);

  // Supply chest outside curing booth holding splash_potion(weakness) & golden_apple
  placeSingleChest(
      world, {35, 66, 12}, "west",
      {makePotionStack("minecraft:splash_potion", "weakness", 1),
       makePotionStack("minecraft:splash_potion", "weakness", 1),
       makeItem("golden_apple", 16)},
      stats);
}

void buildZoneCNether(World &world, BuildStats &stats) {
  // Piglin Bartering Booth: x in [-24..-10], z in [-6..6], y in [65..70]
  const BlockState blackstone = Blocks::BLACKSTONE.defaultState();
  const BlockState bricks = Blocks::POLISHED_BLACKSTONE_BRICKS.defaultState();
  const BlockState netherBricks = Blocks::NETHER_BRICKS.defaultState();
  const BlockState glowstone = Blocks::GLOWSTONE.defaultState();
  const BlockState glass = Blocks::GLASS.defaultState();

  for (int x = -24; x <= -10; ++x) {
    for (int z = -6; z <= 6; ++z) {
      placeRawSupported(world, {x, 65, z}, blackstone, stats);
      const bool isRoofLight = ((x == -20 || x == -14) && (z == -2 || z == 2));
      placeRawSupported(world, {x, 70, z},
                        isRoofLight ? glowstone : netherBricks, stats);

      const bool border = (x == -24 || x == -10 || z == -6 || z == 6);
      if (border) {
        for (int y = 66; y <= 69; ++y) {
          const bool frontGlass = (x == -10 && z >= -4 && z <= 4 && y <= 68);
          if (frontGlass) {
            placeRawSupported(world, {x, y, z}, glass, stats);
          } else if (x == -10 && z == 0 && y == 66) {
            placeRawSupported(world, {x, y, z}, glass, stats);
          } else {
            placeRawSupported(world, {x, y, z}, bricks, stats);
          }
        }
      }
    }
  }

  // Gold centerpiece (GOLD_BLOCK unsupported -> fallback RAW_GOLD_BLOCK)
  placeWithFallback(world, {-17, 66, 0}, Blocks::GOLD_BLOCK,
                    Blocks::RAW_GOLD_BLOCK, stats);
  if (!Blocks::GOLD_BLOCK.supported()) {
    stats.notes.push_back(
        "Zone C: Blocks::GOLD_BLOCK.supported() is false; used RAW_GOLD_BLOCK at (-17,66,0).");
  }

  // Soul torch outside pen (SOUL_TORCH unsupported -> fallback SHROOMLIGHT)
  placeWithFallback(world, {-9, 66, -3}, Blocks::SOUL_TORCH,
                    Blocks::SHROOMLIGHT, stats);
  if (!Blocks::SOUL_TORCH.supported()) {
    stats.notes.push_back(
        "Zone C: Blocks::SOUL_TORCH.supported() is false; used SHROOMLIGHT at (-9,66,-3).");
  }

  // Supply chest outside viewing glass
  placeSingleChest(
      world, {-9, 66, 0}, "east",
      {makeItem("gold_ingot", 64), makeItem("golden_helmet", 1),
       makeItem("golden_boots", 1)},
      stats);

  // 2 persistent Piglins immune to zombification
  for (int i = 0; i < 2; ++i) {
    auto p = spawnPersistentMob<Piglin>(
        world, {-16.5, 66.0, -2.5 + i * 5.0}, "minecraft:piglin", stats);
    p->setImmuneToZombification(true);
    p->setItemSlot(EquipmentSlot::MainHand, makeItem("golden_sword", 1));
  }

  // Adjacent 4x4 Lava Pool: x in [-20..-17], z in [9..12], y = 65
  for (int x = -21; x <= -16; ++x) {
    for (int z = 8; z <= 13; ++z) {
      const bool inner = (x >= -20 && x <= -17 && z >= 9 && z <= 12);
      if (inner) {
        placeRawSupported(world, {x, 64, z}, netherBricks, stats);
        placeRawSupported(world, {x, 65, z}, Blocks::LAVA.defaultState(), stats);
      } else {
        placeRawSupported(world, {x, 65, z}, netherBricks, stats);
        placeSetSupported(world, {x, 66, z}, Blocks::OAK_FENCE.defaultState(),
                          stats);
      }
    }
  }
  spawnPersistentMob<Strider>(world, {-18.5, 66.0, 10.5}, "minecraft:strider",
                              stats);
}

void buildZoneDAquariumPensAndBench(World &world, BuildStats &stats) {
  // Glass Aquarium: x in [-4..6], z in [-24..-14], y in [66..70]
  const BlockState glass = Blocks::GLASS.defaultState();
  const BlockState water = Blocks::WATER.defaultState();
  const BlockState seaLantern = Blocks::SEA_LANTERN.defaultState();
  const BlockState smoothStone = Blocks::SMOOTH_STONE.defaultState();

  for (int x = -4; x <= 6; ++x) {
    for (int z = -24; z <= -14; ++z) {
      const bool border = (x == -4 || x == 6 || z == -24 || z == -14);
      const bool floorLight = (!border && ((x + z) % 3 == 0));
      placeRawSupported(world, {x, 65, z},
                        floorLight ? seaLantern : smoothStone, stats);
      for (int y = 66; y <= 70; ++y) {
        if (border) {
          placeRawSupported(world, {x, y, z}, glass, stats);
        } else if (y <= 69) {
          placeRawSupported(world, {x, y, z}, water, stats);
        }
      }
    }
  }

  for (int i = 0; i < 3; ++i) {
    spawnPersistentMob<Cod>(world, {-1.5 + i * 2.0, 67.5, -20.5},
                            "minecraft:cod", stats);
  }
  for (int i = 0; i < 2; ++i) {
    spawnPersistentMob<Salmon>(world, {-0.5 + i * 3.0, 68.0, -18.5},
                               "minecraft:salmon", stats);
    spawnPersistentMob<TropicalFish>(world, {0.0 + i * 2.5, 67.0, -16.5},
                                     "minecraft:tropical_fish", stats);
  }
  spawnPersistentMob<Pufferfish>(world, {3.5, 67.5, -21.5},
                                 "minecraft:pufferfish", stats);
  spawnPersistentMob<Squid>(world, {1.5, 68.0, -19.5}, "minecraft:squid",
                            stats);
  spawnPersistentMob<GlowSquid>(world, {3.5, 67.5, -17.5},
                                "minecraft:glow_squid", stats);

  // Livestock & Pet Pens: x in [9..22], z in [-24..-10]
  const auto buildFencePen = [&](int x0, int x1, int z0, int z1, Pos gatePos,
                                 std::string_view gateFacing) {
    const BlockState fence = Blocks::OAK_FENCE.defaultState();
    for (int x = x0; x <= x1; ++x) {
      for (int z = z0; z <= z1; ++z) {
        if (x != x0 && x != x1 && z != z0 && z != z1)
          continue;
        const Pos p{x, 66, z};
        if (p == gatePos) {
          placeSetSupported(
              world, p,
              Blocks::OAK_FENCE_GATE.defaultState().with("facing", gateFacing),
              stats);
        } else {
          placeSetSupported(world, p, fence, stats);
        }
      }
    }
  };

  // Sheep pen: x in [9..14], z in [-24..-18]
  buildFencePen(9, 14, -24, -18, {11, 66, -18}, "south");
  {
    auto s1 = spawnPersistentMob<Sheep>(world, {10.5, 66.0, -21.5},
                                        "minecraft:sheep", stats);
    s1->setColor(0); // white
    auto s2 = spawnPersistentMob<Sheep>(world, {11.5, 66.0, -21.5},
                                        "minecraft:sheep", stats);
    s2->setColor(14); // red
    auto s3 = spawnPersistentMob<Sheep>(world, {12.5, 66.0, -21.5},
                                        "minecraft:sheep", stats);
    s3->setColor(9); // cyan
  }

  // Cow & Mooshroom pen: x in [16..22], z in [-24..-18]
  buildFencePen(16, 22, -24, -18, {19, 66, -18}, "south");
  spawnPersistentMob<Cow>(world, {18.0, 66.0, -21.0}, "minecraft:cow", stats);
  spawnPersistentMob<Cow>(world, {20.0, 66.0, -21.0}, "minecraft:mooshroom",
                          stats);

  // Pet pen: x in [15..22], z in [-16..-10]
  buildFencePen(15, 22, -16, -10, {18, 66, -10}, "south");
  spawnPersistentMob<Wolf>(world, {17.0, 66.0, -13.0}, "minecraft:wolf", stats);
  spawnPersistentMob<Cat>(world, {20.0, 66.0, -13.0}, "minecraft:cat", stats);

  // Tool & Golem Construction Bench: z = -7, y = 66
  placeRawSupported(world, {-4, 66, -7}, Blocks::OAK_LOG.defaultState(), stats);
  placeRawSupported(world, {-2, 66, -7}, Blocks::COPPER_BLOCK.defaultState(),
                    stats);
  placeRawSupported(world, {0, 66, -7}, Blocks::EXPOSED_COPPER.defaultState(),
                    stats);
  placeRawSupported(world, {2, 66, -7}, Blocks::WEATHERED_COPPER.defaultState(),
                    stats);
  placeRawSupported(world, {4, 66, -7}, Blocks::OXIDIZED_COPPER.defaultState(),
                    stats);
  placeRawSupported(world, {6, 66, -7}, Blocks::ROOTED_DIRT.defaultState(),
                    stats);
  if (Blocks::PUMPKIN.supported())
    placeRawSupported(world, {8, 66, -7}, Blocks::PUMPKIN.defaultState(), stats);
  else
    ++stats.skippedUnsupportedBlocks[Blocks::PUMPKIN.name()];

  if (Blocks::CAMPFIRE.supported()) {
    placeRawSupported(world, {10, 66, -7},
                      Blocks::CAMPFIRE.defaultState().with("lit", "false"),
                      stats);
  } else {
    ++stats.skippedUnsupportedBlocks[Blocks::CAMPFIRE.name()];
  }

  // Iron Golem T-frame at x=18, z=-7 (fallback RAW_IRON_BLOCK if IRON_BLOCK unsupported)
  for (const Pos p : {Pos{18, 66, -7}, Pos{18, 67, -7}, Pos{17, 67, -7},
                      Pos{19, 67, -7}}) {
    placeWithFallback(world, p, Blocks::IRON_BLOCK, Blocks::RAW_IRON_BLOCK,
                      stats);
  }
  if (!Blocks::IRON_BLOCK.supported()) {
    stats.notes.push_back(
        "Zone D: Blocks::IRON_BLOCK.supported() is false; used RAW_IRON_BLOCK T-frame at x=17..19, z=-7.");
  }

  // Snow Golem 2-block stack at x=21, z=-7 (fallback WHITE_WOOL if SNOW_BLOCK unsupported)
  for (const Pos p : {Pos{21, 66, -7}, Pos{21, 67, -7}}) {
    placeWithFallback(world, p, Blocks::SNOW_BLOCK, Blocks::WHITE_WOOL, stats);
  }
  if (!Blocks::SNOW_BLOCK.supported()) {
    stats.notes.push_back(
        "Zone D: Blocks::SNOW_BLOCK.supported() is false; used WHITE_WOOL 2-high stack at x=21, z=-7.");
  }
}

void forceLoadAndPumpAll(ServerWorldSet &worldSet, DimensionLevel &ow) {
  std::vector<ChunkTicketPos> forced;
  forced.reserve(49);
  for (int cx = kMinChunk; cx <= kMaxChunk; ++cx) {
    for (int cz = kMinChunk; cz <= kMaxChunk; ++cz) {
      const ChunkTicketPos cp{cx, cz};
      (void)ow.chunkManager->setForced(cp, true);
      forced.push_back(cp);
    }
  }
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(30);
  while (std::chrono::steady_clock::now() < deadline) {
    worldSet.pumpAll();
    bool allReady = true;
    for (const ChunkTicketPos &cp : forced) {
      if (!ow.world->isChunkLoaded(cp.x, cp.z) ||
          !ow.chunkManager->isManaged(cp)) {
        allReady = false;
        break;
      }
    }
    if (allReady)
      return;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  throw std::runtime_error("timed out waiting for all 49 forced chunks to load");
}

} // namespace

int main(int argc, char **argv) {
  try {
    std::filesystem::path outputDir = "run/ai-items-test";
    bool hasExplicitOutputDir = false;
    bool forceOverwrite = false;
    for (int i = 1; i < argc; ++i) {
      const std::string_view arg = argv[i] ? argv[i] : "";
      if (arg.empty())
        continue;
      if (arg == "--force" || arg == "--overwrite") {
        forceOverwrite = true;
      } else if (arg.rfind("--", 0) == 0) {
        std::cerr << "Unknown option: '" << arg
                  << "'. Usage: tuff_create_test_world [<output_dir>] [--force|--overwrite]"
                  << std::endl;
        return 1;
      } else if (!hasExplicitOutputDir) {
        outputDir = std::filesystem::path(arg);
        hasExplicitOutputDir = true;
      } else {
        std::cerr << "Unexpected extra argument: '" << arg
                  << "'. Usage: tuff_create_test_world [<output_dir>] [--force|--overwrite]"
                  << std::endl;
        return 1;
      }
    }

    if (!isSafeOutputPath(outputDir)) {
      std::cerr << "Refusing unsafe output directory: '" << outputDir.string()
                << "'" << std::endl;
      return 1;
    }

    std::error_code fsEc;
    const std::filesystem::file_status st =
        std::filesystem::symlink_status(outputDir, fsEc);
    if (fsEc && fsEc != std::errc::no_such_file_or_directory) {
      std::cerr << "Failed to inspect output directory '" << outputDir.string()
                << "': " << fsEc.message() << std::endl;
      return 1;
    }
    if (std::filesystem::exists(st) ||
        st.type() == std::filesystem::file_type::symlink) {
      if (!std::filesystem::is_directory(st)) {
        std::cerr << "Refusing non-directory output path: '"
                  << outputDir.string() << "'" << std::endl;
        return 1;
      }
      const bool empty = std::filesystem::is_empty(outputDir, fsEc);
      if (fsEc) {
        std::cerr << "Failed to inspect directory contents of '"
                  << outputDir.string() << "': " << fsEc.message() << std::endl;
        return 1;
      }
      if (!empty) {
        const std::filesystem::path markerPath =
            outputDir / kWorldOwnershipMarker;
        std::error_code markerEc;
        const bool hasMarker =
            std::filesystem::is_regular_file(markerPath, markerEc) && !markerEc;
        if (!hasMarker) {
          std::cerr << "Refusing to overwrite non-empty directory without "
                    << kWorldOwnershipMarker << " ownership marker: '"
                    << outputDir.string() << "'" << std::endl;
          return 1;
        }
        if (!forceOverwrite) {
          std::cerr << "Output directory already contains a test world ("
                    << kWorldOwnershipMarker
                    << " present); pass --force or --overwrite to regenerate: '"
                    << outputDir.string() << "'" << std::endl;
          return 1;
        }
        std::filesystem::remove_all(outputDir);
      }
    }

    if (!ensureWorldDirectory(outputDir, kWorldSeed)) {
      throw std::runtime_error("ensureWorldDirectory returned false for fresh path");
    }
    writeOwnershipMarker(outputDir);

    const std::filesystem::path overworldRegionDir =
        dimensionRegionDirectory(outputDir, "minecraft:overworld");
    preseedEmptyChunks(overworldRegionDir);

    ServerWorldOptions opts;
    opts.withChunkManagers = true;
    opts.viewDistance = 6;
    opts.simulationDistance = 10;
    opts.saveOnlyOnUnload = false;

    ServerWorldSet worldSet = ServerWorldSet::open(outputDir, opts);
    worldSet.enableLighting();

    DimensionLevel *ow = worldSet.overworld();
    if (!ow || !ow->world || !ow->chunkManager) {
      throw std::runtime_error("overworld DimensionLevel or ChunkManager missing");
    }

    worldSet.setWorldSpawn(Pos{8, 66, 8}, "minecraft:overworld");
    worldSet.metadata().worldClocks.setClock(
        BuiltinWorldClock::Overworld, WorldClockState{1000, 0.0f, 1.0f, false});
    worldSet.syncSkyDarken();

    forceLoadAndPumpAll(worldSet, *ow);

    BuildStats stats;
    buildBaseTerrain(*ow->world, stats);
    buildSupplyChests(*ow->world, stats);
    buildZoneADispensers(*ow->world, stats);
    buildZoneBVillage(*ow->world, stats);
    buildZoneCNether(*ow->world, stats);
    buildZoneDAquariumPensAndBench(*ow->world, stats);

    // Ensure spawn area (8, 66, 8) and immediate buffer are completely clear to sky.
    for (int x = 7; x <= 9; ++x) {
      for (int z = 7; z <= 9; ++z) {
        for (int y = 66; y <= 75; ++y) {
          if (!ow->world->getBlock({x, y, z}).isAir())
            ow->world->rawSetBlock({x, y, z}, Blocks::AIR.defaultState());
        }
      }
    }

    ow->world->primeHeightmaps();
    ow->world->refreshLightSnapshots();
    bool lightConverged = false;
    if (LightService *light = ow->world->lightService()) {
      lightConverged = light->flushAndWait(std::chrono::seconds(30));
    }
    worldSet.pumpAll();
    if (!lightConverged) {
      throw std::runtime_error("lighting did not converge within 30s");
    }

    const std::size_t totalChunks = ow->chunkManager->managedChunks().size();
    saveWorldGameRules(outputDir, worldSet.metadata().gameRules);
    worldSet.flushAndSaveOnShutdown();

    std::cout << "TEST_WORLD_CREATED path=" << outputDir.string()
              << " seed=" << kWorldSeed << " chunks_saved=" << totalChunks
              << " blocks_placed=" << stats.blocksPlaced
              << " chests=" << stats.chestsCreated
              << " dispensers=" << stats.dispensersCreated
              << " block_entities=" << stats.blockEntitiesPopulated
              << " entities=" << stats.entitiesSpawned
              << " light_converged=" << (lightConverged ? "true" : "false")
              << std::endl;
    for (const auto &[name, count] : stats.skippedUnsupportedBlocks) {
      std::cout << "UNSUPPORTED_BLOCK_HANDLED name=" << name
                << " count=" << count << std::endl;
    }
    for (const std::string &note : stats.notes) {
      std::cout << "NOTE " << note << std::endl;
    }
    return 0;
  } catch (const std::exception &ex) {
    std::cerr << "ERROR: " << ex.what() << std::endl;
    return 1;
  }
}
