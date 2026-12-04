#include "tuff/world/level/map_data.hpp"

#include "tuff/world/block/block_tags.hpp"
#include "tuff/world/chunk/data_fixer.hpp"
#include "tuff/world/fluid/fluid.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_nbt_codec.hpp"
#include "tuff/world/level/dimension.hpp"
#include "tuff/world/level/saved_data.hpp"
#include "tuff/world/level/world.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <mutex>
#include <set>
#include <string_view>
#include <utility>

namespace tuff {
namespace {

constexpr std::array<std::pair<std::string_view, std::uint8_t>, 16>
    kDyeColorMapIds{{
        {"white", 3},
        {"orange", 15},
        {"magenta", 16},
        {"light_blue", 17},
        {"yellow", 18},
        {"lime", 19},
        {"pink", 20},
        {"gray", 21},
        {"light_gray", 22},
        {"cyan", 23},
        {"purple", 24},
        {"blue", 25},
        {"brown", 26},
        {"green", 27},
        {"red", 28},
        {"black", 29},
    }};

constexpr std::array<std::pair<std::string_view, std::uint8_t>, 16>
    kTerracottaColorMapIds{{
        {"white", 36},
        {"orange", 37},
        {"magenta", 38},
        {"light_blue", 39},
        {"yellow", 40},
        {"lime", 41},
        {"pink", 42},
        {"gray", 43},
        {"light_gray", 44},
        {"cyan", 45},
        {"purple", 46},
        {"blue", 47},
        {"brown", 48},
        {"green", 49},
        {"red", 50},
        {"black", 51},
    }};

std::optional<std::uint8_t> matchColorPrefix(
    std::string_view name,
    const std::array<std::pair<std::string_view, std::uint8_t>, 16> &table) {
  for (const auto &[prefix, colorId] : table) {
    if (name.starts_with(prefix) && name.size() > prefix.size() &&
        name[prefix.size()] == '_') {
      return colorId;
    }
  }
  return std::nullopt;
}

std::pair<int, BlockState> findTopSurfaceBlock(const World &world, int x,
                                               int z) {
  const int minY = world.minY();
  const int maxY = world.maxY();
  const int cx = x >> 4;
  const int cz = z >> 4;
  if (!world.isChunkLoaded(cx, cz))
    return {minY, Blocks::AIR.defaultState()};

  int y = world.height(HeightmapType::WorldSurface, x, z);
  if (y < minY || y >= maxY)
    y = maxY - 1;
  // Fallback when chunks were populated via rawSetBlock without priming heightmaps.
  if (y == minY && world.getBlock(Pos{x, y, z}).isAir()) {
    const int topSec = (maxY - 1 - minY) >> 4;
    for (int si = topSec; si >= 0; --si) {
      const int secY = minY + si * 16;
      const BlockSection *sec = world.loadedSectionAt(Pos{x, secY, z});
      if (!sec || sec->hasOnlyAir())
        continue;
      y = std::min(maxY - 1, secY + 15);
      break;
    }
  }

  for (; y >= minY; --y) {
    const BlockState s = world.getBlock(Pos{x, y, z});
    if (blockMapColorId(s) != 0)
      return {y, s};
  }
  return {minY, Blocks::BEDROCK.defaultState()};
}

} // namespace

std::uint8_t blockMapColorId(const BlockState &state) {
  if (state.isAir())
    return 0;

  const Block &blk = state.block();
  const std::string_view shortName = state.shortName();

  // Water / fluids
  if (state.is(Blocks::WATER) || state.is(Blocks::BUBBLE_COLUMN) ||
      state.is(Blocks::KELP) || state.is(Blocks::KELP_PLANT) ||
      state.is(Blocks::SEAGRASS) || state.is(Blocks::TALL_SEAGRASS) ||
      state.getView("waterlogged") == "true") {
    return 12; // WATER
  }
  if (state.is(Blocks::LAVA) || state.is(Blocks::FIRE) ||
      state.is(Blocks::SOUL_FIRE) || state.is(Blocks::REDSTONE_BLOCK) ||
      state.is(Blocks::TNT)) {
    return 4; // FIRE
  }

  // Transparent non-map-colored blocks (MapColor.NONE = 0)
  if (state.is(Blocks::GLASS) || state.is(Blocks::GLASS_PANE) ||
      state.is(Blocks::BARRIER) || state.is(Blocks::LIGHT) ||
      state.is(Blocks::STRUCTURE_VOID) || state.is(Blocks::TORCH) ||
      state.is(Blocks::WALL_TORCH) || state.is(Blocks::SOUL_TORCH) ||
      state.is(Blocks::SOUL_WALL_TORCH) || state.is(Blocks::REDSTONE_TORCH) ||
      state.is(Blocks::REDSTONE_WALL_TORCH) || state.is(Blocks::REDSTONE_WIRE) ||
      state.is(Blocks::LADDER) || state.is(Blocks::SCAFFOLDING) ||
      blk.isRail() || blk.isButton() || blk.isIronBars()) {
    return 0;
  }

  if (state.is(Blocks::GRASS_BLOCK) || state.is(Blocks::SLIME_BLOCK))
    return 1; // GRASS
  if (state.is(Blocks::SAND) || state.is(Blocks::SUSPICIOUS_SAND) ||
      state.is(Blocks::SANDSTONE) || state.is(Blocks::CHISELED_SANDSTONE) ||
      state.is(Blocks::CUT_SANDSTONE) || state.is(Blocks::SMOOTH_SANDSTONE) ||
      state.is(Blocks::END_STONE) || state.is(Blocks::END_STONE_BRICKS) ||
      state.is(Blocks::GLOWSTONE) || state.is(Blocks::BONE_BLOCK) ||
      state.is(Blocks::BIRCH_PLANKS) || state.is(Blocks::BIRCH_LOG) ||
      state.is(Blocks::BIRCH_WOOD) || state.is(Blocks::HAY_BLOCK) ||
      state.is(Blocks::SPONGE) || state.is(Blocks::WET_SPONGE)) {
    return 2; // SAND
  }
  if (state.is(Blocks::COBWEB) || state.is(Blocks::MUSHROOM_STEM))
    return 3; // WOOL
  const auto &tags = *vanillaTagBundle();
  if (tags.hasTag(state, BlockTag::Ice)) {
    return 5; // ICE
  }
  if (state.is(Blocks::IRON_BLOCK) || state.is(Blocks::RAW_IRON_BLOCK))
    return state.is(Blocks::RAW_IRON_BLOCK) ? 60 : 6; // RAW_IRON / METAL
  if (state.is(Blocks::HEAVY_WEIGHTED_PRESSURE_PLATE) ||
      tags.hasTag(state, BlockTag::Anvil) || state.is(Blocks::BREWING_STAND) ||
      state.is(Blocks::PISTON_HEAD)) {
    return 6; // METAL
  }
  if (blk.isLeaves() || blk.isSapling() || blk.isFlower() ||
      blk.isVegetation() || state.is(Blocks::CACTUS) ||
      state.is(Blocks::SUGAR_CANE) || state.is(Blocks::VINE) ||
      state.is(Blocks::LILY_PAD) || state.is(Blocks::BAMBOO) ||
      state.is(Blocks::MELON) || state.is(Blocks::MOSS_BLOCK) ||
      state.is(Blocks::MOSS_CARPET)) {
    return 7; // PLANT
  }
  if (state.is(Blocks::SNOW) || state.is(Blocks::SNOW_BLOCK) ||
      state.is(Blocks::POWDER_SNOW) || state.is(Blocks::WHITE_CONCRETE)) {
    return 8; // SNOW
  }
  if (state.is(Blocks::CLAY) || state.is(Blocks::INFESTED_STONE))
    return 9; // CLAY
  if (state.is(Blocks::DIRT) || state.is(Blocks::COARSE_DIRT) ||
      state.is(Blocks::ROOTED_DIRT) || state.is(Blocks::FARMLAND) ||
      state.is(Blocks::DIRT_PATH) || state.is(Blocks::GRANITE) ||
      state.is(Blocks::POLISHED_GRANITE) || state.is(Blocks::JUNGLE_PLANKS) ||
      state.is(Blocks::JUNGLE_LOG) || state.is(Blocks::JUNGLE_WOOD) ||
      state.is(Blocks::PACKED_MUD) || state.is(Blocks::MUD_BRICKS)) {
    return 10; // DIRT
  }
  if (state.is(Blocks::OAK_PLANKS) || state.is(Blocks::OAK_LOG) ||
      state.is(Blocks::OAK_WOOD) || state.is(Blocks::CHEST) ||
      state.is(Blocks::TRAPPED_CHEST) || state.is(Blocks::BARREL) ||
      state.is(Blocks::CRAFTING_TABLE) || state.is(Blocks::BOOKSHELF)) {
    return 13; // WOOD
  }
  if (state.is(Blocks::QUARTZ_BLOCK) || state.is(Blocks::SMOOTH_QUARTZ) ||
      state.is(Blocks::QUARTZ_PILLAR) || state.is(Blocks::DIORITE) ||
      state.is(Blocks::POLISHED_DIORITE) || state.is(Blocks::CALCITE) ||
      state.is(Blocks::SEA_LANTERN)) {
    return 14; // QUARTZ
  }
  if (state.is(Blocks::GOLD_BLOCK) || state.is(Blocks::RAW_GOLD_BLOCK) ||
      state.is(Blocks::LIGHT_WEIGHTED_PRESSURE_PLATE)) {
    return 30; // GOLD
  }
  if (state.is(Blocks::DIAMOND_BLOCK) || state.is(Blocks::BEACON) ||
      state.is(Blocks::PRISMARINE_BRICKS) || state.is(Blocks::DARK_PRISMARINE)) {
    return 31; // DIAMOND
  }
  if (state.is(Blocks::LAPIS_BLOCK))
    return 32; // LAPIS
  if (state.is(Blocks::EMERALD_BLOCK))
    return 33; // EMERALD
  if (state.is(Blocks::PODZOL) || state.is(Blocks::SPRUCE_PLANKS) ||
      state.is(Blocks::SPRUCE_LOG) || state.is(Blocks::SPRUCE_WOOD) ||
      state.is(Blocks::SOUL_SAND) || state.is(Blocks::SOUL_SOIL)) {
    return 34; // PODZOL
  }
  if (state.is(Blocks::NETHERRACK) || state.is(Blocks::NETHER_BRICKS) ||
      state.is(Blocks::RED_NETHER_BRICKS) || state.is(Blocks::NETHER_QUARTZ_ORE) ||
      state.is(Blocks::NETHER_GOLD_ORE) || state.is(Blocks::MAGMA_BLOCK)) {
    return 35; // NETHER
  }
  if (state.is(Blocks::CRIMSON_NYLIUM))
    return 52;
  if (state.is(Blocks::CRIMSON_STEM) || state.is(Blocks::CRIMSON_PLANKS))
    return 53;
  if (state.is(Blocks::CRIMSON_HYPHAE))
    return 54;
  if (state.is(Blocks::WARPED_NYLIUM))
    return 55;
  if (state.is(Blocks::WARPED_STEM) || state.is(Blocks::WARPED_PLANKS))
    return 56;
  if (state.is(Blocks::WARPED_HYPHAE))
    return 57;
  if (state.is(Blocks::WARPED_WART_BLOCK))
    return 58;
  if (shortName.find("deepslate") != std::string_view::npos ||
      state.is(Blocks::TUFF) || state.is(Blocks::POLISHED_TUFF)) {
    return 59; // DEEPSLATE
  }
  if (state.is(Blocks::GLOW_LICHEN))
    return 61;

  if (shortName.find("terracotta") != std::string_view::npos) {
    if (auto c = matchColorPrefix(shortName, kTerracottaColorMapIds))
      return *c;
    return 15; // COLOR_ORANGE (plain terracotta)
  }
  if (shortName.find("stained_glass") != std::string_view::npos)
    return 0;
  if (blk.isWool() || blk.isCarpet() || blk.isBed() || blk.isShulkerBox() ||
      shortName.find("_concrete") != std::string_view::npos ||
      shortName.find("_wool") != std::string_view::npos ||
      shortName.find("_carpet") != std::string_view::npos ||
      shortName.find("_shulker_box") != std::string_view::npos) {
    if (auto c = matchColorPrefix(shortName, kDyeColorMapIds))
      return *c;
  }
  if (state.is(Blocks::OBSIDIAN) || state.is(Blocks::CRYING_OBSIDIAN) ||
      state.is(Blocks::BLACKSTONE) || state.is(Blocks::BASALT) ||
      state.is(Blocks::NETHERITE_BLOCK) || state.is(Blocks::COAL_BLOCK)) {
    return 29; // COLOR_BLACK
  }
  if (state.is(Blocks::MYCELIUM))
    return 24; // COLOR_PURPLE
  if (state.is(Blocks::PRISMARINE))
    return 23; // COLOR_CYAN
  if (state.is(Blocks::ACACIA_PLANKS) || state.is(Blocks::ACACIA_LOG) ||
      state.is(Blocks::COPPER_BLOCK) || state.is(Blocks::RED_SAND) ||
      state.is(Blocks::RED_SANDSTONE) || state.is(Blocks::PUMPKIN)) {
    return 15; // COLOR_ORANGE
  }
  if (state.is(Blocks::DARK_OAK_PLANKS) || state.is(Blocks::DARK_OAK_LOG) ||
      state.is(Blocks::DARK_OAK_WOOD)) {
    return 26; // COLOR_BROWN
  }

  return 11; // STONE default for other opaque/solid blocks
}

MapItemSavedData MapItemSavedData::createFresh(
    double originX, double originZ, std::uint8_t scale, bool trackingPosition,
    bool unlimitedTracking, std::string dimension) {
  const std::uint8_t clampedScale = std::min<std::uint8_t>(scale, 4);
  const int size = 128 * (1 << clampedScale);
  const int areaX = static_cast<int>(std::floor((originX + 64.0) / size));
  const int areaZ = static_cast<int>(std::floor((originZ + 64.0) / size));
  MapItemSavedData data;
  data.centerX = areaX * size + size / 2 - 64;
  data.centerZ = areaZ * size + size / 2 - 64;
  data.scale = clampedScale;
  data.trackingPosition = trackingPosition;
  data.unlimitedTracking = unlimitedTracking;
  data.locked = false;
  data.dimension = std::move(dimension);
  return data;
}

void MapItemSavedData::sampleWorldColors(const World &world, Pos playerPos,
                                         int radius) {
  if (locked || (!dimension.empty() && world.dimensionId() != dimension))
    return;

  const int stepScale = 1 << std::min<std::uint8_t>(scale, 4);
  int effectiveRadius = radius > 0 ? radius : (128 / stepScale);
  if (world.dimension().hasCeiling && radius <= 0)
    effectiveRadius /= 2;
  if (effectiveRadius <= 0)
    return;

  const int playerImgX =
      static_cast<int>(std::floor(playerPos.x - centerX)) / stepScale + 64;
  const int playerImgZ =
      static_cast<int>(std::floor(playerPos.z - centerZ)) / stepScale + 64;
  const int radiusSq = effectiveRadius * effectiveRadius;

  for (int imgX = std::max(0, playerImgX - effectiveRadius + 1);
       imgX < std::min(128, playerImgX + effectiveRadius); ++imgX) {
    double previousAvgHeight = 0.0;
    for (int imgZ = std::max(-1, playerImgZ - effectiveRadius - 1);
         imgZ < std::min(128, playerImgZ + effectiveRadius); ++imgZ) {
      const int dx = imgX - playerImgX;
      const int dz = imgZ - playerImgZ;
      const int distSq = dx * dx + dz * dz;
      const int areaMinX = (centerX / stepScale + imgX - 64) * stepScale;
      const int areaMinZ = (centerZ / stepScale + imgZ - 64) * stepScale;
      if (!world.isChunkLoaded(areaMinX >> 4, areaMinZ >> 4))
        continue;

      std::array<int, 64> counts{};
      int waterDepth = 0;
      double avgHeight = 0.0;
      if (world.dimension().hasCeiling) {
        int noise = areaMinX + areaMinZ * 231871;
        noise = noise * noise * 31287121 + noise * 11;
        if (((noise >> 20) & 1) == 0)
          counts[10] += 10; // DIRT
        else
          counts[11] += 100; // STONE
        avgHeight = 100.0;
      } else {
        for (int ax = 0; ax < stepScale; ++ax) {
          for (int az = 0; az < stepScale; ++az) {
            const int wx = areaMinX + ax;
            const int wz = areaMinZ + az;
            auto [topY, topState] = findTopSurfaceBlock(world, wx, wz);
            if (topY > world.minY() && !fluidStateOf(topState).isEmpty()) {
              int solidY = topY - 1;
              while (solidY > world.minY() &&
                     !fluidStateOf(world.getBlock(Pos{wx, solidY, wz}))
                          .isEmpty()) {
                ++waterDepth;
                --solidY;
              }
              ++waterDepth;
            }
            avgHeight += static_cast<double>(topY) / (stepScale * stepScale);
            const std::uint8_t cid = blockMapColorId(topState);
            if (cid < counts.size())
              ++counts[cid];
          }
        }
      }

      waterDepth /= (stepScale * stepScale);
      std::uint8_t bestColor = 0;
      int bestCount = 0;
      for (std::uint8_t cid = 0; cid < counts.size(); ++cid) {
        if (counts[cid] > bestCount) {
          bestCount = counts[cid];
          bestColor = cid;
        }
      }

      // MapColor.Brightness: 0=LOW, 1=NORMAL, 2=HIGH
      std::uint8_t brightness = 1;
      if (bestColor == 12) { // WATER
        const double diff =
            waterDepth * 0.1 + static_cast<double>((imgX + imgZ) & 1) * 0.2;
        if (diff < 0.5)
          brightness = 2;
        else if (diff > 0.9)
          brightness = 0;
      } else {
        const double diff =
            (avgHeight - previousAvgHeight) * 4.0 / (stepScale + 4) +
            (static_cast<double>((imgX + imgZ) & 1) - 0.5) * 0.4;
        if (diff > 0.6)
          brightness = 2;
        else if (diff < -0.6)
          brightness = 0;
      }

      previousAvgHeight = avgHeight;
      if (imgZ >= 0 && distSq < radiusSq) {
        colors[static_cast<std::size_t>(imgX + imgZ * 128)] =
            static_cast<std::uint8_t>((bestColor << 2) | (brightness & 3));
      }
    }
  }
}

namespace {

std::mutex gMapIdRegistryMutex;
int gMaxAllocatedMapId = -1;
std::set<int> gKnownMapIds;

void recordKnownMapId(int id) {
  std::lock_guard lock(gMapIdRegistryMutex);
  if (id > gMaxAllocatedMapId)
    gMaxAllocatedMapId = id;
  gKnownMapIds.insert(id);
}

std::optional<int> parseMapFilenameId(std::string_view filename) {
  if (!filename.ends_with(".dat"))
    return std::nullopt;
  std::string_view stem = filename.substr(0, filename.size() - 4);
  if (stem.starts_with("map_"))
    stem.remove_prefix(4);
  if (stem.empty())
    return std::nullopt;
  int value = 0;
  for (char c : stem) {
    if (c < '0' || c > '9')
      return std::nullopt;
    if (value > 100000000)
      return std::nullopt;
    value = value * 10 + (c - '0');
  }
  return value;
}

} // namespace

int World::allocateMapId(MapItemSavedData data) {
  const int id = nextMapId_++;
  recordKnownMapId(id);
  maps_.insert_or_assign(id, std::move(data));
  return id;
}

MapItemSavedData *World::getMapData(int mapId) {
  auto it = maps_.find(mapId);
  return it == maps_.end() ? nullptr : &it->second;
}

const MapItemSavedData *World::getMapData(int mapId) const {
  auto it = maps_.find(mapId);
  return it == maps_.end() ? nullptr : &it->second;
}

void World::setMapData(int mapId, MapItemSavedData data) {
  if (mapId >= nextMapId_)
    nextMapId_ = mapId + 1;
  recordKnownMapId(mapId);
  maps_.insert_or_assign(mapId, std::move(data));
}

MapItemSavedData MapItemSavedData::scaled() const {
  return createFresh(static_cast<double>(centerX), static_cast<double>(centerZ),
                     static_cast<std::uint8_t>(std::min<int>(scale + 1, 4)),
                     trackingPosition, unlimitedTracking, dimension);
}

MapItemSavedData MapItemSavedData::lockedCopy() const {
  MapItemSavedData copy = *this;
  copy.locked = true;
  return copy;
}

void applyMapPostProcessing(World &world, ItemStack &stack) {
  if (stack.empty() || !stack.components)
    return;
  auto ppIt =
      stack.components->extraComponents.find("minecraft:map_post_processing");
  if (ppIt == stack.components->extraComponents.end())
    return;
  int op = -1;
  if (ppIt->second.isInteger()) {
    op = static_cast<int>(ppIt->second.asNumber());
  } else if (ppIt->second.isString()) {
    if (ppIt->second.asStringView() == "lock")
      op = 0;
    else if (ppIt->second.asStringView() == "scale")
      op = 1;
  }
  ItemComponentData comp = *stack.components;
  comp.extraComponents.erase("minecraft:map_post_processing");
  std::optional<int> mapId = comp.mapId;
  if (!mapId) {
    if (auto idIt = comp.extraComponents.find("minecraft:map_id");
        idIt != comp.extraComponents.end() && idIt->second.isInteger()) {
      mapId = static_cast<int>(idIt->second.asNumber());
    }
  }
  if (mapId) {
    if (const MapItemSavedData *orig = world.getMapData(*mapId)) {
      if (op == 0) {
        comp.mapId = world.allocateMapId(orig->lockedCopy());
        comp.extraComponents.erase("minecraft:map_id");
      } else if (op == 1) {
        comp.mapId = world.allocateMapId(orig->scaled());
        comp.extraComponents.erase("minecraft:map_id");
      }
    }
  }
  stack = withItemComponents(std::move(stack), std::move(comp));
}

nbt::Tag MapItemSavedData::saveNbt() const {
  nbt::Tag tag = nbt::Tag::makeCompound();
  tag.put("dimension",
          nbt::Tag::makeString(dimension.empty()
                                   ? std::string("minecraft:overworld")
                                   : normalizeDimensionId(dimension)));
  tag.put("xCenter", nbt::Tag::makeInt(centerX));
  tag.put("zCenter", nbt::Tag::makeInt(centerZ));
  tag.put("scale", nbt::Tag::makeByte(static_cast<std::int8_t>(
                       std::min<std::uint8_t>(scale, 4))));
  std::vector<std::int8_t> colorBytes(colors.size());
  for (std::size_t i = 0; i < colors.size(); ++i)
    colorBytes[i] = static_cast<std::int8_t>(colors[i]);
  tag.put("colors", nbt::Tag::makeByteArray(std::move(colorBytes)));
  tag.put("trackingPosition", nbt::Tag::makeByte(trackingPosition ? 1 : 0));
  tag.put("unlimitedTracking", nbt::Tag::makeByte(unlimitedTracking ? 1 : 0));
  tag.put("locked", nbt::Tag::makeByte(locked ? 1 : 0));
  if (!decorations.empty()) {
    std::vector<nbt::Tag> decList;
    decList.reserve(decorations.size());
    for (const auto &dec : decorations) {
      nbt::Tag entry = nbt::Tag::makeCompound();
      entry.put("type", nbt::Tag::makeByte(static_cast<std::int8_t>(dec.type)));
      entry.put("x", nbt::Tag::makeByte(dec.x));
      entry.put("y", nbt::Tag::makeByte(dec.y));
      entry.put("rot", nbt::Tag::makeByte(dec.rot));
      if (dec.name.has_value())
        entry.put("name", nbt::Tag::makeString(*dec.name));
      decList.push_back(std::move(entry));
    }
    tag.put("decorations", nbt::Tag::makeList(10, std::move(decList)));
  }
  return tag;
}

MapItemSavedData MapItemSavedData::loadNbt(const nbt::Tag &tag) {
  MapItemSavedData data;
  if (!tag.isCompound())
    return data;
  if (const nbt::Tag *dim = tag.get("dimension");
      dim && dim->isString() && !dim->asStringView().empty()) {
    try {
      data.dimension = normalizeDimensionId(dim->asStringView());
    } catch (...) {
      data.dimension = "minecraft:overworld";
    }
  }
  if (const nbt::Tag *xc = tag.get("xCenter"); xc && xc->isInteger())
    data.centerX = static_cast<int>(xc->asNumber());
  if (const nbt::Tag *zc = tag.get("zCenter"); zc && zc->isInteger())
    data.centerZ = static_cast<int>(zc->asNumber());
  if (const nbt::Tag *sc = tag.get("scale"); sc && sc->isInteger()) {
    data.scale = static_cast<std::uint8_t>(
        std::clamp<std::int64_t>(sc->asNumber(), 0, 4));
  }
  if (const nbt::Tag *col = tag.get("colors");
      col && col->isByteArray() && col->asBytes().size() == data.colors.size()) {
    const auto &bytes = col->asBytes();
    for (std::size_t i = 0; i < data.colors.size(); ++i)
      data.colors[i] = static_cast<std::uint8_t>(bytes[i]);
  }
  if (const nbt::Tag *tp = tag.get("trackingPosition"); tp && tp->isInteger())
    data.trackingPosition = (tp->asNumber() != 0);
  if (const nbt::Tag *ut = tag.get("unlimitedTracking"); ut && ut->isInteger())
    data.unlimitedTracking = (ut->asNumber() != 0);
  if (const nbt::Tag *lk = tag.get("locked"); lk && lk->isInteger())
    data.locked = (lk->asNumber() != 0);
  if (const nbt::Tag *decs = tag.get("decorations"); decs && decs->isList()) {
    for (const nbt::Tag &entry : decs->asList()) {
      if (!entry.isCompound())
        continue;
      MapDecoration dec;
      if (const nbt::Tag *t = entry.get("type"); t && t->isInteger())
        dec.type = static_cast<std::uint8_t>(t->asNumber());
      if (const nbt::Tag *x = entry.get("x"); x && x->isInteger())
        dec.x = static_cast<std::int8_t>(x->asNumber());
      if (const nbt::Tag *y = entry.get("y"); y && y->isInteger())
        dec.y = static_cast<std::int8_t>(y->asNumber());
      if (const nbt::Tag *r = entry.get("rot"); r && r->isInteger())
        dec.rot = static_cast<std::int8_t>(r->asNumber());
      if (const nbt::Tag *n = entry.get("name")) {
        if (auto s = DataFixer::textComponentTagToString(*n))
          dec.name = std::move(*s);
      }
      data.decorations.push_back(std::move(dec));
    }
  }
  return data;
}

nbt::RootTag MapItemSavedData::saveDocument() const {
  nbt::RootTag root;
  root.name.clear();
  root.value = nbt::Tag::makeCompound();
  root.value.put("DataVersion", nbt::Tag::makeInt(SavedData::kDefaultDataVersion));
  root.value.put("data", saveNbt());
  return root;
}

MapItemSavedData MapItemSavedData::loadDocument(const nbt::RootTag &root) {
  if (!root.value.isCompound())
    throw nbt::Error("map SavedData root is not a compound");
  const nbt::Tag *dvTag = root.value.get("DataVersion");
  const std::int64_t dv =
      (dvTag && dvTag->isInteger()) ? dvTag->asNumber() : 0;
  if (dv > SavedData::kDefaultDataVersion) {
    throw nbt::Error("unsupported future map DataVersion: " +
                     std::to_string(dv));
  }
  const nbt::Tag *data = root.value.get("data");
  return loadNbt((data && data->isCompound()) ? *data : root.value);
}

bool MapItemSavedData::loadFile(const std::filesystem::path &path,
                                MapItemSavedData &out) {
  const auto root = saved_data::readGzipNbt(path);
  if (!root)
    return false;
  out = loadDocument(*root);
  return true;
}

void MapItemSavedData::saveFile(const std::filesystem::path &path) const {
  saved_data::writeGzipNbtAtomic(path, saveDocument(), false);
}

std::filesystem::path mapIndexPath(const std::filesystem::path &worldDir) {
  return worldDir / "data" / "minecraft" / "maps" / "last_id.dat";
}

std::filesystem::path mapDataPath(const std::filesystem::path &worldDir,
                                  int mapId) {
  return worldDir / "data" / "minecraft" / "maps" /
         ("map_" + std::to_string(mapId) + ".dat");
}

std::optional<int> loadMapIndexFile(const std::filesystem::path &path) {
  const auto root = saved_data::readGzipNbt(path);
  if (!root || !root->value.isCompound())
    return std::nullopt;
  const nbt::Tag *dvTag = root->value.get("DataVersion");
  const std::int64_t dv =
      (dvTag && dvTag->isInteger()) ? dvTag->asNumber() : 0;
  if (dv > SavedData::kDefaultDataVersion) {
    throw nbt::Error("unsupported future map index DataVersion: " +
                     std::to_string(dv));
  }
  const nbt::Tag *data = root->value.get("data");
  const nbt::Tag &src = (data && data->isCompound()) ? *data : root->value;
  if (const nbt::Tag *mapTag = src.get("map"); mapTag && mapTag->isInteger())
    return static_cast<int>(mapTag->asNumber());
  return std::nullopt;
}

void saveMapIndexFile(const std::filesystem::path &path, int lastMapId) {
  nbt::RootTag root;
  root.name.clear();
  root.value = nbt::Tag::makeCompound();
  root.value.put("DataVersion", nbt::Tag::makeInt(SavedData::kDefaultDataVersion));
  nbt::Tag data = nbt::Tag::makeCompound();
  data.put("map", nbt::Tag::makeInt(lastMapId));
  root.value.put("data", std::move(data));
  saved_data::writeGzipNbtAtomic(path, root, false);
}

int loadWorldMaps(World &world, const std::filesystem::path &worldDir) {
  if (worldDir.empty())
    return 0;
  std::set<int> candidateIds;
  if (auto lastId = loadMapIndexFile(mapIndexPath(worldDir))) {
    for (int id = 0; id <= *lastId; ++id)
      candidateIds.insert(id);
  }
  const std::array<std::filesystem::path, 2> scanDirs{
      worldDir / "data" / "minecraft" / "maps",
      worldDir / "data",
  };
  for (const auto &dir : scanDirs) {
    std::error_code ec;
    if (!std::filesystem::is_directory(dir, ec) || ec)
      continue;
    for (const auto &entry : std::filesystem::directory_iterator(dir, ec)) {
      if (ec)
        break;
      if (!entry.is_regular_file(ec))
        continue;
      if (auto id = parseMapFilenameId(entry.path().filename().string()))
        candidateIds.insert(*id);
    }
  }
  int loaded = 0;
  for (int id : candidateIds) {
    MapItemSavedData map;
    bool ok = MapItemSavedData::loadFile(mapDataPath(worldDir, id), map);
    if (!ok) {
      ok = MapItemSavedData::loadFile(
          worldDir / "data" / "minecraft" / "maps" /
              (std::to_string(id) + ".dat"),
          map);
    }
    if (!ok) {
      ok = MapItemSavedData::loadFile(
          worldDir / "data" / ("map_" + std::to_string(id) + ".dat"), map);
    }
    if (ok) {
      world.setMapData(id, std::move(map));
      ++loaded;
    }
  }
  return loaded;
}

int saveWorldMaps(const World &world, const std::filesystem::path &worldDir) {
  if (worldDir.empty())
    return 0;
  int maxProbe = 256;
  std::set<int> extraIds;
  {
    std::lock_guard lock(gMapIdRegistryMutex);
    maxProbe = std::max(maxProbe, gMaxAllocatedMapId);
    extraIds = gKnownMapIds;
  }
  std::vector<std::pair<int, const MapItemSavedData *>> toSave;
  int maxExistingId = -1;
  std::set<int> visited;
  for (int id = 0; id <= maxProbe; ++id) {
    visited.insert(id);
    if (const MapItemSavedData *data = world.getMapData(id)) {
      toSave.emplace_back(id, data);
      if (id > maxExistingId)
        maxExistingId = id;
    }
  }
  for (int id : extraIds) {
    if (visited.contains(id))
      continue;
    if (const MapItemSavedData *data = world.getMapData(id)) {
      toSave.emplace_back(id, data);
      if (id > maxExistingId)
        maxExistingId = id;
    }
  }
  if (toSave.empty())
    return 0;
  for (const auto &[id, data] : toSave)
    data->saveFile(mapDataPath(worldDir, id));
  saveMapIndexFile(mapIndexPath(worldDir), maxExistingId);
  return static_cast<int>(toSave.size());
}

} // namespace tuff
