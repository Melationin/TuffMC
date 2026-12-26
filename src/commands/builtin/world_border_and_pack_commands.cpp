#include "tuff/commands/builtin_commands.hpp"
#include "tuff/commands/command.hpp"
#include "tuff/commands/command_arguments.hpp"
#include "tuff/commands/string_reader.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/block_transform.hpp"
#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/level/chunk_map.hpp"
#include "tuff/world/level/datapack_state.hpp"
#include "tuff/world/level/poi.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_border.hpp"
#include "tuff/world/level/world_chunk_manager.hpp"
#include "tuff/world/levelgen/biome_source.hpp"
#include "tuff/world/levelgen/chunk_generator.hpp"
#include "tuff/world/levelgen/chunk_status.hpp"
#include "tuff/world/levelgen/feature.hpp"
#include "tuff/world/levelgen/jigsaw.hpp"
#include "tuff/world/levelgen/noise_chunk_generator.hpp"
#include "tuff/world/levelgen/noise_router.hpp"
#include "tuff/world/levelgen/proto_chunk.hpp"
#include "tuff/world/levelgen/random_source.hpp"
#include "tuff/world/levelgen/structure.hpp"
#include "tuff/world/levelgen/worldgen_scheduler.hpp"

#include "tuff/core/json.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tuff::command {
namespace {

constexpr int kMaxStructureSearchRadius = 100;
constexpr int kMaxBiomeSearchRadius = 6400;
constexpr int kBiomeSampleHorizontal = 32;
constexpr int kBiomeSampleVertical = 64;
constexpr int kPoiSearchRadius = 256;

World *resolveWorld(const Context &ctx, const Source &src) noexcept {
  return src.world ? src.world : ctx.world;
}

std::string formatFixed(double value, int precision) {
  char fmt[16];
  std::snprintf(fmt, sizeof(fmt), "%%.%df", precision);
  char buf[64];
  std::snprintf(buf, sizeof(buf), fmt, value);
  return buf;
}

std::string formatTicksToSeconds(std::int64_t ticks) {
  return formatFixed(static_cast<double>(ticks) / 20.0, 2);
}

Pos floorBlockPos(Vec3 v) noexcept {
  return Pos{static_cast<int>(std::floor(v.x)),
             static_cast<int>(std::floor(v.y)),
             static_cast<int>(std::floor(v.z))};
}

constexpr int chunkCoord(int blockCoord) noexcept { return blockCoord >> 4; }

bool checkChunksLoaded(const World &world, int minCx, int maxCx, int minCz,
                       int maxCz) {
  for (int cx = minCx; cx <= maxCx; ++cx) {
    for (int cz = minCz; cz <= maxCz; ++cz) {
      if (!world.isChunkLoaded(cx, cz))
        return false;
    }
  }
  return true;
}

worldgen::ChunkGenerator *resolveChunkGenerator(const Context &ctx,
                                                World &world) {
  if (world.chunkGenerator != nullptr)
    return world.chunkGenerator;
  if (auto *scheduler = world.chunkMap().scheduler())
    return &scheduler->generator();
  if (ctx.chunkManagerForWorld) {
    if (WorldChunkManager *mgr = ctx.chunkManagerForWorld(&world)) {
      if (mgr->generator() != nullptr)
        return mgr->generator();
    }
  }
  return nullptr;
}

const worldgen::WorldgenRegistries *
resolveWorldgenRegistries(const World &world,
                          const worldgen::ChunkGenerator *gen) noexcept {
  if (const auto *nbg =
          dynamic_cast<const worldgen::NoiseBasedChunkGenerator *>(gen)) {
    return &nbg->registries();
  }
  return world.spawnRegistries;
}

std::int64_t resolveWorldSeed(const Context &ctx, const World &world) noexcept {
  if (world.seed != 0)
    return static_cast<std::int64_t>(world.seed);
  if (ctx.worldSeed != 0)
    return ctx.worldSeed;
  return 0;
}

// ---------------------------------------------------------------------------
// 1. /worldborder
// ---------------------------------------------------------------------------

int executeWorldBorderSetSize(Source &src, World &world, double distance,
                              std::int64_t ticks) {
  WorldBorder &border = world.worldBorder();
  const double current = border.size();
  if (current == distance) {
    src.failure("commands.worldborder.set.failed.nochange");
    return 0;
  }
  if (distance < 1.0) {
    src.failure("commands.worldborder.set.failed.small");
    return 0;
  }
  if (distance > WorldBorder::kMaxSize) {
    src.failure("commands.worldborder.set.failed.big",
                {formatFixed(WorldBorder::kMaxSize, 1)});
    return 0;
  }
  const std::string formatted = formatFixed(distance, 1);
  if (ticks > 0) {
    border.lerpSizeBetween(current, distance, ticks, world.gameTime());
    if (distance > current) {
      src.success("commands.worldborder.set.grow",
                  {formatted, formatTicksToSeconds(ticks)}, true);
    } else {
      src.success("commands.worldborder.set.shrink",
                  {formatted, formatTicksToSeconds(ticks)}, true);
    }
  } else {
    border.setSize(distance);
    src.success("commands.worldborder.set.immediate", {formatted}, true);
  }
  return static_cast<int>(distance - current);
}

int executeWorldBorderCenter(Source &src, World &world, const Coordinates &c) {
  const Vec3 resolved = c.resolve(src);
  const double cx = resolved.x;
  const double cz = resolved.z;
  WorldBorder &border = world.worldBorder();
  if (border.centerX() == cx && border.centerZ() == cz) {
    src.failure("commands.worldborder.center.failed");
    return 0;
  }
  if (std::abs(cx) > WorldBorder::kMaxCenterCoordinate ||
      std::abs(cz) > WorldBorder::kMaxCenterCoordinate) {
    src.failure("commands.worldborder.set.failed.far", {"29999984"});
    return 0;
  }
  border.setCenter(cx, cz);
  src.success("commands.worldborder.center.success",
              {formatFixed(cx, 2), formatFixed(cz, 2)}, true);
  return 0;
}

int executeWorldBorderDamageAmount(Source &src, World &world, float amount) {
  WorldBorder &border = world.worldBorder();
  if (border.damagePerBlock() == static_cast<double>(amount)) {
    src.failure("commands.worldborder.damage.amount.failed");
    return 0;
  }
  border.setDamagePerBlock(static_cast<double>(amount));
  src.success("commands.worldborder.damage.amount.success",
              {formatFixed(static_cast<double>(amount), 2)}, true);
  return static_cast<int>(amount);
}

int executeWorldBorderDamageBuffer(Source &src, World &world, float distance) {
  WorldBorder &border = world.worldBorder();
  if (border.safeZone() == static_cast<double>(distance)) {
    src.failure("commands.worldborder.damage.buffer.failed");
    return 0;
  }
  border.setSafeZone(static_cast<double>(distance));
  src.success("commands.worldborder.damage.buffer.success",
              {formatFixed(static_cast<double>(distance), 2)}, true);
  return static_cast<int>(distance);
}

int executeWorldBorderGet(Source &src, World &world) {
  const double size = world.worldBorder().size();
  src.success("commands.worldborder.get", {formatFixed(size, 0)}, false);
  return static_cast<int>(std::floor(size + 0.5));
}

int executeWorldBorderWarningDistance(Source &src, World &world, int distance) {
  WorldBorder &border = world.worldBorder();
  if (border.warningBlocks() == distance) {
    src.failure("commands.worldborder.warning.distance.failed");
    return 0;
  }
  border.setWarningBlocks(distance);
  src.success("commands.worldborder.warning.distance.success",
              {std::to_string(distance)}, true);
  return distance;
}

int executeWorldBorderWarningTime(Source &src, World &world, int ticks) {
  WorldBorder &border = world.worldBorder();
  if (border.warningTime() == ticks) {
    src.failure("commands.worldborder.warning.time.failed");
    return 0;
  }
  border.setWarningTime(ticks);
  src.success("commands.worldborder.warning.time.success",
              {formatTicksToSeconds(ticks)}, true);
  return ticks;
}

// ---------------------------------------------------------------------------
// 2. /locate
// ---------------------------------------------------------------------------

int emitLocateSuccess(Source &src, std::string key, std::string foundName,
                      Pos foundPos, bool includeY, Pos origin) {
  const double dx = static_cast<double>(foundPos.x - origin.x);
  const double dz = static_cast<double>(foundPos.z - origin.z);
  const double dy =
      includeY ? static_cast<double>(foundPos.y - origin.y) : 0.0;
  const int distance = static_cast<int>(
      std::floor(std::sqrt(dx * dx + dy * dy + dz * dz)));
  const std::string displayedY =
      includeY ? std::to_string(foundPos.y) : std::string("~");
  const std::string coords = "[" + std::to_string(foundPos.x) + ", " +
                             displayedY + ", " + std::to_string(foundPos.z) +
                             "]";
  src.success(std::move(key),
              {std::move(foundName), coords, std::to_string(distance)}, false);
  return distance;
}

std::uint32_t resolvePoiQueryMask(std::string_view input) noexcept {
  if (!input.empty() && input.front() == '#') {
    const std::string_view tag = input.substr(1);
    if (tag == "minecraft:acquirable_job_site")
      return kAcquirableJobSitePoiMask;
    if (tag == "minecraft:village")
      return kVillagePoiMask;
    if (tag == "minecraft:bee_home")
      return kBeeHomePoiMask;
    return 0;
  }
  return poiTypeMask(poiTypeFromName(input));
}

int executeLocatePoi(Source &src, World &world, const std::string &query) {
  const std::uint32_t mask = resolvePoiQueryMask(query);
  if (mask == 0) {
    src.failure("commands.locate.poi.not_found", {query});
    return 0;
  }
  const Pos origin = floorBlockPos(src.position);
  const auto found = world.pois().findClosestWithType(
      PoiPos{origin.x, origin.y, origin.z}, kPoiSearchRadius, mask,
      PoiOccupancy::Any);
  if (!found) {
    src.failure("commands.locate.poi.not_found", {query});
    return 0;
  }
  const std::string_view specName = poiTypeSpec(found->type).name;
  const std::string foundName =
      (!query.empty() && query.front() == '#')
          ? (query + " (" + std::string(specName) + ")")
          : std::string(specName);
  return emitLocateSuccess(src, "commands.locate.poi.success", foundName,
                           Pos{found->pos.x, found->pos.y, found->pos.z}, false,
                           origin);
}

std::vector<int> outFromOriginY(int originY, int minInclusive, int maxExclusive,
                                int step) {
  std::vector<int> out;
  if (minInclusive >= maxExclusive || step <= 0)
    return out;
  const int start = std::clamp(originY, minInclusive, maxExclusive - 1);
  out.push_back(start);
  for (int delta = step;; delta += step) {
    const int up = start + delta;
    const int down = start - delta;
    const bool hasUp = up < maxExclusive;
    const bool hasDown = down >= minInclusive;
    if (!hasUp && !hasDown)
      break;
    if (hasUp)
      out.push_back(up);
    if (hasDown)
      out.push_back(down);
  }
  return out;
}

int executeLocateBiome(const Context &ctx, Source &src, World &world,
                       const std::string &query) {
  const bool isTag = !query.empty() && query.front() == '#';
  const worldgen::ChunkGenerator *gen = resolveChunkGenerator(ctx, world);
  const worldgen::WorldgenRegistries *regs =
      resolveWorldgenRegistries(world, gen);

  if (isTag) {
    const bool hasInWorld = world.tagBundle().biomes.hasTag(query);
    const bool hasInRegs = regs != nullptr && regs->findBiomeTag(query.substr(1));
    if (!hasInWorld && !hasInRegs) {
      src.failure("commands.locate.biome.not_found", {query});
      return 0;
    }
  } else if (regs &&
             regs->findBiomeId(query) ==
                 worldgen::WorldgenRegistries::kInvalidBiomeId) {
    src.failure("commands.locate.biome.not_found", {query});
    return 0;
  }

  auto matchesBiome = [&](std::string_view candidate) -> bool {
    if (isTag) {
      if (const auto res = world.hasBiomeTag(candidate, query))
        return *res;
      return regs != nullptr && regs->biomeMatches(candidate, query);
    }
    return candidate == query;
  };

  const Pos origin = floorBlockPos(src.position);
  if (const auto *nbg =
          dynamic_cast<const worldgen::NoiseBasedChunkGenerator *>(gen)) {
    const auto possible = nbg->biomeSource().possibleBiomes();
    const bool anyPossible = std::any_of(
        possible.begin(), possible.end(),
        [&](const std::string &b) { return matchesBiome(b); });
    if (!anyPossible) {
      src.failure("commands.locate.biome.not_found", {query});
      return 0;
    }
    const auto &sampler =
        nbg->randomStateForSeed(resolveWorldSeed(ctx, world)).sampler();
    const int sampleRadius = kMaxBiomeSearchRadius / kBiomeSampleHorizontal;
    const auto sampleYs =
        outFromOriginY(origin.y, world.minY() + 1, world.maxY(),
                       kBiomeSampleVertical);

    auto testColumn = [&](int dx, int dz) -> std::optional<std::pair<Pos, std::string>> {
      const int bx = origin.x + dx * kBiomeSampleHorizontal;
      const int bz = origin.z + dz * kBiomeSampleHorizontal;
      const int qx = bx >> 2;
      const int qz = bz >> 2;
      for (int by : sampleYs) {
        const std::string_view biome =
            nbg->biomeSource().getNoiseBiome(qx, by >> 2, qz, sampler);
        if (matchesBiome(biome))
          return std::pair<Pos, std::string>{Pos{bx, by, bz},
                                             std::string(biome)};
      }
      return std::nullopt;
    };

    // Spiral outward matching BlockPos.spiralAround(BlockPos.ZERO, sampleRadius, EAST, SOUTH).
    std::optional<std::pair<Pos, std::string>> found;
    if (auto hit = testColumn(0, 0))
      found = std::move(hit);
    for (int r = 1; r <= sampleRadius && !found; ++r) {
      int x = -r;
      int z = -r;
      for (; x < r && !found; ++x)
        found = testColumn(x, z);
      for (; z < r && !found; ++z)
        found = testColumn(x, z);
      for (; x > -r && !found; --x)
        found = testColumn(x, z);
      for (; z > -r && !found; --z)
        found = testColumn(x, z);
    }
    if (!found) {
      src.failure("commands.locate.biome.not_found", {query});
      return 0;
    }
    const std::string foundName =
        isTag ? (query + " (" + found->second + ")") : found->second;
    return emitLocateSuccess(src, "commands.locate.biome.success", foundName,
                             found->first, true, origin);
  }

  // Fallback for standalone worlds without a NoiseBasedChunkGenerator:
  // scan loaded chunks' biome sections within MAX_BIOME_SEARCH_RADIUS.
  const std::int64_t maxDistSq =
      static_cast<std::int64_t>(kMaxBiomeSearchRadius) * kMaxBiomeSearchRadius;
  bool hasBest = false;
  std::int64_t bestDistSq = std::numeric_limits<std::int64_t>::max();
  Pos bestPos{};
  std::string bestBiome;
  for (const auto &[key, chunk] : world.chunkMap().worldIndex()) {
    if (!chunk || !chunk->loaded)
      continue;
    const ChunkTicketPos cpos = unpackChunkKey(key);
    for (std::size_t si = 0; si < chunk->biomeSections.size(); ++si) {
      const BiomePalettedContainer &sec = chunk->biomeSections[si];
      const auto *st = sec.storage();
      bool paletteMatch = false;
      if (!st) {
        paletteMatch = matchesBiome(biomeName(sec.singleValue()));
      } else if (st->isDirect()) {
        paletteMatch = true;
      } else {
        for (std::uint16_t p = 0; p < st->paletteSize; ++p) {
          if (matchesBiome(biomeName(st->palettePtr[p]))) {
            paletteMatch = true;
            break;
          }
        }
      }
      if (!paletteMatch)
        continue;
      const int secBaseY = world.minY() + static_cast<int>(si) * 16;
      for (int qy = 0; qy < 4; ++qy) {
        for (int qz = 0; qz < 4; ++qz) {
          for (int qx = 0; qx < 4; ++qx) {
            const BiomeId bid =
                sec.get(static_cast<std::size_t>((qy * 4 + qz) * 4 + qx));
            const std::string_view b = biomeName(bid);
            if (!matchesBiome(b))
              continue;
            const Pos p{(cpos.x << 4) + qx * 4, secBaseY + qy * 4,
                        (cpos.z << 4) + qz * 4};
            const std::int64_t dx = p.x - origin.x;
            const std::int64_t dy = p.y - origin.y;
            const std::int64_t dz = p.z - origin.z;
            const std::int64_t d2 = dx * dx + dy * dy + dz * dz;
            if (d2 <= maxDistSq && (!hasBest || d2 < bestDistSq)) {
              hasBest = true;
              bestDistSq = d2;
              bestPos = p;
              bestBiome = b;
            }
          }
        }
      }
    }
  }
  if (!hasBest) {
    src.failure("commands.locate.biome.not_found", {query});
    return 0;
  }
  const std::string foundName =
      isTag ? (query + " (" + bestBiome + ")") : bestBiome;
  return emitLocateSuccess(src, "commands.locate.biome.success", foundName,
                           bestPos, true, origin);
}

std::string normalizeWorldgenResourceId(std::string_view id) {
  if (id.empty())
    return {};
  if (id.find(':') == std::string_view::npos)
    return "minecraft:" + std::string(id);
  return std::string(id);
}

std::optional<std::vector<std::string>>
loadStructureTagFileEntries(const std::filesystem::path &path) {
  std::error_code ec;
  if (!std::filesystem::exists(path, ec) ||
      !std::filesystem::is_regular_file(path, ec)) {
    return std::nullopt;
  }
  std::ifstream in(path, std::ios::binary);
  if (!in.is_open())
    return std::nullopt;
  std::string jsonText((std::istreambuf_iterator<char>(in)),
                       std::istreambuf_iterator<char>());
  JsonDoc doc = JsonDoc::parse(jsonText);
  if (!doc || !doc.root().isObject())
    return std::nullopt;
  JsonVal values = doc.root()["values"];
  if (!values.isArray())
    return std::vector<std::string>{};
  std::vector<std::string> raw;
  for (JsonVal entry : values.items()) {
    if (entry.isString()) {
      raw.push_back(entry.asString());
    } else if (entry.isObject()) {
      if (JsonVal idVal = entry["id"]; idVal.isString()) {
        raw.push_back(idVal.asString());
      }
    }
  }
  return raw;
}

std::optional<std::vector<std::string>>
findStructureTagJsonRawEntries(std::string_view normalizedTag) {
  const std::size_t colon = normalizedTag.find(':');
  const std::string ns =
      (colon == std::string_view::npos)
          ? std::string("minecraft")
          : std::string(normalizedTag.substr(0, colon));
  const std::string rel =
      (colon == std::string_view::npos)
          ? std::string(normalizedTag)
          : std::string(normalizedTag.substr(colon + 1));
  if (rel.empty() || rel.find("..") != std::string::npos ||
      ns.find("..") != std::string::npos) {
    return std::nullopt;
  }

  std::vector<std::filesystem::path> roots;
  std::error_code ec;
  const auto cwd = std::filesystem::current_path(ec);
  if (!ec && !cwd.empty()) {
    roots.push_back(cwd / "assets" / "worldgen26_1");
    roots.push_back(cwd / "worldgen26_1");
  }
#ifdef TUFF_ASSET_DIR
  roots.push_back(std::filesystem::path(TUFF_ASSET_DIR) / "worldgen26_1");
#endif

  for (const auto &root : roots) {
    if (!std::filesystem::exists(root, ec))
      continue;
    const std::array<std::filesystem::path, 4> candidates = {
        root / "data" / ns / "tags" / "worldgen" / "structure" / (rel + ".json"),
        root / "tags" / "worldgen" / "structure" /
            (ns == "minecraft" ? (rel + ".json") : (ns + "/" + rel + ".json")),
        root / "tags" / "worldgen" / "structure" / (rel + ".json"),
        root / "tags" / "structure" / (rel + ".json"),
    };
    for (const auto &candidate : candidates) {
      if (auto entries = loadStructureTagFileEntries(candidate))
        return entries;
    }
  }
  return std::nullopt;
}

void expandStructureTagRecursive(const World &world,
                                 std::string_view normalizedTag,
                                 std::vector<std::string> &visiting,
                                 std::vector<std::string> &out) {
  if (std::find(visiting.begin(), visiting.end(), normalizedTag) !=
      visiting.end()) {
    return;
  }
  if (world.tagBundle().structures.hasTag(normalizedTag)) {
    for (std::string_view id :
         world.tagBundle().structures.members(normalizedTag)) {
      if (std::find(out.begin(), out.end(), id) == out.end())
        out.emplace_back(id);
    }
    return;
  }
  auto raw = findStructureTagJsonRawEntries(normalizedTag);
  if (!raw)
    return;
  visiting.push_back(std::string(normalizedTag));
  for (const std::string &entry : *raw) {
    if (entry.empty())
      continue;
    if (entry.front() == '#') {
      const std::string nested = normalizeWorldgenResourceId(entry.substr(1));
      expandStructureTagRecursive(world, nested, visiting, out);
    } else {
      const std::string id = normalizeWorldgenResourceId(entry);
      if (std::find(out.begin(), out.end(), id) == out.end())
        out.push_back(id);
    }
  }
  visiting.pop_back();
}

std::vector<std::string> expandStructureTagOrId(const World &world,
                                                std::string_view query) {
  if (query.empty())
    return {};
  if (query.front() != '#')
    return {normalizeWorldgenResourceId(query)};
  if (world.tagBundle().structures.hasTag(query)) {
    const auto members = world.tagBundle().structures.members(query);
    std::vector<std::string> out;
    out.reserve(members.size());
    for (std::string_view id : members)
      out.emplace_back(id);
    return out;
  }
  const std::string normalizedTag =
      normalizeWorldgenResourceId(query.substr(1));
  std::vector<std::string> visiting;
  std::vector<std::string> out;
  expandStructureTagRecursive(world, normalizedTag, visiting, out);
  return out;
}

std::optional<std::string> pickSetStructureAtChunk(
    const worldgen::StructureSetDefinition &set,
    const std::set<std::string, std::less<>> &wanted,
    const worldgen::NoiseBasedChunkGenerator &nbg,
    worldgen::RandomState &rs,
    const worldgen::ChunkGeneratorStructureState &structState,
    std::int64_t worldSeed, ChunkTicketPos chunkPos) {
  const auto &regs = nbg.registries();
  auto tryStructure = [&](const std::string &id) -> std::optional<std::string> {
    if (!wanted.contains(id))
      return std::nullopt;
    const auto *def = regs.findStructure(id);
    if (!def)
      return std::nullopt;
    const auto start = worldgen::generateStructureStart(
        *def, nbg, rs, structState, worldSeed, chunkPos, nbg.minY(),
        nbg.height());
    if (start && start->isValid())
      return id;
    return std::nullopt;
  };
  if (set.structures.size() == 1)
    return tryStructure(set.structures.front().structureId);
  if (set.structures.empty())
    return std::nullopt;

  std::vector<worldgen::StructureSelectionEntry> options = set.structures;
  worldgen::LegacyRandomSource rng(0);
  worldgen::worldgen_random::setLargeFeatureSeed(rng, worldSeed, chunkPos.x,
                                                 chunkPos.z);
  int totalWeight = 0;
  for (const auto &opt : options)
    totalWeight += opt.weight;
  while (!options.empty() && totalWeight > 0) {
    int roll = rng.nextInt(totalWeight);
    std::size_t idx = 0;
    for (; idx < options.size(); ++idx) {
      roll -= options[idx].weight;
      if (roll < 0)
        break;
    }
    if (idx >= options.size())
      break;
    const auto selected = options[idx];
    const auto *def = regs.findStructure(selected.structureId);
    if (def) {
      const auto start = worldgen::generateStructureStart(
          *def, nbg, rs, structState, worldSeed, chunkPos, nbg.minY(),
          nbg.height());
      if (start && start->isValid()) {
        if (wanted.contains(selected.structureId))
          return selected.structureId;
        return std::nullopt;
      }
    }
    options.erase(options.begin() + static_cast<std::ptrdiff_t>(idx));
    totalWeight -= selected.weight;
  }
  return std::nullopt;
}

int executeLocateStructure(const Context &ctx, Source &src, World &world,
                           const std::string &query) {
  const bool isTag = !query.empty() && query.front() == '#';
  const worldgen::ChunkGenerator *gen = resolveChunkGenerator(ctx, world);
  const worldgen::WorldgenRegistries *regs =
      resolveWorldgenRegistries(world, gen);

  const std::vector<std::string> expanded = expandStructureTagOrId(world, query);
  std::set<std::string, std::less<>> wanted;
  for (const std::string &id : expanded) {
    if (!regs || regs->findStructure(id) != nullptr)
      wanted.insert(id);
  }
  if (wanted.empty()) {
    src.failure(isTag ? "commands.locate.structure.not_found"
                      : "commands.locate.structure.invalid",
                {query});
    return 0;
  }

  const Pos origin = floorBlockPos(src.position);

  if (const auto *nbg =
          dynamic_cast<const worldgen::NoiseBasedChunkGenerator *>(gen)) {
    const std::int64_t worldSeed = resolveWorldSeed(ctx, world);
    worldgen::RandomState &rs = nbg->randomStateForSeed(worldSeed);
    worldgen::ChunkGeneratorStructureState &structState =
        nbg->structureStateForSeed(worldSeed);

    std::vector<const worldgen::StructureSetDefinition *> ringSets;
    std::vector<const worldgen::StructureSetDefinition *> spreadSets;
    for (const auto *set : structState.possibleStructureSets()) {
      bool match = false;
      for (const auto &entry : set->structures) {
        if (wanted.contains(entry.structureId)) {
          match = true;
          break;
        }
      }
      if (!match)
        continue;
      if (set->placement.kind ==
          worldgen::StructurePlacementKind::ConcentricRings) {
        ringSets.push_back(set);
      } else {
        spreadSets.push_back(set);
      }
    }

    if (ringSets.empty() && spreadSets.empty()) {
      src.failure("commands.locate.structure.not_found", {query});
      return 0;
    }

    bool hasNearest = false;
    double bestDistSqr = std::numeric_limits<double>::max();
    Pos bestPos{};
    std::string bestId;

    auto recordCandidate = [&](Pos p, std::string id) {
      const double dx = static_cast<double>(p.x - origin.x);
      const double dz = static_cast<double>(p.z - origin.z);
      const double d2 = dx * dx + dz * dz;
      if (!hasNearest || d2 < bestDistSqr) {
        hasNearest = true;
        bestDistSqr = d2;
        bestPos = p;
        bestId = std::move(id);
      }
    };

    for (const auto *set : ringSets) {
      const auto *positions = structState.getRingPositionsFor(*set);
      if (!positions)
        continue;
      for (const ChunkTicketPos &cpos : *positions) {
        const Pos candidatePos = set->placement.getLocatePos(cpos);
        const double dx = static_cast<double>(candidatePos.x - origin.x);
        const double dz = static_cast<double>(candidatePos.z - origin.z);
        if (hasNearest && (dx * dx + dz * dz) >= bestDistSqr)
          continue;
        if (auto id = pickSetStructureAtChunk(*set, wanted, *nbg, rs,
                                              structState, worldSeed, cpos)) {
          recordCandidate(candidatePos, std::move(*id));
        }
      }
    }

    if (!spreadSets.empty()) {
      const int chunkOriginX = chunkCoord(origin.x);
      const int chunkOriginZ = chunkCoord(origin.z);
      for (int radius = 0; radius <= kMaxStructureSearchRadius; ++radius) {
        bool foundInRadius = false;
        for (const auto *set : spreadSets) {
          const int spacing = std::max(1, set->placement.spacing);
          for (int x = -radius; x <= radius; ++x) {
            const bool xEdge = (x == -radius || x == radius);
            for (int z = -radius; z <= radius; ++z) {
              const bool zEdge = (z == -radius || z == radius);
              if (!xEdge && !zEdge)
                continue;
              const int sectorX = chunkOriginX + spacing * x;
              const int sectorZ = chunkOriginZ + spacing * z;
              const ChunkTicketPos cpos =
                  set->placement.getPotentialStructureChunk(worldSeed, sectorX,
                                                            sectorZ);
              if (!structState.isStructureChunk(*set, cpos.x, cpos.z))
                continue;
              if (auto id = pickSetStructureAtChunk(
                      *set, wanted, *nbg, rs, structState, worldSeed, cpos)) {
                foundInRadius = true;
                recordCandidate(set->placement.getLocatePos(cpos),
                                std::move(*id));
              }
            }
          }
        }
        if (foundInRadius)
          break;
      }
    }

    if (!hasNearest) {
      src.failure("commands.locate.structure.not_found", {query});
      return 0;
    }
    const std::string foundName =
        isTag ? (query + " (" + bestId + ")") : bestId;
    return emitLocateSuccess(src, "commands.locate.structure.success",
                             foundName, bestPos, false, origin);
  }

  // Fallback for standalone worlds without a generator: check ChunkStructureData
  // attached to loaded chunks.
  bool hasNearest = false;
  double bestDistSqr = std::numeric_limits<double>::max();
  Pos bestPos{};
  std::string bestId;
  for (const auto &[_, chunk] : world.chunkMap().worldIndex()) {
    if (!chunk || !chunk->loaded)
      continue;
    const auto *sdata = worldgen::findChunkStructureData(*chunk);
    if (!sdata)
      continue;
    for (const auto &[structId, start] : sdata->starts) {
      if (!start.isValid() || !wanted.contains(structId))
        continue;
      const Pos p{(start.chunkPos.x << 4), 0, (start.chunkPos.z << 4)};
      const double dx = static_cast<double>(p.x - origin.x);
      const double dz = static_cast<double>(p.z - origin.z);
      const double d2 = dx * dx + dz * dz;
      if (!hasNearest || d2 < bestDistSqr) {
        hasNearest = true;
        bestDistSqr = d2;
        bestPos = p;
        bestId = structId;
      }
    }
  }
  if (!hasNearest) {
    src.failure("commands.locate.structure.not_found", {query});
    return 0;
  }
  const std::string foundName = isTag ? (query + " (" + bestId + ")") : bestId;
  return emitLocateSuccess(src, "commands.locate.structure.success", foundName,
                           bestPos, false, origin);
}

// ---------------------------------------------------------------------------
// 3. /place
// ---------------------------------------------------------------------------

class TempRegionWorldBridge {
public:
  TempRegionWorldBridge(World &world, int minCx, int maxCx, int minCz,
                        int maxCz, const worldgen::ChunkStep &step,
                        std::int64_t worldSeed)
      : world_(world), minCx_(minCx), maxCx_(maxCx), minCz_(minCz),
        maxCz_(maxCz), step_(step), worldSeed_(worldSeed) {
    const int strideX = maxCx - minCx + 1;
    const int strideZ = maxCz - minCz + 1;
    protos_.reserve(static_cast<std::size_t>(strideX * strideZ));
    originals_.reserve(static_cast<std::size_t>(strideX * strideZ));
    const int height = world.maxY() - world.minY();
    for (int cz = minCz; cz <= maxCz; ++cz) {
      for (int cx = minCx; cx <= maxCx; ++cx) {
        auto proto =
            std::make_shared<worldgen::ProtoChunk>(ChunkTicketPos{cx, cz},
                                                   world.minY(), height);
        proto->setPersistedStatus(worldgen::ChunkStatusId::Features);
        auto orig = std::make_shared<worldgen::ProtoChunk>(
            ChunkTicketPos{cx, cz}, world.minY(), height);
        if (const WorldChunk *wc = world.chunkMap().findWorldChunk(cx, cz)) {
          const int numSections = std::min(proto->sectionCount(), wc->sectionCount());
          for (int si = 0; si < numSections; ++si) {
            const BlockSection &srcSec = wc->section(si);
            if (!srcSec.hasOnlyAir()) {
              BlockSection &dstProto = proto->section(si);
              BlockSection &dstOrig = orig->section(si);
              for (int cell = 0; cell < kLightVolume; ++cell) {
                const BlockState::Id id = srcSec.get(cell);
                if (id != 0) {
                  dstProto.set(cell, id);
                  dstOrig.set(cell, id);
                }
              }
            }
            if (si < static_cast<int>(wc->biomeSections.size())) {
              proto->biomeSections[static_cast<std::size_t>(si)] =
                  wc->biomeSections[static_cast<std::size_t>(si)];
            }
          }
          static constexpr std::array<HeightmapType, 6> kAllHeightmaps = {
              HeightmapType::WorldSurfaceWG,
              HeightmapType::WorldSurface,
              HeightmapType::OceanFloorWG,
              HeightmapType::OceanFloor,
              HeightmapType::MotionBlocking,
              HeightmapType::MotionBlockingNoLeaves,
          };
          proto->primeHeightmaps(kAllHeightmaps);
        }
        protos_.push_back(std::move(proto));
        originals_.push_back(std::move(orig));
      }
    }
  }

  worldgen::WorldGenRegion makeRegion(int centerCx, int centerCz, int radius) {
    const int stride = radius * 2 + 1;
    std::vector<BaseChunk *> cache(static_cast<std::size_t>(stride * stride),
                                   nullptr);
    std::vector<std::shared_ptr<BaseChunk>> pinned;
    worldgen::ProtoChunk *center = nullptr;
    for (int dz = -radius; dz <= radius; ++dz) {
      for (int dx = -radius; dx <= radius; ++dx) {
        auto p = protoAt(centerCx + dx, centerCz + dz);
        if (!p)
          continue;
        if (dx == 0 && dz == 0)
          center = p.get();
        cache[static_cast<std::size_t>(dz + radius) * stride +
              static_cast<std::size_t>(dx + radius)] = p.get();
        pinned.push_back(p);
      }
    }
    if (!center) {
      throw std::runtime_error("missing center chunk in TempRegionWorldBridge");
    }
    return worldgen::WorldGenRegion(step_, *center, std::move(cache), radius,
                                    worldSeed_, std::move(pinned));
  }

  void commitChanges(int onlyCx = std::numeric_limits<int>::min(),
                     int onlyCz = std::numeric_limits<int>::min()) {
    const bool singleChunk =
        (onlyCx != std::numeric_limits<int>::min() &&
         onlyCz != std::numeric_limits<int>::min());
    for (std::size_t i = 0; i < protos_.size(); ++i) {
      const auto &proto = protos_[i];
      const auto &orig = originals_[i];
      const ChunkTicketPos cpos = proto->pos();
      if (singleChunk && (cpos.x != onlyCx || cpos.z != onlyCz))
        continue;
      if (!world_.isChunkLoaded(cpos.x, cpos.z))
        continue;
      const int baseX = cpos.x << 4;
      const int baseZ = cpos.z << 4;
      const int numSections = proto->sectionCount();
      for (int si = 0; si < numSections; ++si) {
        const auto &pSec = proto->section(si);
        const auto &oSec = orig->section(si);
        const int baseY = static_cast<int>(pSec.sectionY()) << 4;
        for (int ly = 0; ly < 16; ++ly) {
          for (int lz = 0; lz < 16; ++lz) {
            for (int lx = 0; lx < 16; ++lx) {
              const int cell = (ly << 8) | (lz << 4) | lx;
              const BlockState::Id newId = pSec.get(cell);
              if (newId != oSec.get(cell)) {
                world_.setBlock({baseX + lx, baseY + ly, baseZ + lz},
                                BlockState::fromId(newId), 2);
              }
            }
          }
        }
      }
      for (const nbt::Tag &beTag : proto->pendingBlockEntities()) {
        if (!beTag.isCompound())
          continue;
        const nbt::Tag *xt = beTag.get("x");
        const nbt::Tag *yt = beTag.get("y");
        const nbt::Tag *zt = beTag.get("z");
        if (!xt || !yt || !zt || !xt->isInt() || !yt->isInt() || !zt->isInt())
          continue;
        const Pos p{static_cast<int>(xt->asNumber()),
                    static_cast<int>(yt->asNumber()),
                    static_cast<int>(zt->asNumber())};
        if (auto be = loadBlockEntityFromNbt(beTag, world_.getBlock(p))) {
          be->removed = false;
          world_.setBlockEntity(std::move(be));
        }
      }
    }
  }

private:
  std::shared_ptr<worldgen::ProtoChunk> protoAt(int cx, int cz) const noexcept {
    if (cx < minCx_ || cx > maxCx_ || cz < minCz_ || cz > maxCz_)
      return nullptr;
    const std::size_t idx =
        static_cast<std::size_t>(cz - minCz_) *
            static_cast<std::size_t>(maxCx_ - minCx_ + 1) +
        static_cast<std::size_t>(cx - minCx_);
    return protos_[idx];
  }

  World &world_;
  int minCx_;
  int maxCx_;
  int minCz_;
  int maxCz_;
  const worldgen::ChunkStep &step_;
  std::int64_t worldSeed_;
  std::vector<std::shared_ptr<worldgen::ProtoChunk>> protos_;
  std::vector<std::shared_ptr<worldgen::ProtoChunk>> originals_;
};

class DirectWorldFeatureAccess final : public worldgen::FeatureBlockAccess {
public:
  explicit DirectWorldFeatureAccess(World &world) noexcept : world_(world) {}
  int minY() const noexcept override { return world_.minY(); }
  int maxLocalRawBrightness(Pos pos) const override {
    return world_.maxLocalRawBrightness(pos);
  }
  int maxY() const noexcept override { return world_.maxY(); }
  BlockState getBlockState(int x, int y, int z) const noexcept override {
    return world_.getBlock({x, y, z});
  }
  FluidState getFluidState(int x, int y, int z) const noexcept override {
    return fluidStateOf(world_.getBlock({x, y, z}));
  }
  int getHeight(HeightmapType type, int x, int z) const noexcept override {
    return world_.getHeight(type, x, z);
  }
  bool setBlockState(int x, int y, int z, const BlockState &state,
                     int flags) override {
    return world_.isLoaded({x, y, z}) && world_.setBlock({x, y, z}, state, flags);
  }

private:
  World &world_;
};

class EngineRngWrapper final : public worldgen::RandomSource {
public:
  explicit EngineRngWrapper(Random &rng) noexcept : rng_(rng) {}
  worldgen::PositionalRandomFactory forkPositional() override {
    return worldgen::PositionalRandomFactory::legacy(rng_.nextLong());
  }
  void setSeed(std::int64_t seed) override {
    rng_.setSeed(seed);
    gaussian_.reset();
  }
  std::int32_t nextInt() override { return rng_.nextInt(); }
  std::int32_t nextInt(std::int32_t bound) override {
    return rng_.nextInt(bound);
  }
  std::int64_t nextLong() override { return rng_.nextLong(); }
  bool nextBoolean() override { return rng_.nextInt() < 0; }
  float nextFloat() override { return rng_.nextFloat(); }
  double nextDouble() override { return rng_.nextDouble(); }
  double nextGaussian() override { return gaussian_.nextGaussian(*this); }

private:
  Random &rng_;
  worldgen::MarsagliaPolarGaussian gaussian_;
};

const SavedStructureTemplate *findSavedTemplate(const World &world,
                                                std::string_view templateId) {
  if (auto it = world.savedStructureTemplates.find(templateId);
      it != world.savedStructureTemplates.end()) {
    return &it->second;
  }
  if (templateId.starts_with("minecraft:")) {
    if (auto it = world.savedStructureTemplates.find(templateId.substr(10));
        it != world.savedStructureTemplates.end()) {
      return &it->second;
    }
  }
  return nullptr;
}

int executePlaceTemplate(const Context &ctx, Source &src, World &world,
                         const std::string &templateId, Pos pos,
                         TemplateRotation rotation, TemplateMirror mirror,
                         float integrity, int seed, bool strict) {
  const int flags = 2 | (strict ? 816 : 0);
  if (const SavedStructureTemplate *savedTpl =
          findSavedTemplate(world, templateId)) {
    if (savedTpl->blocks.empty() &&
        (savedTpl->size.x <= 0 || savedTpl->size.y <= 0 ||
         savedTpl->size.z <= 0)) {
      src.failure("commands.place.template.failed");
      return 0;
    }
    int minX = pos.x;
    int maxX = pos.x;
    int minZ = pos.z;
    int maxZ = pos.z;
    auto expandCorner = [&](Pos local) {
      const Pos tp = worldgen::StructureTemplate::transformPos(
          local, mirror, rotation, Pos{0, 0, 0});
      minX = std::min(minX, pos.x + tp.x);
      maxX = std::max(maxX, pos.x + tp.x);
      minZ = std::min(minZ, pos.z + tp.z);
      maxZ = std::max(maxZ, pos.z + tp.z);
    };
    if (savedTpl->size.x > 0 && savedTpl->size.z > 0) {
      expandCorner({0, 0, 0});
      expandCorner({savedTpl->size.x - 1, 0, savedTpl->size.z - 1});
    }
    for (const SavedStructureBlock &b : savedTpl->blocks)
      expandCorner(b.pos);

    if (!checkChunksLoaded(world, chunkCoord(minX), chunkCoord(maxX),
                           chunkCoord(minZ), chunkCoord(maxZ))) {
      src.failure("argument.pos.unloaded");
      return 0;
    }

    Random rng(seed);
    for (const SavedStructureBlock &b : savedTpl->blocks) {
      if (b.state.is(Blocks::STRUCTURE_VOID))
        continue;
      if (integrity < 1.0f && rng.nextFloat() > integrity)
        continue;
      const Pos tp = worldgen::StructureTemplate::transformPos(
          b.pos, mirror, rotation, Pos{0, 0, 0});
      const Pos worldPos{pos.x + tp.x, pos.y + tp.y, pos.z + tp.z};
      const BlockState transformed =
          blockTransformApply(b.state, mirror, rotation);
      world.setBlock(worldPos, transformed, flags);
    }
    src.success("commands.place.template.success",
                {templateId, std::to_string(pos.x), std::to_string(pos.y),
                 std::to_string(pos.z)},
                true);
    return 1;
  }

  const worldgen::ChunkGenerator *gen = resolveChunkGenerator(ctx, world);
  const worldgen::WorldgenRegistries *regs =
      resolveWorldgenRegistries(world, gen);
  const worldgen::StructureTemplate *tmpl =
      (regs && regs->templateCache())
          ? regs->templateCache()->getOrLoad(templateId)
          : nullptr;
  if (!tmpl) {
    src.failure("commands.place.template.invalid", {templateId});
    return 0;
  }
  if (tmpl->palettes.empty()) {
    src.failure("commands.place.template.failed");
    return 0;
  }
  const worldgen::BoundingBox bb =
      tmpl->boundingBox(pos, rotation, Pos{0, 0, 0}, mirror);
  if (!checkChunksLoaded(world, chunkCoord(bb.minX), chunkCoord(bb.maxX),
                         chunkCoord(bb.minZ), chunkCoord(bb.maxZ))) {
    src.failure("argument.pos.unloaded");
    return 0;
  }

  Random rng(seed);
  const std::size_t palIdx =
      tmpl->palettes.size() > 1
          ? static_cast<std::size_t>(
                rng.nextInt(static_cast<int>(tmpl->palettes.size())))
          : 0;
  for (const auto &b : tmpl->palettes[palIdx].blocks) {
    if (b.state.is(Blocks::STRUCTURE_VOID))
      continue;
    if (integrity < 1.0f && rng.nextFloat() > integrity)
      continue;
    const Pos tp = worldgen::StructureTemplate::transformPos(
        b.pos, mirror, rotation, Pos{0, 0, 0});
    const Pos worldPos{pos.x + tp.x, pos.y + tp.y, pos.z + tp.z};
    const BlockState transformed =
        blockTransformApply(b.state, mirror, rotation);
    world.setBlock(worldPos, transformed, flags);
  }
  src.success("commands.place.template.success",
              {templateId, std::to_string(pos.x), std::to_string(pos.y),
               std::to_string(pos.z)},
              true);
  return 1;
}

const worldgen::NoiseBasedChunkGenerator *resolveOrMakeNoiseGenerator(
    const worldgen::ChunkGenerator *gen, const World &world,
    const worldgen::WorldgenRegistries &regs, Pos pos,
    std::unique_ptr<worldgen::NoiseBasedChunkGenerator> &owned) {
  if (const auto *nbg =
          dynamic_cast<const worldgen::NoiseBasedChunkGenerator *>(gen)) {
    return nbg;
  }
  worldgen::NoiseGeneratorSettings fallbackNs;
  if (const auto *ns = regs.findNoiseSettings("minecraft:overworld")) {
    fallbackNs = *ns;
  } else if (!regs.noiseSettings().empty()) {
    fallbackNs = regs.noiseSettings().begin()->second;
  } else {
    fallbackNs.id = "minecraft:overworld";
    fallbackNs.minY = world.minY();
    fallbackNs.height = world.maxY() - world.minY();
    fallbackNs.seaLevel = world.seaLevel;
    fallbackNs.defaultBlockState = Blocks::STONE.defaultState();
    fallbackNs.defaultFluidState = Blocks::WATER.defaultState();
  }
  const std::string_view biomeAtPos = world.getBiome(pos);
  const std::string fallbackBiome =
      biomeAtPos.empty() ? std::string("minecraft:plains")
                         : std::string(biomeAtPos);
  owned = std::make_unique<worldgen::NoiseBasedChunkGenerator>(
      regs, std::move(fallbackNs),
      std::make_shared<worldgen::FixedBiomeSource>(fallbackBiome),
      world.minY(), world.maxY() - world.minY());
  return owned.get();
}

int executePlaceFeature(const Context &ctx, Source &src, World &world,
                        const std::string &featureId, Pos pos) {
  const int cx = chunkCoord(pos.x);
  const int cz = chunkCoord(pos.z);
  if (!checkChunksLoaded(world, cx - 1, cx + 1, cz - 1, cz + 1)) {
    src.failure("argument.pos.unloaded");
    return 0;
  }

  worldgen::ChunkGenerator *gen = resolveChunkGenerator(ctx, world);
  const worldgen::WorldgenRegistries *regs =
      resolveWorldgenRegistries(world, gen);
  const worldgen::ConfiguredFeature *cf =
      regs ? regs->findConfiguredFeature(featureId) : nullptr;
  if (!cf) {
    src.failure("commands.place.feature.failed");
    return 0;
  }

  if (cf->kind == worldgen::ConfiguredFeature::Kind::Tree) {
    DirectWorldFeatureAccess access(world);
    EngineRngWrapper rng(world.random);
    if (!worldgen::placeTreeFeature(cf->tree, access, rng, pos)) {
      src.failure("commands.place.feature.failed");
      return 0;
    }
    src.success("commands.place.feature.success",
                {featureId, std::to_string(pos.x), std::to_string(pos.y),
                 std::to_string(pos.z)},
                true);
    return 1;
  }

  std::unique_ptr<worldgen::NoiseBasedChunkGenerator> fallbackGen;
  const auto *nbg =
      resolveOrMakeNoiseGenerator(gen, world, *regs, pos, fallbackGen);
  if (!nbg) {
    src.failure("commands.place.feature.failed");
    return 0;
  }

  const auto &step = worldgen::ChunkPyramid::generationPyramid().getStepTo(
      worldgen::ChunkStatusId::Features);
  const std::int64_t worldSeed = resolveWorldSeed(ctx, world);
  TempRegionWorldBridge bridge(world, cx - 1, cx + 1, cz - 1, cz + 1, step,
                               worldSeed);
  worldgen::WorldGenRegion region = bridge.makeRegion(cx, cz, 1);
  EngineRngWrapper rng(world.random);
  if (!cf->place(region, *nbg, worldSeed, rng, pos)) {
    src.failure("commands.place.feature.failed");
    return 0;
  }
  bridge.commitChanges();
  src.success("commands.place.feature.success",
              {featureId, std::to_string(pos.x), std::to_string(pos.y),
               std::to_string(pos.z)},
              true);
  return 1;
}

int executePlaceStructure(const Context &ctx, Source &src, World &world,
                          const std::string &structureId, Pos pos) {
  worldgen::ChunkGenerator *gen = resolveChunkGenerator(ctx, world);
  const worldgen::WorldgenRegistries *regs =
      resolveWorldgenRegistries(world, gen);
  const auto *nbg =
      dynamic_cast<const worldgen::NoiseBasedChunkGenerator *>(gen);
  if (!nbg || !regs) {
    src.failure("commands.place.structure.failed");
    return 0;
  }
  const worldgen::StructureDefinition *def = regs->findStructure(structureId);
  const auto *templates = regs->templateCache();
  if (!def || !templates) {
    src.failure("commands.place.structure.failed");
    return 0;
  }
  const std::int64_t worldSeed = resolveWorldSeed(ctx, world);
  worldgen::RandomState &rs = nbg->randomStateForSeed(worldSeed);
  worldgen::ChunkGeneratorStructureState &structState =
      nbg->structureStateForSeed(worldSeed);
  const ChunkTicketPos cpos{chunkCoord(pos.x), chunkCoord(pos.z)};
  const auto startOpt = worldgen::generateStructureStart(
      *def, *nbg, rs, structState, worldSeed, cpos, nbg->minY(),
      nbg->height());
  if (!startOpt || !startOpt->isValid()) {
    src.failure("commands.place.structure.failed");
    return 0;
  }

  const worldgen::BoundingBox bb = startOpt->calculateBoundingBox();
  const int minCx = chunkCoord(bb.minX);
  const int maxCx = chunkCoord(bb.maxX);
  const int minCz = chunkCoord(bb.minZ);
  const int maxCz = chunkCoord(bb.maxZ);
  if (!checkChunksLoaded(world, minCx, maxCx, minCz, maxCz)) {
    src.failure("argument.pos.unloaded");
    return 0;
  }

  const auto &step = worldgen::ChunkPyramid::generationPyramid().getStepTo(
      worldgen::ChunkStatusId::Features);
  TempRegionWorldBridge bridge(world, minCx - 1, maxCx + 1, minCz - 1,
                               maxCz + 1, step, worldSeed);
  EngineRngWrapper rng(world.random);
  for (int cz = minCz; cz <= maxCz; ++cz) {
    for (int cx = minCx; cx <= maxCx; ++cx) {
      worldgen::WorldGenRegion region = bridge.makeRegion(cx, cz, 1);
      const worldgen::BoundingBox chunkBounds{
          cx << 4, world.minY(), cz << 4, (cx << 4) + 15, world.maxY(),
          (cz << 4) + 15};
      for (const worldgen::StructurePiece &piece : startOpt->pieces) {
        if (piece.boundingBox.intersects(chunkBounds)) {
          worldgen::placeStructurePieceBlocks(piece, *templates, *regs, region,
                                              chunkBounds, rng);
        }
      }
      bridge.commitChanges(cx, cz);
    }
  }

  src.success("commands.place.structure.success",
              {structureId, std::to_string(pos.x), std::to_string(pos.y),
               std::to_string(pos.z)},
              true);
  return 1;
}

struct JigsawFreeRegion {
  worldgen::BoundingBox outerBox{};
  std::vector<worldgen::BoundingBox> carvedHoles;

  bool fitsWithoutCollision(const worldgen::BoundingBox &target) const noexcept {
    if (target.minX < outerBox.minX || target.maxX > outerBox.maxX ||
        target.minY < outerBox.minY || target.maxY > outerBox.maxY ||
        target.minZ < outerBox.minZ || target.maxZ > outerBox.maxZ) {
      return false;
    }
    for (const auto &hole : carvedHoles) {
      if (target.intersects(hole))
        return false;
    }
    return true;
  }

  void carve(const worldgen::BoundingBox &box) { carvedHoles.push_back(box); }
};

Direction jigsawParseDir(std::string_view token) noexcept {
  if (token == "down")
    return Direction::Down;
  if (token == "up")
    return Direction::Up;
  if (token == "south")
    return Direction::South;
  if (token == "west")
    return Direction::West;
  if (token == "east")
    return Direction::East;
  return Direction::North;
}

Direction jigsawOppositeDir(Direction d) noexcept {
  switch (d) {
  case Direction::Down:
    return Direction::Up;
  case Direction::Up:
    return Direction::Down;
  case Direction::North:
    return Direction::South;
  case Direction::South:
    return Direction::North;
  case Direction::West:
    return Direction::East;
  case Direction::East:
    return Direction::West;
  }
  return Direction::North;
}

Pos jigsawStepPos(Pos p, Direction d) noexcept {
  switch (d) {
  case Direction::Down:
    return {p.x, p.y - 1, p.z};
  case Direction::Up:
    return {p.x, p.y + 1, p.z};
  case Direction::North:
    return {p.x, p.y, p.z - 1};
  case Direction::South:
    return {p.x, p.y, p.z + 1};
  case Direction::West:
    return {p.x - 1, p.y, p.z};
  case Direction::East:
    return {p.x + 1, p.y, p.z};
  }
  return p;
}

int jigsawDirStepY(Direction d) noexcept {
  if (d == Direction::Down)
    return -1;
  if (d == Direction::Up)
    return 1;
  return 0;
}

void jigsawParseOrientation(const BlockState &state, Direction &front,
                            Direction &top) noexcept {
  const std::string_view orient = state.getView("orientation", "north_up");
  const std::size_t sep = orient.find('_');
  if (sep == std::string_view::npos) {
    front = Direction::North;
    top = Direction::Up;
    return;
  }
  front = jigsawParseDir(orient.substr(0, sep));
  top = jigsawParseDir(orient.substr(sep + 1));
}

bool jigsawBlocksCanAttach(const worldgen::JigsawBlockInfo &src,
                           const worldgen::JigsawBlockInfo &dst) {
  Direction sf = Direction::North, st = Direction::Up;
  Direction tf = Direction::North, tt = Direction::Up;
  jigsawParseOrientation(src.info.state, sf, st);
  jigsawParseOrientation(dst.info.state, tf, tt);
  const bool rollable = (src.joint == "rollable");
  return sf == jigsawOppositeDir(tf) && (rollable || st == tt) &&
         normalizeWorldgenResourceId(src.target) ==
             normalizeWorldgenResourceId(dst.name);
}

template <class T>
void jigsawShuffle(std::vector<T> &vec, worldgen::RandomSource &rng) {
  for (int i = static_cast<int>(vec.size()); i > 1; --i) {
    const int j = rng.nextInt(i);
    std::swap(vec[static_cast<std::size_t>(i - 1)],
              vec[static_cast<std::size_t>(j)]);
  }
}

std::vector<Rotation>
jigsawShuffledRotations(worldgen::RandomSource &rng) {
  std::vector<Rotation> rots = {
      Rotation::None, Rotation::Clockwise90,
      Rotation::Clockwise180,
      Rotation::Counterclockwise90};
  jigsawShuffle(rots, rng);
  return rots;
}

const worldgen::StructurePoolElement *
jigsawPickRandomElement(const worldgen::StructureTemplatePool &pool,
                        worldgen::RandomSource &rng) {
  int totalWeight = 0;
  for (const auto &we : pool.elements) {
    if (we.weight > 0)
      totalWeight += we.weight;
  }
  if (totalWeight <= 0)
    return nullptr;
  int roll = rng.nextInt(totalWeight);
  for (const auto &we : pool.elements) {
    if (we.weight <= 0)
      continue;
    roll -= we.weight;
    if (roll < 0)
      return &we.element;
  }
  return nullptr;
}

std::vector<const worldgen::StructurePoolElement *>
jigsawShuffledPoolElements(const worldgen::StructureTemplatePool &pool,
                           worldgen::RandomSource &rng) {
  std::vector<const worldgen::StructurePoolElement *> expanded;
  for (const auto &we : pool.elements) {
    if (we.weight <= 0)
      continue;
    for (int i = 0; i < we.weight; ++i)
      expanded.push_back(&we.element);
  }
  jigsawShuffle(expanded, rng);
  std::vector<const worldgen::StructurePoolElement *> uniqueOrder;
  uniqueOrder.reserve(expanded.size());
  for (const auto *el : expanded) {
    if (std::find(uniqueOrder.begin(), uniqueOrder.end(), el) ==
        uniqueOrder.end()) {
      uniqueOrder.push_back(el);
    }
  }
  return uniqueOrder;
}

worldgen::BoundingBox
jigsawElementBoundingBox(const worldgen::StructurePoolElement &el,
                         const worldgen::StructureTemplateCache &templates,
                         Pos pos, Rotation rot) {
  if (el.kind == worldgen::StructurePoolElement::Kind::Single ||
      el.kind == worldgen::StructurePoolElement::Kind::LegacySingle) {
    if (const auto *tmpl = templates.getOrLoad(el.location)) {
      return tmpl->boundingBox(pos, rot, Pos{0, 0, 0},
                               Mirror::None);
    }
  } else if (el.kind == worldgen::StructurePoolElement::Kind::List &&
             !el.children.empty()) {
    worldgen::BoundingBox box =
        jigsawElementBoundingBox(el.children.front(), templates, pos, rot);
    for (std::size_t i = 1; i < el.children.size(); ++i) {
      if (el.children[i].kind != worldgen::StructurePoolElement::Kind::Empty) {
        box.encapsulate(
            jigsawElementBoundingBox(el.children[i], templates, pos, rot));
      }
    }
    return box;
  }
  return worldgen::BoundingBox{pos.x, pos.y, pos.z, pos.x, pos.y, pos.z};
}

std::vector<worldgen::JigsawBlockInfo>
jigsawElementShuffledJigsaws(const worldgen::StructurePoolElement &el,
                             const worldgen::StructureTemplateCache &templates,
                             Pos pos, Rotation rot,
                             worldgen::RandomSource &rng) {
  std::vector<worldgen::JigsawBlockInfo> out;
  if (el.kind == worldgen::StructurePoolElement::Kind::Single ||
      el.kind == worldgen::StructurePoolElement::Kind::LegacySingle) {
    if (const auto *tmpl = templates.getOrLoad(el.location))
      out = tmpl->getJigsaws(pos, rot);
  } else if (el.kind == worldgen::StructurePoolElement::Kind::Feature) {
    worldgen::JigsawBlockInfo jb;
    jb.info.pos = pos;
    jb.info.state =
        Blocks::JIGSAW.defaultState().with("orientation", "down_south");
    jb.name = "minecraft:bottom";
    jb.target = "minecraft:empty";
    jb.pool = "minecraft:empty";
    jb.finalState = "minecraft:air";
    jb.joint = "rollable";
    out.push_back(std::move(jb));
  } else if (el.kind == worldgen::StructurePoolElement::Kind::List &&
             !el.children.empty()) {
    out = jigsawElementShuffledJigsaws(el.children.front(), templates, pos, rot,
                                       rng);
  }
  jigsawShuffle(out, rng);
  std::stable_sort(out.begin(), out.end(),
                   [](const worldgen::JigsawBlockInfo &a,
                      const worldgen::JigsawBlockInfo &b) {
                     return a.selectionPriority > b.selectionPriority;
                   });
  return out;
}

bool placeJigsawPoolInWorld(const Context &ctx, World &world,
                            const worldgen::ChunkGenerator *gen,
                            const worldgen::WorldgenRegistries &regs,
                            std::string_view poolId,
                            std::string_view targetName, int maxDepth,
                            Pos pos) {
  if (maxDepth < 0)
    return false;
  const int effectiveDepth = std::min(maxDepth, 20);
  const auto *templates = regs.templateCache();
  if (!templates)
    return false;

  const std::string normPool = normalizeWorldgenResourceId(poolId);
  const auto *centerPool = regs.findTemplatePool(normPool);
  if (!centerPool)
    return false;

  worldgen::LegacyRandomSource rng(
      static_cast<std::uint64_t>(world.random.nextLong()));
  const worldgen::StructurePoolElement *centerEl =
      jigsawPickRandomElement(*centerPool, rng);
  if (!centerEl ||
      centerEl->kind == worldgen::StructurePoolElement::Kind::Empty) {
    return false;
  }

  const Rotation centerRot =
      static_cast<Rotation>(rng.nextInt(4));
  Pos anchoredPos = pos;
  if (!targetName.empty()) {
    const std::string normTarget = normalizeWorldgenResourceId(targetName);
    const auto jigsaws = jigsawElementShuffledJigsaws(
        *centerEl, *templates, pos, centerRot, rng);
    bool found = false;
    for (const auto &jb : jigsaws) {
      if (normalizeWorldgenResourceId(jb.name) == normTarget) {
        anchoredPos = jb.info.pos;
        found = true;
        break;
      }
    }
    if (!found)
      return false;
  }

  const Pos localAnchor{anchoredPos.x - pos.x, anchoredPos.y - pos.y,
                        anchoredPos.z - pos.z};
  Pos adjustedPos{pos.x - localAnchor.x, pos.y - localAnchor.y,
                  pos.z - localAnchor.z};
  worldgen::BoundingBox box =
      jigsawElementBoundingBox(*centerEl, *templates, adjustedPos, centerRot);
  const int centerX = (box.maxX + box.minX) / 2;
  const int centerZ = (box.maxZ + box.minZ) / 2;
  constexpr int kCenterGroundLevelDelta = 1;
  const int dyShift = adjustedPos.y - (box.minY + kCenterGroundLevelDelta);
  adjustedPos.y += dyShift;
  box = box.moved(0, dyShift, 0);
  if (box.minY < world.minY() || box.maxY >= world.maxY())
    return false;
  const int centerY = adjustedPos.y + localAnchor.y;

  struct PlacedEntry {
    worldgen::StructurePiece piece;
    const std::vector<worldgen::StructureProcessor> *inlineProcessors = nullptr;
    bool isFeature = false;
  };
  struct NodeState {
    worldgen::BoundingBox box;
    Pos position{};
    Rotation rotation = Rotation::None;
    int groundLevelDelta = 1;
    const worldgen::StructurePoolElement *element = nullptr;
    std::shared_ptr<JigsawFreeRegion> free;
    int depth = 0;
  };

  std::vector<PlacedEntry> placed;
  auto emitElementEntries = [&](const worldgen::StructurePoolElement &el,
                                Pos elPos, int gDelta, Rotation rot,
                                worldgen::BoundingBox bb) {
    auto emitLeaf = [&](const worldgen::StructurePoolElement &leaf,
                        worldgen::BoundingBox leafBB) {
      if (leaf.kind == worldgen::StructurePoolElement::Kind::Single ||
          leaf.kind == worldgen::StructurePoolElement::Kind::LegacySingle) {
        PlacedEntry entry;
        entry.piece.kind = worldgen::StructurePiece::Kind::PoolElement;
        entry.piece.boundingBox = leafBB;
        entry.piece.groundLevelDelta = gDelta;
        entry.piece.rigidProjection = leaf.projectionRigid;
        entry.piece.rotation = rot;
        entry.piece.mirror = Mirror::None;
        entry.piece.position = elPos;
        entry.piece.pivot = Pos{0, 0, 0};
        entry.piece.liquidSettings =
            worldgen::LiquidSettings::ApplyWaterlogging;
        entry.piece.templateId = leaf.location;
        entry.piece.processorListId = leaf.processorListId;
        entry.piece.overwriteAirOnly =
            (leaf.kind == worldgen::StructurePoolElement::Kind::LegacySingle);
        entry.inlineProcessors = &leaf.inlineProcessors;
        placed.push_back(std::move(entry));
      } else if (leaf.kind == worldgen::StructurePoolElement::Kind::Feature) {
        PlacedEntry entry;
        entry.piece.boundingBox = leafBB;
        entry.piece.position = elPos;
        entry.piece.templateId = leaf.location;
        entry.isFeature = true;
        placed.push_back(std::move(entry));
      }
    };
    if (el.kind == worldgen::StructurePoolElement::Kind::List) {
      for (const auto &child : el.children) {
        if (child.kind != worldgen::StructurePoolElement::Kind::Empty) {
          emitLeaf(child,
                   jigsawElementBoundingBox(child, *templates, elPos, rot));
        }
      }
    } else {
      emitLeaf(el, bb);
    }
  };

  emitElementEntries(*centerEl, adjustedPos, kCenterGroundLevelDelta, centerRot,
                     box);

  const auto *nbg =
      dynamic_cast<const worldgen::NoiseBasedChunkGenerator *>(gen);
  const std::int64_t worldSeed = resolveWorldSeed(ctx, world);
  auto sampleGroundHeight = [&](int x, int z, int fallbackY) -> int {
    if (nbg) {
      return nbg->getBaseHeight(x, z, HeightmapType::WorldSurfaceWG,
                                worldSeed);
    }
    const int h = world.getHeight(HeightmapType::WorldSurfaceWG, x, z);
    return h > world.minY() ? h : fallbackY;
  };

  if (effectiveDepth > 0) {
    auto outerFree = std::make_shared<JigsawFreeRegion>();
    outerFree->outerBox = worldgen::BoundingBox{
        centerX - 128, std::max(centerY - 128, world.minY()), centerZ - 128,
        centerX + 128, std::min(centerY + 128, world.maxY() - 1),
        centerZ + 128};
    outerFree->carve(box);

    std::map<int, std::deque<NodeState>, std::greater<int>> placing;
    auto tryChildren = [&](const NodeState &src) {
      const int srcBoxY = src.box.minY;
      const bool srcRigid = src.element->projectionRigid;
      std::shared_ptr<JigsawFreeRegion> insideFree;

      for (const auto &srcJig : jigsawElementShuffledJigsaws(
               *src.element, *templates, src.position, src.rotation, rng)) {
        Direction srcDir = Direction::North, srcTop = Direction::Up;
        jigsawParseOrientation(srcJig.info.state, srcDir, srcTop);
        const Pos srcJigPos = srcJig.info.pos;
        const Pos targetJigPos = jigsawStepPos(srcJigPos, srcDir);
        const int srcJigLocalY = srcJigPos.y - srcBoxY;
        int cachedBaseHeight = std::numeric_limits<int>::min();

        const std::string targetPoolId =
            normalizeWorldgenResourceId(srcJig.pool);
        const auto *targetPool = regs.findTemplatePool(targetPoolId);
        if (!targetPool)
          continue;
        if (targetPool->elements.empty() && targetPoolId != "minecraft:empty")
          continue;
        const std::string fallbackPoolId =
            normalizeWorldgenResourceId(targetPool->fallback);
        const auto *fallbackPool = regs.findTemplatePool(fallbackPoolId);
        if (!fallbackPool && fallbackPoolId != "minecraft:empty")
          continue;

        const bool attachInside =
            src.box.isInside(targetJigPos.x, targetJigPos.y, targetJigPos.z);
        std::shared_ptr<JigsawFreeRegion> childrenFree = src.free;
        if (attachInside) {
          if (!insideFree) {
            insideFree = std::make_shared<JigsawFreeRegion>();
            insideFree->outerBox = src.box;
          }
          childrenFree = insideFree;
        }

        std::vector<const worldgen::StructurePoolElement *> candidates;
        if (src.depth != effectiveDepth) {
          auto mainCands = jigsawShuffledPoolElements(*targetPool, rng);
          candidates.insert(candidates.end(), mainCands.begin(),
                            mainCands.end());
        }
        if (fallbackPool) {
          auto fbCands = jigsawShuffledPoolElements(*fallbackPool, rng);
          candidates.insert(candidates.end(), fbCands.begin(), fbCands.end());
        }

        bool placedThisJigsaw = false;
        for (const worldgen::StructurePoolElement *targetEl : candidates) {
          if (targetEl->kind == worldgen::StructurePoolElement::Kind::Empty)
            break;
          for (Rotation targetRot : jigsawShuffledRotations(rng)) {
            const auto targetJigsaws = jigsawElementShuffledJigsaws(
                *targetEl, *templates, Pos{0, 0, 0}, targetRot, rng);
            for (const auto &targetJig : targetJigsaws) {
              if (!jigsawBlocksCanAttach(srcJig, targetJig))
                continue;
              const Pos targetJigLocal = targetJig.info.pos;
              const Pos rawBoxPos{targetJigPos.x - targetJigLocal.x,
                                  targetJigPos.y - targetJigLocal.y,
                                  targetJigPos.z - targetJigLocal.z};
              const worldgen::BoundingBox rawBB = jigsawElementBoundingBox(
                  *targetEl, *templates, rawBoxPos, targetRot);
              const bool targetRigid = targetEl->projectionRigid;
              const int deltaY =
                  srcJigLocalY - targetJigLocal.y + jigsawDirStepY(srcDir);
              int targetBoxY = 0;
              if (srcRigid && targetRigid) {
                targetBoxY = srcBoxY + deltaY;
              } else {
                if (cachedBaseHeight == std::numeric_limits<int>::min()) {
                  cachedBaseHeight =
                      sampleGroundHeight(srcJigPos.x, srcJigPos.z, pos.y);
                }
                targetBoxY = cachedBaseHeight - targetJigLocal.y;
              }
              const int yOff = targetBoxY - rawBB.minY;
              const worldgen::BoundingBox candBB = rawBB.moved(0, yOff, 0);
              const Pos candPos{rawBoxPos.x, rawBoxPos.y + yOff, rawBoxPos.z};
              if (!childrenFree->fitsWithoutCollision(candBB))
                continue;
              childrenFree->carve(candBB);
              const int targetGDelta =
                  targetRigid ? (src.groundLevelDelta - deltaY) : 1;
              emitElementEntries(*targetEl, candPos, targetGDelta, targetRot,
                                 candBB);
              if (src.depth + 1 <= effectiveDepth) {
                NodeState nextState;
                nextState.box = candBB;
                nextState.position = candPos;
                nextState.rotation = targetRot;
                nextState.groundLevelDelta = targetGDelta;
                nextState.element = targetEl;
                nextState.free = childrenFree;
                nextState.depth = src.depth + 1;
                placing[srcJig.placementPriority].push_back(
                    std::move(nextState));
              }
              placedThisJigsaw = true;
              break;
            }
            if (placedThisJigsaw)
              break;
          }
          if (placedThisJigsaw)
            break;
        }
      }
    };

    NodeState rootNode;
    rootNode.box = box;
    rootNode.position = adjustedPos;
    rootNode.rotation = centerRot;
    rootNode.groundLevelDelta = kCenterGroundLevelDelta;
    rootNode.element = centerEl;
    rootNode.free = outerFree;
    rootNode.depth = 0;
    tryChildren(rootNode);

    while (!placing.empty()) {
      auto it = placing.begin();
      NodeState cur = std::move(it->second.front());
      it->second.pop_front();
      if (it->second.empty())
        placing.erase(it);
      tryChildren(cur);
    }
  }

  if (placed.empty())
    return false;

  int minX = placed.front().piece.boundingBox.minX;
  int maxX = placed.front().piece.boundingBox.maxX;
  int minZ = placed.front().piece.boundingBox.minZ;
  int maxZ = placed.front().piece.boundingBox.maxZ;
  for (const auto &entry : placed) {
    minX = std::min(minX, entry.piece.boundingBox.minX);
    maxX = std::max(maxX, entry.piece.boundingBox.maxX);
    minZ = std::min(minZ, entry.piece.boundingBox.minZ);
    maxZ = std::max(maxZ, entry.piece.boundingBox.maxZ);
  }

  const int minCx = chunkCoord(minX);
  const int maxCx = chunkCoord(maxX);
  const int minCz = chunkCoord(minZ);
  const int maxCz = chunkCoord(maxZ);
  const auto &step = worldgen::ChunkPyramid::generationPyramid().getStepTo(
      worldgen::ChunkStatusId::Features);
  TempRegionWorldBridge bridge(world, minCx - 1, maxCx + 1, minCz - 1,
                               maxCz + 1, step, worldSeed);
  std::unique_ptr<worldgen::NoiseBasedChunkGenerator> fallbackGen;
  const worldgen::NoiseBasedChunkGenerator *effectiveNbg = nullptr;
  for (const auto &entry : placed) {
    if (entry.isFeature) {
      effectiveNbg =
          resolveOrMakeNoiseGenerator(gen, world, regs, pos, fallbackGen);
      break;
    }
  }

  EngineRngWrapper regionRng(world.random);
  for (int cz = minCz; cz <= maxCz; ++cz) {
    for (int cx = minCx; cx <= maxCx; ++cx) {
      if (!world.isChunkLoaded(cx, cz))
        continue;
      worldgen::WorldGenRegion region = bridge.makeRegion(cx, cz, 1);
      const worldgen::BoundingBox chunkBounds{
          cx << 4, world.minY(), cz << 4, (cx << 4) + 15, world.maxY(),
          (cz << 4) + 15};
      for (const auto &entry : placed) {
        if (entry.isFeature) {
          if (chunkCoord(entry.piece.position.x) == cx &&
              chunkCoord(entry.piece.position.z) == cz && effectiveNbg) {
            if (const auto *pf = regs.findPlacedFeature(entry.piece.templateId)) {
              (void)pf->place(region, *effectiveNbg, worldSeed, regionRng,
                              entry.piece.position, false);
            } else if (const auto *cf =
                           regs.findConfiguredFeature(entry.piece.templateId)) {
              (void)cf->place(region, *effectiveNbg, worldSeed, regionRng,
                              entry.piece.position);
            }
          }
          continue;
        }
        if (!entry.piece.boundingBox.intersects(chunkBounds))
          continue;
        if (entry.inlineProcessors && !entry.inlineProcessors->empty()) {
          (void)worldgen::placeStructureTemplateWithCustomProcessors(
              entry.piece.templateId, *entry.inlineProcessors,
              entry.piece.position, entry.piece.rotation, entry.piece.mirror,
              entry.piece.pivot, chunkBounds, entry.piece.liquidSettings,
              *templates, regs, region, regionRng, entry.piece.overwriteAirOnly,
              false, 18, entry.piece.processorListId);
        } else {
          worldgen::placeStructurePieceBlocks(entry.piece, *templates, regs,
                                              region, chunkBounds, regionRng);
        }
      }
    }
  }
  bridge.commitChanges();
  return true;
}

int executePlaceJigsaw(const Context &ctx, Source &src, World &world,
                       const std::string &poolId, const std::string &target,
                       int maxDepth, Pos pos) {
  const int cx = chunkCoord(pos.x);
  const int cz = chunkCoord(pos.z);
  if (!world.isChunkLoaded(cx, cz)) {
    src.failure("argument.pos.unloaded");
    return 0;
  }

  if (const SavedStructureTemplate *savedTpl = findSavedTemplate(world, poolId)) {
    for (const SavedStructureBlock &b : savedTpl->blocks) {
      if (b.state.is(Blocks::STRUCTURE_VOID))
        continue;
      world.setBlock(Pos{pos.x + b.pos.x, pos.y + b.pos.y, pos.z + b.pos.z},
                     b.state, 2);
    }
    src.success("commands.place.jigsaw.success",
                {std::to_string(pos.x), std::to_string(pos.y),
                 std::to_string(pos.z)},
                true);
    return 1;
  }

  const worldgen::ChunkGenerator *gen = resolveChunkGenerator(ctx, world);
  const worldgen::WorldgenRegistries *regs =
      resolveWorldgenRegistries(world, gen);
  if (!regs || !placeJigsawPoolInWorld(ctx, world, gen, *regs, poolId, target,
                                       maxDepth, pos)) {
    src.failure("commands.place.jigsaw.failed");
    return 0;
  }

  src.success("commands.place.jigsaw.success",
              {std::to_string(pos.x), std::to_string(pos.y),
               std::to_string(pos.z)},
              true);
  return 1;
}

// ---------------------------------------------------------------------------
// 4. /reload & /datapack
// ---------------------------------------------------------------------------

DataPackState *resolveDataPacks(const Context &ctx, Source &src) noexcept {
  if (ctx.dataPacks != nullptr)
    return ctx.dataPacks;
  if (World *w = resolveWorld(ctx, src))
    return &w->dataPacks();
  return nullptr;
}

bool invokePackReload(const Context &ctx, DataPackState &packs,
                      std::string *outError = nullptr) {
  if (ctx.reloadCallback)
    return ctx.reloadCallback(packs.enabledPacks, outError);
  if (packs.reloadCallback)
    return packs.reloadCallback(packs.enabledPacks, outError);
  return true;
}

std::string joinPackList(const std::vector<std::string> &packs) {
  std::string out;
  for (std::size_t i = 0; i < packs.size(); ++i) {
    if (i > 0)
      out += ", ";
    out += "[" + packs[i] + "]";
  }
  return out;
}

int executeReload(const Context &ctx, Source &src) {
  DataPackState *packs = resolveDataPacks(ctx, src);
  std::vector<std::string> prevEnabled;
  std::vector<std::string> prevDisabled;
  std::vector<std::string> prevDiscovered;
  std::vector<std::string> candidateEnabled{"vanilla"};
  if (packs) {
    // Aligns with 26.1 ReloadCommand.discoverNewPacks + MinecraftServer.reloadResources:
    // collect newly discovered non-disabled packs into a candidate selection and
    // commit ONLY if the reload succeeds (rolling back cleanly on failure).
    prevEnabled = packs->enabledPacks;
    prevDisabled = packs->disabledPacks;
    prevDiscovered = packs->discoveredPacks;
    candidateEnabled = packs->enabledPacks;
    if (packs->discoverPacks) {
      const auto available = packs->discoverPacks();
      for (const std::string &pack : available) {
        if (!packs->isDisabled(pack) &&
            std::find(candidateEnabled.begin(), candidateEnabled.end(), pack) ==
                candidateEnabled.end()) {
          candidateEnabled.push_back(pack);
        }
      }
    }
    packs->enabledPacks = candidateEnabled;
  }
  std::string err;
  bool ok = true;
  if (ctx.reloadCallback)
    ok = ctx.reloadCallback(candidateEnabled, &err);
  else if (packs && packs->reloadCallback)
    ok = packs->reloadCallback(candidateEnabled, &err);
  if (!ok) {
    if (packs) {
      packs->enabledPacks = std::move(prevEnabled);
      packs->disabledPacks = std::move(prevDisabled);
      packs->discoveredPacks = std::move(prevDiscovered);
    }
    src.failure("commands.reload.failure");
    return 0;
  }
  if (packs) {
    packs->discoveredPacks.erase(
        std::remove_if(packs->discoveredPacks.begin(),
                       packs->discoveredPacks.end(),
                       [&](const std::string &id) {
                         return packs->isEnabled(id) || packs->isDisabled(id);
                       }),
        packs->discoveredPacks.end());
  }
  src.success("commands.reload.success", {}, true);
  return 0;
}

int listEnabledPacks(const Context &ctx, Source &src) {
  DataPackState *packs = resolveDataPacks(ctx, src);
  if (!packs) {
    src.success("commands.datapack.list.enabled.none", {}, false);
    return 0;
  }
  // Refreshes available/unselected discovery view without mutating enabledPacks.
  packs->discoverNewPacks();
  if (packs->enabledPacks.empty()) {
    src.success("commands.datapack.list.enabled.none", {}, false);
    return 0;
  }
  src.success("commands.datapack.list.enabled.success",
              {std::to_string(packs->enabledPacks.size()),
               joinPackList(packs->enabledPacks)},
              false);
  return static_cast<int>(packs->enabledPacks.size());
}

int listAvailablePacks(const Context &ctx, Source &src) {
  DataPackState *packs = resolveDataPacks(ctx, src);
  if (!packs) {
    src.success("commands.datapack.list.available.none", {}, false);
    return 0;
  }
  // Refreshes available/unselected discovery view without mutating enabledPacks
  // or explicitly disabledPacks (DataPackCommand.java:248-267).
  packs->discoverNewPacks();
  const auto available = packs->availableUnselectedPacks();
  if (available.empty()) {
    src.success("commands.datapack.list.available.none", {}, false);
    return 0;
  }
  src.success("commands.datapack.list.available.success",
              {std::to_string(available.size()), joinPackList(available)},
              false);
  return static_cast<int>(available.size());
}

enum class PackInsertMode { Default, First, Last, Before, After };

int executeEnablePack(const Context &ctx, Source &src, const std::string &name,
                      PackInsertMode mode, const std::string &existing) {
  DataPackState *packs = resolveDataPacks(ctx, src);
  if (!packs) {
    src.failure("commands.datapack.unknown", {name});
    return 0;
  }
  packs->discoverNewPacks();
  if (packs->isEnabled(name)) {
    src.failure("commands.datapack.enable.failed", {name});
    return 0;
  }
  auto disIt = std::find(packs->disabledPacks.begin(),
                         packs->disabledPacks.end(), name);
  auto discIt = std::find(packs->discoveredPacks.begin(),
                          packs->discoveredPacks.end(), name);
  if (disIt == packs->disabledPacks.end() &&
      discIt == packs->discoveredPacks.end()) {
    src.failure("commands.datapack.unknown", {name});
    return 0;
  }

  std::size_t insertIdx = packs->enabledPacks.size();
  if (mode == PackInsertMode::First) {
    insertIdx = 0;
  } else if (mode == PackInsertMode::Before || mode == PackInsertMode::After) {
    if (packs->isAvailableUnselected(existing)) {
      src.failure("commands.datapack.disable.failed", {existing});
      return 0;
    }
    auto exIt = std::find(packs->enabledPacks.begin(),
                          packs->enabledPacks.end(), existing);
    if (exIt == packs->enabledPacks.end()) {
      src.failure("commands.datapack.unknown", {existing});
      return 0;
    }
    insertIdx = static_cast<std::size_t>(exIt - packs->enabledPacks.begin()) +
                (mode == PackInsertMode::After ? 1 : 0);
  }

  const auto prevEnabled = packs->enabledPacks;
  const auto prevDisabled = packs->disabledPacks;
  const auto prevDiscovered = packs->discoveredPacks;
  if (disIt != packs->disabledPacks.end())
    packs->disabledPacks.erase(disIt);
  if (discIt != packs->discoveredPacks.end())
    packs->discoveredPacks.erase(discIt);
  packs->enabledPacks.insert(
      packs->enabledPacks.begin() + static_cast<std::ptrdiff_t>(insertIdx),
      name);

  if (!invokePackReload(ctx, *packs)) {
    packs->enabledPacks = prevEnabled;
    packs->disabledPacks = prevDisabled;
    packs->discoveredPacks = prevDiscovered;
    src.failure("commands.reload.failure");
    return 0;
  }
  src.success("commands.datapack.modify.enable", {name}, true);
  return static_cast<int>(packs->enabledPacks.size());
}

int executeDisablePack(const Context &ctx, Source &src,
                       const std::string &name) {
  DataPackState *packs = resolveDataPacks(ctx, src);
  if (!packs) {
    src.failure("commands.datapack.unknown", {name});
    return 0;
  }
  packs->discoverNewPacks();
  if (packs->isAvailableUnselected(name)) {
    src.failure("commands.datapack.disable.failed", {name});
    return 0;
  }
  auto enIt =
      std::find(packs->enabledPacks.begin(), packs->enabledPacks.end(), name);
  if (enIt == packs->enabledPacks.end()) {
    src.failure("commands.datapack.unknown", {name});
    return 0;
  }
  if (packs->isFeaturePack(name)) {
    src.failure("commands.datapack.disable.failed.feature", {name});
    return 0;
  }

  const auto prevEnabled = packs->enabledPacks;
  const auto prevDisabled = packs->disabledPacks;
  const auto prevDiscovered = packs->discoveredPacks;
  packs->enabledPacks.erase(enIt);
  packs->discoveredPacks.erase(
      std::remove(packs->discoveredPacks.begin(), packs->discoveredPacks.end(),
                  name),
      packs->discoveredPacks.end());
  packs->disabledPacks.push_back(name);

  if (!invokePackReload(ctx, *packs)) {
    packs->enabledPacks = prevEnabled;
    packs->disabledPacks = prevDisabled;
    packs->discoveredPacks = prevDiscovered;
    src.failure("commands.reload.failure");
    return 0;
  }
  src.success("commands.datapack.modify.disable", {name}, true);
  return static_cast<int>(packs->enabledPacks.size());
}

// ---------------------------------------------------------------------------
// 5. /trigger
// ---------------------------------------------------------------------------

TriggerStore *resolveTriggers(const Context &ctx, Source &src) noexcept {
  if (ctx.triggers != nullptr)
    return ctx.triggers;
  if (World *w = resolveWorld(ctx, src))
    return &w->triggers();
  return nullptr;
}

std::string resolvePlayerKey(const Source &src, ServerPlayer *&outPlayer) {
  outPlayer = dynamic_cast<ServerPlayer *>(src.entity);
  if (!outPlayer)
    return {};
  if (!outPlayer->username.empty())
    return outPlayer->username;
  return src.name;
}

int executeTrigger(const Context &ctx, Source &src,
                   const std::string &objective, int delta, bool isSet,
                   bool isSimple) {
  ServerPlayer *player = nullptr;
  const std::string playerKey = resolvePlayerKey(src, player);
  if (!player) {
    src.failure("permissions.requires.player");
    return 0;
  }
  TriggerStore *store = resolveTriggers(ctx, src);
  if (!store || !store->hasObjective(objective)) {
    src.failure("commands.trigger.failed.invalid");
    return 0;
  }
  if (!store->isPrimed(playerKey, objective)) {
    src.failure("commands.trigger.failed.unprimed");
    return 0;
  }

  int resultValue = 0;
  if (store->triggerHook) {
    const auto hooked = store->triggerHook(playerKey, objective, delta, isSet);
    if (!hooked) {
      src.failure("commands.trigger.failed.unprimed");
      return 0;
    }
    resultValue = *hooked;
  } else {
    auto objIt = store->objectives.find(objective);
    if (objIt == store->objectives.end()) {
      src.failure("commands.trigger.failed.invalid");
      return 0;
    }
    auto &entry = objIt->second.scores[playerKey];
    if (!entry.primed) {
      src.failure("commands.trigger.failed.unprimed");
      return 0;
    }
    entry.primed = false;
    entry.value = isSet ? delta : (entry.value + delta);
    resultValue = entry.value;
  }

  const std::string display = [&]() -> std::string {
    const auto it = store->objectives.find(objective);
    if (it != store->objectives.end() && !it->second.displayName.empty())
      return it->second.displayName;
    return objective;
  }();

  if (isSimple) {
    src.success("commands.trigger.simple.success", {display}, true);
  } else if (isSet) {
    src.success("commands.trigger.set.success",
                {display, std::to_string(resultValue)}, true);
  } else {
    src.success("commands.trigger.add.success",
                {display, std::to_string(delta)}, true);
  }
  return resultValue;
}

ArgumentBuilder attachPlaceTemplateArgs() {
  return argument("template", Node::ArgumentKind::Identifier)
      .executes([](const Context &ctx, Source &src, const CommandContext &cmd) {
        World *world = resolveWorld(ctx, src);
        if (!world)
          return 0;
        return executePlaceTemplate(ctx, src, *world, cmd.getString("template"),
                                    floorBlockPos(src.position),
                                    TemplateRotation::None,
                                    TemplateMirror::None, 1.0f, 0, false);
      })
      .then(
          argument("pos", Node::ArgumentKind::BlockPos)
              .executes([](const Context &ctx, Source &src,
                           const CommandContext &cmd) {
                World *world = resolveWorld(ctx, src);
                if (!world)
                  return 0;
                return executePlaceTemplate(
                    ctx, src, *world, cmd.getString("template"),
                    cmd.getCoords("pos").resolveBlockPos(src),
                    TemplateRotation::None, TemplateMirror::None, 1.0f, 0,
                    false);
              })
              .then(
                  argument("rotation", Node::ArgumentKind::TemplateRotation)
                      .executes([](const Context &ctx, Source &src,
                                   const CommandContext &cmd) {
                        World *world = resolveWorld(ctx, src);
                        if (!world)
                          return 0;
                        return executePlaceTemplate(
                            ctx, src, *world, cmd.getString("template"),
                            cmd.getCoords("pos").resolveBlockPos(src),
                            cmd.getTemplateRotation("rotation"),
                            TemplateMirror::None, 1.0f, 0, false);
                      })
                      .then(
                          argument("mirror", Node::ArgumentKind::TemplateMirror)
                              .executes([](const Context &ctx, Source &src,
                                           const CommandContext &cmd) {
                                World *world = resolveWorld(ctx, src);
                                if (!world)
                                  return 0;
                                return executePlaceTemplate(
                                    ctx, src, *world, cmd.getString("template"),
                                    cmd.getCoords("pos").resolveBlockPos(src),
                                    cmd.getTemplateRotation("rotation"),
                                    cmd.getTemplateMirror("mirror"), 1.0f, 0,
                                    false);
                              })
                              .then(
                                  argument("integrity",
                                           Node::ArgumentKind::Float)
                                      .bounds(0.0, 1.0)
                                      .executes([](const Context &ctx,
                                                   Source &src,
                                                   const CommandContext &cmd) {
                                        World *world = resolveWorld(ctx, src);
                                        if (!world)
                                          return 0;
                                        return executePlaceTemplate(
                                            ctx, src, *world,
                                            cmd.getString("template"),
                                            cmd.getCoords("pos")
                                                .resolveBlockPos(src),
                                            cmd.getTemplateRotation("rotation"),
                                            cmd.getTemplateMirror("mirror"),
                                            cmd.getFloat("integrity"), 0,
                                            false);
                                      })
                                      .then(
                                          argument("seed",
                                                   Node::ArgumentKind::Integer)
                                              .executes([](const Context &ctx,
                                                           Source &src,
                                                           const CommandContext
                                                               &cmd) {
                                                World *world =
                                                    resolveWorld(ctx, src);
                                                if (!world)
                                                  return 0;
                                                return executePlaceTemplate(
                                                    ctx, src, *world,
                                                    cmd.getString("template"),
                                                    cmd.getCoords("pos")
                                                        .resolveBlockPos(src),
                                                    cmd.getTemplateRotation(
                                                        "rotation"),
                                                    cmd.getTemplateMirror(
                                                        "mirror"),
                                                    cmd.getFloat("integrity"),
                                                    cmd.getInt("seed"), false);
                                              })
                                              .then(
                                                  literal("strict").executes(
                                                      [](const Context &ctx,
                                                         Source &src,
                                                         const CommandContext
                                                             &cmd) {
                                                        World *world =
                                                            resolveWorld(ctx,
                                                                         src);
                                                        if (!world)
                                                          return 0;
                                                        return executePlaceTemplate(
                                                            ctx, src, *world,
                                                            cmd.getString(
                                                                "template"),
                                                            cmd.getCoords("pos")
                                                                .resolveBlockPos(
                                                                    src),
                                                            cmd.getTemplateRotation(
                                                                "rotation"),
                                                            cmd.getTemplateMirror(
                                                                "mirror"),
                                                            cmd.getFloat(
                                                                "integrity"),
                                                            cmd.getInt("seed"),
                                                            true);
                                                      })))))));
}

} // namespace

void registerWorldBorderCommand(Dispatcher &dispatcher) {
  const double kMaxDist = WorldBorder::kMaxSize;
  dispatcher.registerCommand(
      literal("worldborder")
          .requiresPermission(2)
          .then(
              literal("add")
                  .then(argument("distance", Node::ArgumentKind::Double)
                            .bounds(-kMaxDist, kMaxDist)
                            .executes([](const Context &ctx, Source &src,
                                         const CommandContext &cmd) {
                              World *world = resolveWorld(ctx, src);
                              if (!world)
                                return 0;
                              const double d = cmd.getDouble("distance");
                              return executeWorldBorderSetSize(
                                  src, *world,
                                  world->worldBorder().size() + d, 0);
                            })
                            .then(argument("time", Node::ArgumentKind::Time)
                                      .min(0)
                                      .executes([](const Context &ctx,
                                                   Source &src,
                                                   const CommandContext &cmd) {
                                        World *world = resolveWorld(ctx, src);
                                        if (!world)
                                          return 0;
                                        const double d =
                                            cmd.getDouble("distance");
                                        const std::int64_t t =
                                            world->worldBorder().lerpTime() +
                                            cmd.getInt("time");
                                        return executeWorldBorderSetSize(
                                            src, *world,
                                            world->worldBorder().size() + d, t);
                                      }))))
          .then(
              literal("set")
                  .then(argument("distance", Node::ArgumentKind::Double)
                            .bounds(-kMaxDist, kMaxDist)
                            .executes([](const Context &ctx, Source &src,
                                         const CommandContext &cmd) {
                              World *world = resolveWorld(ctx, src);
                              if (!world)
                                return 0;
                              return executeWorldBorderSetSize(
                                  src, *world, cmd.getDouble("distance"), 0);
                            })
                            .then(argument("time", Node::ArgumentKind::Time)
                                      .min(0)
                                      .executes([](const Context &ctx,
                                                   Source &src,
                                                   const CommandContext &cmd) {
                                        World *world = resolveWorld(ctx, src);
                                        if (!world)
                                          return 0;
                                        return executeWorldBorderSetSize(
                                            src, *world,
                                            cmd.getDouble("distance"),
                                            cmd.getInt("time"));
                                      }))))
          .then(literal("center").then(
              argument("pos", Node::ArgumentKind::Vec2)
                  .executes([](const Context &ctx, Source &src,
                               const CommandContext &cmd) {
                    World *world = resolveWorld(ctx, src);
                    if (!world)
                      return 0;
                    return executeWorldBorderCenter(src, *world,
                                                    cmd.getCoords("pos"));
                  })))
          .then(
              literal("damage")
                  .then(literal("amount").then(
                      argument("damagePerBlock", Node::ArgumentKind::Float)
                          .min(0.0)
                          .executes([](const Context &ctx, Source &src,
                                       const CommandContext &cmd) {
                            World *world = resolveWorld(ctx, src);
                            if (!world)
                              return 0;
                            return executeWorldBorderDamageAmount(
                                src, *world, cmd.getFloat("damagePerBlock"));
                          })))
                  .then(literal("buffer").then(
                      argument("distance", Node::ArgumentKind::Float)
                          .min(0.0)
                          .executes([](const Context &ctx, Source &src,
                                       const CommandContext &cmd) {
                            World *world = resolveWorld(ctx, src);
                            if (!world)
                              return 0;
                            return executeWorldBorderDamageBuffer(
                                src, *world, cmd.getFloat("distance"));
                          }))))
          .then(literal("get").executes(
              [](const Context &ctx, Source &src, const CommandContext &) {
                World *world = resolveWorld(ctx, src);
                if (!world)
                  return 0;
                return executeWorldBorderGet(src, *world);
              }))
          .then(
              literal("warning")
                  .then(literal("distance").then(
                      argument("distance", Node::ArgumentKind::Integer)
                          .min(0)
                          .executes([](const Context &ctx, Source &src,
                                       const CommandContext &cmd) {
                            World *world = resolveWorld(ctx, src);
                            if (!world)
                              return 0;
                            return executeWorldBorderWarningDistance(
                                src, *world, cmd.getInt("distance"));
                          })))
                  .then(literal("time").then(
                      argument("time", Node::ArgumentKind::Time)
                          .min(0)
                          .executes([](const Context &ctx, Source &src,
                                       const CommandContext &cmd) {
                            World *world = resolveWorld(ctx, src);
                            if (!world)
                              return 0;
                            return executeWorldBorderWarningTime(
                                src, *world, cmd.getInt("time"));
                          })))));
}

void registerLocateCommand(Dispatcher &dispatcher) {
  dispatcher.registerCommand(
      literal("locate")
          .requiresPermission(2)
          .then(literal("structure")
                    .then(argument("structure",
                                   Node::ArgumentKind::ResourceOrTagKey)
                              .registry("minecraft:worldgen/structure")
                              .executes([](const Context &ctx, Source &src,
                                           const CommandContext &cmd) {
                                World *world = resolveWorld(ctx, src);
                                if (!world)
                                  return 0;
                                return executeLocateStructure(
                                    ctx, src, *world,
                                    cmd.getString("structure"));
                              })))
          .then(literal("biome")
                    .then(argument("biome", Node::ArgumentKind::ResourceOrTag)
                              .registry("minecraft:worldgen/biome")
                              .executes([](const Context &ctx, Source &src,
                                           const CommandContext &cmd) {
                                World *world = resolveWorld(ctx, src);
                                if (!world)
                                  return 0;
                                return executeLocateBiome(
                                    ctx, src, *world, cmd.getString("biome"));
                              })))
          .then(literal("poi").then(
              argument("poi", Node::ArgumentKind::ResourceOrTag)
                  .registry("minecraft:point_of_interest_type")
                  .executes([](const Context &ctx, Source &src,
                               const CommandContext &cmd) {
                    World *world = resolveWorld(ctx, src);
                    if (!world)
                      return 0;
                    return executeLocatePoi(src, *world, cmd.getString("poi"));
                  }))));
}

void registerPlaceCommand(Dispatcher &dispatcher) {
  dispatcher.registerCommand(
      literal("place")
          .requiresPermission(2)
          .then(
              literal("feature")
                  .then(argument("feature", Node::ArgumentKind::ResourceKey)
                            .registry("minecraft:worldgen/configured_feature")
                            .executes([](const Context &ctx, Source &src,
                                         const CommandContext &cmd) {
                              World *world = resolveWorld(ctx, src);
                              if (!world)
                                return 0;
                              return executePlaceFeature(
                                  ctx, src, *world, cmd.getString("feature"),
                                  floorBlockPos(src.position));
                            })
                            .then(argument("pos", Node::ArgumentKind::BlockPos)
                                      .executes([](const Context &ctx,
                                                   Source &src,
                                                   const CommandContext &cmd) {
                                        World *world = resolveWorld(ctx, src);
                                        if (!world)
                                          return 0;
                                        return executePlaceFeature(
                                            ctx, src, *world,
                                            cmd.getString("feature"),
                                            cmd.getCoords("pos")
                                                .resolveBlockPos(src));
                                      }))))
          .then(
              literal("jigsaw")
                  .then(
                      argument("pool", Node::ArgumentKind::ResourceKey)
                          .registry("minecraft:worldgen/template_pool")
                          .then(
                              argument("target",
                                       Node::ArgumentKind::Identifier)
                                  .then(
                                      argument("max_depth",
                                               Node::ArgumentKind::Integer)
                                          .bounds(1, 20)
                                          .executes([](const Context &ctx,
                                                       Source &src,
                                                       const CommandContext
                                                           &cmd) {
                                            World *world =
                                                resolveWorld(ctx, src);
                                            if (!world)
                                              return 0;
                                            return executePlaceJigsaw(
                                                ctx, src, *world,
                                                cmd.getString("pool"),
                                                cmd.getString("target"),
                                                cmd.getInt("max_depth"),
                                                floorBlockPos(src.position));
                                          })
                                          .then(
                                              argument(
                                                  "position",
                                                  Node::ArgumentKind::BlockPos)
                                                  .executes([](const Context &ctx,
                                                               Source &src,
                                                               const CommandContext
                                                                   &cmd) {
                                                    World *world =
                                                        resolveWorld(ctx, src);
                                                    if (!world)
                                                      return 0;
                                                    return executePlaceJigsaw(
                                                        ctx, src, *world,
                                                        cmd.getString("pool"),
                                                        cmd.getString("target"),
                                                        cmd.getInt("max_depth"),
                                                        cmd.getCoords(
                                                               "position")
                                                            .resolveBlockPos(
                                                                src));
                                                  }))))))
          .then(
              literal("structure")
                  .then(
                      argument("structure", Node::ArgumentKind::ResourceKey)
                          .registry("minecraft:worldgen/structure")
                          .executes([](const Context &ctx, Source &src,
                                       const CommandContext &cmd) {
                            World *world = resolveWorld(ctx, src);
                            if (!world)
                              return 0;
                            return executePlaceStructure(
                                ctx, src, *world, cmd.getString("structure"),
                                floorBlockPos(src.position));
                          })
                          .then(argument("pos", Node::ArgumentKind::BlockPos)
                                    .executes([](const Context &ctx,
                                                 Source &src,
                                                 const CommandContext &cmd) {
                                      World *world = resolveWorld(ctx, src);
                                      if (!world)
                                        return 0;
                                      return executePlaceStructure(
                                          ctx, src, *world,
                                          cmd.getString("structure"),
                                          cmd.getCoords("pos").resolveBlockPos(
                                              src));
                                    }))))
          .then(literal("template").then(attachPlaceTemplateArgs())));
}

void registerReloadCommand(Dispatcher &dispatcher) {
  dispatcher.registerCommand(
      literal("reload")
          .requiresPermission(2)
          .executes([](const Context &ctx, Source &src,
                       const CommandContext &) {
            return executeReload(ctx, src);
          }));
}

void registerDataPackCommand(Dispatcher &dispatcher) {
  auto suggestEnabled = [](const Context *ctx, const Source &src,
                           const CommandContext &) -> std::vector<std::string> {
    Source mutableSrc = src;
    const DataPackState *packs =
        ctx ? resolveDataPacks(*ctx, mutableSrc)
            : (src.world ? &src.world->dataPacks() : nullptr);
    return packs ? packs->enabledPacks : std::vector<std::string>{};
  };
  auto suggestDisabled =
      [](const Context *ctx, const Source &src,
         const CommandContext &) -> std::vector<std::string> {
    Source mutableSrc = src;
    const DataPackState *packs =
        ctx ? resolveDataPacks(*ctx, mutableSrc)
            : (src.world ? &src.world->dataPacks() : nullptr);
    return packs ? packs->availableUnselectedPacks()
                 : std::vector<std::string>{};
  };

  dispatcher.registerCommand(
      literal("datapack")
          .requiresPermission(2)
          .then(
              literal("enable").then(
                  argument("name", Node::ArgumentKind::StringQuotable)
                      .suggests(suggestDisabled)
                      .executes([](const Context &ctx, Source &src,
                                   const CommandContext &cmd) {
                        return executeEnablePack(ctx, src,
                                                 cmd.getString("name"),
                                                 PackInsertMode::Default, {});
                      })
                      .then(literal("after").then(
                          argument("existing",
                                   Node::ArgumentKind::StringQuotable)
                              .suggests(suggestEnabled)
                              .executes([](const Context &ctx, Source &src,
                                           const CommandContext &cmd) {
                                return executeEnablePack(
                                    ctx, src, cmd.getString("name"),
                                    PackInsertMode::After,
                                    cmd.getString("existing"));
                              })))
                      .then(literal("before").then(
                          argument("existing",
                                   Node::ArgumentKind::StringQuotable)
                              .suggests(suggestEnabled)
                              .executes([](const Context &ctx, Source &src,
                                           const CommandContext &cmd) {
                                return executeEnablePack(
                                    ctx, src, cmd.getString("name"),
                                    PackInsertMode::Before,
                                    cmd.getString("existing"));
                              })))
                      .then(literal("last").executes(
                          [](const Context &ctx, Source &src,
                             const CommandContext &cmd) {
                            return executeEnablePack(ctx, src,
                                                     cmd.getString("name"),
                                                     PackInsertMode::Last, {});
                          }))
                      .then(literal("first").executes(
                          [](const Context &ctx, Source &src,
                             const CommandContext &cmd) {
                            return executeEnablePack(ctx, src,
                                                     cmd.getString("name"),
                                                     PackInsertMode::First, {});
                          }))))
          .then(
              literal("disable").then(
                  argument("name", Node::ArgumentKind::StringQuotable)
                      .suggests(suggestEnabled)
                      .executes([](const Context &ctx, Source &src,
                                   const CommandContext &cmd) {
                        return executeDisablePack(ctx, src,
                                                  cmd.getString("name"));
                      })))
          .then(literal("list")
                    .executes([](const Context &ctx, Source &src,
                                 const CommandContext &) {
                      return listEnabledPacks(ctx, src) +
                             listAvailablePacks(ctx, src);
                    })
                    .then(literal("available").executes(
                        [](const Context &ctx, Source &src,
                           const CommandContext &) {
                          return listAvailablePacks(ctx, src);
                        }))
                    .then(literal("enabled").executes(
                        [](const Context &ctx, Source &src,
                           const CommandContext &) {
                          return listEnabledPacks(ctx, src);
                        }))));
}

void registerTriggerCommand(Dispatcher &dispatcher) {
  auto suggestPrimed = [](const Context *ctx, const Source &src,
                          const CommandContext &) -> std::vector<std::string> {
    ServerPlayer *player = nullptr;
    const std::string key = resolvePlayerKey(src, player);
    if (!player)
      return {};
    Source mutableSrc = src;
    const TriggerStore *store =
        ctx ? resolveTriggers(*ctx, mutableSrc)
            : (src.world ? &src.world->triggers() : nullptr);
    return store ? store->primedObjectives(key) : std::vector<std::string>{};
  };

  dispatcher.registerCommand(
      literal("trigger").then(
          argument("objective", Node::ArgumentKind::StringWord)
              .suggests(std::move(suggestPrimed))
              .executes([](const Context &ctx, Source &src,
                           const CommandContext &cmd) {
                return executeTrigger(ctx, src, cmd.getString("objective"), 1,
                                      false, true);
              })
              .then(literal("add").then(
                  argument("value", Node::ArgumentKind::Integer)
                      .executes([](const Context &ctx, Source &src,
                                   const CommandContext &cmd) {
                        return executeTrigger(ctx, src,
                                              cmd.getString("objective"),
                                              cmd.getInt("value"), false,
                                              false);
                      })))
              .then(literal("set").then(
                  argument("value", Node::ArgumentKind::Integer)
                      .executes([](const Context &ctx, Source &src,
                                   const CommandContext &cmd) {
                        return executeTrigger(ctx, src,
                                              cmd.getString("objective"),
                                              cmd.getInt("value"), true, false);
                      })))));
}

void registerWorldBorderAndPackCommands(Dispatcher &dispatcher) {
  registerWorldBorderCommand(dispatcher);
  registerLocateCommand(dispatcher);
  registerPlaceCommand(dispatcher);
  registerReloadCommand(dispatcher);
  registerDataPackCommand(dispatcher);
  registerTriggerCommand(dispatcher);
}

} // namespace tuff::command
