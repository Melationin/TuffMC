#include "tuff/world/levelgen/structure.hpp"

#include "tuff/core/json.hpp"
#include "tuff/world/block/block_nbt_codec.hpp"
#include "tuff/world/chunk/chunk_section.hpp"
#include "tuff/world/levelgen/biome_source.hpp"
#include "tuff/world/levelgen/noise_router.hpp"
#include "tuff/world/levelgen/proto_chunk.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <exception>
#include <limits>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace tuff::worldgen {
namespace {

constexpr double kPiDouble = 3.14159265358979323846;

int floorDivInt(int a, int b) noexcept {
  const int q = a / b;
  const int r = a % b;
  return (r != 0 && ((a ^ b) < 0)) ? q - 1 : q;
}

std::string normId(std::string_view id) {
  if (id.find(':') != std::string_view::npos)
    return std::string(id);
  return "minecraft:" + std::string(id);
}

JsonVal asObj(JsonVal v, std::string_view ctx) {
  if (!v.isObject())
    throw std::runtime_error("Expected object in " + std::string(ctx));
  return v;
}

JsonVal req(JsonVal obj, const char *key, std::string_view ctx) {
  JsonVal val = obj[key];
  if (!val)
    throw std::runtime_error("Missing '" + std::string(key) + "' in " +
                             std::string(ctx));
  return val;
}

double asNum(JsonVal v, std::string_view ctx) {
  if (!v.isNumber())
    throw std::runtime_error("Expected number in " + std::string(ctx));
  return v.asDouble();
}

int asInt(JsonVal v, std::string_view ctx) {
  return static_cast<int>(asNum(v, ctx));
}

bool asBoolVal(JsonVal v, std::string_view ctx) {
  if (!v.isBool())
    throw std::runtime_error("Expected bool in " + std::string(ctx));
  return v.asBool();
}

std::string asStr(JsonVal v, std::string_view ctx) {
  if (!v.isString())
    throw std::runtime_error("Expected string in " + std::string(ctx));
  return v.asString();
}

double fastInvSqrt(double x) noexcept {
  const double xhalf = 0.5 * x;
  std::uint64_t i = std::bit_cast<std::uint64_t>(x);
  i = 6910469410427058090ULL - (i >> 1);
  x = std::bit_cast<double>(i);
  return x * (1.5 - xhalf * x * x);
}

const std::array<float, 13824> &beardKernel() {
  static const std::array<float, 13824> kKernel = []() {
    std::array<float, 13824> arr{};
    for (int zi = 0; zi < 24; ++zi) {
      for (int xi = 0; xi < 24; ++xi) {
        for (int yi = 0; yi < 24; ++yi) {
          const double dx = static_cast<double>(xi - 12);
          const double dy = static_cast<double>(yi - 12) + 0.5;
          const double dz = static_cast<double>(zi - 12);
          const double distSq = dx * dx + dy * dy + dz * dz;
          arr[static_cast<std::size_t>(zi * 576 + xi * 24 + yi)] =
              static_cast<float>(std::exp(-distSq / 16.0));
        }
      }
    }
    return arr;
  }();
  return kKernel;
}

double getBuryContribution(double dx, double dy, double dz) noexcept {
  const double distance = std::sqrt(dx * dx + dy * dy + dz * dz);
  return worldgen_math::clampedLerp(distance / 6.0, 1.0, 0.0);
}

double getBeardContribution(int dx, int dy, int dz, int yToGround) noexcept {
  const int xi = dx + 12;
  const int yi = dy + 12;
  const int zi = dz + 12;
  if (xi >= 0 && xi < 24 && yi >= 0 && yi < 24 && zi >= 0 && zi < 24) {
    const double dyWithOffset = static_cast<double>(yToGround) + 0.5;
    const double distSq = static_cast<double>(dx) * dx +
                          dyWithOffset * dyWithOffset +
                          static_cast<double>(dz) * dz;
    const double value = -dyWithOffset * fastInvSqrt(distSq / 2.0) / 2.0;
    return value *
           static_cast<double>(
               beardKernel()[static_cast<std::size_t>(zi * 576 + xi * 24 + yi)]);
  }
  return 0.0;
}

int evaluateSpread(SpreadType type, RandomSource &rng, int limit) {
  if (limit <= 0)
    return 0;
  if (type == SpreadType::Triangular) {
    const int a = rng.nextInt(limit);
    const int b = rng.nextInt(limit);
    return (a + b) / 2;
  }
  return rng.nextInt(limit);
}

StructureDefinition::PoolAliasEntry parsePoolAlias(JsonVal v,
                                                   std::string_view ctx) {
  const JsonVal obj = asObj(v, ctx);
  const std::string type = normId(asStr(req(obj, "type", ctx), ctx));
  StructureDefinition::PoolAliasEntry out;
  if (type == "minecraft:direct") {
    out.kind = StructureDefinition::PoolAliasEntry::Kind::Direct;
    out.alias = normId(asStr(req(obj, "alias", ctx), ctx));
    out.target = normId(asStr(req(obj, "target", ctx), ctx));
  } else if (type == "minecraft:random") {
    out.kind = StructureDefinition::PoolAliasEntry::Kind::Random;
    out.alias = normId(asStr(req(obj, "alias", ctx), ctx));
    const JsonVal targets = req(obj, "targets", ctx);
    if (!targets.isArray())
      throw std::runtime_error("Expected targets array in " + std::string(ctx));
    for (JsonVal t : targets.items()) {
      const JsonVal to = asObj(t, ctx);
      out.weighted.push_back(
          {normId(asStr(req(to, "data", ctx), ctx)),
           asInt(req(to, "weight", ctx), ctx)});
    }
  } else if (type == "minecraft:random_group") {
    out.kind = StructureDefinition::PoolAliasEntry::Kind::RandomGroup;
    const JsonVal groups = req(obj, "groups", ctx);
    if (!groups.isArray())
      throw std::runtime_error("Expected groups array in " + std::string(ctx));
    for (JsonVal g : groups.items()) {
      const JsonVal go = asObj(g, ctx);
      StructureDefinition::PoolAliasEntry::GroupEntry ge;
      ge.weight = asInt(req(go, "weight", ctx), ctx);
      const JsonVal dataArr = req(go, "data", ctx);
      if (dataArr.isArray()) {
        for (JsonVal sub : dataArr.items())
          ge.entries.push_back(parsePoolAlias(sub, ctx));
      }
      out.groups.push_back(std::move(ge));
    }
  }
  return out;
}

HeightmapType parseHeightmapTypeStr(std::string_view s) {
  if (s == "WORLD_SURFACE_WG")
    return HeightmapType::WorldSurfaceWG;
  if (s == "WORLD_SURFACE")
    return HeightmapType::WorldSurface;
  if (s == "OCEAN_FLOOR_WG")
    return HeightmapType::OceanFloorWG;
  if (s == "OCEAN_FLOOR")
    return HeightmapType::OceanFloor;
  if (s == "MOTION_BLOCKING")
    return HeightmapType::MotionBlocking;
  if (s == "MOTION_BLOCKING_NO_LEAVES")
    return HeightmapType::MotionBlockingNoLeaves;
  throw std::runtime_error("Unknown HeightmapType: " + std::string(s));
}

} // namespace

DecorationStep parseDecorationStep(std::string_view name) {
  if (name == "raw_generation")
    return DecorationStep::RawGeneration;
  if (name == "lakes")
    return DecorationStep::Lakes;
  if (name == "local_modifications")
    return DecorationStep::LocalModifications;
  if (name == "underground_structures")
    return DecorationStep::UndergroundStructures;
  if (name == "surface_structures")
    return DecorationStep::SurfaceStructures;
  if (name == "strongholds")
    return DecorationStep::Strongholds;
  if (name == "underground_ores")
    return DecorationStep::UndergroundOres;
  if (name == "underground_decoration")
    return DecorationStep::UndergroundDecoration;
  if (name == "fluid_springs")
    return DecorationStep::FluidSprings;
  if (name == "vegetal_decoration")
    return DecorationStep::VegetalDecoration;
  if (name == "top_layer_modification")
    return DecorationStep::TopLayerModification;
  throw std::runtime_error("Unknown DecorationStep: " + std::string(name));
}

TerrainAdjustment parseTerrainAdjustment(std::string_view name) {
  if (name == "none")
    return TerrainAdjustment::None;
  if (name == "bury")
    return TerrainAdjustment::Bury;
  if (name == "beard_thin")
    return TerrainAdjustment::BeardThin;
  if (name == "beard_box")
    return TerrainAdjustment::BeardBox;
  if (name == "encapsulate")
    return TerrainAdjustment::Encapsulate;
  throw std::runtime_error("Unknown TerrainAdjustment: " + std::string(name));
}

BoundingBox BoundingBox::fromCorners(Pos a, Pos b) noexcept {
  return {std::min(a.x, b.x), std::min(a.y, b.y), std::min(a.z, b.z),
          std::max(a.x, b.x), std::max(a.y, b.y), std::max(a.z, b.z)};
}

BoundingBox BoundingBox::orientBox(int footX, int footY, int footZ, int offX,
                                   int offY, int offZ, int width, int height,
                                   int depth, Direction dir) noexcept {
  switch (dir) {
  case Direction::North:
    return {footX + offX, footY + offY, footZ - depth + 1 + offZ,
            footX + width - 1 + offX, footY + height - 1 + offY, footZ + offZ};
  case Direction::West:
    return {footX - depth + 1 + offZ, footY + offY, footZ + offX,
            footX + offZ, footY + height - 1 + offY, footZ + width - 1 + offX};
  case Direction::East:
    return {footX + offZ, footY + offY, footZ + offX,
            footX + depth - 1 + offZ, footY + height - 1 + offY,
            footZ + width - 1 + offX};
  default:
    return {footX + offX, footY + offY, footZ + offZ,
            footX + width - 1 + offX, footY + height - 1 + offY,
            footZ + depth - 1 + offZ};
  }
}

void BoundingBox::encapsulate(const BoundingBox &o) noexcept {
  minX = std::min(minX, o.minX);
  minY = std::min(minY, o.minY);
  minZ = std::min(minZ, o.minZ);
  maxX = std::max(maxX, o.maxX);
  maxY = std::max(maxY, o.maxY);
  maxZ = std::max(maxZ, o.maxZ);
}

void BoundingBox::encapsulate(Pos p) noexcept {
  minX = std::min(minX, p.x);
  minY = std::min(minY, p.y);
  minZ = std::min(minZ, p.z);
  maxX = std::max(maxX, p.x);
  maxY = std::max(maxY, p.y);
  maxZ = std::max(maxZ, p.z);
}

BoundingBox StructureStart::calculateBoundingBox() const noexcept {
  if (pieces.empty())
    return {};
  BoundingBox box = pieces.front().readBoundingBox();
  for (std::size_t i = 1; i < pieces.size(); ++i)
    box.encapsulate(pieces[i].readBoundingBox());
  return terrainAdjustment != TerrainAdjustment::None ? box.inflatedBy(12) : box;
}

std::shared_ptr<Beardifier> Beardifier::empty() {
  static const std::shared_ptr<Beardifier> kEmpty =
      std::make_shared<Beardifier>(std::vector<Rigid>{},
                                   std::vector<JigsawJunction>{},
                                   std::nullopt);
  return kEmpty;
}

std::shared_ptr<Beardifier>
Beardifier::forChunk(const std::vector<const StructureStart *> &starts,
                     ChunkTicketPos chunkPos) {
  if (starts.empty())
    return empty();
  const int chunkStartBlockX = chunkPos.x << 4;
  const int chunkStartBlockZ = chunkPos.z << 4;
  std::vector<Rigid> rigids;
  std::vector<JigsawJunction> junctions;
  std::optional<BoundingBox> anyBox;

  auto include = [&](const BoundingBox &b) {
    if (!anyBox.has_value())
      anyBox = b;
    else
      anyBox->encapsulate(b);
  };

  for (const StructureStart *start : starts) {
    if (!start || start->terrainAdjustment == TerrainAdjustment::None)
      continue;
    for (const StructurePiece &piece : start->pieces) {
      const BoundingBox pieceBox = piece.readBoundingBox();
      const int minBlockX = chunkPos.x * 16 - 12;
      const int minBlockZ = chunkPos.z * 16 - 12;
      if (!pieceBox.intersectsXZ(minBlockX, minBlockZ, minBlockX + 15 + 24,
                                 minBlockZ + 15 + 24))
        continue;
      if (piece.kind == StructurePiece::Kind::PoolElement) {
        if (piece.rigidProjection) {
          rigids.push_back(
              Rigid{pieceBox, start->terrainAdjustment,
                    piece.groundLevelDelta});
          include(pieceBox);
        }
        for (const JigsawJunction &j : piece.junctions) {
          if (j.sourceX > chunkStartBlockX - 12 &&
              j.sourceZ > chunkStartBlockZ - 12 &&
              j.sourceX < chunkStartBlockX + 15 + 12 &&
              j.sourceZ < chunkStartBlockZ + 15 + 12) {
            junctions.push_back(j);
            include(BoundingBox::fromCorners(
                Pos{j.sourceX, j.sourceGroundY, j.sourceZ},
                Pos{j.sourceX, j.sourceGroundY, j.sourceZ}));
          }
        }
      } else {
        rigids.push_back(Rigid{pieceBox, start->terrainAdjustment, 0});
        include(pieceBox);
      }
    }
  }
  if (!anyBox.has_value())
    return empty();
  return std::make_shared<Beardifier>(
      std::move(rigids), std::move(junctions), anyBox->inflatedBy(24));
}

Beardifier::Beardifier(std::vector<Rigid> pieces,
                       std::vector<JigsawJunction> junctions,
                       std::optional<BoundingBox> affectedBox)
    : pieces_(std::move(pieces)), junctions_(std::move(junctions)),
      affectedBox_(affectedBox) {}

double Beardifier::compute(const DensityFunctionContext &ctx) {
  if (!affectedBox_.has_value())
    return 0.0;
  const int blockX = ctx.blockX;
  const int blockY = ctx.blockY;
  const int blockZ = ctx.blockZ;
  if (!affectedBox_->isInside(blockX, blockY, blockZ))
    return 0.0;

  double noiseValue = 0.0;
  for (const Rigid &rigid : pieces_) {
    const BoundingBox &box = rigid.box;
    const int dx = std::max(0, std::max(box.minX - blockX, blockX - box.maxX));
    const int dz = std::max(0, std::max(box.minZ - blockZ, blockZ - box.maxZ));
    if (dx >= 12 || dz >= 12)
      continue;
    const int groundY = box.minY + rigid.groundLevelDelta;
    const int dyToGround = blockY - groundY;

    switch (rigid.terrainAdjustment) {
    case TerrainAdjustment::None:
      break;
    case TerrainAdjustment::Bury: {
      if (dx * dx + dz * dz >= 36)
        break;
      noiseValue +=
          getBuryContribution(static_cast<double>(dx),
                              static_cast<double>(dyToGround) / 2.0,
                              static_cast<double>(dz));
      break;
    }
    case TerrainAdjustment::BeardThin: {
      if (dyToGround >= -12 && dyToGround < 12) {
        noiseValue += getBeardContribution(dx, dyToGround, dz, dyToGround) * 0.8;
      }
      break;
    }
    case TerrainAdjustment::BeardBox: {
      const int dy = std::max(0, std::max(groundY - blockY, blockY - box.maxY));
      if (dy < 12) {
        noiseValue += getBeardContribution(dx, dy, dz, dyToGround) * 0.8;
      }
      break;
    }
    case TerrainAdjustment::Encapsulate: {
      const int dy = std::max(0, std::max(box.minY - blockY, blockY - box.maxY));
      if (dx * dx + dy * dy + dz * dz >= 144)
        break;
      noiseValue += getBuryContribution(static_cast<double>(dx) / 2.0,
                                        static_cast<double>(dy) / 2.0,
                                        static_cast<double>(dz) / 2.0) *
                    0.8;
      break;
    }
    }
  }

  for (const JigsawJunction &j : junctions_) {
    const int dx = blockX - j.sourceX;
    if (static_cast<unsigned>(dx + 12) >= 24u)
      continue;
    const int dz = blockZ - j.sourceZ;
    if (static_cast<unsigned>(dz + 12) >= 24u)
      continue;
    const int dy = blockY - j.sourceGroundY;
    if (static_cast<unsigned>(dy + 12) >= 24u)
      continue;
    noiseValue += getBeardContribution(dx, dy, dz, dy) * 0.4;
  }
  return noiseValue;
}

void Beardifier::fillArray(double *output, std::size_t count,
                           DensityContextProvider &provider) {
  if (!affectedBox_.has_value()) {
    std::fill_n(output, count, 0.0);
    return;
  }
  int minX = 0, minY = 0, minZ = 0, maxX = 0, maxY = 0, maxZ = 0;
  if (provider.cellBounds(minX, minY, minZ, maxX, maxY, maxZ)) {
    if (maxX < affectedBox_->minX || minX > affectedBox_->maxX ||
        maxY < affectedBox_->minY || minY > affectedBox_->maxY ||
        maxZ < affectedBox_->minZ || minZ > affectedBox_->maxZ) {
      std::fill_n(output, count, 0.0);
      return;
    }
    constexpr std::size_t kStackCap = 32;
    const Rigid *pieceStack[kStackCap];
    const JigsawJunction *juncStack[kStackCap];
    std::vector<const Rigid *> pieceHeap;
    std::vector<const JigsawJunction *> juncHeap;
    const Rigid **activePieces = pieceStack;
    std::size_t nPieces = 0;
    for (const Rigid &rigid : pieces_) {
      if (rigid.terrainAdjustment == TerrainAdjustment::None)
        continue;
      const BoundingBox &box = rigid.box;
      if (maxX < box.minX - 11 || minX > box.maxX + 11 ||
          maxZ < box.minZ - 11 || minZ > box.maxZ + 11) {
        continue;
      }
      const int groundY = box.minY + rigid.groundLevelDelta;
      if (rigid.terrainAdjustment == TerrainAdjustment::BeardThin) {
        if (maxY < groundY - 12 || minY > groundY + 11)
          continue;
      } else if (rigid.terrainAdjustment == TerrainAdjustment::BeardBox) {
        if (maxY < groundY - 11 || minY > box.maxY + 11)
          continue;
      } else if (rigid.terrainAdjustment == TerrainAdjustment::Encapsulate) {
        if (maxY < box.minY - 11 || minY > box.maxY + 11)
          continue;
      }
      if (nPieces < kStackCap && pieceHeap.empty()) {
        pieceStack[nPieces++] = &rigid;
      } else {
        if (pieceHeap.empty())
          pieceHeap.assign(pieceStack, pieceStack + nPieces);
        pieceHeap.push_back(&rigid);
        activePieces = pieceHeap.data();
        nPieces = pieceHeap.size();
      }
    }
    const JigsawJunction **activeJuncs = juncStack;
    std::size_t nJuncs = 0;
    for (const JigsawJunction &j : junctions_) {
      if (maxX < j.sourceX - 12 || minX > j.sourceX + 11 ||
          maxZ < j.sourceZ - 12 || minZ > j.sourceZ + 11 ||
          maxY < j.sourceGroundY - 12 || minY > j.sourceGroundY + 11) {
        continue;
      }
      if (nJuncs < kStackCap && juncHeap.empty()) {
        juncStack[nJuncs++] = &j;
      } else {
        if (juncHeap.empty())
          juncHeap.assign(juncStack, juncStack + nJuncs);
        juncHeap.push_back(&j);
        activeJuncs = juncHeap.data();
        nJuncs = juncHeap.size();
      }
    }
    if (nPieces == 0 && nJuncs == 0) {
      std::fill_n(output, count, 0.0);
      return;
    }
    for (std::size_t i = 0; i < count; ++i) {
      const DensityFunctionContext ctx = provider.forIndex(static_cast<int>(i));
      const int blockX = ctx.blockX;
      const int blockY = ctx.blockY;
      const int blockZ = ctx.blockZ;
      if (!affectedBox_->isInside(blockX, blockY, blockZ)) {
        output[i] = 0.0;
        continue;
      }
      double noiseValue = 0.0;
      for (std::size_t p = 0; p < nPieces; ++p) {
        const Rigid &rigid = *activePieces[p];
        const BoundingBox &box = rigid.box;
        const int dx =
            std::max(0, std::max(box.minX - blockX, blockX - box.maxX));
        const int dz =
            std::max(0, std::max(box.minZ - blockZ, blockZ - box.maxZ));
        if (dx >= 12 || dz >= 12)
          continue;
        const int groundY = box.minY + rigid.groundLevelDelta;
        const int dyToGround = blockY - groundY;
        switch (rigid.terrainAdjustment) {
        case TerrainAdjustment::None:
          break;
        case TerrainAdjustment::Bury:
          if (dx * dx + dz * dz < 36) {
            noiseValue +=
                getBuryContribution(static_cast<double>(dx),
                                    static_cast<double>(dyToGround) / 2.0,
                                    static_cast<double>(dz));
          }
          break;
        case TerrainAdjustment::BeardThin:
          if (dyToGround >= -12 && dyToGround < 12) {
            noiseValue +=
                getBeardContribution(dx, dyToGround, dz, dyToGround) * 0.8;
          }
          break;
        case TerrainAdjustment::BeardBox: {
          const int dy =
              std::max(0, std::max(groundY - blockY, blockY - box.maxY));
          if (dy < 12) {
            noiseValue += getBeardContribution(dx, dy, dz, dyToGround) * 0.8;
          }
          break;
        }
        case TerrainAdjustment::Encapsulate: {
          const int dy =
              std::max(0, std::max(box.minY - blockY, blockY - box.maxY));
          if (dx * dx + dy * dy + dz * dz < 144) {
            noiseValue +=
                getBuryContribution(static_cast<double>(dx) / 2.0,
                                    static_cast<double>(dy) / 2.0,
                                    static_cast<double>(dz) / 2.0) *
                0.8;
          }
          break;
        }
        }
      }
      for (std::size_t ji = 0; ji < nJuncs; ++ji) {
        const JigsawJunction &j = *activeJuncs[ji];
        const int dx = blockX - j.sourceX;
        if (static_cast<unsigned>(dx + 12) >= 24u)
          continue;
        const int dz = blockZ - j.sourceZ;
        if (static_cast<unsigned>(dz + 12) >= 24u)
          continue;
        const int dy = blockY - j.sourceGroundY;
        if (static_cast<unsigned>(dy + 12) >= 24u)
          continue;
        noiseValue += getBeardContribution(dx, dy, dz, dy) * 0.4;
      }
      output[i] = noiseValue;
    }
    return;
  }
  for (std::size_t i = 0; i < count; ++i)
    output[i] = compute(provider.forIndex(static_cast<int>(i)));
}

ChunkTicketPos StructurePlacementConfig::getPotentialStructureChunk(
    std::int64_t worldSeed, int sourceX, int sourceZ) const noexcept {
  const int spacedGridX = floorDivInt(sourceX, spacing);
  const int spacedGridZ = floorDivInt(sourceZ, spacing);
  LegacyRandomSource random(0);
  worldgen_random::setLargeFeatureWithSalt(random, worldSeed, spacedGridX,
                                           spacedGridZ, salt);
  const int limit = spacing - separation;
  const int spreadX = evaluateSpread(spreadType, random, limit);
  const int spreadZ = evaluateSpread(spreadType, random, limit);
  return {spacedGridX * spacing + spreadX, spacedGridZ * spacing + spreadZ};
}

bool StructurePlacementConfig::applyAdditionalChunkRestrictions(
    int sourceX, int sourceZ, std::int64_t worldSeed) const noexcept {
  if (!(frequency < 1.0f))
    return true;
  LegacyRandomSource random(0);
  switch (frequencyReductionMethod) {
  case FrequencyReductionMethod::Default:
    worldgen_random::setLargeFeatureWithSalt(random, worldSeed, salt, sourceX,
                                             sourceZ);
    return random.nextFloat() < frequency;
  case FrequencyReductionMethod::LegacyType1: {
    const int cx = sourceX >> 4;
    const int cz = sourceZ >> 4;
    const std::int64_t s = static_cast<std::int64_t>(
        static_cast<std::uint64_t>(cx) ^
        (static_cast<std::uint64_t>(cz) << 4) ^
        static_cast<std::uint64_t>(worldSeed));
    random.setSeed(s);
    (void)random.nextInt();
    return random.nextInt(static_cast<int>(1.0f / frequency)) == 0;
  }
  case FrequencyReductionMethod::LegacyType2:
    worldgen_random::setLargeFeatureWithSalt(random, worldSeed, sourceX,
                                             sourceZ, 10387320);
    return random.nextFloat() < frequency;
  case FrequencyReductionMethod::LegacyType3:
    worldgen_random::setLargeFeatureSeed(random, worldSeed, sourceX, sourceZ);
    return random.nextDouble() < static_cast<double>(frequency);
  }
  return true;
}

ChunkGeneratorStructureState::ChunkGeneratorStructureState(
    std::int64_t levelSeed, std::int64_t concentricRingsSeed,
    const WorldgenRegistries &registries, const BiomeSource &biomeSource,
    const ClimateSampler &sampler, bool includeConcentricRings)
    : levelSeed_(levelSeed), concentricRingsSeed_(concentricRingsSeed),
      includeConcentricRings_(includeConcentricRings),
      registries_(registries), biomeSource_(biomeSource), sampler_(sampler) {
  const auto possibleList = biomeSource_.possibleBiomes();
  const std::set<std::string> possibleSet(possibleList.begin(),
                                          possibleList.end());
  for (const auto &[setId, setDef] : registries_.structureSets()) {
    (void)setId;
    if (!includeConcentricRings_ &&
        setDef.placement.kind == StructurePlacementKind::ConcentricRings) {
      continue;
    }
    bool matchesAny = false;
    for (const auto &entry : setDef.structures) {
      const StructureDefinition *sDef =
          registries_.findStructure(entry.structureId);
      if (!sDef)
        continue;
      for (const auto &sel : sDef->biomeSelectors) {
        for (const auto &b : possibleSet) {
          if (registries_.biomeMatches(b, sel)) {
            matchesAny = true;
            break;
          }
        }
        if (matchesAny)
          break;
      }
      if (matchesAny)
        break;
    }
    if (matchesAny)
      possibleStructureSets_.push_back(&setDef);
  }
}

void ChunkGeneratorStructureState::ensureStructuresGenerated() const {
  std::lock_guard<std::mutex> lock(mutex_);
  if (generated_)
    return;
  for (const StructureSetDefinition *set : possibleStructureSets_) {
    if (set->placement.kind == StructurePlacementKind::ConcentricRings) {
      ringPositions_.emplace(set->id, generateRingPositions(set->placement));
    }
  }
  generated_ = true;
}

std::vector<ChunkTicketPos>
ChunkGeneratorStructureState::generateRingPositions(
    const StructurePlacementConfig &placement) const {
  if (placement.count == 0)
    return {};
  const int distance = placement.distance;
  const int count = placement.count;
  int spread = placement.spread;

  LegacyRandomSource random(0);
  random.setSeed(concentricRingsSeed_);
  double angle = random.nextDouble() * kPiDouble * 2.0;
  int positionInCircle = 0;
  int circle = 0;

  // 预先把生物群系选择器编译成整数位掩码，避免 41 万个采样点每次都做字符串查找。
  std::vector<std::uint64_t> preferredMask;
  const bool hasMask = registries_.buildBiomeSelectorMask(
      std::span<const std::string>(&placement.preferredBiomesSelector, 1),
      preferredMask);
  auto preferredPred = [&](std::string_view biome) {
    if (!hasMask)
      return registries_.biomeMatches(biome, placement.preferredBiomesSelector);
    return WorldgenRegistries::biomeMatchesMask(registries_.findBiomeId(biome),
                                                preferredMask);
  };

  // 对齐 26.1 ChunkGeneratorStructureState.generateRingPositions：
  // 先在主循环中按固定顺序派生子随机源，再把 128 个独立的大半径群系搜索并行执行；
  // 每个搜索只读写自己的 RandomSource，结果按原索引收集，保持与原版一致的确定性。
  struct RingSearchTask {
    int initialX = 0;
    int initialZ = 0;
    LegacyRandomSource rng{0};
  };
  std::vector<RingSearchTask> tasks;
  tasks.reserve(static_cast<std::size_t>(count));
  for (int i = 0; i < count; ++i) {
    const double dist = 4.0 * distance + distance * circle * 6.0 +
                        (random.nextDouble() - 0.5) * (distance * 2.5);
    RingSearchTask task;
    task.initialX = static_cast<int>(std::llround(std::cos(angle) * dist));
    task.initialZ = static_cast<int>(std::llround(std::sin(angle) * dist));
    task.rng = random.fork();
    tasks.push_back(std::move(task));

    angle += (kPiDouble * 2.0) / static_cast<double>(spread);
    if (++positionInCircle == spread) {
      ++circle;
      positionInCircle = 0;
      spread += 2 * spread / (circle + 1);
      spread = std::min(spread, count - i);
      angle += random.nextDouble() * kPiDouble * 2.0;
    }
  }

  std::vector<ChunkTicketPos> positions(tasks.size());
  std::vector<std::exception_ptr> failures(tasks.size());
  auto runTask = [&](std::size_t index) noexcept {
    try {
      RingSearchTask &task = tasks[index];
      const auto found = biomeSource_.findBiomeHorizontal(
          (task.initialX << 4) + 8, 0, (task.initialZ << 4) + 8, 112,
          preferredPred, task.rng, sampler_);
      positions[index] =
          found.has_value()
              ? ChunkTicketPos{found->pos.x >> 4, found->pos.z >> 4}
              : ChunkTicketPos{task.initialX, task.initialZ};
    } catch (...) {
      failures[index] = std::current_exception();
    }
  };

  const std::size_t hardware =
      std::max(1u, std::thread::hardware_concurrency());
  const std::size_t workerCount = std::min<std::size_t>(hardware, tasks.size());
  if (workerCount <= 1) {
    for (std::size_t i = 0; i < tasks.size(); ++i)
      runTask(i);
  } else {
    std::atomic<std::size_t> next{0};
    std::vector<std::thread> workers;
    workers.reserve(workerCount - 1);
    auto workerLoop = [&]() {
      for (;;) {
        const std::size_t index = next.fetch_add(1, std::memory_order_relaxed);
        if (index >= tasks.size())
          return;
        runTask(index);
      }
    };
    for (std::size_t w = 1; w < workerCount; ++w)
      workers.emplace_back(workerLoop);
    workerLoop();
    for (std::thread &worker : workers)
      worker.join();
  }
  for (const std::exception_ptr &failure : failures) {
    if (failure)
      std::rethrow_exception(failure);
  }
  return positions;
}

const std::vector<ChunkTicketPos> *
ChunkGeneratorStructureState::getRingPositionsFor(
    const StructureSetDefinition &set) const {
  ensureStructuresGenerated();
  auto it = ringPositions_.find(set.id);
  return it == ringPositions_.end() ? nullptr : &it->second;
}

bool ChunkGeneratorStructureState::isStructureChunk(
    const StructureSetDefinition &set, int chunkX, int chunkZ) const {
  bool isPlacement = false;
  if (set.placement.kind == StructurePlacementKind::ConcentricRings) {
    const auto *list = getRingPositionsFor(set);
    if (list) {
      const ChunkTicketPos target{chunkX, chunkZ};
      isPlacement =
          std::find(list->begin(), list->end(), target) != list->end();
    }
  } else {
    const ChunkTicketPos p =
        set.placement.getPotentialStructureChunk(levelSeed_, chunkX, chunkZ);
    isPlacement = (p.x == chunkX && p.z == chunkZ);
  }
  if (!isPlacement)
    return false;
  if (!set.placement.applyAdditionalChunkRestrictions(chunkX, chunkZ,
                                                      levelSeed_)) {
    return false;
  }
  if (set.placement.exclusionZone.has_value()) {
    if (hasStructureChunkInRange(set.placement.exclusionZone->otherSetId,
                                 chunkX, chunkZ,
                                 set.placement.exclusionZone->chunkCount)) {
      return false;
    }
  }
  return true;
}

bool ChunkGeneratorStructureState::hasStructureChunkInRange(
    std::string_view structureSetId, int chunkX, int chunkZ, int range) const {
  const StructureSetDefinition *otherSet =
      registries_.findStructureSet(structureSetId);
  if (!otherSet)
    return false;
  for (int tx = chunkX - range; tx <= chunkX + range; ++tx) {
    for (int tz = chunkZ - range; tz <= chunkZ + range; ++tz) {
      if (isStructureChunk(*otherSet, tx, tz))
        return true;
    }
  }
  return false;
}

StructureDefinition parseStructureDefinitionJson(JsonVal v,
                                                 std::string_view id) {
  const JsonVal obj = asObj(v, id);
  StructureDefinition def;
  def.id = normId(id);
  const std::string type = normId(asStr(req(obj, "type", id), id));
  if (type == "minecraft:jigsaw") {
    def.type = StructureType::Jigsaw;
    def.terrainAdjustment = TerrainAdjustment::None;
  } else if (type == "minecraft:buried_treasure") {
    def.type = StructureType::BuriedTreasure;
  } else if (type == "minecraft:desert_pyramid") {
    def.type = StructureType::DesertPyramid;
  } else if (type == "minecraft:end_city") {
    def.type = StructureType::EndCity;
  } else if (type == "minecraft:fortress") {
    def.type = StructureType::Fortress;
  } else if (type == "minecraft:igloo") {
    def.type = StructureType::Igloo;
  } else if (type == "minecraft:jungle_temple") {
    def.type = StructureType::JungleTemple;
  } else if (type == "minecraft:mineshaft") {
    def.type = StructureType::Mineshaft;
  } else if (type == "minecraft:nether_fossil") {
    def.type = StructureType::NetherFossil;
  } else if (type == "minecraft:ocean_monument") {
    def.type = StructureType::OceanMonument;
  } else if (type == "minecraft:ocean_ruin") {
    def.type = StructureType::OceanRuin;
  } else if (type == "minecraft:ruined_portal") {
    def.type = StructureType::RuinedPortal;
  } else if (type == "minecraft:shipwreck") {
    def.type = StructureType::Shipwreck;
  } else if (type == "minecraft:stronghold") {
    def.type = StructureType::Stronghold;
  } else if (type == "minecraft:swamp_hut") {
    def.type = StructureType::SwampHut;
  } else if (type == "minecraft:woodland_mansion") {
    def.type = StructureType::WoodlandMansion;
  } else {
    throw std::runtime_error("Unknown structure type '" + type + "' in " +
                             std::string(id));
  }

  const JsonVal biomesVal = req(obj, "biomes", id);
  if (biomesVal.isString()) {
    const std::string s = biomesVal.asString();
    def.biomeSelectors.push_back(
        (!s.empty() && s.front() == '#') ? ("#" + normId(s.substr(1)))
                                         : normId(s));
  } else if (biomesVal.isArray()) {
    for (JsonVal el : biomesVal.items()) {
      const std::string s = asStr(el, id);
      def.biomeSelectors.push_back(
          (!s.empty() && s.front() == '#') ? ("#" + normId(s.substr(1)))
                                           : normId(s));
    }
  }
  def.step = parseDecorationStep(asStr(req(obj, "step", id), id));
  if (JsonVal x = obj["terrain_adaptation"])
    def.terrainAdjustment = parseTerrainAdjustment(asStr(x, id));

  if (def.type == StructureType::Jigsaw) {
    def.startPool = normId(asStr(req(obj, "start_pool", id), id));
    if (JsonVal x = obj["start_jigsaw_name"])
      def.startJigsawName = normId(asStr(x, id));
    def.size = asInt(req(obj, "size", id), id);
    def.startHeight = parseHeightProviderJson(req(obj, "start_height", id), id);
    def.useExpansionHack =
        asBoolVal(req(obj, "use_expansion_hack", id), id);
    if (JsonVal x = obj["project_start_to_heightmap"]) {
      def.projectStartToHeightmap = parseHeightmapTypeStr(asStr(x, id));
    }
    if (JsonVal md = obj["max_distance_from_center"]) {
      if (md.isNumber()) {
        def.maxDistanceHorizontal = asInt(md, id);
        def.maxDistanceVertical = def.maxDistanceHorizontal;
      } else if (md.isObject()) {
        def.maxDistanceHorizontal = asInt(req(md, "horizontal", id), id);
        if (JsonVal vVal = md["vertical"])
          def.maxDistanceVertical = asInt(vVal, id);
      }
    }
    if (JsonVal dp = obj["dimension_padding"]) {
      if (dp.isNumber()) {
        def.dimensionPaddingBottom = asInt(dp, id);
        def.dimensionPaddingTop = def.dimensionPaddingBottom;
      } else if (dp.isObject()) {
        if (JsonVal bVal = dp["bottom"])
          def.dimensionPaddingBottom = asInt(bVal, id);
        if (JsonVal tVal = dp["top"])
          def.dimensionPaddingTop = asInt(tVal, id);
      }
    }
    if (JsonVal ls = obj["liquid_settings"]) {
      if (asStr(ls, id) == "ignore_waterlogging")
        def.liquidSettings = LiquidSettings::IgnoreWaterlogging;
    }
    if (JsonVal pa = obj["pool_aliases"]; pa && pa.isArray()) {
      for (JsonVal al : pa.items())
        def.poolAliases.push_back(parsePoolAlias(al, id));
    }
  } else if (def.type == StructureType::NetherFossil) {
    def.fossilHeight = parseHeightProviderJson(req(obj, "height", id), id);
  } else if (def.type == StructureType::Shipwreck) {
    if (JsonVal x = obj["is_beached"])
      def.isBeached = asBoolVal(x, id);
  } else if (def.type == StructureType::OceanRuin) {
    def.oceanRuinTemp = asStr(req(obj, "biome_temp", id), id);
    def.largeProbability =
        static_cast<float>(asNum(req(obj, "large_probability", id), id));
    def.clusterProbability =
        static_cast<float>(asNum(req(obj, "cluster_probability", id), id));
  } else if (def.type == StructureType::Mineshaft) {
    if (JsonVal x = obj["mineshaft_type"])
      def.mineshaftType = asStr(x, id);
  } else if (def.type == StructureType::RuinedPortal) {
    if (JsonVal setups = obj["setups"]; setups && setups.isArray()) {
      for (JsonVal s : setups.items()) {
        const JsonVal so = asObj(s, id);
        StructureDefinition::RuinedPortalSetup rp;
        rp.placement = asStr(req(so, "placement", id), id);
        rp.airPocketProbability = static_cast<float>(
            asNum(req(so, "air_pocket_probability", id), id));
        rp.mossiness =
            static_cast<float>(asNum(req(so, "mossiness", id), id));
        rp.overgrown = asBoolVal(req(so, "overgrown", id), id);
        rp.vines = asBoolVal(req(so, "vines", id), id);
        rp.canBeCold = asBoolVal(req(so, "can_be_cold", id), id);
        rp.replaceWithBlackstone =
            asBoolVal(req(so, "replace_with_blackstone", id), id);
        rp.weight = static_cast<float>(asNum(req(so, "weight", id), id));
        def.portalSetups.push_back(std::move(rp));
      }
    }
  }
  return def;
}

StructureSetDefinition parseStructureSetJson(JsonVal v, std::string_view id) {
  const JsonVal obj = asObj(v, id);
  StructureSetDefinition out;
  out.id = normId(id);

  const JsonVal arr = req(obj, "structures", id);
  if (!arr.isArray())
    throw std::runtime_error("Expected structures array in " + std::string(id));
  for (JsonVal el : arr.items()) {
    const JsonVal eo = asObj(el, id);
    out.structures.push_back(
        {normId(asStr(req(eo, "structure", id), id)),
         asInt(req(eo, "weight", id), id)});
  }

  const JsonVal p = asObj(req(obj, "placement", id), id);
  const std::string ptype = normId(asStr(req(p, "type", id), id));
  if (JsonVal x = p["salt"])
    out.placement.salt = asInt(x, id);
  if (JsonVal x = p["frequency"])
    out.placement.frequency = static_cast<float>(asNum(x, id));
  if (JsonVal x = p["frequency_reduction_method"]) {
    const std::string m = asStr(x, id);
    if (m == "legacy_type_1")
      out.placement.frequencyReductionMethod =
          FrequencyReductionMethod::LegacyType1;
    else if (m == "legacy_type_2")
      out.placement.frequencyReductionMethod =
          FrequencyReductionMethod::LegacyType2;
    else if (m == "legacy_type_3")
      out.placement.frequencyReductionMethod =
          FrequencyReductionMethod::LegacyType3;
    else
      out.placement.frequencyReductionMethod =
          FrequencyReductionMethod::Default;
  }
  if (JsonVal a = p["locate_offset"]; a && a.isArray()) {
    if (a.size() == 3) {
      out.placement.locateOffset = Pos{asInt(a.at(0), id), asInt(a.at(1), id),
                                       asInt(a.at(2), id)};
    }
  }
  if (JsonVal ez = p["exclusion_zone"]; ez && ez.isObject()) {
    out.placement.exclusionZone = ExclusionZoneConfig{
        normId(asStr(req(ez, "other_set", id), id)),
        asInt(req(ez, "chunk_count", id), id),
    };
  }

  if (ptype == "minecraft:random_spread") {
    out.placement.kind = StructurePlacementKind::RandomSpread;
    out.placement.spacing = asInt(req(p, "spacing", id), id);
    out.placement.separation = asInt(req(p, "separation", id), id);
    if (JsonVal x = p["spread_type"]) {
      out.placement.spreadType =
          asStr(x, id) == "triangular" ? SpreadType::Triangular
                                       : SpreadType::Linear;
    }
  } else if (ptype == "minecraft:concentric_rings") {
    out.placement.kind = StructurePlacementKind::ConcentricRings;
    out.placement.distance = asInt(req(p, "distance", id), id);
    out.placement.spread = asInt(req(p, "spread", id), id);
    out.placement.count = asInt(req(p, "count", id), id);
    const std::string pb = asStr(req(p, "preferred_biomes", id), id);
    out.placement.preferredBiomesSelector =
        (!pb.empty() && pb.front() == '#') ? ("#" + normId(pb.substr(1)))
                                           : normId(pb);
  } else {
    throw std::runtime_error("Unsupported StructurePlacement '" + ptype +
                             "' in " + std::string(id));
  }
  return out;
}

// ---------------------------------------------------------------------------
// 区块结构缓存（对应 26.1 ChunkAccess.structureStarts / structureReferences）
//
// 缓存本体仍由 BaseChunk::structureStartsRaw() 的 opaque 指针独占持有：ProtoChunk 晋升为
// WorldChunk 时由 chunk_map.cpp / residency_persistence.cpp 调用 cloneChunkStructureDataRaw
// 做一次深拷贝，因此这里既不复制几何，也不新增镜像表。
// ---------------------------------------------------------------------------
void deleteChunkStructureData(void *ptr) noexcept {
  delete static_cast<ChunkStructureData *>(ptr);
}

ChunkStructureData &chunkStructureData(tuff::BaseChunk &chunk) {
  if (void *cached = chunk.structureStartsRaw())
    return *static_cast<ChunkStructureData *>(cached);
  auto *data = new ChunkStructureData();
  chunk.setStructureStartsRaw(
      tuff::BaseChunk::OpaqueUniquePtr(data, &deleteChunkStructureData));
  return *data;
}

const ChunkStructureData *
findChunkStructureData(const tuff::BaseChunk &chunk) {
  return static_cast<const ChunkStructureData *>(chunk.structureStartsRaw());
}

bool setStructureStart(tuff::BaseChunk &chunk, StructureStart start) {
  if (!start.isValid())
    return false;
  const std::string id = start.structureId;
  if (id.empty())
    return false;
  // 对齐 Java 26.1 `ProtoChunk.setStartForStructure` (lines 208-219)：
  // 升级中的旧区块丢弃包围盒超出 `generationMinY..generationMaxY` ([-64, -1]) 的结构起点。
  if (chunk.isProtoChunk()) {
    const auto &proto = static_cast<const ProtoChunk &>(chunk);
    if (proto.isUpgrading()) {
      const BoundingBox bb = start.calculateBoundingBox();
      if (bb.minY < proto.generationMinY() || bb.maxY >= proto.generationMaxY())
        return false;
    }
  }
  // 原版 setStartForStructure 以 Structure 对象为键；本实现以资源 ID 为键，两者一一对应。
  chunkStructureData(chunk).starts[id] = std::move(start);
  return true;
}

void addStructureReference(tuff::BaseChunk &chunk, std::string_view structureId,
                           ChunkTicketPos source) {
  auto &refs = chunkStructureData(chunk).references[std::string(structureId)];
  if (std::find(refs.begin(), refs.end(), source) == refs.end())
    refs.push_back(source);
}

namespace {

nbt::Tag encodeIntProviderNbt(const IntProvider &p) {
  nbt::Tag t = nbt::Tag::makeCompound();
  t.put("k", nbt::Tag::makeInt(static_cast<std::int32_t>(p.kind)));
  t.put("min", nbt::Tag::makeInt(p.minInclusive));
  t.put("max", nbt::Tag::makeInt(p.maxInclusive));
  if (p.plateau != 0)
    t.put("plat", nbt::Tag::makeInt(p.plateau));
  if (p.mean != 0.0f)
    t.put("mean", nbt::Tag::makeFloat(p.mean));
  if (p.deviation != 0.0f)
    t.put("dev", nbt::Tag::makeFloat(p.deviation));
  if (!p.child.empty()) {
    nbt::Tag cl = nbt::Tag::makeList(10);
    for (const IntProvider &c : p.child)
      cl.asList().push_back(encodeIntProviderNbt(c));
    t.put("child", std::move(cl));
  }
  if (!p.weighted.empty()) {
    nbt::Tag wl = nbt::Tag::makeList(10);
    for (const WeightedIntEntry &w : p.weighted) {
      nbt::Tag entry = nbt::Tag::makeCompound();
      entry.put("w", nbt::Tag::makeInt(w.weight));
      if (!w.provider.empty())
        entry.put("p", encodeIntProviderNbt(w.provider.front()));
      wl.asList().push_back(std::move(entry));
    }
    t.put("weighted", std::move(wl));
  }
  return t;
}

IntProvider decodeIntProviderNbt(const nbt::Tag &t) {
  IntProvider p;
  if (!t.isCompound())
    return p;
  if (const nbt::Tag *k = t.get("k");
      k && k->isInt() && k->asNumber() >= 0 &&
      k->asNumber() <= static_cast<std::int64_t>(IntProviderKind::Trapezoid)) {
    p.kind = static_cast<IntProviderKind>(k->asNumber());
  }
  if (const nbt::Tag *mn = t.get("min"); mn && mn->isInt())
    p.minInclusive = static_cast<int>(mn->asNumber());
  if (const nbt::Tag *mx = t.get("max"); mx && mx->isInt())
    p.maxInclusive = static_cast<int>(mx->asNumber());
  if (const nbt::Tag *pl = t.get("plat"); pl && pl->isInt())
    p.plateau = static_cast<int>(pl->asNumber());
  if (const nbt::Tag *m = t.get("mean"); m && (m->isFloat() || m->isDouble()))
    p.mean = static_cast<float>(m->asReal());
  if (const nbt::Tag *d = t.get("dev"); d && (d->isFloat() || d->isDouble()))
    p.deviation = static_cast<float>(d->asReal());
  if (const nbt::Tag *cl = t.get("child"); cl && cl->isList()) {
    for (const nbt::Tag &c : cl->asList())
      p.child.push_back(decodeIntProviderNbt(c));
  }
  if (const nbt::Tag *wl = t.get("weighted"); wl && wl->isList()) {
    for (const nbt::Tag &wTag : wl->asList()) {
      if (!wTag.isCompound())
        continue;
      WeightedIntEntry e;
      if (const nbt::Tag *w = wTag.get("w"); w && w->isInt())
        e.weight = static_cast<int>(w->asNumber());
      if (const nbt::Tag *pr = wTag.get("p"); pr && pr->isCompound())
        e.provider.push_back(decodeIntProviderNbt(*pr));
      p.weighted.push_back(std::move(e));
    }
  }
  return p;
}

nbt::Tag encodeRulePredicateNbt(const RulePredicate &pred) {
  nbt::Tag t = nbt::Tag::makeCompound();
  t.put("k", nbt::Tag::makeInt(static_cast<std::int32_t>(pred.kind)));
  if (!pred.blockOrTag.empty())
    t.put("bt", nbt::Tag::makeString(pred.blockOrTag));
  if (pred.kind == RulePredicate::Kind::BlockStateMatch ||
      pred.kind == RulePredicate::Kind::RandomBlockStateMatch) {
    t.put("st", codec::NbtCodec<BlockState>::encode(pred.matchState));
  }
  if (pred.probability != 1.0f)
    t.put("p", nbt::Tag::makeFloat(pred.probability));
  return t;
}

RulePredicate decodeRulePredicateNbt(const nbt::Tag &t) {
  RulePredicate pred;
  if (!t.isCompound())
    return pred;
  if (const nbt::Tag *k = t.get("k");
      k && k->isInt() && k->asNumber() >= 0 &&
      k->asNumber() <=
          static_cast<std::int64_t>(RulePredicate::Kind::RandomBlockStateMatch)) {
    pred.kind = static_cast<RulePredicate::Kind>(k->asNumber());
  }
  if (const nbt::Tag *bt = t.get("bt"); bt && bt->isString())
    pred.blockOrTag = bt->asString();
  if (const nbt::Tag *st = t.get("st")) {
    if (auto decoded = codec::NbtCodec<BlockState>::decode(*st))
      pred.matchState = decoded.value();
  }
  if (const nbt::Tag *p = t.get("p"); p && (p->isFloat() || p->isDouble()))
    pred.probability = static_cast<float>(p->asReal());
  pred.prepare();
  return pred;
}

nbt::Tag encodePosRulePredicateNbt(const PosRulePredicate &pred) {
  nbt::Tag t = nbt::Tag::makeCompound();
  t.put("k", nbt::Tag::makeInt(static_cast<std::int32_t>(pred.kind)));
  if (pred.kind != PosRulePredicate::Kind::AlwaysTrue) {
    t.put("minC", nbt::Tag::makeFloat(pred.minChance));
    t.put("maxC", nbt::Tag::makeFloat(pred.maxChance));
    t.put("minD", nbt::Tag::makeInt(pred.minDist));
    t.put("maxD", nbt::Tag::makeInt(pred.maxDist));
    t.put("axis", nbt::Tag::makeByte(static_cast<std::int8_t>(pred.axis)));
  }
  return t;
}

PosRulePredicate decodePosRulePredicateNbt(const nbt::Tag &t) {
  PosRulePredicate pred;
  if (!t.isCompound())
    return pred;
  if (const nbt::Tag *k = t.get("k");
      k && k->isInt() && k->asNumber() >= 0 &&
      k->asNumber() <=
          static_cast<std::int64_t>(PosRulePredicate::Kind::AxisAlignedLinearPos)) {
    pred.kind = static_cast<PosRulePredicate::Kind>(k->asNumber());
  }
  if (const nbt::Tag *v = t.get("minC"); v && (v->isFloat() || v->isDouble()))
    pred.minChance = static_cast<float>(v->asReal());
  if (const nbt::Tag *v = t.get("maxC"); v && (v->isFloat() || v->isDouble()))
    pred.maxChance = static_cast<float>(v->asReal());
  if (const nbt::Tag *v = t.get("minD"); v && v->isInt())
    pred.minDist = static_cast<int>(v->asNumber());
  if (const nbt::Tag *v = t.get("maxD"); v && v->isInt())
    pred.maxDist = static_cast<int>(v->asNumber());
  if (const nbt::Tag *v = t.get("axis"); v && v->isInteger())
    pred.axis = static_cast<std::uint8_t>(v->asNumber());
  return pred;
}

nbt::Tag encodeBlockEntityModifierNbt(const BlockEntityModifier &mod) {
  nbt::Tag t = nbt::Tag::makeCompound();
  t.put("k", nbt::Tag::makeInt(static_cast<std::int32_t>(mod.kind)));
  if (!mod.lootTable.empty())
    t.put("lt", nbt::Tag::makeString(mod.lootTable));
  if (mod.staticData.has_value())
    t.put("sd", *mod.staticData);
  return t;
}

BlockEntityModifier decodeBlockEntityModifierNbt(const nbt::Tag &t) {
  BlockEntityModifier mod;
  if (!t.isCompound())
    return mod;
  if (const nbt::Tag *k = t.get("k");
      k && k->isInt() && k->asNumber() >= 0 &&
      k->asNumber() <=
          static_cast<std::int64_t>(BlockEntityModifier::Kind::AppendLoot)) {
    mod.kind = static_cast<BlockEntityModifier::Kind>(k->asNumber());
  }
  if (const nbt::Tag *lt = t.get("lt"); lt && lt->isString())
    mod.lootTable = lt->asString();
  if (const nbt::Tag *sd = t.get("sd"); sd && !sd->isEnd())
    mod.staticData = *sd;
  return mod;
}

nbt::Tag encodeStructureProcessorNbt(const StructureProcessor &proc) {
  nbt::Tag t = nbt::Tag::makeCompound();
  t.put("k", nbt::Tag::makeInt(static_cast<std::int32_t>(proc.kind)));
  if (!proc.rules.empty()) {
    nbt::Tag rl = nbt::Tag::makeList(10);
    for (const ProcessorRule &r : proc.rules) {
      nbt::Tag rt = nbt::Tag::makeCompound();
      rt.put("in", encodeRulePredicateNbt(r.inputPredicate));
      rt.put("loc", encodeRulePredicateNbt(r.locationPredicate));
      if (r.positionPredicate.kind != PosRulePredicate::Kind::AlwaysTrue)
        rt.put("pos", encodePosRulePredicateNbt(r.positionPredicate));
      rt.put("out", codec::NbtCodec<BlockState>::encode(r.outputState));
      if (r.blockEntityModifier.kind != BlockEntityModifier::Kind::Passthrough)
        rt.put("bem", encodeBlockEntityModifierNbt(r.blockEntityModifier));
      rl.asList().push_back(std::move(rt));
    }
    t.put("rules", std::move(rl));
  }
  if (proc.integrity != 1.0f)
    t.put("int", nbt::Tag::makeFloat(proc.integrity));
  if (proc.mossiness != 0.0f)
    t.put("moss", nbt::Tag::makeFloat(proc.mossiness));
  if (!proc.rotTag.empty())
    t.put("rtag", nbt::Tag::makeString(proc.rotTag));
  if (!proc.protectedTag.empty())
    t.put("ptag", nbt::Tag::makeString(proc.protectedTag));
  if (proc.capLimit != 0)
    t.put("cap", nbt::Tag::makeInt(proc.capLimit));
  if (proc.hasCapLimitProvider)
    t.put("capP", encodeIntProviderNbt(proc.capLimitProvider));
  if (!proc.delegate.empty()) {
    nbt::Tag dl = nbt::Tag::makeList(10);
    for (const StructureProcessor &d : proc.delegate)
      dl.asList().push_back(encodeStructureProcessorNbt(d));
    t.put("del", std::move(dl));
  }
  return t;
}

StructureProcessor decodeStructureProcessorNbt(const nbt::Tag &t) {
  StructureProcessor proc;
  if (!t.isCompound())
    return proc;
  if (const nbt::Tag *k = t.get("k");
      k && k->isInt() && k->asNumber() >= 0 &&
      k->asNumber() <=
          static_cast<std::int64_t>(StructureProcessor::Kind::Nop)) {
    proc.kind = static_cast<StructureProcessor::Kind>(k->asNumber());
  }
  if (const nbt::Tag *rl = t.get("rules"); rl && rl->isList()) {
    for (const nbt::Tag &rt : rl->asList()) {
      if (!rt.isCompound())
        continue;
      ProcessorRule rule;
      if (const nbt::Tag *in = rt.get("in"))
        rule.inputPredicate = decodeRulePredicateNbt(*in);
      if (const nbt::Tag *loc = rt.get("loc"))
        rule.locationPredicate = decodeRulePredicateNbt(*loc);
      if (const nbt::Tag *pos = rt.get("pos"))
        rule.positionPredicate = decodePosRulePredicateNbt(*pos);
      if (const nbt::Tag *out = rt.get("out")) {
        if (auto decoded = codec::NbtCodec<BlockState>::decode(*out))
          rule.outputState = decoded.value();
      }
      if (const nbt::Tag *bem = rt.get("bem"))
        rule.blockEntityModifier = decodeBlockEntityModifierNbt(*bem);
      proc.rules.push_back(std::move(rule));
    }
  }
  if (const nbt::Tag *v = t.get("int"); v && (v->isFloat() || v->isDouble()))
    proc.integrity = static_cast<float>(v->asReal());
  if (const nbt::Tag *v = t.get("moss"); v && (v->isFloat() || v->isDouble()))
    proc.mossiness = static_cast<float>(v->asReal());
  if (const nbt::Tag *v = t.get("rtag"); v && v->isString())
    proc.rotTag = v->asString();
  if (const nbt::Tag *v = t.get("ptag"); v && v->isString())
    proc.protectedTag = v->asString();
  if (const nbt::Tag *v = t.get("cap"); v && v->isInt())
    proc.capLimit = static_cast<int>(v->asNumber());
  if (const nbt::Tag *v = t.get("capP"); v && v->isCompound()) {
    proc.hasCapLimitProvider = true;
    proc.capLimitProvider = decodeIntProviderNbt(*v);
  }
  if (const nbt::Tag *dl = t.get("del"); dl && dl->isList()) {
    for (const nbt::Tag &dt : dl->asList())
      proc.delegate.push_back(decodeStructureProcessorNbt(dt));
  }
  return proc;
}

} // namespace

nbt::Tag encodeChunkStructureDataTag(
    const ChunkStructureData *data,
    const std::map<std::string, std::vector<std::int64_t>, std::less<>>
        *legacyReferences) {
  auto addField = [](nbt::Tag &compound, std::string name, nbt::Tag value) {
    compound.put(std::move(name), std::move(value));
  };
  auto makeInt = [](std::int32_t v) { return nbt::Tag::makeInt(v); };
  auto makeStr = [](std::string s) { return nbt::Tag::makeString(s); };
  auto makeFloat = [](float v) { return nbt::Tag::makeFloat(v); };
  auto makeIntArray = [](std::vector<std::int32_t> vals) {
    return nbt::Tag::makeIntArray(std::move(vals));
  };
  auto makeBb = [](const BoundingBox &bb) {
    return nbt::Tag::makeIntArray(
        {bb.minX, bb.minY, bb.minZ, bb.maxX, bb.maxY, bb.maxZ});
  };
  auto dirToVanilla2D = [](Direction d) noexcept -> std::int32_t {
    switch (d) {
    case Direction::South:
      return 0;
    case Direction::West:
      return 1;
    case Direction::North:
      return 2;
    case Direction::East:
      return 3;
    default:
      return -1;
    }
  };

  nbt::Tag structuresTag = nbt::Tag::makeCompound();

  nbt::Tag startsTag = nbt::Tag::makeCompound();
  if (data != nullptr) {
    for (const auto &[id, start] : data->starts) {
      if (!start.isValid())
        continue;
      nbt::Tag entry = nbt::Tag::makeCompound();
      addField(entry, "id",
               makeStr(start.structureId.empty() ? id : start.structureId));
      addField(entry, "ChunkX", makeInt(start.chunkPos.x));
      addField(entry, "ChunkZ", makeInt(start.chunkPos.z));
      addField(entry, "references", makeInt(start.references));
      addField(entry, "BB", makeBb(start.calculateBoundingBox()));
      if (start.terrainAdjustment != TerrainAdjustment::None) {
        addField(entry, "TuffTerrainAdj",
                 makeInt(static_cast<std::int32_t>(start.terrainAdjustment)));
      }

      nbt::Tag children = nbt::Tag::makeList(10);
      auto &childList = children.asList();
      childList.reserve(start.pieces.size());
      for (const StructurePiece &piece : start.pieces) {
        BoundingBox pieceBb{};
        int pieceCachedH = -1;
        bool pieceHasCachedH = false;
        std::uint32_t pieceFlags = 0;
        {
          auto pieceLock = piece.lockMutableState();
          pieceBb = piece.boundingBox;
          pieceCachedH = piece.cachedHeightPosition;
          pieceHasCachedH = piece.hasCachedHeightPosition;
          pieceFlags = piece.flags;
        }
        nbt::Tag child = nbt::Tag::makeCompound();
        addField(child, "id",
                 makeStr(piece.templateId.empty() ? "redstone:piece"
                                                  : piece.templateId));
        addField(child, "BB", makeBb(pieceBb));
        addField(child, "TuffKind",
                 makeInt(static_cast<std::int32_t>(piece.kind)));
        if (piece.rotation != Rotation::None)
          addField(child, "TuffRot",
                   makeInt(static_cast<std::int32_t>(piece.rotation)));
        if (piece.mirror != Mirror::None)
          addField(child, "TuffMir",
                   makeInt(static_cast<std::int32_t>(piece.mirror)));
        if (piece.position.x != 0 || piece.position.y != 0 ||
            piece.position.z != 0) {
          addField(child, "TuffPos",
                   makeIntArray(
                       {piece.position.x, piece.position.y, piece.position.z}));
        }
        if (piece.pivot.x != 0 || piece.pivot.y != 0 || piece.pivot.z != 0) {
          addField(child, "TuffPivot",
                   makeIntArray({piece.pivot.x, piece.pivot.y, piece.pivot.z}));
        }
        if (piece.referencePos.has_value()) {
          addField(child, "TuffRefPos",
                   makeIntArray({piece.referencePos->x, piece.referencePos->y,
                                 piece.referencePos->z}));
        }
        if (!piece.processorListId.empty())
          addField(child, "TuffProcList", makeStr(piece.processorListId));
        if (piece.liquidSettings != LiquidSettings::ApplyWaterlogging) {
          addField(child, "TuffLiq",
                   makeInt(static_cast<std::int32_t>(piece.liquidSettings)));
        }
        if (piece.groundLevelDelta != 0)
          addField(child, "TuffGld", makeInt(piece.groundLevelDelta));
        if (!piece.rigidProjection)
          addField(child, "TuffRigid", nbt::Tag::makeByte(0));
        if (piece.overwriteAirOnly)
          addField(child, "TuffAirOnly", nbt::Tag::makeByte(1));
        if (piece.ignoreEntities)
          addField(child, "TuffIgnoreEnt", nbt::Tag::makeByte(1));
        if (pieceHasCachedH || pieceCachedH >= 0 ||
            (piece.proceduralType == ProceduralPieceType::Shipwreck &&
             (pieceFlags & 2u) != 0u)) {
          addField(child, "TuffCachedH", makeInt(pieceCachedH));
        }
        if (pieceHasCachedH) {
          addField(child, "TuffHasCachedH", nbt::Tag::makeByte(1));
        }
        if (piece.kind == StructurePiece::Kind::SimpleBoxFill) {
          addField(child, "TuffFillBlock",
                   codec::NbtCodec<BlockState>::encode(piece.fillBlock));
        }
        if (!piece.extraData.empty()) {
          std::vector<std::int32_t> extra(piece.extraData.begin(),
                                          piece.extraData.end());
          addField(child, "TuffExtra", makeIntArray(std::move(extra)));
        }
        if (!piece.junctions.empty()) {
          nbt::Tag jList = nbt::Tag::makeList(10);
          auto &jl = jList.asList();
          jl.reserve(piece.junctions.size());
          for (const JigsawJunction &j : piece.junctions) {
            nbt::Tag jt = nbt::Tag::makeCompound();
            addField(jt, "sx", makeInt(j.sourceX));
            addField(jt, "sy", makeInt(j.sourceGroundY));
            addField(jt, "sz", makeInt(j.sourceZ));
            addField(jt, "dy", makeInt(j.deltaY));
            addField(jt, "rigid",
                     nbt::Tag::makeByte(j.destProjectionRigid ? 1 : 0));
            jl.push_back(std::move(jt));
          }
          addField(child, "TuffJunctions", std::move(jList));
        }
        if (!piece.inlineProcessors.empty()) {
          nbt::Tag pl = nbt::Tag::makeList(10);
          for (const StructureProcessor &p : piece.inlineProcessors)
            pl.asList().push_back(encodeStructureProcessorNbt(p));
          addField(child, "TuffInlineProcs", std::move(pl));
        }
        if (!piece.poolChildren.empty()) {
          nbt::Tag pcl = nbt::Tag::makeList(10);
          for (const StructurePiece::PoolChildElement &ce : piece.poolChildren) {
            nbt::Tag ct = nbt::Tag::makeCompound();
            addField(ct, "feat", nbt::Tag::makeByte(ce.isFeature ? 1 : 0));
            addField(ct, "air", nbt::Tag::makeByte(ce.overwriteAirOnly ? 1 : 0));
            if (!ce.templateId.empty())
              addField(ct, "tmpl", makeStr(ce.templateId));
            if (!ce.processorListId.empty())
              addField(ct, "proc", makeStr(ce.processorListId));
            if (ce.overrideLiquidSettings.has_value()) {
              addField(ct, "liq",
                       makeInt(static_cast<std::int32_t>(
                           *ce.overrideLiquidSettings)));
            }
            if (!ce.inlineProcessors.empty()) {
              nbt::Tag ipl = nbt::Tag::makeList(10);
              for (const StructureProcessor &ip : ce.inlineProcessors)
                ipl.asList().push_back(encodeStructureProcessorNbt(ip));
              addField(ct, "inProcs", std::move(ipl));
            }
            pcl.asList().push_back(std::move(ct));
          }
          addField(child, "TuffPoolChildren", std::move(pcl));
        }
        if (piece.kind == StructurePiece::Kind::ProceduralPiece) {
          addField(child, "O", makeInt(dirToVanilla2D(piece.orientation)));
          addField(child, "GD", makeInt(piece.genDepth));
          addField(child, "TuffProc",
                   makeInt(static_cast<std::int32_t>(piece.proceduralType)));
          addField(child, "TuffDir",
                   makeInt(static_cast<std::int32_t>(piece.orientation)));
          addField(child, "TuffVariant", makeInt(piece.variant));
          addField(child, "TuffFlags",
                   makeInt(static_cast<std::int32_t>(pieceFlags)));
          addField(child, "TuffIntegrity", makeFloat(piece.integrity));
          if (!piece.lootTable.empty())
            addField(child, "TuffLoot", makeStr(piece.lootTable));
        }
        childList.push_back(std::move(child));
      }
      addField(entry, "Children", std::move(children));
      addField(startsTag, id, std::move(entry));
    }
  }
  addField(structuresTag, "starts", std::move(startsTag));

  std::map<std::string, std::vector<std::int64_t>, std::less<>> mergedRefs;
  if (legacyReferences != nullptr) {
    for (const auto &[id, longs] : *legacyReferences) {
      auto &dst = mergedRefs[id];
      for (std::int64_t packed : longs) {
        if (std::find(dst.begin(), dst.end(), packed) == dst.end())
          dst.push_back(packed);
      }
    }
  }
  if (data != nullptr) {
    for (const auto &[id, positions] : data->references) {
      auto &dst = mergedRefs[id];
      for (const ChunkTicketPos &pos : positions) {
        const std::int64_t packed = static_cast<std::int64_t>(
            (static_cast<std::uint64_t>(static_cast<std::uint32_t>(pos.z))
             << 32) |
            static_cast<std::uint32_t>(pos.x));
        if (std::find(dst.begin(), dst.end(), packed) == dst.end())
          dst.push_back(packed);
      }
    }
  }

  nbt::Tag refsTag = nbt::Tag::makeCompound();
  for (const auto &[id, longs] : mergedRefs) {
    addField(refsTag, id, nbt::Tag::makeLongArray(longs));
  }
  addField(structuresTag, "References", std::move(refsTag));
  return structuresTag;
}

ChunkStructureData decodeChunkStructureDataTag(const nbt::Tag &structuresTag) {
  ChunkStructureData out;
  if (!structuresTag.isCompound())
    return out;
  auto readBb = [](const nbt::Tag *tag, BoundingBox &bb) -> bool {
    if (!tag || !tag->isIntArray() || tag->asInts().size() != 6)
      return false;
    const auto &ints = tag->asInts();
    bb = BoundingBox{ints[0], ints[1], ints[2], ints[3], ints[4], ints[5]};
    return true;
  };
  if (const nbt::Tag *startsTag = structuresTag.get("starts");
      startsTag && startsTag->isCompound()) {
    for (const auto &[key, entry] : startsTag->asCompound()) {
      if (!entry.isCompound())
        continue;
      const nbt::Tag *idTag = entry.get("id");
      std::string id = (idTag && idTag->isString()) ? idTag->asString() : key;
      if (id.empty() || id == "INVALID")
        continue;
      StructureStart start;
      start.structureId = id;
      if (const nbt::Tag *cx = entry.get("ChunkX"); cx && cx->isInt())
        start.chunkPos.x = static_cast<int>(cx->asNumber());
      if (const nbt::Tag *cz = entry.get("ChunkZ"); cz && cz->isInt())
        start.chunkPos.z = static_cast<int>(cz->asNumber());
      if (const nbt::Tag *refs = entry.get("references"); refs && refs->isInt())
        start.references = static_cast<int>(refs->asNumber());
      if (const nbt::Tag *ta = entry.get("TuffTerrainAdj");
          ta && ta->isInt() && ta->asNumber() >= 0 &&
          ta->asNumber() <=
              static_cast<std::int64_t>(TerrainAdjustment::Encapsulate)) {
        start.terrainAdjustment =
            static_cast<TerrainAdjustment>(ta->asNumber());
      }
      if (const nbt::Tag *children = entry.get("Children");
          children && children->isList()) {
        for (const nbt::Tag &child : children->asList()) {
          if (!child.isCompound())
            continue;
          BoundingBox bb{};
          if (!readBb(child.get("BB"), bb))
            continue;
          StructurePiece piece;
          piece.boundingBox = bb;
          if (const nbt::Tag *pid = child.get("id");
              pid && pid->isString() &&
              pid->asStringView() != "redstone:piece") {
            piece.templateId = pid->asString();
          }
          if (const nbt::Tag *kt = child.get("TuffKind");
              kt && kt->isInt() && kt->asNumber() >= 0 &&
              kt->asNumber() <=
                  static_cast<std::int64_t>(
                      StructurePiece::Kind::ProceduralPiece)) {
            piece.kind = static_cast<StructurePiece::Kind>(kt->asNumber());
          }
          if (const nbt::Tag *pt = child.get("TuffProc");
              pt && pt->isInt() && pt->asNumber() >= 0 &&
              pt->asNumber() <=
                  static_cast<std::int64_t>(
                      ProceduralPieceType::NetherFossil)) {
            piece.proceduralType =
                static_cast<ProceduralPieceType>(pt->asNumber());
          }
          if (const nbt::Tag *dt = child.get("TuffDir");
              dt && dt->isInt() && dt->asNumber() >= 0 && dt->asNumber() <= 5) {
            piece.orientation = static_cast<Direction>(dt->asNumber());
          } else if (const nbt::Tag *ot = child.get("O"); ot && ot->isInt()) {
            switch (ot->asNumber()) {
            case 0:
              piece.orientation = Direction::South;
              break;
            case 1:
              piece.orientation = Direction::West;
              break;
            case 2:
              piece.orientation = Direction::North;
              break;
            case 3:
              piece.orientation = Direction::East;
              break;
            default:
              piece.orientation = Direction::Down;
              break;
            }
          }
          if (const nbt::Tag *gd = child.get("GD"); gd && gd->isInt())
            piece.genDepth = static_cast<int>(gd->asNumber());
          if (const nbt::Tag *vt = child.get("TuffVariant");
              vt && vt->isInt()) {
            piece.variant = static_cast<int>(vt->asNumber());
          }
          if (const nbt::Tag *ft = child.get("TuffFlags"); ft && ft->isInt()) {
            piece.flags = static_cast<std::uint32_t>(
                static_cast<std::int32_t>(ft->asNumber()));
          }
          if (const nbt::Tag *it = child.get("TuffIntegrity");
              it && (it->isFloat() || it->isDouble())) {
            piece.integrity = static_cast<float>(it->asReal());
          }
          if (const nbt::Tag *lt = child.get("TuffLoot");
              lt && lt->isString()) {
            piece.lootTable = lt->asString();
          }
          if (const nbt::Tag *et = child.get("TuffExtra");
              et && et->isIntArray()) {
            piece.extraData.assign(et->asInts().begin(), et->asInts().end());
          }
          if (const nbt::Tag *rt = child.get("TuffRot");
              rt && rt->isInt() && rt->asNumber() >= 0 && rt->asNumber() <= 3) {
            piece.rotation = static_cast<Rotation>(rt->asNumber());
          }
          if (const nbt::Tag *mt = child.get("TuffMir");
              mt && mt->isInt() && mt->asNumber() >= 0 && mt->asNumber() <= 2) {
            piece.mirror = static_cast<Mirror>(mt->asNumber());
          }
          if (const nbt::Tag *ptag = child.get("TuffPos");
              ptag && ptag->isIntArray() && ptag->asInts().size() == 3) {
            const auto &ints = ptag->asInts();
            piece.position = Pos{ints[0], ints[1], ints[2]};
          }
          if (const nbt::Tag *pvtag = child.get("TuffPivot");
              pvtag && pvtag->isIntArray() && pvtag->asInts().size() == 3) {
            const auto &ints = pvtag->asInts();
            piece.pivot = Pos{ints[0], ints[1], ints[2]};
          }
          if (const nbt::Tag *plt = child.get("TuffProcList");
              plt && plt->isString()) {
            piece.processorListId = plt->asString();
          }
          if (const nbt::Tag *lqt = child.get("TuffLiq");
              lqt && lqt->isInt() &&
              (lqt->asNumber() == 0 || lqt->asNumber() == 1)) {
            piece.liquidSettings =
                static_cast<LiquidSettings>(lqt->asNumber());
          }
          if (const nbt::Tag *rftag = child.get("TuffRefPos");
              rftag && rftag->isIntArray() && rftag->asInts().size() == 3) {
            const auto &ints = rftag->asInts();
            piece.referencePos = Pos{ints[0], ints[1], ints[2]};
          }
          if (const nbt::Tag *gld = child.get("TuffGld"); gld && gld->isInt())
            piece.groundLevelDelta = static_cast<int>(gld->asNumber());
          if (const nbt::Tag *rg = child.get("TuffRigid");
              rg && rg->isInteger())
            piece.rigidProjection = rg->asNumber() != 0;
          if (const nbt::Tag *ao = child.get("TuffAirOnly");
              ao && ao->isInteger())
            piece.overwriteAirOnly = ao->asNumber() != 0;
          if (const nbt::Tag *ie = child.get("TuffIgnoreEnt");
              ie && ie->isInteger())
            piece.ignoreEntities = ie->asNumber() != 0;
          if (const nbt::Tag *ch = child.get("TuffCachedH"); ch && ch->isInt())
            piece.cachedHeightPosition = static_cast<int>(ch->asNumber());
          if (const nbt::Tag *hch = child.get("TuffHasCachedH");
              hch && hch->isInteger()) {
            piece.hasCachedHeightPosition = (hch->asNumber() != 0);
          }
          if (const nbt::Tag *fb = child.get("TuffFillBlock")) {
            if (auto decoded = codec::NbtCodec<BlockState>::decode(*fb))
              piece.fillBlock = decoded.value();
          }
          if (const nbt::Tag *jl = child.get("TuffJunctions");
              jl && jl->isList()) {
            for (const nbt::Tag &jt : jl->asList()) {
              if (!jt.isCompound())
                continue;
              JigsawJunction j;
              if (const nbt::Tag *v = jt.get("sx"); v && v->isInt())
                j.sourceX = static_cast<int>(v->asNumber());
              if (const nbt::Tag *v = jt.get("sy"); v && v->isInt())
                j.sourceGroundY = static_cast<int>(v->asNumber());
              if (const nbt::Tag *v = jt.get("sz"); v && v->isInt())
                j.sourceZ = static_cast<int>(v->asNumber());
              if (const nbt::Tag *v = jt.get("dy"); v && v->isInt())
                j.deltaY = static_cast<int>(v->asNumber());
              if (const nbt::Tag *v = jt.get("rigid"); v && v->isInteger())
                j.destProjectionRigid = v->asNumber() != 0;
              piece.junctions.push_back(j);
            }
          }
          if (const nbt::Tag *ipl = child.get("TuffInlineProcs");
              ipl && ipl->isList()) {
            for (const nbt::Tag &pt : ipl->asList())
              piece.inlineProcessors.push_back(decodeStructureProcessorNbt(pt));
          }
          if (const nbt::Tag *pcl = child.get("TuffPoolChildren");
              pcl && pcl->isList()) {
            for (const nbt::Tag &ct : pcl->asList()) {
              if (!ct.isCompound())
                continue;
              StructurePiece::PoolChildElement ce;
              if (const nbt::Tag *v = ct.get("feat"); v && v->isInteger())
                ce.isFeature = v->asNumber() != 0;
              if (const nbt::Tag *v = ct.get("air"); v && v->isInteger())
                ce.overwriteAirOnly = v->asNumber() != 0;
              if (const nbt::Tag *v = ct.get("tmpl"); v && v->isString())
                ce.templateId = v->asString();
              if (const nbt::Tag *v = ct.get("proc"); v && v->isString())
                ce.processorListId = v->asString();
              if (const nbt::Tag *v = ct.get("liq");
                  v && v->isInt() &&
                  (v->asNumber() == 0 || v->asNumber() == 1)) {
                ce.overrideLiquidSettings =
                    static_cast<LiquidSettings>(v->asNumber());
              }
              if (const nbt::Tag *pl = ct.get("inProcs"); pl && pl->isList()) {
                for (const nbt::Tag &pt : pl->asList()) {
                  ce.inlineProcessors.push_back(
                      decodeStructureProcessorNbt(pt));
                }
              }
              piece.poolChildren.push_back(std::move(ce));
            }
          }
          start.pieces.push_back(std::move(piece));
        }
      }
      if (start.pieces.empty()) {
        BoundingBox bb{};
        if (readBb(entry.get("BB"), bb)) {
          StructurePiece piece;
          piece.boundingBox = bb;
          start.pieces.push_back(std::move(piece));
        }
      }
      if (start.isValid())
        out.starts[key] = std::move(start);
    }
  }
  if (const nbt::Tag *refsTag = structuresTag.get("References");
      refsTag && refsTag->isCompound()) {
    for (const auto &[key, arrTag] : refsTag->asCompound()) {
      if (!arrTag.isLongArray())
        continue;
      auto &dst = out.references[key];
      for (std::int64_t packed : arrTag.asLongs()) {
        const ChunkTicketPos pos{
            static_cast<std::int32_t>(static_cast<std::uint32_t>(packed)),
            static_cast<std::int32_t>(static_cast<std::uint32_t>(
                static_cast<std::uint64_t>(packed) >> 32))};
        if (std::find(dst.begin(), dst.end(), pos) == dst.end())
          dst.push_back(pos);
      }
    }
  }
  return out;
}

} // namespace tuff::worldgen
