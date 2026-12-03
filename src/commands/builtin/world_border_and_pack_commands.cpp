#include "tuff/commands/builtin_commands.hpp"
#include "tuff/commands/command.hpp"
#include "tuff/commands/command_arguments.hpp"
#include "tuff/commands/string_reader.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/block_transform.hpp"
#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/entity/entity.hpp"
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

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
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
    if (!regs || !regs->findBiomeTag(query.substr(1))) {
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
    if (isTag)
      return regs != nullptr && regs->biomeMatches(candidate, query);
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
        outFromOriginY(origin.y, world.minY() + 1, world.maxY() + 1,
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
      const auto &sec = chunk->biomeSections[si];
      if (!sec || sec->palette.empty())
        continue;
      bool paletteMatch = false;
      for (const std::string &entry : sec->palette) {
        if (matchesBiome(entry)) {
          paletteMatch = true;
          break;
        }
      }
      if (!paletteMatch)
        continue;
      const int secBaseY = world.minY() + static_cast<int>(si) * 16;
      for (int qy = 0; qy < 4; ++qy) {
        for (int qz = 0; qz < 4; ++qz) {
          for (int qx = 0; qx < 4; ++qx) {
            const std::uint8_t idx =
                sec->indices[static_cast<std::size_t>((qy * 4 + qz) * 4 + qx)];
            if (idx >= sec->palette.size())
              continue;
            const std::string &b = sec->palette[idx];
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

// TODO: Load data-driven `tags/worldgen/structure/*.json` once extracted into
// `assets/worldgen26_1/tags/worldgen/structure/`. Until then, expand vanilla
// 26.1 structure tags from `StructureTags.java`.
std::vector<std::string> expandStructureTagOrId(std::string_view query) {
  if (query.empty())
    return {};
  if (query.front() != '#')
    return {std::string(query)};
  const std::string_view tag = query.substr(1);
  if (tag == "minecraft:village") {
    return {"minecraft:village_plains", "minecraft:village_desert",
            "minecraft:village_savanna", "minecraft:village_snowy",
            "minecraft:village_taiga"};
  }
  if (tag == "minecraft:eye_of_ender_located")
    return {"minecraft:stronghold"};
  if (tag == "minecraft:mineshaft")
    return {"minecraft:mineshaft", "minecraft:mineshaft_mesa"};
  if (tag == "minecraft:ocean_ruin")
    return {"minecraft:ocean_ruin_cold", "minecraft:ocean_ruin_warm"};
  if (tag == "minecraft:shipwreck")
    return {"minecraft:shipwreck", "minecraft:shipwreck_beached"};
  if (tag == "minecraft:ruined_portal") {
    return {"minecraft:ruined_portal",       "minecraft:ruined_portal_desert",
            "minecraft:ruined_portal_jungle",
            "minecraft:ruined_portal_mountain",
            "minecraft:ruined_portal_nether",
            "minecraft:ruined_portal_ocean",
            "minecraft:ruined_portal_swamp"};
  }
  if (tag == "minecraft:dolphin_located") {
    return {"minecraft:ocean_ruin_cold", "minecraft:ocean_ruin_warm",
            "minecraft:shipwreck", "minecraft:shipwreck_beached"};
  }
  if (tag == "minecraft:on_ocean_explorer_maps")
    return {"minecraft:monument"};
  if (tag == "minecraft:on_woodland_explorer_maps")
    return {"minecraft:mansion"};
  if (tag == "minecraft:on_treasure_maps")
    return {"minecraft:buried_treasure"};
  if (tag == "minecraft:on_trial_chambers_maps")
    return {"minecraft:trial_chambers"};
  if (tag == "minecraft:on_plains_village_maps")
    return {"minecraft:village_plains"};
  if (tag == "minecraft:on_desert_village_maps")
    return {"minecraft:village_desert"};
  if (tag == "minecraft:on_savanna_village_maps")
    return {"minecraft:village_savanna"};
  if (tag == "minecraft:on_snowy_village_maps")
    return {"minecraft:village_snowy"};
  if (tag == "minecraft:on_taiga_village_maps")
    return {"minecraft:village_taiga"};
  if (tag == "minecraft:on_jungle_explorer_maps")
    return {"minecraft:jungle_pyramid"};
  if (tag == "minecraft:on_swamp_explorer_maps")
    return {"minecraft:swamp_hut"};
  if (tag == "minecraft:cats_spawn_in" ||
      tag == "minecraft:cats_spawn_as_black") {
    return {"minecraft:swamp_hut"};
  }
  return {};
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

  const std::vector<std::string> expanded = expandStructureTagOrId(query);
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
            if (si < static_cast<int>(wc->biomeSections.size()) &&
                wc->biomeSections[static_cast<std::size_t>(si)]) {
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

  const auto *nbg =
      dynamic_cast<const worldgen::NoiseBasedChunkGenerator *>(gen);
  std::unique_ptr<worldgen::NoiseBasedChunkGenerator> fallbackGen;
  if (!nbg && regs) {
    const auto *ns = regs->findNoiseSettings("minecraft:overworld");
    if (ns) {
      fallbackGen = std::make_unique<worldgen::NoiseBasedChunkGenerator>(
          *regs, *ns,
          std::make_shared<worldgen::FixedBiomeSource>("minecraft:plains"),
          world.minY(), world.maxY() - world.minY());
      nbg = fallbackGen.get();
    }
  }
  if (!nbg) {
    // TODO: Support non-tree ConfiguredFeature::place without NoiseBasedChunkGenerator.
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

int executePlaceJigsaw(const Context &ctx, Source &src, World &world,
                       const std::string &poolId, const std::string &target,
                       int maxDepth, Pos pos) {
  (void)target;
  (void)maxDepth;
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

  // TODO: Wire full standalone JigsawPlacement.generateJigsaw(pool, target,
  // maxDepth, pos, keepJigsaws=false) once standalone pool placement without a
  // StructureDefinition is extracted from generateJigsawStructureStart.
  const worldgen::ChunkGenerator *gen = resolveChunkGenerator(ctx, world);
  const worldgen::WorldgenRegistries *regs =
      resolveWorldgenRegistries(world, gen);
  const worldgen::StructureTemplatePool *pool =
      regs ? regs->findTemplatePool(poolId) : nullptr;
  const auto *templates = regs ? regs->templateCache() : nullptr;
  if (pool && templates && !pool->elements.empty()) {
    for (const auto &we : pool->elements) {
      if (we.element.kind == worldgen::StructurePoolElement::Kind::Single ||
          we.element.kind ==
              worldgen::StructurePoolElement::Kind::LegacySingle) {
        if (const auto *tmpl = templates->getOrLoad(we.element.location)) {
          if (!tmpl->palettes.empty()) {
            for (const auto &b : tmpl->palettes.front().blocks) {
              if (b.state.is(Blocks::STRUCTURE_VOID) ||
                  b.state.is(Blocks::STRUCTURE_BLOCK)) {
                continue;
              }
              world.setBlock(
                  Pos{pos.x + b.pos.x, pos.y + b.pos.y, pos.z + b.pos.z},
                  b.state, 2);
            }
            src.success("commands.place.jigsaw.success",
                        {std::to_string(pos.x), std::to_string(pos.y),
                         std::to_string(pos.z)},
                        true);
            return 1;
          }
        }
      }
    }
  }

  src.failure("commands.place.jigsaw.failed");
  return 0;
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
  if (packs)
    packs->discoverNewPacks();
  const std::vector<std::string> selected =
      packs ? packs->enabledPacks : std::vector<std::string>{"vanilla"};
  std::string err;
  bool ok = true;
  if (ctx.reloadCallback)
    ok = ctx.reloadCallback(selected, &err);
  else if (packs && packs->reloadCallback)
    ok = packs->reloadCallback(selected, &err);
  if (!ok) {
    src.failure("commands.reload.failure");
    return 0;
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
  packs->discoverNewPacks();
  if (packs->disabledPacks.empty()) {
    src.success("commands.datapack.list.available.none", {}, false);
    return 0;
  }
  src.success("commands.datapack.list.available.success",
              {std::to_string(packs->disabledPacks.size()),
               joinPackList(packs->disabledPacks)},
              false);
  return static_cast<int>(packs->disabledPacks.size());
}

enum class PackInsertMode { Default, First, Last, Before, After };

int executeEnablePack(const Context &ctx, Source &src, const std::string &name,
                      PackInsertMode mode, const std::string &existing) {
  DataPackState *packs = resolveDataPacks(ctx, src);
  if (!packs) {
    src.failure("commands.datapack.unknown", {name});
    return 0;
  }
  if (packs->isEnabled(name)) {
    src.failure("commands.datapack.enable.failed", {name});
    return 0;
  }
  auto disIt = std::find(packs->disabledPacks.begin(),
                         packs->disabledPacks.end(), name);
  if (disIt == packs->disabledPacks.end()) {
    src.failure("commands.datapack.unknown", {name});
    return 0;
  }

  std::size_t insertIdx = packs->enabledPacks.size();
  if (mode == PackInsertMode::First) {
    insertIdx = 0;
  } else if (mode == PackInsertMode::Before || mode == PackInsertMode::After) {
    if (packs->isDisabled(existing)) {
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
  packs->disabledPacks.erase(disIt);
  packs->enabledPacks.insert(
      packs->enabledPacks.begin() + static_cast<std::ptrdiff_t>(insertIdx),
      name);

  if (!invokePackReload(ctx, *packs)) {
    packs->enabledPacks = prevEnabled;
    packs->disabledPacks = prevDisabled;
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
  if (packs->isDisabled(name)) {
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
  packs->enabledPacks.erase(enIt);
  packs->disabledPacks.push_back(name);

  if (!invokePackReload(ctx, *packs)) {
    packs->enabledPacks = prevEnabled;
    packs->disabledPacks = prevDisabled;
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
                                   Node::ArgumentKind::ResourceOrTag)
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
    return packs ? packs->disabledPacks : std::vector<std::string>{};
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
