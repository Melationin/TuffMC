// Zero-disk-I/O in-memory storage serialization/deserialization benchmark.
//
// Establishes a reproducible CPU & memory baseline for TuffMC's Anvil save/load
// stack (nbt::Tag DOM, zlib, terrain_codec, entity_codec, poi codec) completely
// in memory without disk I/O noise.

#include "tuff/core/nbt.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/chunk/heightmap.hpp"
#include "tuff/world/chunk/region.hpp"
#include "tuff/world/chunk/terrain_codec.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/entity/item/falling_block.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/living_entity.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/mob/bee.hpp"
#include "tuff/world/entity/mob/livestock.hpp"
#include "tuff/world/entity/mob/monster.hpp"
#include "tuff/world/entity/mob/villager.hpp"
#include "tuff/world/entity/npc/merchant_offers.hpp"
#include "tuff/world/entity/vehicle/boat.hpp"
#include "tuff/world/entity/vehicle/minecart.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_stack.hpp"
#include "tuff/world/level/dimension.hpp"
#include "tuff/world/level/poi.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/levelgen/proto_chunk.hpp"
#include "tuff/world/levelgen/worldgen.hpp"
#include "tuff/world/levelgen/worldgen_scheduler.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <numeric>
#include <random>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

using namespace tuff;
using Clock = std::chrono::steady_clock;

volatile std::uint64_t gBenchmarkSink = 0;

inline void consumeBytes(std::span<const std::uint8_t> bytes) noexcept {
  std::uint64_t acc = bytes.size();
  if (!bytes.empty()) {
    acc ^= static_cast<std::uint64_t>(bytes.front()) << 8;
    acc ^= static_cast<std::uint64_t>(bytes[bytes.size() / 2]) << 16;
    acc ^= static_cast<std::uint64_t>(bytes.back()) << 24;
  }
  gBenchmarkSink = gBenchmarkSink ^ acc;
}

inline void consumeU64(std::uint64_t v) noexcept {
  gBenchmarkSink = gBenchmarkSink ^ v;
}

[[noreturn]] void fatal(const std::string &msg) {
  std::fprintf(stderr, "tuff_storage_codec_benchmark: %s\n", msg.c_str());
  std::exit(1);
}

void require(bool cond, const std::string &msg) {
  if (!cond)
    fatal(msg);
}

struct Options {
  int chunks = 64;
  int rounds = 10;
  std::uint64_t seed = 42;
  bool worldgen = false;
  std::string assetsDir = "assets/worldgen26_1";
};

void printUsage(const char *prog) {
  std::printf(
      "Usage: %s [options]\n"
      "  --chunks <N>    Number of distinct chunks in corpus (default: 64)\n"
      "  --rounds <R>    Timed rounds over full corpus after 1 warmup (default: 10)\n"
      "  --seed <S>      Deterministic RNG seed (default: 42)\n"
      "  --worldgen      Generate real 26.1 Overworld chunks via NoiseChunkGenerator\n"
      "  --assets <dir>  Worldgen assets dir for --worldgen (default: assets/worldgen26_1)\n"
      "  --help          Show this help\n",
      prog);
}

Options parseArgs(int argc, char **argv) {
  Options opts;
  for (int i = 1; i < argc; ++i) {
    const std::string_view arg(argv[i]);
    auto nextVal = [&](const char *flag) -> const char * {
      if (i + 1 >= argc)
        fatal(std::string("missing value for ") + flag);
      return argv[++i];
    };
    if (arg == "--help" || arg == "-h") {
      printUsage(argv[0]);
      std::exit(0);
    } else if (arg == "--chunks") {
      opts.chunks = std::atoi(nextVal("--chunks"));
      if (opts.chunks <= 0)
        fatal("--chunks must be > 0");
    } else if (arg == "--rounds") {
      opts.rounds = std::atoi(nextVal("--rounds"));
      if (opts.rounds <= 0)
        fatal("--rounds must be > 0");
    } else if (arg == "--seed") {
      opts.seed = static_cast<std::uint64_t>(std::strtoull(nextVal("--seed"), nullptr, 10));
    } else if (arg == "--worldgen") {
      opts.worldgen = true;
    } else if (arg == "--assets") {
      opts.assetsDir = nextVal("--assets");
    } else {
      fatal("unknown argument: " + std::string(arg));
    }
  }
  return opts;
}

// ---------------------------------------------------------------------------
// DOM Node Counting
// ---------------------------------------------------------------------------

struct NbtDomStats {
  std::size_t total = 0;
  std::size_t compounds = 0;
  std::size_t lists = 0;
  std::size_t scalars = 0;
  std::size_t arrays = 0;

  void add(const NbtDomStats &o) noexcept {
    total += o.total;
    compounds += o.compounds;
    lists += o.lists;
    scalars += o.scalars;
    arrays += o.arrays;
  }
};

void countDomNodesRecursive(const nbt::Tag &tag, NbtDomStats &stats) {
  ++stats.total;
  switch (tag.type()) {
  case 10:
    ++stats.compounds;
    for (const auto &kv : tag.asCompound()) {
      countDomNodesRecursive(kv.second, stats);
    }
    break;
  case 9:
    ++stats.lists;
    for (const auto &elem : tag.asList()) {
      countDomNodesRecursive(elem, stats);
    }
    break;
  case 7:
  case 11:
  case 12:
    ++stats.arrays;
    break;
  default:
    ++stats.scalars;
    break;
  }
}

// ---------------------------------------------------------------------------
// Realistic Corpus Helpers
// ---------------------------------------------------------------------------

struct SupportedPalette {
  BlockState air;
  BlockState bedrock;
  BlockState deepslate;
  BlockState cobbledDeepslate;
  BlockState deepslateIronOre;
  BlockState deepslateRedstoneOre;
  BlockState deepslateDiamondOre;
  BlockState deepslateGoldOre;
  BlockState deepslateCoalOre;
  BlockState deepslateCopperOre;
  BlockState stone;
  BlockState cobblestone;
  BlockState smoothStone;
  BlockState granite;
  BlockState diorite;
  BlockState andesite;
  BlockState coalOre;
  BlockState copperOre;
  BlockState ironOre;
  BlockState goldOre;
  BlockState dirt;
  BlockState coarseDirt;
  BlockState grassBlock;
  BlockState sand;
  BlockState gravel;
  BlockState oakLog;
  BlockState oakLeaves;
  BlockState oakPlanks;
  BlockState water;
  BlockState lava;
  BlockState glass;
  BlockState obsidian;
  BlockState torch;
  BlockState redstoneTorch;
  BlockState redstoneWire;
  BlockState repeater;
  BlockState comparator;
  BlockState piston;
  BlockState stickyPiston;
  BlockState redstoneLamp;
  BlockState redstoneBlock;
  BlockState lever;
  BlockState observer;
  BlockState chest;
  BlockState furnace;
  BlockState oakSign;
  BlockState campfire;
  BlockState beehive;
  BlockState hopper;
  std::vector<BlockState> supportedAlternatives;
};

SupportedPalette buildSupportedPalette() {
  SupportedPalette p;
  auto pick = [](const Block &b, const char *name) -> BlockState {
    if (!b.supported())
      fatal(std::string("block is unexpectedly unsupported: ") + name);
    return b.defaultState();
  };
  auto pickOpt = [](const Block &b, const BlockState &fallback) -> BlockState {
    if (!fallback.block().supported())
      fatal("fallback block is unexpectedly unsupported");
    return b.supported() ? b.defaultState() : fallback;
  };

  p.air = Blocks::AIR.defaultState();
  p.bedrock = pick(Blocks::BEDROCK, "bedrock");
  p.stone = pick(Blocks::STONE, "stone");
  p.cobblestone = pick(Blocks::COBBLESTONE, "cobblestone");
  p.smoothStone = pick(Blocks::SMOOTH_STONE, "smooth_stone");
  p.deepslate = pickOpt(Blocks::DEEPSLATE, p.stone);
  p.cobbledDeepslate = pickOpt(Blocks::COBBLED_DEEPSLATE, p.cobblestone);
  p.coalOre = pickOpt(Blocks::COAL_ORE, p.stone);
  p.copperOre = pickOpt(Blocks::COPPER_ORE, p.stone);
  p.ironOre = pickOpt(Blocks::IRON_ORE, p.stone);
  p.goldOre = pickOpt(Blocks::GOLD_ORE, p.stone);
  p.deepslateIronOre = pickOpt(Blocks::DEEPSLATE_IRON_ORE, p.ironOre);
  p.deepslateRedstoneOre = pickOpt(Blocks::DEEPSLATE_REDSTONE_ORE, p.deepslate);
  p.deepslateDiamondOre = pickOpt(Blocks::DEEPSLATE_DIAMOND_ORE, p.deepslate);
  p.deepslateGoldOre = pickOpt(Blocks::DEEPSLATE_GOLD_ORE, p.goldOre);
  p.deepslateCoalOre = pickOpt(Blocks::DEEPSLATE_COAL_ORE, p.coalOre);
  p.deepslateCopperOre = pickOpt(Blocks::DEEPSLATE_COPPER_ORE, p.copperOre);
  p.granite = pickOpt(Blocks::GRANITE, p.stone);
  p.diorite = pickOpt(Blocks::DIORITE, p.stone);
  p.andesite = pickOpt(Blocks::ANDESITE, p.stone);
  p.dirt = pick(Blocks::DIRT, "dirt");
  p.coarseDirt = pickOpt(Blocks::COARSE_DIRT, p.dirt);
  p.grassBlock = pick(Blocks::GRASS_BLOCK, "grass_block");
  p.sand = pick(Blocks::SAND, "sand");
  p.gravel = pickOpt(Blocks::GRAVEL, p.sand);
  p.oakLog = pickOpt(Blocks::OAK_LOG, p.cobblestone);
  p.oakPlanks = pickOpt(Blocks::OAK_PLANKS, p.cobblestone);
  p.glass = pick(Blocks::GLASS, "glass");
  p.oakLeaves = pickOpt(Blocks::OAK_LEAVES, pickOpt(Blocks::GREEN_WOOL, p.glass));
  p.water = pick(Blocks::WATER, "water");
  p.lava = pick(Blocks::LAVA, "lava");
  p.obsidian = pick(Blocks::OBSIDIAN, "obsidian");
  p.redstoneTorch = pick(Blocks::REDSTONE_TORCH, "redstone_torch");
  p.torch = pickOpt(Blocks::TORCH, p.redstoneTorch);
  p.redstoneWire = pick(Blocks::REDSTONE_WIRE, "redstone_wire");
  p.repeater = pick(Blocks::REPEATER, "repeater");
  p.comparator = pick(Blocks::COMPARATOR, "comparator");
  p.piston = pick(Blocks::PISTON, "piston");
  p.stickyPiston = pick(Blocks::STICKY_PISTON, "sticky_piston");
  p.redstoneLamp = pick(Blocks::REDSTONE_LAMP, "redstone_lamp");
  p.redstoneBlock = pick(Blocks::REDSTONE_BLOCK, "redstone_block");
  p.lever = pick(Blocks::LEVER, "lever");
  p.observer = pick(Blocks::OBSERVER, "observer");
  p.chest = pick(Blocks::CHEST, "chest");
  p.furnace = pick(Blocks::FURNACE, "furnace");
  p.oakSign = pickOpt(Blocks::OAK_SIGN, p.oakPlanks);
  p.campfire = pickOpt(Blocks::CAMPFIRE, p.furnace);
  p.beehive = pickOpt(Blocks::BEEHIVE, p.oakPlanks);
  p.hopper = pick(Blocks::HOPPER, "hopper");

  p.supportedAlternatives = {
      p.stone, p.cobblestone, p.smoothStone, p.obsidian, p.redstoneBlock,
      p.glass, p.sand, p.dirt, p.oakPlanks, p.redstoneLamp,
  };
  return p;
}

ItemStack makeRichItem(std::string_view itemId, int count, int damage,
                       std::string_view customName,
                       std::initializer_list<std::pair<std::string_view, int>> enchants) {
  ItemStack stack = itemStack(itemId, count);
  if (damage > 0)
    stack = withItemDamage(std::move(stack), damage);
  if (!customName.empty())
    stack = withItemCustomName(std::move(stack), std::string(customName));
  for (const auto &[enchId, lvl] : enchants) {
    stack = withItemEnchantment(std::move(stack), std::string(enchId), lvl);
  }
  return stack;
}

std::vector<nbt::Tag> buildChunkBlockEntities(int cx, int cz,
                                              const SupportedPalette &pal,
                                              std::mt19937_64 &rng) {
  const int bx = cx * 16;
  const int bz = cz * 16;
  std::vector<nbt::Tag> out;
  out.reserve(6);

  // 1. ChestBlockEntity with 27 rich ItemStacks
  {
    auto chest = std::make_shared<ChestBlockEntity>(Pos{bx + 2, 65, bz + 2});
    chest->cachedState = pal.chest;
    static constexpr std::array<std::string_view, 9> kChestItems = {
        "minecraft:diamond_pickaxe", "minecraft:diamond_sword",
        "minecraft:iron_chestplate", "minecraft:bow",
        "minecraft:golden_apple",    "minecraft:emerald",
        "minecraft:redstone",        "minecraft:ender_pearl",
        "minecraft:cooked_beef",
    };
    for (int slot = 0; slot < 27; ++slot) {
      const std::string_view id = kChestItems[static_cast<std::size_t>(slot % kChestItems.size())];
      const int mod = slot % 4;
      if (mod == 0) {
        chest->setItem(
            slot,
            makeRichItem(id, 1, 12 + static_cast<int>(rng() % 50),
                         "Bench Tool #" + std::to_string(slot),
                         {{"minecraft:efficiency", 4}, {"minecraft:unbreaking", 3}}));
      } else if (mod == 1) {
        chest->setItem(
            slot,
            makeRichItem(id, 1, 5 + static_cast<int>(rng() % 20),
                         "Relic Gear",
                         {{"minecraft:sharpness", 5}, {"minecraft:mending", 1}}));
      } else if (mod == 2) {
        chest->setItem(
            slot,
            makeRichItem("minecraft:enchanted_book", 1, 0, "",
                         {{"minecraft:protection", 4}}));
      } else {
        chest->setItem(slot, itemStack(id, 16 + static_cast<int>(rng() % 48)));
      }
    }
    out.push_back(saveBlockEntityWithId(*chest));
  }

  // 2. FurnaceBlockEntity
  {
    auto furnace = std::make_shared<AbstractFurnaceBlockEntity>(
        BlockEntityType::Furnace, Pos{bx + 4, 65, bz + 2});
    furnace->cachedState = pal.furnace;
    furnace->setItem(0, itemStack("minecraft:raw_iron", 32));
    furnace->setItem(1, itemStack("minecraft:coal", 16));
    furnace->setItem(2, itemStack("minecraft:iron_ingot", 12));
    furnace->litTimeRemaining = 900;
    furnace->litTotalTime = 1600;
    furnace->cookingTimer = 115;
    furnace->cookingTotalTime = 200;
    furnace->recipesUsed.emplace("minecraft:iron_smelting", 12);
    out.push_back(saveBlockEntityWithId(*furnace));
  }

  // 3. SignBlockEntity
  {
    auto sign = std::make_shared<SignBlockEntity>(
        BlockEntityType::Sign, Pos{bx + 6, 65, bz + 2}, pal.oakSign);
    sign->frontText.setLiteralMessages(
        {"TuffMC Bench", "Chunk (" + std::to_string(cx) + "," + std::to_string(cz) + ")",
         "Storage Codec", "26.1 Anvil"});
    sign->frontText.color = "blue";
    sign->frontText.hasExplicitColor = true;
    sign->frontText.hasGlowingText = true;
    sign->frontText.hasExplicitGlowing = true;
    sign->backText.setLiteralMessages({"Back Line 1", "Back Line 2", "", ""});
    sign->isWaxed = true;
    out.push_back(saveBlockEntityWithId(*sign));
  }

  // 4. CampfireBlockEntity with 4 cooking items
  {
    auto campfire = std::make_shared<CampfireBlockEntity>(
        Pos{bx + 8, 65, bz + 2}, pal.campfire);
    campfire->items[0] = itemStack("minecraft:beef", 1);
    campfire->items[1] = itemStack("minecraft:porkchop", 1);
    campfire->items[2] = itemStack("minecraft:chicken", 1);
    campfire->items[3] = itemStack("minecraft:potato", 1);
    campfire->cookingProgress = {120, 240, 360, 480};
    campfire->cookingTime = {600, 600, 600, 600};
    out.push_back(saveBlockEntityWithId(*campfire));
  }

  // 5. BeehiveBlockEntity with 3 bees
  {
    auto hive = std::make_shared<BeehiveBlockEntity>(
        Pos{bx + 10, 66, bz + 2}, pal.beehive);
    for (int b = 0; b < 3; ++b) {
      nbt::Tag occupant = nbt::Tag::makeCompound();
      nbt::Tag entityData = nbt::Tag::makeCompound();
      entityData.put("id", nbt::Tag::makeString("minecraft:bee"));
      entityData.put("HasNectar",
                     nbt::Tag::makeByte((b % 2 == 0) ? 1 : 0));

      occupant.put("entity_data", std::move(entityData));
      occupant.put("ticks_in_hive", nbt::Tag::makeInt(150 + b * 100));
      occupant.put("min_ticks_in_hive", nbt::Tag::makeInt(600));
      hive->bees.push_back(std::move(occupant));
    }
    hive->flowerPos = std::array<int, 3>{bx + 12, 65, bz + 4};
    out.push_back(saveBlockEntityWithId(*hive));
  }

  // 6. HopperBlockEntity
  {
    auto hopper = std::make_shared<HopperBlockEntity>(Pos{bx + 2, 64, bz + 2});
    hopper->cachedState = pal.hopper;
    hopper->cooldownTime = 4;
    hopper->facing = Direction::Down;
    hopper->setItem(0, itemStack("minecraft:redstone", 32));
    hopper->setItem(1, itemStack("minecraft:repeater", 16));
    hopper->setItem(2, itemStack("minecraft:comparator", 8));
    hopper->setItem(3, itemStack("minecraft:hopper", 4));
    hopper->setItem(4, itemStack("minecraft:iron_ingot", 24));
    out.push_back(saveBlockEntityWithId(*hopper));
  }

  return out;
}

terrain::TickListPatch buildChunkTicks(int cx, int cz, std::mt19937_64 &rng) {
  const int bx = cx * 16;
  const int bz = cz * 16;
  terrain::TickListPatch patch;
  patch.blockTicks.emplace();
  patch.fluidTicks.emplace();

  static constexpr std::array<const char *, 4> kBlockTickIds = {
      "minecraft:repeater",
      "minecraft:redstone_torch",
      "minecraft:comparator",
      "minecraft:observer",
  };
  for (int i = 0; i < 16; ++i) {
    terrain::SavedTick t;
    t.id = kBlockTickIds[static_cast<std::size_t>(i % kBlockTickIds.size())];
    t.x = bx + (i % 16);
    t.y = 20 + (i % 4) * 12;
    t.z = bz + ((i * 5) % 16);
    t.delay = 1 + static_cast<int>(rng() % 10);
    t.priority = (i % 5) - 2;
    patch.blockTicks->push_back(std::move(t));
  }

  for (int i = 0; i < 8; ++i) {
    terrain::SavedTick t;
    t.id = (i < 5) ? "minecraft:water" : "minecraft:lava";
    t.x = bx + ((i * 3) % 16);
    t.y = (i < 5) ? 60 : -20;
    t.z = bz + ((i * 7) % 16);
    t.delay = 5 + static_cast<int>(rng() % 25);
    t.priority = 0;
    patch.fluidTicks->push_back(std::move(t));
  }
  return patch;
}

terrain::ChunkLightPatch buildChunkLightPatch(std::mt19937_64 &rng) {
  terrain::ChunkLightPatch patch;
  patch.isLightOn = true;
  // Active sections from -4..7 (12 sections), with non-zero block & sky light
  for (int secY = -4; secY <= 7; ++secY) {
    terrain::SectionLightPatch sp;
    sp.y = static_cast<std::int8_t>(secY);

    std::array<std::uint8_t, 2048> blockLight{};
    for (std::size_t idx = 0; idx < blockLight.size(); ++idx) {
      const std::uint8_t lo = static_cast<std::uint8_t>((idx + secY * 13 + rng() % 5) & 0x0Fu);
      const std::uint8_t hi = static_cast<std::uint8_t>((idx + secY * 7 + 3) & 0x0Fu);
      blockLight[idx] = static_cast<std::uint8_t>(lo | (hi << 4));
    }
    sp.blockLight = blockLight;

    if (secY >= 2) {
      std::array<std::uint8_t, 2048> skyLight{};
      const std::uint8_t base = (secY >= 5) ? 0xFFu : static_cast<std::uint8_t>((secY + 1) * 0x22u);
      for (std::size_t idx = 0; idx < skyLight.size(); ++idx) {
        skyLight[idx] = static_cast<std::uint8_t>(base ^ (idx & 0x0Fu));
      }
      sp.skyLight = skyLight;
    }
    patch.sections.push_back(std::move(sp));
  }
  return patch;
}

std::unique_ptr<worldgen::ProtoChunk> buildSyntheticProtoChunk(
    int cx, int cz, const SupportedPalette &pal, std::mt19937_64 &rng) {
  auto proto = std::make_unique<worldgen::ProtoChunk>(
      ChunkTicketPos{cx, cz}, -64, 384, "minecraft:plains");
  proto->setPersistedStatus(worldgen::ChunkStatusId::Full);
  proto->setInhabitedTime(2400 + static_cast<std::int64_t>(rng() % 50000));
  proto->setLightCorrect(true);

  const std::array<BlockState, 10> deepPalette = {
      pal.deepslate,           pal.cobbledDeepslate,   pal.deepslateIronOre,
      pal.deepslateRedstoneOre, pal.deepslateDiamondOre, pal.deepslateGoldOre,
      pal.deepslateCoalOre,    pal.deepslateCopperOre, pal.gravel,
      pal.obsidian,
  };
  const std::array<BlockState, 12> stonePalette = {
      pal.stone,       pal.granite,     pal.diorite,      pal.andesite,
      pal.cobblestone, pal.smoothStone, pal.coalOre,      pal.copperOre,
      pal.ironOre,     pal.goldOre,     pal.dirt,         pal.gravel,
  };
  const std::array<BlockState, 10> techPalette = {
      pal.redstoneWire, pal.repeater,     pal.comparator,   pal.piston,
      pal.stickyPiston, pal.redstoneTorch, pal.redstoneLamp, pal.redstoneBlock,
      pal.lever,        pal.observer,
  };

  // Fill strata y = -64..74 with realistic multi-palette variation
  for (int lx = 0; lx < 16; ++lx) {
    for (int lz = 0; lz < 16; ++lz) {
      const int surfY =
          62 + ((lx * 3 + lz * 5 + static_cast<int>(rng() % 3)) % 7);
      const bool waterPool = (lx >= 11 && lz >= 11 && surfY <= 64);

      for (int y = -64; y <= surfY; ++y) {
        BlockState st = pal.stone;
        if (y == -64 || (y <= -61 && (rng() % 3 == 0))) {
          st = pal.bedrock;
        } else if (y < 0) {
          // Carved caves in deepslate
          if ((y >= -45 && y <= -25) && ((lx - 7) * (lx - 7) + (lz - 7) * (lz - 7) +
                                             (y + 35) * (y + 35) < 36)) {
            st = (y < -40) ? pal.lava : pal.air;
          } else {
            const std::uint64_t r = rng();
            if (r % 19 == 0) {
              st = deepPalette[r % deepPalette.size()];
            } else if (r % 29 == 0) {
              st = techPalette[r % techPalette.size()];
            } else {
              st = (r % 5 == 0) ? pal.cobbledDeepslate : pal.deepslate;
            }
          }
        } else if (y < surfY - 3) {
          if ((y >= 16 && y <= 34) && ((lx - 8) * (lx - 8) + (lz - 8) * (lz - 8) +
                                           (y - 25) * (y - 25) < 32)) {
            st = pal.air;
          } else {
            const std::uint64_t r = rng();
            if (r % 11 == 0) {
              st = stonePalette[r % stonePalette.size()];
            } else if (r % 23 == 0) {
              st = techPalette[r % techPalette.size()];
            } else {
              st = pal.stone;
            }
          }
        } else if (y < surfY) {
          st = waterPool ? pal.sand : pal.dirt;
        } else {
          st = waterPool ? pal.water : pal.grassBlock;
        }
        if (!st.isAir())
          proto->setBlockState(lx, y, lz, st);
      }

      if (waterPool) {
        for (int wy = surfY + 1; wy <= 64; ++wy) {
          proto->setBlockState(lx, wy, lz, pal.water);
        }
      }
    }
  }

  // Enrich active sections (-4..5) so every active section has 14-24+ palette entries!
  for (int secY = -4; secY <= 5; ++secY) {
    const int baseY = secY * 16;
    for (int i = 0; i < 10; ++i) {
      proto->setBlockState(i, baseY + 1, 0, techPalette[static_cast<std::size_t>(i)]);
    }
    proto->setBlockState(10, baseY + 1, 0, pal.torch);
    proto->setBlockState(11, baseY + 1, 0, pal.glass);
    proto->setBlockState(12, baseY + 1, 0, pal.water);
    proto->setBlockState(13, baseY + 1, 0, pal.oakPlanks);
    proto->setBlockState(14, baseY + 1, 0, pal.oakLog);
    proto->setBlockState(15, baseY + 1, 0, pal.oakLeaves);
    if (secY < 0) {
      for (std::size_t i = 0; i < deepPalette.size(); ++i) {
        proto->setBlockState(static_cast<int>(i), baseY + 2, 1, deepPalette[i]);
      }
    } else {
      for (std::size_t i = 0; i < stonePalette.size(); ++i) {
        proto->setBlockState(static_cast<int>(i), baseY + 2, 1, stonePalette[i]);
      }
    }
  }

  // Add a small oak tree on surface (section 4, y=69..75)
  for (int ty = 69; ty <= 73; ++ty) {
    proto->setBlockState(13, ty, 3, pal.oakLog);
  }
  for (int dx = -1; dx <= 1; ++dx) {
    for (int dz = -1; dz <= 1; ++dz) {
      if (dx != 0 || dz != 0)
        proto->setBlockState(13 + dx, 73, 3 + dz, pal.oakLeaves);
      proto->setBlockState(13 + dx, 74, 3 + dz, pal.oakLeaves);
    }
  }
  proto->setBlockState(13, 75, 3, pal.oakLeaves);

  // Place matching blocks for the 6 block entities
  proto->setBlockState(2, 65, 2, pal.chest);
  proto->setBlockState(4, 65, 2, pal.furnace);
  proto->setBlockState(6, 65, 2, pal.oakSign);
  proto->setBlockState(8, 65, 2, pal.campfire);
  proto->setBlockState(10, 66, 2, pal.beehive);
  proto->setBlockState(2, 64, 2, pal.hopper);
  proto->setBlockState(3, 66, 3, pal.torch);

  // Realistic 4x4x4 biomes across all 24 sections
  static constexpr std::array<std::string_view, 3> kBiomes = {
      "minecraft:plains",
      "minecraft:forest",
      "minecraft:river",
  };
  for (int qy = -16; qy < 80; ++qy) {
    for (int qx = 0; qx < 4; ++qx) {
      for (int qz = 0; qz < 4; ++qz) {
        const std::size_t bIdx =
            static_cast<std::size_t>((cx + cz + qx + qz + (qy >> 2)) & 3) %
            kBiomes.size();
        proto->setNoiseBiome(qx, qy, qz, kBiomes[bIdx]);
      }
    }
  }

  static constexpr std::array<HeightmapType, 4> kFinalHeightmaps = {
      HeightmapType::WorldSurface,
      HeightmapType::OceanFloor,
      HeightmapType::MotionBlocking,
      HeightmapType::MotionBlockingNoLeaves,
  };
  proto->primeHeightmaps(kFinalHeightmaps);
  proto->flushDirtyHeightmaps();
  return proto;
}

struct ChunkFixture {
  int cx = 0;
  int cz = 0;

  // Terrain
  std::vector<std::uint8_t> rawTerrainBytes;
  std::vector<std::uint8_t> zlibTerrainBytes;
  std::vector<std::uint8_t> lz4TerrainBytes;
  nbt::RootTag parsedTerrainRoot;

  // Incremental patch-save inputs
  std::vector<terrain::CompactBlockEdit> blockEdits;
  terrain::TickListPatch tickPatch;
  std::vector<nbt::Tag> blockEntityTags;
  terrain::ChunkLightPatch lightPatch;

  // Entities (owned shared_ptrs keep passengers alive for rootEntityPtrs)
  std::vector<std::shared_ptr<Entity>> ownedEntities;
  std::vector<const Entity *> rootEntityPtrs;
  std::vector<std::uint8_t> rawEntityBytes;
  std::vector<std::uint8_t> zlibEntityBytes;
  std::vector<std::uint8_t> lz4EntityBytes;

  // POI (owned directly on fixture to avoid hash map pointer invalidation)
  PoiChunkColumn poiColumn;
  std::vector<std::uint8_t> rawPoiBytes;
  std::vector<std::uint8_t> zlibPoiBytes;
  std::vector<std::uint8_t> lz4PoiBytes;
};

struct BenchmarkCorpus {
  std::unique_ptr<World> entityWorld;
  std::vector<ChunkFixture> chunks;
};

void populateChunkEntities(ChunkFixture &fix, World &world, std::uint64_t seed,
                           int chunkIndex, std::mt19937_64 &rng) {
  const double bx = static_cast<double>(fix.cx * 16);
  const double bz = static_cast<double>(fix.cz * 16);
  const std::int32_t seedHi = static_cast<std::int32_t>((seed & 0x7FFFFFFFULL) | 1ULL);
  auto makeUuid = [&](int idx) -> EntityUuid {
    return EntityUuid{seedHi, chunkIndex + 1, idx + 1, 0x5A17BEEF};
  };

  // 1. Villager with offers + inventory
  {
    auto mob = createMob(world, "minecraft:villager");
    auto v = std::dynamic_pointer_cast<Villager>(mob);
    require(v != nullptr, "createMob(minecraft:villager) failed");
    v->uuid = makeUuid(1);
    v->setPos({bx + 3.5, 66.0, bz + 3.5});
    v->oldPosition = v->position;
    v->setProfession(VillagerProfessionId::Librarian);
    v->setVillagerType(VillagerTypeId::Plains);
    v->setVillagerLevel(3);
    v->setVillagerXp(180);
    v->setFoodLevel(12);
    for (int o = 0; o < 4; ++o) {
      MerchantOffer offer;
      offer.baseCostA = itemStack("minecraft:emerald", 8 + o * 4);
      offer.costB = itemStack("minecraft:book", 1);
      offer.result = makeRichItem("minecraft:enchanted_book", 1, 0, "",
                                  {{"minecraft:efficiency", 1 + (o % 4)}});
      offer.uses = o;
      offer.maxUses = 12;
      offer.xp = 5 * (o + 1);
      v->mutableOffers().offers.push_back(std::move(offer));
    }
    v->addToInventory(itemStack("minecraft:bread", 8));
    v->addToInventory(itemStack("minecraft:wheat", 16));
    v->addToInventory(itemStack("minecraft:carrot", 6));
    fix.ownedEntities.push_back(v);
    fix.rootEntityPtrs.push_back(v.get());
  }

  // 2. Bee with nectar + hive
  {
    auto bee = std::make_shared<Bee>();
    bee->ensureAiInitialized();
    bee->uuid = makeUuid(2);
    bee->setPos({bx + 10.5, 68.5, bz + 3.5});
    bee->oldPosition = bee->position;
    bee->setHasNectar(true);
    bee->setHivePos(Pos{fix.cx * 16 + 10, 66, fix.cz * 16 + 2});
    bee->setSavedFlowerPos(Pos{fix.cx * 16 + 12, 65, fix.cz * 16 + 4});
    fix.ownedEntities.push_back(bee);
    fix.rootEntityPtrs.push_back(bee.get());
  }

  // 3. Zombie with armor & weapon
  {
    auto mob = createMob(world, "minecraft:zombie");
    auto z = std::dynamic_pointer_cast<Zombie>(mob);
    require(z != nullptr, "createMob(minecraft:zombie) failed");
    z->uuid = makeUuid(3);
    z->setPos({bx + 6.5, 22.0, bz + 6.5});
    z->oldPosition = z->position;
    z->setPersistenceRequired();
    z->setItemSlot(EquipmentSlot::MainHand,
                   makeRichItem("minecraft:iron_sword", 1, 10, "Zombie Blade",
                                {{"minecraft:sharpness", 2}}));
    z->setItemSlot(EquipmentSlot::Head, itemStack("minecraft:iron_helmet", 1));
    z->setItemSlot(EquipmentSlot::Chest, itemStack("minecraft:iron_chestplate", 1));
    z->setItemSlot(EquipmentSlot::Legs, itemStack("minecraft:iron_leggings", 1));
    z->setItemSlot(EquipmentSlot::Feet, itemStack("minecraft:iron_boots", 1));
    fix.ownedEntities.push_back(z);
    fix.rootEntityPtrs.push_back(z.get());
  }

  // 4. Pig
  {
    auto mob = createMob(world, "minecraft:pig");
    auto pig = std::dynamic_pointer_cast<Pig>(mob);
    require(pig != nullptr, "createMob(minecraft:pig) failed");
    pig->uuid = makeUuid(4);
    pig->setPos({bx + 5.5, 66.0, bz + 8.5});
    pig->oldPosition = pig->position;
    fix.ownedEntities.push_back(pig);
    fix.rootEntityPtrs.push_back(pig.get());
  }

  // 5. ItemEntity
  {
    auto itemEnt = std::make_shared<ItemEntity>(
        world, Vec3{bx + 7.25, 66.25, bz + 4.75},
        makeRichItem("minecraft:diamond_pickaxe", 1, 42, "Quarry Pick",
                     {{"minecraft:efficiency", 5}, {"minecraft:fortune", 3}}),
        Vec3{0.05, 0.08, -0.04}, RestoreFromStorageTag{});
    itemEnt->uuid = makeUuid(5);
    itemEnt->age = static_cast<int>(rng() % 500);
    itemEnt->pickupDelay = 15;
    fix.ownedEntities.push_back(itemEnt);
    fix.rootEntityPtrs.push_back(itemEnt.get());
  }

  // 6. Minecart
  {
    auto cart = std::make_shared<Minecart>(
        world, Vec3{bx + 9.5, 21.0, bz + 9.5});
    cart->uuid = makeUuid(6);
    cart->deltaMovement = {0.15, 0.0, 0.05};
    cart->flipped = (chunkIndex % 2) == 0;
    cart->firstTick = false;
    fix.ownedEntities.push_back(cart);
    fix.rootEntityPtrs.push_back(cart.get());
  }

  // 7. Boat with passenger
  {
    auto boat = std::make_shared<Boat>(
        world, Vec3{bx + 12.5, 64.0, bz + 12.5},
        "minecraft:oak_boat", "minecraft:oak_boat");
    boat->uuid = makeUuid(7);
    auto passenger = createMob(world, "minecraft:chicken");
    require(passenger != nullptr, "createMob(minecraft:chicken) failed");
    passenger->uuid = makeUuid(9);
    passenger->setPos(boat->position);
    passenger->oldPosition = boat->position;
    require(passenger->startRiding(*boat, true, false),
            "passenger failed to mount boat");
    fix.ownedEntities.push_back(passenger);
    fix.ownedEntities.push_back(boat);
    fix.rootEntityPtrs.push_back(boat.get());
  }

  // 8. FallingBlockEntity
  {
    auto falling = std::make_shared<FallingBlockEntity>(
        world, Vec3{bx + 4.5, 72.5, bz + 10.5}, Blocks::SAND.defaultState());
    falling->uuid = makeUuid(8);
    falling->time = 14;
    falling->dropItem = true;
    falling->setHurtsEntities(2.0f, 40);
    fix.ownedEntities.push_back(falling);
    fix.rootEntityPtrs.push_back(falling.get());
  }

  std::string err;
  fix.rawEntityBytes = entity_codec::encodeGeneralEntityChunk(
      fix.cx, fix.cz, fix.rootEntityPtrs, err);
  require(!fix.rawEntityBytes.empty() && err.empty(),
          "encodeGeneralEntityChunk failed: " + err);
  fix.zlibEntityBytes = nbt::compress(fix.rawEntityBytes, 15);
  fix.lz4EntityBytes = region::compressLz4BlockStream(fix.rawEntityBytes);
}

void populateChunkPois(ChunkFixture &fix) {
  const int bx = fix.cx * 16;
  const int bz = fix.cz * 16;
  auto addPoi = [&](int wx, int wy, int wz, PoiTypeId type) {
    const int si = (wy - (-64)) >> 4;
    require(si >= 0 && si < static_cast<int>(kPoiSectionCapacity),
            "POI section index out of range");
    auto &sec = fix.poiColumn.sections[static_cast<std::size_t>(si)];
    if (!sec) {
      sec = std::make_unique<PoiSection>();
      sec->valid = true;
    }
    const std::uint16_t localPos = static_cast<std::uint16_t>(
        ((wy & 15) << 8) | ((wz & 15) << 4) | (wx & 15));
    const std::uint8_t tickets = poiTypeSpec(type).maxTickets;
    require(sec->add(localPos, type, tickets), "add POI to section failed");
    const std::uint32_t secBit = std::uint32_t{1} << static_cast<unsigned>(si);
    fix.poiColumn.validMask |= secBit;
    fix.poiColumn.nonEmptyMask |= secBit;
    fix.poiColumn.typeMask |= poiTypeMask(type);
    fix.poiColumn.sectionMasksByType[static_cast<std::size_t>(type) - 1u] |= secBit;
  };

  addPoi(bx + 3, 64, bz + 3, PoiTypeId::Home);
  addPoi(bx + 4, 64, bz + 3, PoiTypeId::Home);
  addPoi(bx + 6, 65, bz + 6, PoiTypeId::Librarian);
  addPoi(bx + 8, 48, bz + 8, PoiTypeId::Armorer);
  addPoi(bx + 10, 80, bz + 10, PoiTypeId::Beehive);
  addPoi(bx + 12, 12, bz + 12, PoiTypeId::NetherPortal);

  fix.rawPoiBytes = encodePoiChunk(fix.cx, fix.cz, -4, 24, fix.poiColumn);
  require(!fix.rawPoiBytes.empty(), "encodePoiChunk returned empty");
  fix.zlibPoiBytes = nbt::compress(fix.rawPoiBytes, 15);
  fix.lz4PoiBytes = region::compressLz4BlockStream(fix.rawPoiBytes);
}

std::vector<terrain::CompactBlockEdit> buildCompactEditsForChunk(
    const worldgen::ProtoChunk &proto, const SupportedPalette &pal) {
  std::vector<terrain::CompactBlockEdit> edits;
  edits.reserve(64);
  // 16 edits across each of 4 sections: 0, 1, 2, 3
  for (int secIdx = 0; secIdx < 4; ++secIdx) {
    const std::int8_t secY = static_cast<std::int8_t>(secIdx);
    const int baseY = secY * 16;
    for (int j = 0; j < 16; ++j) {
      const int lx = (j * 3 + secIdx) & 15;
      const int ly = (j * 5 + 3) & 15;
      const int lz = (j * 7 + 2) & 15;
      const std::uint16_t localIndex =
          static_cast<std::uint16_t>((ly << 8) | (lz << 4) | lx);
      const BlockState existing = proto.getBlockState(lx, baseY + ly, lz);
      BlockState replacement = pal.supportedAlternatives[0];
      for (const BlockState &cand : pal.supportedAlternatives) {
        if (cand.id() != existing.id()) {
          replacement = cand;
          break;
        }
      }
      edits.push_back(terrain::CompactBlockEdit{secY, localIndex, replacement.id()});
    }
  }
  return edits;
}

BenchmarkCorpus buildCorpus(const Options &opts, const SupportedPalette &pal) {
  BenchmarkCorpus corpus;
  corpus.entityWorld = std::make_unique<World>(-64, 320);
  corpus.chunks.resize(static_cast<std::size_t>(opts.chunks));

  const int gridSide = static_cast<int>(std::ceil(std::sqrt(static_cast<double>(opts.chunks))));

  // Generate ProtoChunks (either real 26.1 Overworld worldgen or fast synthetic)
  std::vector<std::unique_ptr<worldgen::ProtoChunk>> protos(
      static_cast<std::size_t>(opts.chunks));

  if (opts.worldgen) {
    const std::filesystem::path assetsPath(opts.assetsDir);
    if (!std::filesystem::exists(assetsPath / "noise_settings" / "overworld.json")) {
      fatal("missing worldgen assets at " + opts.assetsDir);
    }
    auto registries = worldgen::WorldgenRegistries::loadFromDirectory(assetsPath);
    const auto *settings = registries.findNoiseSettings("minecraft:overworld");
    require(settings != nullptr, "missing minecraft:overworld noise settings");
    worldgen::NoiseBasedChunkGenerator generator(
        registries, *settings,
        std::make_shared<worldgen::MultiNoiseBiomeSource>(
            worldgen::MultiNoiseBiomeSource::createOverworld()),
        overworldDimensionType().minY, overworldDimensionType().height);
    generator.setConcentricRingsEnabled(false);

    worldgen::WorldGenSchedulerConfig cfg;
    const unsigned hw = std::thread::hardware_concurrency();
    cfg.threadCount = hw > 0 ? hw : 4;
    worldgen::WorldGenScheduler scheduler(
        generator, static_cast<std::int64_t>(opts.seed), nullptr, nullptr,
        nullptr, nullptr, cfg);

    std::vector<worldgen::ChunkBatchRequest> reqs;
    reqs.reserve(static_cast<std::size_t>(opts.chunks));
    for (int i = 0; i < opts.chunks; ++i) {
      const int cx = i % gridSide;
      const int cz = i / gridSide;
      reqs.push_back(worldgen::ChunkBatchRequest{{cx, cz}, worldgen::ChunkStatusId::Full});
    }
    scheduler.ensureStatusBatch(reqs, ChunkTicketPos{0, 0});
    for (int i = 0; i < opts.chunks; ++i) {
      const int cx = i % gridSide;
      const int cz = i / gridSide;
      auto taken = scheduler.takeProtoChunk(ChunkTicketPos{cx, cz});
      require(taken != nullptr, "takeProtoChunk returned null");
      auto copyProto = std::make_unique<worldgen::ProtoChunk>(std::move(*taken));
      copyProto->setPersistedStatus(worldgen::ChunkStatusId::Full);
      protos[static_cast<std::size_t>(i)] = std::move(copyProto);
    }
  } else {
    for (int i = 0; i < opts.chunks; ++i) {
      const int cx = i % gridSide;
      const int cz = i / gridSide;
      std::mt19937_64 chunkRng(
          opts.seed ^ (static_cast<std::uint64_t>(i + 1) * 0x9E3779B97F4A7C15ULL));
      protos[static_cast<std::size_t>(i)] =
          buildSyntheticProtoChunk(cx, cz, pal, chunkRng);
    }
  }

  for (int i = 0; i < opts.chunks; ++i) {
    ChunkFixture &fix = corpus.chunks[static_cast<std::size_t>(i)];
    const auto &proto = *protos[static_cast<std::size_t>(i)];
    fix.cx = proto.pos().x;
    fix.cz = proto.pos().z;

    std::mt19937_64 rng(
        (opts.seed + 17ULL) ^
        (static_cast<std::uint64_t>(i + 1) * 0xBF58476D1CE4E5B9ULL));

    nbt::RootTag root =
        worldgen::encodeProtoChunkToNbt(proto, 10000 + static_cast<std::int64_t>(i));

    fix.lightPatch = buildChunkLightPatch(rng);
    fix.tickPatch = buildChunkTicks(fix.cx, fix.cz, rng);
    fix.blockEntityTags = buildChunkBlockEntities(fix.cx, fix.cz, pal, rng);
    fix.blockEdits = buildCompactEditsForChunk(proto, pal);

    std::string err;
    require(terrain::patchChunkLight(root, fix.lightPatch, err),
            "corpus patchChunkLight failed: " + err);
    require(terrain::patchChunkTicks(root, fix.tickPatch, err),
            "corpus patchChunkTicks failed: " + err);
    require(terrain::patchBlockEntities(root, fix.blockEntityTags, err),
            "corpus patchBlockEntities failed: " + err);

    fix.rawTerrainBytes = terrain::encodeChunkNbt(root);
    fix.zlibTerrainBytes = nbt::compress(fix.rawTerrainBytes, 15);
    fix.lz4TerrainBytes = region::compressLz4BlockStream(fix.rawTerrainBytes);
    fix.parsedTerrainRoot = nbt::parseRoot(fix.rawTerrainBytes);

    populateChunkEntities(fix, *corpus.entityWorld, opts.seed, i, rng);
    populateChunkPois(fix);

    // Verify clean decoding before timing starts
    terrain::DecodeOptions decOpts;
    decOpts.allowUnimplementedBlocks = opts.worldgen;
    decOpts.requireFullStatus = true;
    const terrain::DecodedChunk decTerrain =
        terrain::decodeChunkNbt(fix.rawTerrainBytes, decOpts);
    require(decTerrain.status == terrain::DecodeStatus::Ok,
            "terrain decode check failed: " + decTerrain.detail);
    require(decTerrain.sections.size() == 24,
            "expected 24 sections, got " +
                std::to_string(decTerrain.sections.size()));
    require(decTerrain.blockTicks.size() == 16 && decTerrain.fluidTicks.size() == 8,
            "unexpected tick count after decode");
    require(decTerrain.blockEntities.size() == 6,
            "unexpected block entity count after decode");

    const entity_codec::DecodedGeneralEntityChunk decEnt =
        entity_codec::decodeGeneralEntityChunk(*corpus.entityWorld,
                                               fix.rawEntityBytes);
    require(decEnt.status == entity_codec::DecodeStatus::Ok,
            "entity decode check failed: " + decEnt.detail);
    require(decEnt.roots.size() == 8 && decEnt.entities.size() == 9,
            "unexpected decoded entity counts");

    const DecodedPoiChunk decPoi = decodePoiChunk(fix.rawPoiBytes, -4, 19);
    require(decPoi.status == DecodedPoiChunk::Status::Ok,
            "poi decode check failed: " + decPoi.detail);

    // Verify incremental patch-save path once
    nbt::RootTag checkRoot = fix.parsedTerrainRoot;
    const terrain::PatchResult pr =
        terrain::patchBlockStatesCompact(checkRoot, fix.blockEdits);
    require(pr.edited && pr.changedCells == 64 && pr.repackedSections == 4,
            "patchBlockStatesCompact verification failed: " + pr.error);
    require(terrain::patchChunkTicks(checkRoot, fix.tickPatch, err), err);
    require(terrain::patchBlockEntities(checkRoot, fix.blockEntityTags, err), err);
    require(terrain::patchChunkLight(checkRoot, fix.lightPatch, err), err);
    require(terrain::validateChunkRootForSave(checkRoot, err, opts.worldgen),
            "validateChunkRootForSave failed: " + err);
    const auto repackedBytes = terrain::encodeChunkNbt(checkRoot);
    const auto redec = terrain::decodeChunkNbt(repackedBytes, decOpts);
    require(redec.status == terrain::DecodeStatus::Ok,
            "re-decode after patch failed: " + redec.detail);
  }

  return corpus;
}

// ---------------------------------------------------------------------------
// Stats & Reporting
// ---------------------------------------------------------------------------

struct BenchResult {
  std::string name;
  std::vector<double> samplesUs;
  std::size_t avgRawBytes = 0;

  double meanUs() const {
    if (samplesUs.empty())
      return 0.0;
    const double sum = std::accumulate(samplesUs.begin(), samplesUs.end(), 0.0);
    return sum / static_cast<double>(samplesUs.size());
  }

  double percentileUs(double p) const {
    if (samplesUs.empty())
      return 0.0;
    std::vector<double> sorted = samplesUs;
    std::sort(sorted.begin(), sorted.end());
    const double idx = p * static_cast<double>(sorted.size() - 1);
    const auto lo = static_cast<std::size_t>(std::floor(idx));
    const auto hi = static_cast<std::size_t>(std::ceil(idx));
    if (lo == hi)
      return sorted[lo];
    const double frac = idx - static_cast<double>(lo);
    return sorted[lo] * (1.0 - frac) + sorted[hi] * frac;
  }
};

template <class Fn>
BenchResult runBench(const std::string &name, const BenchmarkCorpus &corpus,
                     int rounds, std::size_t avgRawBytes, Fn &&fn) {
  BenchResult res;
  res.name = name;
  res.avgRawBytes = avgRawBytes;
  const std::size_t n = corpus.chunks.size();
  res.samplesUs.reserve(static_cast<std::size_t>(rounds) * n);

  // 1 warmup round
  for (std::size_t i = 0; i < n; ++i) {
    fn(corpus.chunks[i]);
  }

  // Timed rounds
  for (int r = 0; r < rounds; ++r) {
    for (std::size_t i = 0; i < n; ++i) {
      const auto t0 = Clock::now();
      fn(corpus.chunks[i]);
      const auto t1 = Clock::now();
      const double us =
          std::chrono::duration<double, std::micro>(t1 - t0).count();
      res.samplesUs.push_back(us);
    }
  }
  return res;
}

template <class PrepFn, class BenchFn>
BenchResult runBenchWithPrep(const std::string &name,
                             const BenchmarkCorpus &corpus, int rounds,
                             std::size_t avgRawBytes, PrepFn &&prepFn,
                             BenchFn &&benchFn) {
  BenchResult res;
  res.name = name;
  res.avgRawBytes = avgRawBytes;
  const std::size_t n = corpus.chunks.size();
  res.samplesUs.reserve(static_cast<std::size_t>(rounds) * n);

  for (std::size_t i = 0; i < n; ++i) {
    auto state = prepFn(corpus.chunks[i]);
    benchFn(corpus.chunks[i], state);
  }

  for (int r = 0; r < rounds; ++r) {
    for (std::size_t i = 0; i < n; ++i) {
      auto state = prepFn(corpus.chunks[i]);
      const auto t0 = Clock::now();
      benchFn(corpus.chunks[i], state);
      const auto t1 = Clock::now();
      const double us =
          std::chrono::duration<double, std::micro>(t1 - t0).count();
      res.samplesUs.push_back(us);
    }
  }
  return res;
}

double toUs(Clock::time_point a, Clock::time_point b) noexcept {
  return std::chrono::duration<double, std::micro>(b - a).count();
}

} // namespace

int main(int argc, char **argv) {
  try {
    const Options opts = parseArgs(argc, argv);
    const SupportedPalette pal = buildSupportedPalette();

    const auto buildT0 = Clock::now();
    const BenchmarkCorpus corpus = buildCorpus(opts, pal);
    const auto buildT1 = Clock::now();
    const double buildMs =
        std::chrono::duration<double, std::milli>(buildT1 - buildT0).count();

    // Footprint & DOM inspection
    std::size_t sumRawTerrain = 0, sumZlibTerrain = 0, sumLz4Terrain = 0;
    std::size_t sumRawEntity = 0, sumZlibEntity = 0, sumLz4Entity = 0;
    std::size_t sumRawPoi = 0, sumZlibPoi = 0, sumLz4Poi = 0;
    NbtDomStats terrainDomSum, entityDomSum, poiDomSum;

    for (const ChunkFixture &fix : corpus.chunks) {
      sumRawTerrain += fix.rawTerrainBytes.size();
      sumZlibTerrain += fix.zlibTerrainBytes.size();
      sumLz4Terrain += fix.lz4TerrainBytes.size();
      sumRawEntity += fix.rawEntityBytes.size();
      sumZlibEntity += fix.zlibEntityBytes.size();
      sumLz4Entity += fix.lz4EntityBytes.size();
      sumRawPoi += fix.rawPoiBytes.size();
      sumZlibPoi += fix.zlibPoiBytes.size();
      sumLz4Poi += fix.lz4PoiBytes.size();

      countDomNodesRecursive(fix.parsedTerrainRoot.value, terrainDomSum);
      const nbt::RootTag entRoot = nbt::parseRoot(fix.rawEntityBytes);
      countDomNodesRecursive(entRoot.value, entityDomSum);
      const nbt::RootTag poiRoot = nbt::parseRoot(fix.rawPoiBytes);
      countDomNodesRecursive(poiRoot.value, poiDomSum);
    }

    const double dChunks = static_cast<double>(corpus.chunks.size());
    const std::size_t avgRawTerrain = sumRawTerrain / corpus.chunks.size();
    const std::size_t avgZlibTerrain = sumZlibTerrain / corpus.chunks.size();
    const std::size_t avgLz4Terrain = sumLz4Terrain / corpus.chunks.size();
    const std::size_t avgRawEntity = sumRawEntity / corpus.chunks.size();
    const std::size_t avgZlibEntity = sumZlibEntity / corpus.chunks.size();
    const std::size_t avgLz4Entity = sumLz4Entity / corpus.chunks.size();
    const std::size_t avgRawPoi = sumRawPoi / corpus.chunks.size();
    const std::size_t avgZlibPoi = sumZlibPoi / corpus.chunks.size();
    const std::size_t avgLz4Poi = sumLz4Poi / corpus.chunks.size();
    const std::size_t avgRawTotal = avgRawTerrain + avgRawEntity + avgRawPoi;
    const std::size_t avgZlibTotal = avgZlibTerrain + avgZlibEntity + avgZlibPoi;
    const std::size_t avgLz4Total = avgLz4Terrain + avgLz4Entity + avgLz4Poi;

    const double avgTerrainNodes = static_cast<double>(terrainDomSum.total) / dChunks;
    const double avgTerrainCompounds = static_cast<double>(terrainDomSum.compounds) / dChunks;
    const double avgTerrainLists = static_cast<double>(terrainDomSum.lists) / dChunks;
    const double avgTerrainScalars = static_cast<double>(terrainDomSum.scalars) / dChunks;
    const double avgTerrainArrays = static_cast<double>(terrainDomSum.arrays) / dChunks;
    const double estTerrainDomBytes = avgTerrainNodes * static_cast<double>(sizeof(nbt::Tag));

    std::printf("=== TuffMC In-Memory Storage Codec Benchmark ===\n");
    std::printf("Mode: %s | Chunks: %d | Rounds: %d (+1 warmup) | Seed: %llu | Corpus build: %.1f ms\n",
                opts.worldgen ? "worldgen26_1" : "synthetic",
                opts.chunks, opts.rounds,
                static_cast<unsigned long long>(opts.seed), buildMs);
    std::printf("\n--- Memory & DOM Footprint ---\n");
    std::printf("sizeof(tuff::nbt::Tag) = %zu bytes\n", sizeof(nbt::Tag));
    std::printf("Payload sizes (avg per chunk):\n");
    auto printRatio = [](std::size_t raw, std::size_t comp) {
      const double ratio = comp > 0 ? static_cast<double>(raw) / comp : 0.0;
      const double pct = raw > 0 ? 100.0 * comp / raw : 0.0;
      std::printf("%.2fx (%4.1f%%)", ratio, pct);
    };
    std::printf("  Terrain : raw = %7zu B | zlib = %6zu B ",
                avgRawTerrain, avgZlibTerrain);
    printRatio(avgRawTerrain, avgZlibTerrain);
    std::printf(" | lz4 = %6zu B ", avgLz4Terrain);
    printRatio(avgRawTerrain, avgLz4Terrain);
    std::printf("\n");
    std::printf("  Entities: raw = %7zu B | zlib = %6zu B ",
                avgRawEntity, avgZlibEntity);
    printRatio(avgRawEntity, avgZlibEntity);
    std::printf(" | lz4 = %6zu B ", avgLz4Entity);
    printRatio(avgRawEntity, avgLz4Entity);
    std::printf("\n");
    std::printf("  POI     : raw = %7zu B | zlib = %6zu B ",
                avgRawPoi, avgZlibPoi);
    printRatio(avgRawPoi, avgZlibPoi);
    std::printf(" | lz4 = %6zu B ", avgLz4Poi);
    printRatio(avgRawPoi, avgLz4Poi);
    std::printf("\n");
    std::printf("  Total   : raw = %7zu B | zlib = %6zu B ",
                avgRawTotal, avgZlibTotal);
    printRatio(avgRawTotal, avgZlibTotal);
    std::printf(" | lz4 = %6zu B ", avgLz4Total);
    printRatio(avgRawTotal, avgLz4Total);
    std::printf("\n");
    std::printf("Terrain RootTag DOM nodes (avg per chunk): %.1f total "
                "(Compound: %.1f, List: %.1f, Scalar: %.1f, Array: %.1f)\n",
                avgTerrainNodes, avgTerrainCompounds, avgTerrainLists,
                avgTerrainScalars, avgTerrainArrays);
    std::printf("Estimated raw DOM node memory (nodeCount * sizeof(Tag)): %.1f KiB vs raw NBT %.1f KiB (%.2fx expansion)\n",
                estTerrainDomBytes / 1024.0,
                static_cast<double>(avgRawTerrain) / 1024.0,
                avgRawTerrain > 0 ? estTerrainDomBytes / static_cast<double>(avgRawTerrain) : 0.0);
    std::printf("Entities RootTag DOM nodes (avg): %.1f | POI RootTag DOM nodes (avg): %.1f\n\n",
                static_cast<double>(entityDomSum.total) / dChunks,
                static_cast<double>(poiDomSum.total) / dChunks);

    // Working World for entity decode
    World decodeWorld(-64, 320);
    terrain::DecodeOptions terrainDecOpts;
    terrainDecOpts.allowUnimplementedBlocks = opts.worldgen;
    terrainDecOpts.requireFullStatus = true;

    std::vector<BenchResult> results;
    results.reserve(16);

    // 1. nbt_parse_terrain
    results.push_back(runBench(
        "nbt_parse_terrain", corpus, opts.rounds, avgRawTerrain,
        [](const ChunkFixture &fix) {
          nbt::RootTag parsed = nbt::parseRoot(fix.rawTerrainBytes);
          consumeU64(parsed.value.asCompound().size());
        }));

    // 2. nbt_write_terrain
    results.push_back(runBench(
        "nbt_write_terrain", corpus, opts.rounds, avgRawTerrain,
        [](const ChunkFixture &fix) {
          std::vector<std::uint8_t> out = nbt::writeRoot(fix.parsedTerrainRoot);
          consumeBytes(out);
        }));

    // 3. zlib_decompress_terrain
    results.push_back(runBench(
        "zlib_decompress_terrain", corpus, opts.rounds, avgRawTerrain,
        [](const ChunkFixture &fix) {
          std::vector<std::uint8_t> out = nbt::decompress(fix.zlibTerrainBytes, 15);
          consumeBytes(out);
        }));

    // 4. zlib_compress_terrain
    results.push_back(runBench(
        "zlib_compress_terrain", corpus, opts.rounds, avgRawTerrain,
        [](const ChunkFixture &fix) {
          std::vector<std::uint8_t> out = nbt::compress(fix.rawTerrainBytes, 15);
          consumeBytes(out);
        }));

    // 5. lz4_decompress_terrain
    results.push_back(runBench(
        "lz4_decompress_terrain", corpus, opts.rounds, avgRawTerrain,
        [](const ChunkFixture &fix) {
          std::vector<std::uint8_t> out =
              region::decompressLz4BlockStream(fix.lz4TerrainBytes);
          consumeBytes(out);
        }));

    // 6. lz4_compress_terrain
    results.push_back(runBench(
        "lz4_compress_terrain", corpus, opts.rounds, avgRawTerrain,
        [](const ChunkFixture &fix) {
          std::vector<std::uint8_t> out =
              region::compressLz4BlockStream(fix.rawTerrainBytes);
          consumeBytes(out);
        }));

    // 5. terrain_decode_full
    results.push_back(runBench(
        "terrain_decode_full", corpus, opts.rounds, avgRawTerrain,
        [&](const ChunkFixture &fix) {
          terrain::DecodedChunk dec =
              terrain::decodeChunkNbt(fix.rawTerrainBytes, terrainDecOpts);
          consumeU64(dec.sections.size() + static_cast<std::uint64_t>(dec.status));
        }));

    // 6. terrain_patch_save
    results.push_back(runBenchWithPrep(
        "terrain_patch_save", corpus, opts.rounds, avgRawTerrain,
        [](const ChunkFixture &fix) { return fix.parsedTerrainRoot; },
        [&](const ChunkFixture &fix, nbt::RootTag &workingRoot) {
          std::string err;
          const auto pr = terrain::patchBlockStatesCompact(workingRoot, fix.blockEdits);
          const bool okTicks = terrain::patchChunkTicks(workingRoot, fix.tickPatch, err);
          const bool okBe = terrain::patchBlockEntities(workingRoot, fix.blockEntityTags, err);
          const bool okLight = terrain::patchChunkLight(workingRoot, fix.lightPatch, err);
          const bool okVal =
              terrain::validateChunkRootForSave(workingRoot, err, opts.worldgen);
          std::vector<std::uint8_t> out = terrain::encodeChunkNbt(workingRoot);
          consumeBytes(out);
          consumeU64(pr.changedCells + (okTicks ? 1u : 0u) + (okBe ? 2u : 0u) +
                     (okLight ? 4u : 0u) + (okVal ? 8u : 0u));
        }));

    // 7. entity_chunk_decode
    results.push_back(runBench(
        "entity_chunk_decode", corpus, opts.rounds, avgRawEntity,
        [&](const ChunkFixture &fix) {
          auto dec = entity_codec::decodeGeneralEntityChunk(
              decodeWorld, fix.rawEntityBytes);
          consumeU64(dec.entities.size() + static_cast<std::uint64_t>(dec.status));
        }));

    // 8. entity_chunk_encode
    results.push_back(runBench(
        "entity_chunk_encode", corpus, opts.rounds, avgRawEntity,
        [](const ChunkFixture &fix) {
          std::string err;
          std::vector<std::uint8_t> out = entity_codec::encodeGeneralEntityChunk(
              fix.cx, fix.cz, fix.rootEntityPtrs, err);
          consumeBytes(out);
        }));

    // 9. poi_chunk_decode
    results.push_back(runBench(
        "poi_chunk_decode", corpus, opts.rounds, avgRawPoi,
        [](const ChunkFixture &fix) {
          const DecodedPoiChunk dec = decodePoiChunk(fix.rawPoiBytes, -4, 19);
          consumeU64(dec.sections.size() + static_cast<std::uint64_t>(dec.status));
        }));

    // 10. poi_chunk_encode
    results.push_back(runBench(
        "poi_chunk_encode", corpus, opts.rounds, avgRawPoi,
        [](const ChunkFixture &fix) {
          std::vector<std::uint8_t> out =
              encodePoiChunk(fix.cx, fix.cz, -4, 24, fix.poiColumn);
          consumeBytes(out);
        }));

    // 11. e2e_chunk_load (with internal sub-stage breakdown)
    double loadZlibUs = 0.0, loadTerrainUs = 0.0, loadEntityUs = 0.0, loadPoiUs = 0.0;
    {
      BenchResult e2eLoad;
      e2eLoad.name = "e2e_chunk_load";
      e2eLoad.avgRawBytes = avgRawTotal;
      const std::size_t n = corpus.chunks.size();
      e2eLoad.samplesUs.reserve(static_cast<std::size_t>(opts.rounds) * n);

      auto runOne = [&](const ChunkFixture &fix, bool recordBreakdown) {
        const auto t0 = Clock::now();
        const auto rawTer = nbt::decompress(fix.zlibTerrainBytes, 15);
        const auto rawEnt = nbt::decompress(fix.zlibEntityBytes, 15);
        const auto rawPoi = nbt::decompress(fix.zlibPoiBytes, 15);
        const auto t1 = Clock::now();
        const auto decTer = terrain::decodeChunkNbt(rawTer, terrainDecOpts);
        const auto t2 = Clock::now();
        const auto decEnt = entity_codec::decodeGeneralEntityChunk(decodeWorld, rawEnt);
        const auto t3 = Clock::now();
        const auto decPoi = decodePoiChunk(rawPoi, -4, 19);
        const auto t4 = Clock::now();

        consumeU64(decTer.sections.size() + decEnt.entities.size() +
                   decPoi.sections.size());
        const double totalUs = toUs(t0, t4);
        if (recordBreakdown) {
          e2eLoad.samplesUs.push_back(totalUs);
          loadZlibUs += toUs(t0, t1);
          loadTerrainUs += toUs(t1, t2);
          loadEntityUs += toUs(t2, t3);
          loadPoiUs += toUs(t3, t4);
        }
      };

      for (std::size_t i = 0; i < n; ++i)
        runOne(corpus.chunks[i], false);
      for (int r = 0; r < opts.rounds; ++r) {
        for (std::size_t i = 0; i < n; ++i)
          runOne(corpus.chunks[i], true);
      }
      results.push_back(std::move(e2eLoad));
    }

    // 12. e2e_chunk_save (with internal sub-stage breakdown)
    double saveTerrainPatchUs = 0.0, saveNbtWriteUs = 0.0;
    double saveZlibUs = 0.0, saveEntityUs = 0.0, savePoiUs = 0.0;
    {
      BenchResult e2eSave;
      e2eSave.name = "e2e_chunk_save";
      e2eSave.avgRawBytes = avgRawTotal;
      const std::size_t n = corpus.chunks.size();
      e2eSave.samplesUs.reserve(static_cast<std::size_t>(opts.rounds) * n);

      auto runOne = [&](const ChunkFixture &fix, nbt::RootTag &workingRoot,
                        bool recordBreakdown) {
        std::string err;
        const auto t0 = Clock::now();
        const auto pr = terrain::patchBlockStatesCompact(workingRoot, fix.blockEdits);
        const bool okTicks = terrain::patchChunkTicks(workingRoot, fix.tickPatch, err);
        const bool okBe = terrain::patchBlockEntities(workingRoot, fix.blockEntityTags, err);
        const bool okLight = terrain::patchChunkLight(workingRoot, fix.lightPatch, err);
        const bool okVal =
            terrain::validateChunkRootForSave(workingRoot, err, opts.worldgen);
        const auto t1 = Clock::now();
        const auto rawTer = terrain::encodeChunkNbt(workingRoot);
        const auto t2 = Clock::now();
        const auto zTer = nbt::compress(rawTer, 15);
        const auto t3 = Clock::now();
        const auto rawEnt = entity_codec::encodeGeneralEntityChunk(
            fix.cx, fix.cz, fix.rootEntityPtrs, err);
        const auto t4 = Clock::now();
        const auto zEnt = nbt::compress(rawEnt, 15);
        const auto t5 = Clock::now();
        const auto rawPoi =
            encodePoiChunk(fix.cx, fix.cz, -4, 24, fix.poiColumn);
        const auto t6 = Clock::now();
        const auto zPoi = nbt::compress(rawPoi, 15);
        const auto t7 = Clock::now();

        consumeBytes(zTer);
        consumeBytes(zEnt);
        consumeBytes(zPoi);
        consumeU64(pr.changedCells + (okTicks ? 1u : 0u) + (okBe ? 2u : 0u) +
                   (okLight ? 4u : 0u) + (okVal ? 8u : 0u));

        const double totalUs = toUs(t0, t7);
        if (recordBreakdown) {
          e2eSave.samplesUs.push_back(totalUs);
          saveTerrainPatchUs += toUs(t0, t1);
          saveNbtWriteUs += toUs(t1, t2);
          saveZlibUs += toUs(t2, t3) + toUs(t4, t5) + toUs(t6, t7);
          saveEntityUs += toUs(t3, t4);
          savePoiUs += toUs(t5, t6);
        }
      };

      for (std::size_t i = 0; i < n; ++i) {
        nbt::RootTag workingRoot = corpus.chunks[i].parsedTerrainRoot;
        runOne(corpus.chunks[i], workingRoot, false);
      }
      for (int r = 0; r < opts.rounds; ++r) {
        for (std::size_t i = 0; i < n; ++i) {
          nbt::RootTag workingRoot = corpus.chunks[i].parsedTerrainRoot;
          runOne(corpus.chunks[i], workingRoot, true);
        }
      }
      results.push_back(std::move(e2eSave));
    }

    // 13. e2e_chunk_load_lz4 (with internal sub-stage breakdown)
    double loadLz4Us = 0.0, loadLz4TerrainUs = 0.0, loadLz4EntityUs = 0.0,
           loadLz4PoiUs = 0.0;
    {
      BenchResult e2eLoadLz4;
      e2eLoadLz4.name = "e2e_chunk_load_lz4";
      e2eLoadLz4.avgRawBytes = avgRawTotal;
      const std::size_t n = corpus.chunks.size();
      e2eLoadLz4.samplesUs.reserve(static_cast<std::size_t>(opts.rounds) * n);

      auto runOne = [&](const ChunkFixture &fix, bool recordBreakdown) {
        const auto t0 = Clock::now();
        const auto rawTer = region::decompressLz4BlockStream(fix.lz4TerrainBytes);
        const auto rawEnt = region::decompressLz4BlockStream(fix.lz4EntityBytes);
        const auto rawPoi = region::decompressLz4BlockStream(fix.lz4PoiBytes);
        const auto t1 = Clock::now();
        const auto decTer = terrain::decodeChunkNbt(rawTer, terrainDecOpts);
        const auto t2 = Clock::now();
        const auto decEnt =
            entity_codec::decodeGeneralEntityChunk(decodeWorld, rawEnt);
        const auto t3 = Clock::now();
        const auto decPoi = decodePoiChunk(rawPoi, -4, 19);
        const auto t4 = Clock::now();

        consumeU64(decTer.sections.size() + decEnt.entities.size() +
                   decPoi.sections.size());
        const double totalUs = toUs(t0, t4);
        if (recordBreakdown) {
          e2eLoadLz4.samplesUs.push_back(totalUs);
          loadLz4Us += toUs(t0, t1);
          loadLz4TerrainUs += toUs(t1, t2);
          loadLz4EntityUs += toUs(t2, t3);
          loadLz4PoiUs += toUs(t3, t4);
        }
      };

      for (std::size_t i = 0; i < n; ++i)
        runOne(corpus.chunks[i], false);
      for (int r = 0; r < opts.rounds; ++r) {
        for (std::size_t i = 0; i < n; ++i)
          runOne(corpus.chunks[i], true);
      }
      results.push_back(std::move(e2eLoadLz4));
    }

    // 14. e2e_chunk_save_lz4 (with internal sub-stage breakdown)
    double saveLz4TerrainPatchUs = 0.0, saveLz4NbtWriteUs = 0.0;
    double saveLz4Us = 0.0, saveLz4EntityUs = 0.0, saveLz4PoiUs = 0.0;
    {
      BenchResult e2eSaveLz4;
      e2eSaveLz4.name = "e2e_chunk_save_lz4";
      e2eSaveLz4.avgRawBytes = avgRawTotal;
      const std::size_t n = corpus.chunks.size();
      e2eSaveLz4.samplesUs.reserve(static_cast<std::size_t>(opts.rounds) * n);

      auto runOne = [&](const ChunkFixture &fix, nbt::RootTag &workingRoot,
                        bool recordBreakdown) {
        std::string err;
        const auto t0 = Clock::now();
        const auto pr =
            terrain::patchBlockStatesCompact(workingRoot, fix.blockEdits);
        const bool okTicks =
            terrain::patchChunkTicks(workingRoot, fix.tickPatch, err);
        const bool okBe =
            terrain::patchBlockEntities(workingRoot, fix.blockEntityTags, err);
        const bool okLight =
            terrain::patchChunkLight(workingRoot, fix.lightPatch, err);
        const bool okVal =
            terrain::validateChunkRootForSave(workingRoot, err, opts.worldgen);
        const auto t1 = Clock::now();
        const auto rawTer = terrain::encodeChunkNbt(workingRoot);
        const auto t2 = Clock::now();
        const auto lTer = region::compressLz4BlockStream(rawTer);
        const auto t3 = Clock::now();
        const auto rawEnt = entity_codec::encodeGeneralEntityChunk(
            fix.cx, fix.cz, fix.rootEntityPtrs, err);
        const auto t4 = Clock::now();
        const auto lEnt = region::compressLz4BlockStream(rawEnt);
        const auto t5 = Clock::now();
        const auto rawPoi =
            encodePoiChunk(fix.cx, fix.cz, -4, 24, fix.poiColumn);
        const auto t6 = Clock::now();
        const auto lPoi = region::compressLz4BlockStream(rawPoi);
        const auto t7 = Clock::now();

        consumeBytes(lTer);
        consumeBytes(lEnt);
        consumeBytes(lPoi);
        consumeU64(pr.changedCells + (okTicks ? 1u : 0u) + (okBe ? 2u : 0u) +
                   (okLight ? 4u : 0u) + (okVal ? 8u : 0u));

        const double totalUs = toUs(t0, t7);
        if (recordBreakdown) {
          e2eSaveLz4.samplesUs.push_back(totalUs);
          saveLz4TerrainPatchUs += toUs(t0, t1);
          saveLz4NbtWriteUs += toUs(t1, t2);
          saveLz4Us += toUs(t2, t3) + toUs(t4, t5) + toUs(t6, t7);
          saveLz4EntityUs += toUs(t3, t4);
          saveLz4PoiUs += toUs(t5, t6);
        }
      };

      for (std::size_t i = 0; i < n; ++i) {
        nbt::RootTag workingRoot = corpus.chunks[i].parsedTerrainRoot;
        runOne(corpus.chunks[i], workingRoot, false);
      }
      for (int r = 0; r < opts.rounds; ++r) {
        for (std::size_t i = 0; i < n; ++i) {
          nbt::RootTag workingRoot = corpus.chunks[i].parsedTerrainRoot;
          runOne(corpus.chunks[i], workingRoot, true);
        }
      }
      results.push_back(std::move(e2eSaveLz4));
    }

    // Print aligned summary table
    std::printf("--- Benchmark Summary (%zu samples/bench; MB/s uses uncompressed MiB/s) ---\n",
                static_cast<std::size_t>(opts.rounds) * corpus.chunks.size());
    std::printf("%-24s | %10s | %10s | %10s | %10s | %10s | %8s\n",
                "Benchmark", "Median(us)", "p95(us)", "p99(us)", "Mean(us)",
                "Chunks/s", "MB/s");
    std::printf("-------------------------+------------+------------+------------+------------+------------+---------\n");

    double nbtParseMeanUs = 0.0;
    double terrainDecodeMeanUs = 0.0;
    for (const BenchResult &r : results) {
      const double med = r.percentileUs(0.50);
      const double p95 = r.percentileUs(0.95);
      const double p99 = r.percentileUs(0.99);
      const double mean = r.meanUs();
      const double cps = mean > 0.0 ? 1.0e6 / mean : 0.0;
      const double mbps =
          (static_cast<double>(r.avgRawBytes) * cps) / (1024.0 * 1024.0);
      std::printf("%-24s | %10.2f | %10.2f | %10.2f | %10.2f | %10.1f | %8.2f\n",
                  r.name.c_str(), med, p95, p99, mean, cps, mbps);
      if (r.name == "nbt_parse_terrain")
        nbtParseMeanUs = mean;
      if (r.name == "terrain_decode_full")
        terrainDecodeMeanUs = mean;
    }

    // Load & Save Time Breakdown (%)
    const double loadTotalUs = loadZlibUs + loadTerrainUs + loadEntityUs + loadPoiUs;
    const double parseShareOfTerrain =
        (terrainDecodeMeanUs > 0.0)
            ? std::clamp(nbtParseMeanUs / terrainDecodeMeanUs, 0.0, 1.0)
            : 0.0;
    const double loadNbtParseUs = loadTerrainUs * parseShareOfTerrain;
    const double loadTerrainOverheadUs = loadTerrainUs - loadNbtParseUs;
    const double nSamples =
        static_cast<double>(opts.rounds) * static_cast<double>(corpus.chunks.size());

    std::printf("\n--- e2e_chunk_load Time Breakdown (mean = %.2f us/chunk) ---\n",
                loadTotalUs / nSamples);
    auto printBreak = [&](const char *label, double us, double total) {
      const double pct = total > 0.0 ? (100.0 * us / total) : 0.0;
      std::printf("  %-26s : %9.2f us/chunk  (%5.1f%%)\n",
                  label, us / nSamples, pct);
    };
    printBreak("zlib_decompress", loadZlibUs, loadTotalUs);
    printBreak("nbt_parse (terrain est.)", loadNbtParseUs, loadTotalUs);
    printBreak("terrain_decode_overhead", loadTerrainOverheadUs, loadTotalUs);
    printBreak("entity_decode", loadEntityUs, loadTotalUs);
    printBreak("poi_decode", loadPoiUs, loadTotalUs);

    const double saveTotalUs =
        saveTerrainPatchUs + saveNbtWriteUs + saveZlibUs + saveEntityUs + savePoiUs;
    std::printf("\n--- e2e_chunk_save Time Breakdown (mean = %.2f us/chunk) ---\n",
                saveTotalUs / nSamples);
    printBreak("terrain_patch+encode", saveTerrainPatchUs, saveTotalUs);
    printBreak("nbt_write (terrain)", saveNbtWriteUs, saveTotalUs);
    printBreak("zlib_compress", saveZlibUs, saveTotalUs);
    printBreak("entity_encode", saveEntityUs, saveTotalUs);
    printBreak("poi_encode", savePoiUs, saveTotalUs);

    const double loadLz4TotalUs =
        loadLz4Us + loadLz4TerrainUs + loadLz4EntityUs + loadLz4PoiUs;
    const double loadLz4NbtParseUs = loadLz4TerrainUs * parseShareOfTerrain;
    const double loadLz4TerrainOverheadUs = loadLz4TerrainUs - loadLz4NbtParseUs;
    std::printf("\n--- e2e_chunk_load_lz4 Time Breakdown (mean = %.2f us/chunk) ---\n",
                loadLz4TotalUs / nSamples);
    printBreak("lz4_decompress", loadLz4Us, loadLz4TotalUs);
    printBreak("nbt_parse (terrain est.)", loadLz4NbtParseUs, loadLz4TotalUs);
    printBreak("terrain_decode_overhead", loadLz4TerrainOverheadUs, loadLz4TotalUs);
    printBreak("entity_decode", loadLz4EntityUs, loadLz4TotalUs);
    printBreak("poi_decode", loadLz4PoiUs, loadLz4TotalUs);

    const double saveLz4TotalUs = saveLz4TerrainPatchUs + saveLz4NbtWriteUs +
                                  saveLz4Us + saveLz4EntityUs + saveLz4PoiUs;
    std::printf("\n--- e2e_chunk_save_lz4 Time Breakdown (mean = %.2f us/chunk) ---\n",
                saveLz4TotalUs / nSamples);
    printBreak("terrain_patch+encode", saveLz4TerrainPatchUs, saveLz4TotalUs);
    printBreak("nbt_write (terrain)", saveLz4NbtWriteUs, saveLz4TotalUs);
    printBreak("lz4_compress", saveLz4Us, saveLz4TotalUs);
    printBreak("entity_encode", saveLz4EntityUs, saveLz4TotalUs);
    printBreak("poi_encode", saveLz4PoiUs, saveLz4TotalUs);

    std::printf("\nchecksum_sink=0x%016llx\n",
                static_cast<unsigned long long>(gBenchmarkSink));
    return 0;
  } catch (const std::exception &ex) {
    std::fprintf(stderr, "tuff_storage_codec_benchmark: exception: %s\n",
                 ex.what());
    return 1;
  }
}
