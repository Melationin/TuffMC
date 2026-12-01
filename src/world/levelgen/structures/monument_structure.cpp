#include "tuff/world/levelgen/structures/monument_structure.hpp"

#include "tuff/world/block/block.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/levelgen/biome_source.hpp"
#include "tuff/world/levelgen/chunk_generator.hpp"
#include "tuff/world/levelgen/noise_chunk_generator.hpp"
#include "tuff/world/levelgen/noise_router.hpp"
#include "tuff/world/levelgen/random_source.hpp"
#include "tuff/world/levelgen/structure_pieces_common.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace tuff::worldgen {
namespace {

constexpr int kGridWidth = 5;
constexpr int kGridDepth = 5;
constexpr int kGridHeight = 3;
constexpr int kGridFloorCount = 25;
constexpr int kGridSize = 75;

constexpr int getRoomIndex(int roomX, int roomY, int roomZ) noexcept {
  return roomY * kGridFloorCount + roomZ * kGridWidth + roomX;
}

constexpr int kGridRoomSourceIndex = getRoomIndex(2, 0, 0);
constexpr int kGridRoomTopConnectIndex = getRoomIndex(2, 2, 0);
constexpr int kGridRoomLeftWingConnectIndex = getRoomIndex(0, 1, 0);
constexpr int kGridRoomRightWingConnectIndex = getRoomIndex(4, 1, 0);
constexpr int kLeftWingIndex = 1001;
constexpr int kRightWingIndex = 1002;
constexpr int kPenthouseIndex = 1003;

constexpr int dirIdx(Direction d) noexcept { return static_cast<int>(d); }

constexpr int stepX(Direction d) noexcept {
  switch (d) {
  case Direction::West:
    return -1;
  case Direction::East:
    return 1;
  default:
    return 0;
  }
}

constexpr int stepY(Direction d) noexcept {
  switch (d) {
  case Direction::Down:
    return -1;
  case Direction::Up:
    return 1;
  default:
    return 0;
  }
}

constexpr int stepZ(Direction d) noexcept {
  switch (d) {
  case Direction::North:
    return -1;
  case Direction::South:
    return 1;
  default:
    return 0;
  }
}

constexpr std::array<Direction, 6> kAllDirections{
    Direction::Down,  Direction::Up,   Direction::North,
    Direction::South, Direction::West, Direction::East};

struct RoomDefinition {
  int index = 0;
  std::array<RoomDefinition *, 6> connections{};
  std::array<bool, 6> hasOpening{};
  bool claimed = false;
  bool isSource = false;
  int scanIndex = 0;

  explicit RoomDefinition(int roomIndex) noexcept : index(roomIndex) {}

  void setConnection(Direction direction, RoomDefinition *definition) noexcept {
    connections[dirIdx(direction)] = definition;
    definition->connections[dirIdx(opposite(direction))] = this;
  }

  void updateOpenings() noexcept {
    for (int i = 0; i < 6; ++i) {
      hasOpening[static_cast<std::size_t>(i)] =
          (connections[static_cast<std::size_t>(i)] != nullptr);
    }
  }

  bool findSource(int targetScanIndex) noexcept {
    if (isSource)
      return true;
    scanIndex = targetScanIndex;
    for (int i = 0; i < 6; ++i) {
      RoomDefinition *neighbor = connections[static_cast<std::size_t>(i)];
      if (neighbor != nullptr && hasOpening[static_cast<std::size_t>(i)] &&
          neighbor->scanIndex != targetScanIndex &&
          neighbor->findSource(targetScanIndex)) {
        return true;
      }
    }
    return false;
  }

  bool isSpecial() const noexcept { return index >= kGridSize; }

  int countOpenings() const noexcept {
    int count = 0;
    for (bool open : hasOpening) {
      if (open)
        ++count;
    }
    return count;
  }
};

// Compactly pack a RoomDefinition into 32 bits for storage in
// StructurePiece::flags / extraData:
//   bits  0..5 : hasOpening[Down..East]
//   bits  6..11: hasConnection[Down..East]
//   bit   12   : isSource
//   bit   13   : claimed
//   bits 16..27: room index (0..1003)
struct UnpackedRoom {
  int index = 0;
  std::array<bool, 6> hasOpening{};
  std::array<bool, 6> hasConnection{};
  bool isSource = false;
  bool claimed = false;

  int countOpenings() const noexcept {
    int count = 0;
    for (bool open : hasOpening) {
      if (open)
        ++count;
    }
    return count;
  }
};

std::uint32_t packRoomNode(const RoomDefinition &r) noexcept {
  std::uint32_t bits = 0;
  for (int i = 0; i < 6; ++i) {
    if (r.hasOpening[static_cast<std::size_t>(i)])
      bits |= (1u << i);
    if (r.connections[static_cast<std::size_t>(i)] != nullptr)
      bits |= (1u << (6 + i));
  }
  if (r.isSource)
    bits |= (1u << 12);
  if (r.claimed)
    bits |= (1u << 13);
  bits |= (static_cast<std::uint32_t>(r.index) & 0xFFFu) << 16;
  return bits;
}

UnpackedRoom unpackRoomNode(std::uint32_t bits) noexcept {
  UnpackedRoom out;
  for (int i = 0; i < 6; ++i) {
    out.hasOpening[static_cast<std::size_t>(i)] = ((bits >> i) & 1u) != 0u;
    out.hasConnection[static_cast<std::size_t>(i)] =
        ((bits >> (6 + i)) & 1u) != 0u;
  }
  out.isSource = ((bits >> 12) & 1u) != 0u;
  out.claimed = ((bits >> 13) & 1u) != 0u;
  out.index = static_cast<int>((bits >> 16) & 0xFFFu);
  return out;
}

UnpackedRoom readRoomSlot(const StructurePiece &piece,
                          std::size_t slot) noexcept {
  if (slot < piece.extraData.size()) {
    return unpackRoomNode(static_cast<std::uint32_t>(piece.extraData[slot]));
  }
  if (slot == 0) {
    return unpackRoomNode(piece.flags);
  }
  return {};
}

// Equivalent to Util.shuffle(List, RandomSource) in 26.1.
template <typename T>
void javaShuffle(std::vector<T> &list, RandomSource &rng) {
  for (int i = static_cast<int>(list.size()); i > 1; --i) {
    const int swapTo = rng.nextInt(i);
    std::swap(list[static_cast<std::size_t>(i - 1)],
              list[static_cast<std::size_t>(swapTo)]);
  }
}

BoundingBox makeMonumentRoomBoundingBox(Direction orientation, int roomIndex,
                                        int roomWidth, int roomHeight,
                                        int roomDepth) noexcept {
  const int roomX = roomIndex % 5;
  const int roomZ = (roomIndex / 5) % 5;
  const int roomY = roomIndex / 25;
  BoundingBox box = makePieceBoundingBox(0, 0, 0, orientation, roomWidth * 8,
                                         roomHeight * 4, roomDepth * 8);
  switch (orientation) {
  case Direction::North:
    return box.moved(roomX * 8, roomY * 4, -(roomZ + roomDepth) * 8 + 1);
  case Direction::South:
    return box.moved(roomX * 8, roomY * 4, roomZ * 8);
  case Direction::West:
    return box.moved(-(roomZ + roomDepth) * 8 + 1, roomY * 4, roomX * 8);
  case Direction::East:
  default:
    return box.moved(roomZ * 8, roomY * 4, roomX * 8);
  }
}

StructurePiece makeRoomPiece(ProceduralPieceType type, Direction orientation,
                             const RoomDefinition &def, int roomWidth,
                             int roomHeight, int roomDepth, int variant,
                             std::initializer_list<const RoomDefinition *> cells) {
  StructurePiece p;
  p.kind = StructurePiece::Kind::ProceduralPiece;
  p.proceduralType = type;
  p.orientation = orientation;
  p.genDepth = 1;
  p.boundingBox = makeMonumentRoomBoundingBox(orientation, def.index, roomWidth,
                                              roomHeight, roomDepth);
  p.variant = variant;
  p.flags = packRoomNode(def);
  p.extraData.reserve(cells.size());
  for (const RoomDefinition *cell : cells) {
    p.extraData.push_back(static_cast<int>(packRoomNode(*cell)));
  }
  return p;
}

// ---------------------------------------------------------------------------
// Room fitters (matching OceanMonumentPieces.Fit* in exact priority order)
// ---------------------------------------------------------------------------

bool fitsDoubleXY(const RoomDefinition &def) noexcept {
  constexpr int kEast = dirIdx(Direction::East);
  constexpr int kUp = dirIdx(Direction::Up);
  if (def.hasOpening[kEast] && !def.connections[kEast]->claimed &&
      def.hasOpening[kUp] && !def.connections[kUp]->claimed) {
    const RoomDefinition *east = def.connections[kEast];
    return east->hasOpening[kUp] && !east->connections[kUp]->claimed;
  }
  return false;
}

StructurePiece createDoubleXY(Direction orientation, RoomDefinition &def) {
  constexpr int kEast = dirIdx(Direction::East);
  constexpr int kUp = dirIdx(Direction::Up);
  RoomDefinition *east = def.connections[kEast];
  RoomDefinition *up = def.connections[kUp];
  RoomDefinition *eastUp = east->connections[kUp];
  def.claimed = true;
  east->claimed = true;
  up->claimed = true;
  eastUp->claimed = true;
  return makeRoomPiece(ProceduralPieceType::MonumentDoubleXYRoom, orientation,
                       def, 2, 2, 1, 0, {&def, east, up, eastUp});
}

bool fitsDoubleYZ(const RoomDefinition &def) noexcept {
  constexpr int kNorth = dirIdx(Direction::North);
  constexpr int kUp = dirIdx(Direction::Up);
  if (def.hasOpening[kNorth] && !def.connections[kNorth]->claimed &&
      def.hasOpening[kUp] && !def.connections[kUp]->claimed) {
    const RoomDefinition *north = def.connections[kNorth];
    return north->hasOpening[kUp] && !north->connections[kUp]->claimed;
  }
  return false;
}

StructurePiece createDoubleYZ(Direction orientation, RoomDefinition &def) {
  constexpr int kNorth = dirIdx(Direction::North);
  constexpr int kUp = dirIdx(Direction::Up);
  RoomDefinition *north = def.connections[kNorth];
  RoomDefinition *up = def.connections[kUp];
  RoomDefinition *northUp = north->connections[kUp];
  def.claimed = true;
  north->claimed = true;
  up->claimed = true;
  northUp->claimed = true;
  return makeRoomPiece(ProceduralPieceType::MonumentDoubleYZRoom, orientation,
                       def, 1, 2, 2, 0, {&def, north, up, northUp});
}

bool fitsDoubleZ(const RoomDefinition &def) noexcept {
  constexpr int kNorth = dirIdx(Direction::North);
  return def.hasOpening[kNorth] && !def.connections[kNorth]->claimed;
}

StructurePiece createDoubleZ(Direction orientation, RoomDefinition &def) {
  constexpr int kNorth = dirIdx(Direction::North);
  constexpr int kSouth = dirIdx(Direction::South);
  RoomDefinition *source = &def;
  if (!def.hasOpening[kNorth] || def.connections[kNorth]->claimed) {
    source = def.connections[kSouth];
  }
  RoomDefinition *north = source->connections[kNorth];
  source->claimed = true;
  north->claimed = true;
  return makeRoomPiece(ProceduralPieceType::MonumentDoubleZRoom, orientation,
                       *source, 1, 1, 2, 0, {source, north});
}

bool fitsDoubleX(const RoomDefinition &def) noexcept {
  constexpr int kEast = dirIdx(Direction::East);
  return def.hasOpening[kEast] && !def.connections[kEast]->claimed;
}

StructurePiece createDoubleX(Direction orientation, RoomDefinition &def) {
  constexpr int kEast = dirIdx(Direction::East);
  RoomDefinition *east = def.connections[kEast];
  def.claimed = true;
  east->claimed = true;
  return makeRoomPiece(ProceduralPieceType::MonumentDoubleXRoom, orientation,
                       def, 2, 1, 1, 0, {&def, east});
}

bool fitsDoubleY(const RoomDefinition &def) noexcept {
  constexpr int kUp = dirIdx(Direction::Up);
  return def.hasOpening[kUp] && !def.connections[kUp]->claimed;
}

StructurePiece createDoubleY(Direction orientation, RoomDefinition &def) {
  constexpr int kUp = dirIdx(Direction::Up);
  RoomDefinition *up = def.connections[kUp];
  def.claimed = true;
  up->claimed = true;
  return makeRoomPiece(ProceduralPieceType::MonumentDoubleYRoom, orientation,
                       def, 1, 2, 1, 0, {&def, up});
}

bool fitsSimpleTop(const RoomDefinition &def) noexcept {
  return !def.hasOpening[dirIdx(Direction::West)] &&
         !def.hasOpening[dirIdx(Direction::East)] &&
         !def.hasOpening[dirIdx(Direction::North)] &&
         !def.hasOpening[dirIdx(Direction::South)] &&
         !def.hasOpening[dirIdx(Direction::Up)];
}

StructurePiece createSimpleTop(Direction orientation, RoomDefinition &def) {
  def.claimed = true;
  return makeRoomPiece(ProceduralPieceType::MonumentSimpleTopRoom, orientation,
                       def, 1, 1, 1, 0, {&def});
}

StructurePiece createSimple(Direction orientation, RoomDefinition &def,
                            RandomSource &rng) {
  def.claimed = true;
  const int mainDesign = rng.nextInt(3);
  return makeRoomPiece(ProceduralPieceType::MonumentSimpleRoom, orientation,
                       def, 1, 1, 1, mainDesign, {&def});
}

// ---------------------------------------------------------------------------
// Block palette & shared placement helpers (matching OceanMonumentPiece)
// ---------------------------------------------------------------------------

BlockState baseGray() { return Blocks::PRISMARINE.defaultState(); }
BlockState baseLight() { return Blocks::PRISMARINE_BRICKS.defaultState(); }
BlockState baseBlack() { return Blocks::DARK_PRISMARINE.defaultState(); }
BlockState dotDecoData() { return baseLight(); }
BlockState lampBlock() { return Blocks::SEA_LANTERN.defaultState(); }
BlockState fillBlock() { return Blocks::WATER.defaultState(); }

bool isFillKeep(const BlockState &state) noexcept {
  return state.is(Blocks::ICE) || state.is(Blocks::PACKED_ICE) ||
         state.is(Blocks::BLUE_ICE) || state.is(Blocks::WATER);
}

void generateWaterBox(WorldGenRegion &region, const StructurePiece &p,
                      const BoundingBox &chunkBounds, int x0, int y0, int z0,
                      int x1, int y1, int z1) {
  const BlockState water = fillBlock();
  const BlockState air = Blocks::AIR.defaultState();
  const int seaLevel = region.seaLevel();
  for (int y = y0; y <= y1; ++y) {
    const int wy = getWorldY(p, y);
    for (int x = x0; x <= x1; ++x) {
      for (int z = z0; z <= z1; ++z) {
        const Pos pos{getWorldX(p, x, z), wy, getWorldZ(p, x, z)};
        if (!chunkBounds.isInside(pos.x, pos.y, pos.z))
          continue;
        const BlockState block = region.getBlockState(pos.x, pos.y, pos.z);
        if (!isFillKeep(block)) {
          if (wy >= seaLevel && block != water) {
            placeBlock(region, p, air, x, y, z, chunkBounds);
          } else {
            placeBlock(region, p, water, x, y, z, chunkBounds);
          }
        }
      }
    }
  }
}

void generateDefaultFloor(WorldGenRegion &region, const StructurePiece &p,
                          const BoundingBox &chunkBounds, int xOff, int zOff,
                          bool downOpening) {
  const BlockState gray = baseGray();
  const BlockState light = baseLight();
  if (downOpening) {
    generateBox(region, p, chunkBounds, xOff + 0, 0, zOff + 0, xOff + 2, 0,
                zOff + 7, gray, gray, false);
    generateBox(region, p, chunkBounds, xOff + 5, 0, zOff + 0, xOff + 7, 0,
                zOff + 7, gray, gray, false);
    generateBox(region, p, chunkBounds, xOff + 3, 0, zOff + 0, xOff + 4, 0,
                zOff + 2, gray, gray, false);
    generateBox(region, p, chunkBounds, xOff + 3, 0, zOff + 5, xOff + 4, 0,
                zOff + 7, gray, gray, false);
    generateBox(region, p, chunkBounds, xOff + 3, 0, zOff + 2, xOff + 4, 0,
                zOff + 2, light, light, false);
    generateBox(region, p, chunkBounds, xOff + 3, 0, zOff + 5, xOff + 4, 0,
                zOff + 5, light, light, false);
    generateBox(region, p, chunkBounds, xOff + 2, 0, zOff + 3, xOff + 2, 0,
                zOff + 4, light, light, false);
    generateBox(region, p, chunkBounds, xOff + 5, 0, zOff + 3, xOff + 5, 0,
                zOff + 4, light, light, false);
  } else {
    generateBox(region, p, chunkBounds, xOff + 0, 0, zOff + 0, xOff + 7, 0,
                zOff + 7, gray, gray, false);
  }
}

void generateBoxOnFillOnly(WorldGenRegion &region, const StructurePiece &p,
                           const BoundingBox &chunkBounds, int x0, int y0,
                           int z0, int x1, int y1, int z1,
                           const BlockState &targetBlock) {
  const BlockState water = fillBlock();
  for (int y = y0; y <= y1; ++y) {
    for (int x = x0; x <= x1; ++x) {
      for (int z = z0; z <= z1; ++z) {
        if (getBlock(region, p, x, y, z, chunkBounds) == water) {
          placeBlock(region, p, targetBlock, x, y, z, chunkBounds);
        }
      }
    }
  }
}

bool chunkIntersects(const StructurePiece &p, const BoundingBox &chunkBounds,
                     int x0, int z0, int x1, int z1) noexcept {
  const int wx0 = getWorldX(p, x0, z0);
  const int wz0 = getWorldZ(p, x0, z0);
  const int wx1 = getWorldX(p, x1, z1);
  const int wz1 = getWorldZ(p, x1, z1);
  return chunkBounds.intersectsXZ(std::min(wx0, wx1), std::min(wz0, wz1),
                                  std::max(wx0, wx1), std::max(wz0, wz1));
}

void spawnElder(WorldGenRegion &region, const StructurePiece &p,
                const BoundingBox &chunkBounds, int x, int y, int z) {
  const Pos pos = getWorldPos(p, x, y, z);
  if (!chunkBounds.isInside(pos.x, pos.y, pos.z))
    return;
  // TODO: Mark minecraft:elder_guardian as MobSpecFlag::Supported in mob.cpp
  // so createMob/decodeEntityNbt accept structure-spawned Elder Guardians.
  if (!isSupportedMobType("minecraft:elder_guardian"))
    return;

  std::shared_ptr<Mob> elder = createMob("minecraft:elder_guardian");
  if (!elder)
    return;
  elder->setHealth(elder->maxHealth());
  elder->setPos(static_cast<double>(pos.x) + 0.5, static_cast<double>(pos.y),
                static_cast<double>(pos.z) + 0.5);
  elder->yaw = 0.0f;
  elder->pitch = 0.0f;
  elder->oldYaw = 0.0f;
  elder->oldPitch = 0.0f;
  elder->setYHeadRot(0.0f);
  Random spawnRng(0);
  SpawnGroupData groupData;
  (void)elder->finalizeSpawn(spawnRng, 1.0f, groupData,
                             EntitySpawnReason::Structure);
  elder->uuid = generateEntityUuid();
  std::string error;
  nbt::Tag tag = entity_codec::encodeEntityNbt(*elder, error);
  if (tag.isCompound()) {
    (void)region.addFreshEntity(std::move(tag), &error);
  }
}

// ---------------------------------------------------------------------------
// MonumentBuilding exterior shell generators
// ---------------------------------------------------------------------------

void generateWing(WorldGenRegion &region, const StructurePiece &p,
                  const BoundingBox &chunkBounds, bool isFlipped, int xoff) {
  const BlockState gray = baseGray();
  const BlockState light = baseLight();
  const BlockState deco = dotDecoData();

  if (chunkIntersects(p, chunkBounds, xoff, 0, xoff + 23, 20)) {
    generateBox(region, p, chunkBounds, xoff + 0, 0, 0, xoff + 24, 0, 20, gray,
                gray, false);
    generateWaterBox(region, p, chunkBounds, xoff + 0, 1, 0, xoff + 24, 10, 20);

    for (int i = 0; i < 4; ++i) {
      generateBox(region, p, chunkBounds, xoff + i, i + 1, i, xoff + i, i + 1,
                  20, light, light, false);
      generateBox(region, p, chunkBounds, xoff + i + 7, i + 5, i + 7,
                  xoff + i + 7, i + 5, 20, light, light, false);
      generateBox(region, p, chunkBounds, xoff + 17 - i, i + 5, i + 7,
                  xoff + 17 - i, i + 5, 20, light, light, false);
      generateBox(region, p, chunkBounds, xoff + 24 - i, i + 1, i,
                  xoff + 24 - i, i + 1, 20, light, light, false);
      generateBox(region, p, chunkBounds, xoff + i + 1, i + 1, i,
                  xoff + 23 - i, i + 1, i, light, light, false);
      generateBox(region, p, chunkBounds, xoff + i + 8, i + 5, i + 7,
                  xoff + 16 - i, i + 5, i + 7, light, light, false);
    }

    generateBox(region, p, chunkBounds, xoff + 4, 4, 4, xoff + 6, 4, 20, gray,
                gray, false);
    generateBox(region, p, chunkBounds, xoff + 7, 4, 4, xoff + 17, 4, 6, gray,
                gray, false);
    generateBox(region, p, chunkBounds, xoff + 18, 4, 4, xoff + 20, 4, 20, gray,
                gray, false);
    generateBox(region, p, chunkBounds, xoff + 11, 8, 11, xoff + 13, 8, 20,
                gray, gray, false);
    placeBlock(region, p, deco, xoff + 12, 9, 12, chunkBounds);
    placeBlock(region, p, deco, xoff + 12, 9, 15, chunkBounds);
    placeBlock(region, p, deco, xoff + 12, 9, 18, chunkBounds);

    const int leftPos = xoff + (isFlipped ? 19 : 5);
    const int rightPos = xoff + (isFlipped ? 5 : 19);

    for (int z = 20; z >= 5; z -= 3) {
      placeBlock(region, p, deco, leftPos, 5, z, chunkBounds);
    }
    for (int z = 19; z >= 7; z -= 3) {
      placeBlock(region, p, deco, rightPos, 5, z, chunkBounds);
    }
    for (int i = 0; i < 4; ++i) {
      const int pos =
          isFlipped ? xoff + 24 - (17 - i * 3) : xoff + 17 - i * 3;
      placeBlock(region, p, deco, pos, 5, 5, chunkBounds);
    }

    placeBlock(region, p, deco, rightPos, 5, 5, chunkBounds);
    generateBox(region, p, chunkBounds, xoff + 11, 1, 12, xoff + 13, 7, 12,
                gray, gray, false);
    generateBox(region, p, chunkBounds, xoff + 12, 1, 11, xoff + 12, 7, 13,
                gray, gray, false);
  }
}

void generateEntranceArchs(WorldGenRegion &region, const StructurePiece &p,
                           const BoundingBox &chunkBounds) {
  const BlockState gray = baseGray();
  const BlockState light = baseLight();
  const BlockState lamp = lampBlock();

  if (chunkIntersects(p, chunkBounds, 22, 5, 35, 17)) {
    generateWaterBox(region, p, chunkBounds, 25, 0, 0, 32, 8, 20);

    for (int i = 0; i < 4; ++i) {
      generateBox(region, p, chunkBounds, 24, 2, 5 + i * 4, 24, 4, 5 + i * 4,
                  light, light, false);
      generateBox(region, p, chunkBounds, 22, 4, 5 + i * 4, 23, 4, 5 + i * 4,
                  light, light, false);
      placeBlock(region, p, light, 25, 5, 5 + i * 4, chunkBounds);
      placeBlock(region, p, light, 26, 6, 5 + i * 4, chunkBounds);
      placeBlock(region, p, lamp, 26, 5, 5 + i * 4, chunkBounds);
      generateBox(region, p, chunkBounds, 33, 2, 5 + i * 4, 33, 4, 5 + i * 4,
                  light, light, false);
      generateBox(region, p, chunkBounds, 34, 4, 5 + i * 4, 35, 4, 5 + i * 4,
                  light, light, false);
      placeBlock(region, p, light, 32, 5, 5 + i * 4, chunkBounds);
      placeBlock(region, p, light, 31, 6, 5 + i * 4, chunkBounds);
      placeBlock(region, p, lamp, 31, 5, 5 + i * 4, chunkBounds);
      generateBox(region, p, chunkBounds, 27, 6, 5 + i * 4, 30, 6, 5 + i * 4,
                  gray, gray, false);
    }
  }
}

void generateEntranceWall(WorldGenRegion &region, const StructurePiece &p,
                          const BoundingBox &chunkBounds) {
  const BlockState gray = baseGray();
  const BlockState light = baseLight();
  const BlockState black = baseBlack();

  if (chunkIntersects(p, chunkBounds, 15, 20, 42, 21)) {
    generateBox(region, p, chunkBounds, 15, 0, 21, 42, 0, 21, gray, gray,
                false);
    generateWaterBox(region, p, chunkBounds, 26, 1, 21, 31, 3, 21);
    generateBox(region, p, chunkBounds, 21, 12, 21, 36, 12, 21, gray, gray,
                false);
    generateBox(region, p, chunkBounds, 17, 11, 21, 40, 11, 21, gray, gray,
                false);
    generateBox(region, p, chunkBounds, 16, 10, 21, 41, 10, 21, gray, gray,
                false);
    generateBox(region, p, chunkBounds, 15, 7, 21, 42, 9, 21, gray, gray,
                false);
    generateBox(region, p, chunkBounds, 16, 6, 21, 41, 6, 21, gray, gray,
                false);
    generateBox(region, p, chunkBounds, 17, 5, 21, 40, 5, 21, gray, gray,
                false);
    generateBox(region, p, chunkBounds, 21, 4, 21, 36, 4, 21, gray, gray,
                false);
    generateBox(region, p, chunkBounds, 22, 3, 21, 26, 3, 21, gray, gray,
                false);
    generateBox(region, p, chunkBounds, 31, 3, 21, 35, 3, 21, gray, gray,
                false);
    generateBox(region, p, chunkBounds, 23, 2, 21, 25, 2, 21, gray, gray,
                false);
    generateBox(region, p, chunkBounds, 32, 2, 21, 34, 2, 21, gray, gray,
                false);
    generateBox(region, p, chunkBounds, 28, 4, 20, 29, 4, 21, light, light,
                false);
    placeBlock(region, p, light, 27, 3, 21, chunkBounds);
    placeBlock(region, p, light, 30, 3, 21, chunkBounds);
    placeBlock(region, p, light, 26, 2, 21, chunkBounds);
    placeBlock(region, p, light, 31, 2, 21, chunkBounds);
    placeBlock(region, p, light, 25, 1, 21, chunkBounds);
    placeBlock(region, p, light, 32, 1, 21, chunkBounds);

    for (int i = 0; i < 7; ++i) {
      placeBlock(region, p, black, 28 - i, 6 + i, 21, chunkBounds);
      placeBlock(region, p, black, 29 + i, 6 + i, 21, chunkBounds);
    }
    for (int i = 0; i < 4; ++i) {
      placeBlock(region, p, black, 28 - i, 9 + i, 21, chunkBounds);
      placeBlock(region, p, black, 29 + i, 9 + i, 21, chunkBounds);
    }
    placeBlock(region, p, black, 28, 12, 21, chunkBounds);
    placeBlock(region, p, black, 29, 12, 21, chunkBounds);

    for (int i = 0; i < 3; ++i) {
      placeBlock(region, p, black, 22 - i * 2, 8, 21, chunkBounds);
      placeBlock(region, p, black, 22 - i * 2, 9, 21, chunkBounds);
      placeBlock(region, p, black, 35 + i * 2, 8, 21, chunkBounds);
      placeBlock(region, p, black, 35 + i * 2, 9, 21, chunkBounds);
    }

    generateWaterBox(region, p, chunkBounds, 15, 13, 21, 42, 15, 21);
    generateWaterBox(region, p, chunkBounds, 15, 1, 21, 15, 6, 21);
    generateWaterBox(region, p, chunkBounds, 16, 1, 21, 16, 5, 21);
    generateWaterBox(region, p, chunkBounds, 17, 1, 21, 20, 4, 21);
    generateWaterBox(region, p, chunkBounds, 21, 1, 21, 21, 3, 21);
    generateWaterBox(region, p, chunkBounds, 22, 1, 21, 22, 2, 21);
    generateWaterBox(region, p, chunkBounds, 23, 1, 21, 24, 1, 21);
    generateWaterBox(region, p, chunkBounds, 42, 1, 21, 42, 6, 21);
    generateWaterBox(region, p, chunkBounds, 41, 1, 21, 41, 5, 21);
    generateWaterBox(region, p, chunkBounds, 37, 1, 21, 40, 4, 21);
    generateWaterBox(region, p, chunkBounds, 36, 1, 21, 36, 3, 21);
    generateWaterBox(region, p, chunkBounds, 33, 1, 21, 34, 1, 21);
    generateWaterBox(region, p, chunkBounds, 35, 1, 21, 35, 2, 21);
  }
}

void generateRoofPiece(WorldGenRegion &region, const StructurePiece &p,
                       const BoundingBox &chunkBounds) {
  const BlockState gray = baseGray();
  const BlockState light = baseLight();
  const BlockState lamp = lampBlock();

  if (chunkIntersects(p, chunkBounds, 21, 21, 36, 36)) {
    generateBox(region, p, chunkBounds, 21, 0, 22, 36, 0, 36, gray, gray,
                false);
    generateWaterBox(region, p, chunkBounds, 21, 1, 22, 36, 23, 36);

    for (int i = 0; i < 4; ++i) {
      generateBox(region, p, chunkBounds, 21 + i, 13 + i, 21 + i, 36 - i,
                  13 + i, 21 + i, light, light, false);
      generateBox(region, p, chunkBounds, 21 + i, 13 + i, 36 - i, 36 - i,
                  13 + i, 36 - i, light, light, false);
      generateBox(region, p, chunkBounds, 21 + i, 13 + i, 22 + i, 21 + i,
                  13 + i, 35 - i, light, light, false);
      generateBox(region, p, chunkBounds, 36 - i, 13 + i, 22 + i, 36 - i,
                  13 + i, 35 - i, light, light, false);
    }

    generateBox(region, p, chunkBounds, 25, 16, 25, 32, 16, 32, gray, gray,
                false);
    generateBox(region, p, chunkBounds, 25, 17, 25, 25, 19, 25, light, light,
                false);
    generateBox(region, p, chunkBounds, 32, 17, 25, 32, 19, 25, light, light,
                false);
    generateBox(region, p, chunkBounds, 25, 17, 32, 25, 19, 32, light, light,
                false);
    generateBox(region, p, chunkBounds, 32, 17, 32, 32, 19, 32, light, light,
                false);
    placeBlock(region, p, light, 26, 20, 26, chunkBounds);
    placeBlock(region, p, light, 27, 21, 27, chunkBounds);
    placeBlock(region, p, lamp, 27, 20, 27, chunkBounds);
    placeBlock(region, p, light, 26, 20, 31, chunkBounds);
    placeBlock(region, p, light, 27, 21, 30, chunkBounds);
    placeBlock(region, p, lamp, 27, 20, 30, chunkBounds);
    placeBlock(region, p, light, 31, 20, 31, chunkBounds);
    placeBlock(region, p, light, 30, 21, 30, chunkBounds);
    placeBlock(region, p, lamp, 30, 20, 30, chunkBounds);
    placeBlock(region, p, light, 31, 20, 26, chunkBounds);
    placeBlock(region, p, light, 30, 21, 27, chunkBounds);
    placeBlock(region, p, lamp, 30, 20, 27, chunkBounds);
    generateBox(region, p, chunkBounds, 28, 21, 27, 29, 21, 27, gray, gray,
                false);
    generateBox(region, p, chunkBounds, 27, 21, 28, 27, 21, 29, gray, gray,
                false);
    generateBox(region, p, chunkBounds, 28, 21, 30, 29, 21, 30, gray, gray,
                false);
    generateBox(region, p, chunkBounds, 30, 21, 28, 30, 21, 29, gray, gray,
                false);
  }
}

void generateLowerWall(WorldGenRegion &region, const StructurePiece &p,
                       const BoundingBox &chunkBounds) {
  const BlockState gray = baseGray();
  const BlockState light = baseLight();
  const BlockState deco = dotDecoData();

  if (chunkIntersects(p, chunkBounds, 0, 21, 6, 58)) {
    generateBox(region, p, chunkBounds, 0, 0, 21, 6, 0, 57, gray, gray, false);
    generateWaterBox(region, p, chunkBounds, 0, 1, 21, 6, 7, 57);
    generateBox(region, p, chunkBounds, 4, 4, 21, 6, 4, 53, gray, gray, false);

    for (int i = 0; i < 4; ++i) {
      generateBox(region, p, chunkBounds, i, i + 1, 21, i, i + 1, 57 - i,
                  light, light, false);
    }
    for (int z = 23; z < 53; z += 3) {
      placeBlock(region, p, deco, 5, 5, z, chunkBounds);
    }
    placeBlock(region, p, deco, 5, 5, 52, chunkBounds);
    for (int i = 0; i < 4; ++i) {
      generateBox(region, p, chunkBounds, i, i + 1, 21, i, i + 1, 57 - i,
                  light, light, false);
    }
    generateBox(region, p, chunkBounds, 4, 1, 52, 6, 3, 52, gray, gray, false);
    generateBox(region, p, chunkBounds, 5, 1, 51, 5, 3, 53, gray, gray, false);
  }

  if (chunkIntersects(p, chunkBounds, 51, 21, 58, 58)) {
    generateBox(region, p, chunkBounds, 51, 0, 21, 57, 0, 57, gray, gray,
                false);
    generateWaterBox(region, p, chunkBounds, 51, 1, 21, 57, 7, 57);
    generateBox(region, p, chunkBounds, 51, 4, 21, 53, 4, 53, gray, gray,
                false);

    for (int i = 0; i < 4; ++i) {
      generateBox(region, p, chunkBounds, 57 - i, i + 1, 21, 57 - i, i + 1,
                  57 - i, light, light, false);
    }
    for (int z = 23; z < 53; z += 3) {
      placeBlock(region, p, deco, 52, 5, z, chunkBounds);
    }
    placeBlock(region, p, deco, 52, 5, 52, chunkBounds);
    generateBox(region, p, chunkBounds, 51, 1, 52, 53, 3, 52, gray, gray,
                false);
    generateBox(region, p, chunkBounds, 52, 1, 51, 52, 3, 53, gray, gray,
                false);
  }

  if (chunkIntersects(p, chunkBounds, 0, 51, 57, 57)) {
    generateBox(region, p, chunkBounds, 7, 0, 51, 50, 0, 57, gray, gray, false);
    generateWaterBox(region, p, chunkBounds, 7, 1, 51, 50, 10, 57);
    for (int i = 0; i < 4; ++i) {
      generateBox(region, p, chunkBounds, i + 1, i + 1, 57 - i, 56 - i, i + 1,
                  57 - i, light, light, false);
    }
  }
}

void generateMiddleWall(WorldGenRegion &region, const StructurePiece &p,
                        const BoundingBox &chunkBounds) {
  const BlockState gray = baseGray();
  const BlockState light = baseLight();
  const BlockState deco = dotDecoData();

  if (chunkIntersects(p, chunkBounds, 7, 21, 13, 50)) {
    generateBox(region, p, chunkBounds, 7, 0, 21, 13, 0, 50, gray, gray, false);
    generateWaterBox(region, p, chunkBounds, 7, 1, 21, 13, 10, 50);
    generateBox(region, p, chunkBounds, 11, 8, 21, 13, 8, 53, gray, gray,
                false);
    for (int i = 0; i < 4; ++i) {
      generateBox(region, p, chunkBounds, i + 7, i + 5, 21, i + 7, i + 5, 54,
                  light, light, false);
    }
    for (int z = 21; z <= 45; z += 3) {
      placeBlock(region, p, deco, 12, 9, z, chunkBounds);
    }
  }

  if (chunkIntersects(p, chunkBounds, 44, 21, 50, 54)) {
    generateBox(region, p, chunkBounds, 44, 0, 21, 50, 0, 50, gray, gray,
                false);
    generateWaterBox(region, p, chunkBounds, 44, 1, 21, 50, 10, 50);
    generateBox(region, p, chunkBounds, 44, 8, 21, 46, 8, 53, gray, gray,
                false);
    for (int i = 0; i < 4; ++i) {
      generateBox(region, p, chunkBounds, 50 - i, i + 5, 21, 50 - i, i + 5, 54,
                  light, light, false);
    }
    for (int z = 21; z <= 45; z += 3) {
      placeBlock(region, p, deco, 45, 9, z, chunkBounds);
    }
  }

  if (chunkIntersects(p, chunkBounds, 8, 44, 49, 54)) {
    generateBox(region, p, chunkBounds, 14, 0, 44, 43, 0, 50, gray, gray,
                false);
    generateWaterBox(region, p, chunkBounds, 14, 1, 44, 43, 10, 50);
    for (int x = 12; x <= 45; x += 3) {
      placeBlock(region, p, deco, x, 9, 45, chunkBounds);
      placeBlock(region, p, deco, x, 9, 52, chunkBounds);
      if (x == 12 || x == 18 || x == 24 || x == 33 || x == 39 || x == 45) {
        placeBlock(region, p, deco, x, 9, 47, chunkBounds);
        placeBlock(region, p, deco, x, 9, 50, chunkBounds);
        placeBlock(region, p, deco, x, 10, 45, chunkBounds);
        placeBlock(region, p, deco, x, 10, 46, chunkBounds);
        placeBlock(region, p, deco, x, 10, 51, chunkBounds);
        placeBlock(region, p, deco, x, 10, 52, chunkBounds);
        placeBlock(region, p, deco, x, 11, 47, chunkBounds);
        placeBlock(region, p, deco, x, 11, 50, chunkBounds);
        placeBlock(region, p, deco, x, 12, 48, chunkBounds);
        placeBlock(region, p, deco, x, 12, 49, chunkBounds);
      }
    }
    for (int i = 0; i < 3; ++i) {
      generateBox(region, p, chunkBounds, 8 + i, 5 + i, 54, 49 - i, 5 + i, 54,
                  gray, gray, false);
    }
    generateBox(region, p, chunkBounds, 11, 8, 54, 46, 8, 54, light, light,
                false);
    generateBox(region, p, chunkBounds, 14, 8, 44, 43, 8, 53, gray, gray,
                false);
  }
}

void generateUpperWall(WorldGenRegion &region, const StructurePiece &p,
                       const BoundingBox &chunkBounds) {
  const BlockState gray = baseGray();
  const BlockState light = baseLight();
  const BlockState deco = dotDecoData();

  if (chunkIntersects(p, chunkBounds, 14, 21, 20, 43)) {
    generateBox(region, p, chunkBounds, 14, 0, 21, 20, 0, 43, gray, gray,
                false);
    generateWaterBox(region, p, chunkBounds, 14, 1, 22, 20, 14, 43);
    generateBox(region, p, chunkBounds, 18, 12, 22, 20, 12, 39, gray, gray,
                false);
    generateBox(region, p, chunkBounds, 18, 12, 21, 20, 12, 21, light, light,
                false);
    for (int i = 0; i < 4; ++i) {
      generateBox(region, p, chunkBounds, i + 14, i + 9, 21, i + 14, i + 9,
                  43 - i, light, light, false);
    }
    for (int z = 23; z <= 39; z += 3) {
      placeBlock(region, p, deco, 19, 13, z, chunkBounds);
    }
  }

  if (chunkIntersects(p, chunkBounds, 37, 21, 43, 43)) {
    generateBox(region, p, chunkBounds, 37, 0, 21, 43, 0, 43, gray, gray,
                false);
    generateWaterBox(region, p, chunkBounds, 37, 1, 22, 43, 14, 43);
    generateBox(region, p, chunkBounds, 37, 12, 22, 39, 12, 39, gray, gray,
                false);
    generateBox(region, p, chunkBounds, 37, 12, 21, 39, 12, 21, light, light,
                false);
    for (int i = 0; i < 4; ++i) {
      generateBox(region, p, chunkBounds, 43 - i, i + 9, 21, 43 - i, i + 9,
                  43 - i, light, light, false);
    }
    for (int z = 23; z <= 39; z += 3) {
      placeBlock(region, p, deco, 38, 13, z, chunkBounds);
    }
  }

  if (chunkIntersects(p, chunkBounds, 15, 37, 42, 43)) {
    generateBox(region, p, chunkBounds, 21, 0, 37, 36, 0, 43, gray, gray,
                false);
    generateWaterBox(region, p, chunkBounds, 21, 1, 37, 36, 14, 43);
    generateBox(region, p, chunkBounds, 21, 12, 37, 36, 12, 39, gray, gray,
                false);
    for (int i = 0; i < 4; ++i) {
      generateBox(region, p, chunkBounds, 15 + i, i + 9, 43 - i, 42 - i, i + 9,
                  43 - i, light, light, false);
    }
    for (int x = 21; x <= 36; x += 3) {
      placeBlock(region, p, deco, x, 13, 38, chunkBounds);
    }
  }
}

void placeMonumentBuilding(WorldGenRegion &region, const StructurePiece &p,
                           const BoundingBox &chunkBounds) {
  const int waterHeight = std::max(region.seaLevel(), 64) - p.boundingBox.minY;
  generateWaterBox(region, p, chunkBounds, 0, 0, 0, 58, waterHeight, 58);
  generateWing(region, p, chunkBounds, false, 0);
  generateWing(region, p, chunkBounds, true, 33);
  generateEntranceArchs(region, p, chunkBounds);
  generateEntranceWall(region, p, chunkBounds);
  generateRoofPiece(region, p, chunkBounds);
  generateLowerWall(region, p, chunkBounds);
  generateMiddleWall(region, p, chunkBounds);
  generateUpperWall(region, p, chunkBounds);

  const BlockState light = baseLight();
  for (int pillarX = 0; pillarX < 7; ++pillarX) {
    int pillarZ = 0;
    while (pillarZ < 7) {
      if (pillarZ == 0 && pillarX == 3) {
        pillarZ = 6;
      }
      const int bx = pillarX * 9;
      const int bz = pillarZ * 9;
      for (int w = 0; w < 4; ++w) {
        for (int d = 0; d < 4; ++d) {
          placeBlock(region, p, light, bx + w, 0, bz + d, chunkBounds);
          fillColumnDown(region, p, light, bx + w, -1, bz + d, chunkBounds);
        }
      }
      if (pillarX != 0 && pillarX != 6) {
        pillarZ += 6;
      } else {
        ++pillarZ;
      }
    }
  }

  for (int i = 0; i < 5; ++i) {
    generateWaterBox(region, p, chunkBounds, -1 - i, 0 + i * 2, -1 - i, -1 - i,
                     23, 58 + i);
    generateWaterBox(region, p, chunkBounds, 58 + i, 0 + i * 2, -1 - i, 58 + i,
                     23, 58 + i);
    generateWaterBox(region, p, chunkBounds, 0 - i, 0 + i * 2, -1 - i, 57 + i,
                     23, -1 - i);
    generateWaterBox(region, p, chunkBounds, 0 - i, 0 + i * 2, 58 + i, 57 + i,
                     23, 58 + i);
  }
}

// ---------------------------------------------------------------------------
// 11 child room piece postProcess implementations
// ---------------------------------------------------------------------------

void placeCoreRoom(WorldGenRegion &region, const StructurePiece &p,
                   const BoundingBox &chunkBounds) {
  const BlockState gray = baseGray();
  const BlockState light = baseLight();
  const BlockState black = baseBlack();
  const BlockState lamp = lampBlock();
  const BlockState gold = Blocks::GOLD_BLOCK.defaultState();

  generateBoxOnFillOnly(region, p, chunkBounds, 1, 8, 0, 14, 8, 14, gray);
  generateBox(region, p, chunkBounds, 0, 7, 0, 0, 7, 15, light, light, false);
  generateBox(region, p, chunkBounds, 15, 7, 0, 15, 7, 15, light, light, false);
  generateBox(region, p, chunkBounds, 1, 7, 0, 15, 7, 0, light, light, false);
  generateBox(region, p, chunkBounds, 1, 7, 15, 14, 7, 15, light, light, false);

  for (int yx = 1; yx <= 6; ++yx) {
    const BlockState wallBlock = (yx == 2 || yx == 6) ? gray : light;
    for (int x = 0; x <= 15; x += 15) {
      generateBox(region, p, chunkBounds, x, yx, 0, x, yx, 1, wallBlock,
                  wallBlock, false);
      generateBox(region, p, chunkBounds, x, yx, 6, x, yx, 9, wallBlock,
                  wallBlock, false);
      generateBox(region, p, chunkBounds, x, yx, 14, x, yx, 15, wallBlock,
                  wallBlock, false);
    }
    generateBox(region, p, chunkBounds, 1, yx, 0, 1, yx, 0, wallBlock,
                wallBlock, false);
    generateBox(region, p, chunkBounds, 6, yx, 0, 9, yx, 0, wallBlock,
                wallBlock, false);
    generateBox(region, p, chunkBounds, 14, yx, 0, 14, yx, 0, wallBlock,
                wallBlock, false);
    generateBox(region, p, chunkBounds, 1, yx, 15, 14, yx, 15, wallBlock,
                wallBlock, false);
  }

  generateBox(region, p, chunkBounds, 6, 3, 6, 9, 6, 9, black, black, false);
  generateBox(region, p, chunkBounds, 7, 4, 7, 8, 5, 8, gold, gold, false);

  for (int yx = 3; yx <= 6; yx += 3) {
    for (int x = 6; x <= 9; x += 3) {
      placeBlock(region, p, lamp, x, yx, 6, chunkBounds);
      placeBlock(region, p, lamp, x, yx, 9, chunkBounds);
    }
  }

  generateBox(region, p, chunkBounds, 5, 1, 6, 5, 2, 6, light, light, false);
  generateBox(region, p, chunkBounds, 5, 1, 9, 5, 2, 9, light, light, false);
  generateBox(region, p, chunkBounds, 10, 1, 6, 10, 2, 6, light, light, false);
  generateBox(region, p, chunkBounds, 10, 1, 9, 10, 2, 9, light, light, false);
  generateBox(region, p, chunkBounds, 6, 1, 5, 6, 2, 5, light, light, false);
  generateBox(region, p, chunkBounds, 9, 1, 5, 9, 2, 5, light, light, false);
  generateBox(region, p, chunkBounds, 6, 1, 10, 6, 2, 10, light, light, false);
  generateBox(region, p, chunkBounds, 9, 1, 10, 9, 2, 10, light, light, false);
  generateBox(region, p, chunkBounds, 5, 2, 5, 5, 6, 5, light, light, false);
  generateBox(region, p, chunkBounds, 5, 2, 10, 5, 6, 10, light, light, false);
  generateBox(region, p, chunkBounds, 10, 2, 5, 10, 6, 5, light, light, false);
  generateBox(region, p, chunkBounds, 10, 2, 10, 10, 6, 10, light, light, false);
  generateBox(region, p, chunkBounds, 5, 7, 1, 5, 7, 6, light, light, false);
  generateBox(region, p, chunkBounds, 10, 7, 1, 10, 7, 6, light, light, false);
  generateBox(region, p, chunkBounds, 5, 7, 9, 5, 7, 14, light, light, false);
  generateBox(region, p, chunkBounds, 10, 7, 9, 10, 7, 14, light, light, false);
  generateBox(region, p, chunkBounds, 1, 7, 5, 6, 7, 5, light, light, false);
  generateBox(region, p, chunkBounds, 1, 7, 10, 6, 7, 10, light, light, false);
  generateBox(region, p, chunkBounds, 9, 7, 5, 14, 7, 5, light, light, false);
  generateBox(region, p, chunkBounds, 9, 7, 10, 14, 7, 10, light, light, false);
  generateBox(region, p, chunkBounds, 2, 1, 2, 2, 1, 3, light, light, false);
  generateBox(region, p, chunkBounds, 3, 1, 2, 3, 1, 2, light, light, false);
  generateBox(region, p, chunkBounds, 13, 1, 2, 13, 1, 3, light, light, false);
  generateBox(region, p, chunkBounds, 12, 1, 2, 12, 1, 2, light, light, false);
  generateBox(region, p, chunkBounds, 2, 1, 12, 2, 1, 13, light, light, false);
  generateBox(region, p, chunkBounds, 3, 1, 13, 3, 1, 13, light, light, false);
  generateBox(region, p, chunkBounds, 13, 1, 12, 13, 1, 13, light, light, false);
  generateBox(region, p, chunkBounds, 12, 1, 13, 12, 1, 13, light, light, false);
}

void placeDoubleXRoom(WorldGenRegion &region, const StructurePiece &p,
                      const BoundingBox &chunkBounds) {
  const UnpackedRoom west = readRoomSlot(p, 0);
  const UnpackedRoom east = readRoomSlot(p, 1);
  const BlockState gray = baseGray();
  const BlockState light = baseLight();
  const BlockState lamp = lampBlock();

  if (west.index / 25 > 0) {
    generateDefaultFloor(region, p, chunkBounds, 8, 0,
                         east.hasOpening[dirIdx(Direction::Down)]);
    generateDefaultFloor(region, p, chunkBounds, 0, 0,
                         west.hasOpening[dirIdx(Direction::Down)]);
  }
  if (!west.hasConnection[dirIdx(Direction::Up)]) {
    generateBoxOnFillOnly(region, p, chunkBounds, 1, 4, 1, 7, 4, 6, gray);
  }
  if (!east.hasConnection[dirIdx(Direction::Up)]) {
    generateBoxOnFillOnly(region, p, chunkBounds, 8, 4, 1, 14, 4, 6, gray);
  }

  generateBox(region, p, chunkBounds, 0, 3, 0, 0, 3, 7, light, light, false);
  generateBox(region, p, chunkBounds, 15, 3, 0, 15, 3, 7, light, light, false);
  generateBox(region, p, chunkBounds, 1, 3, 0, 15, 3, 0, light, light, false);
  generateBox(region, p, chunkBounds, 1, 3, 7, 14, 3, 7, light, light, false);
  generateBox(region, p, chunkBounds, 0, 2, 0, 0, 2, 7, gray, gray, false);
  generateBox(region, p, chunkBounds, 15, 2, 0, 15, 2, 7, gray, gray, false);
  generateBox(region, p, chunkBounds, 1, 2, 0, 15, 2, 0, gray, gray, false);
  generateBox(region, p, chunkBounds, 1, 2, 7, 14, 2, 7, gray, gray, false);
  generateBox(region, p, chunkBounds, 0, 1, 0, 0, 1, 7, light, light, false);
  generateBox(region, p, chunkBounds, 15, 1, 0, 15, 1, 7, light, light, false);
  generateBox(region, p, chunkBounds, 1, 1, 0, 15, 1, 0, light, light, false);
  generateBox(region, p, chunkBounds, 1, 1, 7, 14, 1, 7, light, light, false);
  generateBox(region, p, chunkBounds, 5, 1, 0, 10, 1, 4, light, light, false);
  generateBox(region, p, chunkBounds, 6, 2, 0, 9, 2, 3, gray, gray, false);
  generateBox(region, p, chunkBounds, 5, 3, 0, 10, 3, 4, light, light, false);
  placeBlock(region, p, lamp, 6, 2, 3, chunkBounds);
  placeBlock(region, p, lamp, 9, 2, 3, chunkBounds);

  if (west.hasOpening[dirIdx(Direction::South)]) {
    generateWaterBox(region, p, chunkBounds, 3, 1, 0, 4, 2, 0);
  }
  if (west.hasOpening[dirIdx(Direction::North)]) {
    generateWaterBox(region, p, chunkBounds, 3, 1, 7, 4, 2, 7);
  }
  if (west.hasOpening[dirIdx(Direction::West)]) {
    generateWaterBox(region, p, chunkBounds, 0, 1, 3, 0, 2, 4);
  }
  if (east.hasOpening[dirIdx(Direction::South)]) {
    generateWaterBox(region, p, chunkBounds, 11, 1, 0, 12, 2, 0);
  }
  if (east.hasOpening[dirIdx(Direction::North)]) {
    generateWaterBox(region, p, chunkBounds, 11, 1, 7, 12, 2, 7);
  }
  if (east.hasOpening[dirIdx(Direction::East)]) {
    generateWaterBox(region, p, chunkBounds, 15, 1, 3, 15, 2, 4);
  }
}

void placeDoubleXYRoom(WorldGenRegion &region, const StructurePiece &p,
                       const BoundingBox &chunkBounds) {
  const UnpackedRoom west = readRoomSlot(p, 0);
  const UnpackedRoom east = readRoomSlot(p, 1);
  const UnpackedRoom westUp = readRoomSlot(p, 2);
  const UnpackedRoom eastUp = readRoomSlot(p, 3);
  const BlockState gray = baseGray();
  const BlockState light = baseLight();
  const BlockState lamp = lampBlock();

  if (west.index / 25 > 0) {
    generateDefaultFloor(region, p, chunkBounds, 8, 0,
                         east.hasOpening[dirIdx(Direction::Down)]);
    generateDefaultFloor(region, p, chunkBounds, 0, 0,
                         west.hasOpening[dirIdx(Direction::Down)]);
  }
  if (!westUp.hasConnection[dirIdx(Direction::Up)]) {
    generateBoxOnFillOnly(region, p, chunkBounds, 1, 8, 1, 7, 8, 6, gray);
  }
  if (!eastUp.hasConnection[dirIdx(Direction::Up)]) {
    generateBoxOnFillOnly(region, p, chunkBounds, 8, 8, 1, 14, 8, 6, gray);
  }

  for (int y = 1; y <= 7; ++y) {
    const BlockState block = (y == 2 || y == 6) ? gray : light;
    generateBox(region, p, chunkBounds, 0, y, 0, 0, y, 7, block, block, false);
    generateBox(region, p, chunkBounds, 15, y, 0, 15, y, 7, block, block,
                false);
    generateBox(region, p, chunkBounds, 1, y, 0, 15, y, 0, block, block, false);
    generateBox(region, p, chunkBounds, 1, y, 7, 14, y, 7, block, block, false);
  }

  generateBox(region, p, chunkBounds, 2, 1, 3, 2, 7, 4, light, light, false);
  generateBox(region, p, chunkBounds, 3, 1, 2, 4, 7, 2, light, light, false);
  generateBox(region, p, chunkBounds, 3, 1, 5, 4, 7, 5, light, light, false);
  generateBox(region, p, chunkBounds, 13, 1, 3, 13, 7, 4, light, light, false);
  generateBox(region, p, chunkBounds, 11, 1, 2, 12, 7, 2, light, light, false);
  generateBox(region, p, chunkBounds, 11, 1, 5, 12, 7, 5, light, light, false);
  generateBox(region, p, chunkBounds, 5, 1, 3, 5, 3, 4, light, light, false);
  generateBox(region, p, chunkBounds, 10, 1, 3, 10, 3, 4, light, light, false);
  generateBox(region, p, chunkBounds, 5, 7, 2, 10, 7, 5, light, light, false);
  generateBox(region, p, chunkBounds, 5, 5, 2, 5, 7, 2, light, light, false);
  generateBox(region, p, chunkBounds, 10, 5, 2, 10, 7, 2, light, light, false);
  generateBox(region, p, chunkBounds, 5, 5, 5, 5, 7, 5, light, light, false);
  generateBox(region, p, chunkBounds, 10, 5, 5, 10, 7, 5, light, light, false);
  placeBlock(region, p, light, 6, 6, 2, chunkBounds);
  placeBlock(region, p, light, 9, 6, 2, chunkBounds);
  placeBlock(region, p, light, 6, 6, 5, chunkBounds);
  placeBlock(region, p, light, 9, 6, 5, chunkBounds);
  generateBox(region, p, chunkBounds, 5, 4, 3, 6, 4, 4, light, light, false);
  generateBox(region, p, chunkBounds, 9, 4, 3, 10, 4, 4, light, light, false);
  placeBlock(region, p, lamp, 5, 4, 2, chunkBounds);
  placeBlock(region, p, lamp, 5, 4, 5, chunkBounds);
  placeBlock(region, p, lamp, 10, 4, 2, chunkBounds);
  placeBlock(region, p, lamp, 10, 4, 5, chunkBounds);

  if (west.hasOpening[dirIdx(Direction::South)]) {
    generateWaterBox(region, p, chunkBounds, 3, 1, 0, 4, 2, 0);
  }
  if (west.hasOpening[dirIdx(Direction::North)]) {
    generateWaterBox(region, p, chunkBounds, 3, 1, 7, 4, 2, 7);
  }
  if (west.hasOpening[dirIdx(Direction::West)]) {
    generateWaterBox(region, p, chunkBounds, 0, 1, 3, 0, 2, 4);
  }
  if (east.hasOpening[dirIdx(Direction::South)]) {
    generateWaterBox(region, p, chunkBounds, 11, 1, 0, 12, 2, 0);
  }
  if (east.hasOpening[dirIdx(Direction::North)]) {
    generateWaterBox(region, p, chunkBounds, 11, 1, 7, 12, 2, 7);
  }
  if (east.hasOpening[dirIdx(Direction::East)]) {
    generateWaterBox(region, p, chunkBounds, 15, 1, 3, 15, 2, 4);
  }
  if (westUp.hasOpening[dirIdx(Direction::South)]) {
    generateWaterBox(region, p, chunkBounds, 3, 5, 0, 4, 6, 0);
  }
  if (westUp.hasOpening[dirIdx(Direction::North)]) {
    generateWaterBox(region, p, chunkBounds, 3, 5, 7, 4, 6, 7);
  }
  if (westUp.hasOpening[dirIdx(Direction::West)]) {
    generateWaterBox(region, p, chunkBounds, 0, 5, 3, 0, 6, 4);
  }
  if (eastUp.hasOpening[dirIdx(Direction::South)]) {
    generateWaterBox(region, p, chunkBounds, 11, 5, 0, 12, 6, 0);
  }
  if (eastUp.hasOpening[dirIdx(Direction::North)]) {
    generateWaterBox(region, p, chunkBounds, 11, 5, 7, 12, 6, 7);
  }
  if (eastUp.hasOpening[dirIdx(Direction::East)]) {
    generateWaterBox(region, p, chunkBounds, 15, 5, 3, 15, 6, 4);
  }
}

void placeDoubleYRoom(WorldGenRegion &region, const StructurePiece &p,
                      const BoundingBox &chunkBounds) {
  const UnpackedRoom bottom = readRoomSlot(p, 0);
  const UnpackedRoom above = readRoomSlot(p, 1);
  const BlockState gray = baseGray();
  const BlockState light = baseLight();

  if (bottom.index / 25 > 0) {
    generateDefaultFloor(region, p, chunkBounds, 0, 0,
                         bottom.hasOpening[dirIdx(Direction::Down)]);
  }
  if (!above.hasConnection[dirIdx(Direction::Up)]) {
    generateBoxOnFillOnly(region, p, chunkBounds, 1, 8, 1, 6, 8, 6, gray);
  }

  generateBox(region, p, chunkBounds, 0, 4, 0, 0, 4, 7, light, light, false);
  generateBox(region, p, chunkBounds, 7, 4, 0, 7, 4, 7, light, light, false);
  generateBox(region, p, chunkBounds, 1, 4, 0, 6, 4, 0, light, light, false);
  generateBox(region, p, chunkBounds, 1, 4, 7, 6, 4, 7, light, light, false);
  generateBox(region, p, chunkBounds, 2, 4, 1, 2, 4, 2, light, light, false);
  generateBox(region, p, chunkBounds, 1, 4, 2, 1, 4, 2, light, light, false);
  generateBox(region, p, chunkBounds, 5, 4, 1, 5, 4, 2, light, light, false);
  generateBox(region, p, chunkBounds, 6, 4, 2, 6, 4, 2, light, light, false);
  generateBox(region, p, chunkBounds, 2, 4, 5, 2, 4, 6, light, light, false);
  generateBox(region, p, chunkBounds, 1, 4, 5, 1, 4, 5, light, light, false);
  generateBox(region, p, chunkBounds, 5, 4, 5, 5, 4, 6, light, light, false);
  generateBox(region, p, chunkBounds, 6, 4, 5, 6, 4, 5, light, light, false);

  UnpackedRoom def = bottom;
  for (int y = 1; y <= 5; y += 4) {
    constexpr int zS = 0;
    if (def.hasOpening[dirIdx(Direction::South)]) {
      generateBox(region, p, chunkBounds, 2, y, zS, 2, y + 2, zS, light, light,
                  false);
      generateBox(region, p, chunkBounds, 5, y, zS, 5, y + 2, zS, light, light,
                  false);
      generateBox(region, p, chunkBounds, 3, y + 2, zS, 4, y + 2, zS, light,
                  light, false);
    } else {
      generateBox(region, p, chunkBounds, 0, y, zS, 7, y + 2, zS, light, light,
                  false);
      generateBox(region, p, chunkBounds, 0, y + 1, zS, 7, y + 1, zS, gray,
                  gray, false);
    }

    constexpr int zN = 7;
    if (def.hasOpening[dirIdx(Direction::North)]) {
      generateBox(region, p, chunkBounds, 2, y, zN, 2, y + 2, zN, light, light,
                  false);
      generateBox(region, p, chunkBounds, 5, y, zN, 5, y + 2, zN, light, light,
                  false);
      generateBox(region, p, chunkBounds, 3, y + 2, zN, 4, y + 2, zN, light,
                  light, false);
    } else {
      generateBox(region, p, chunkBounds, 0, y, zN, 7, y + 2, zN, light, light,
                  false);
      generateBox(region, p, chunkBounds, 0, y + 1, zN, 7, y + 1, zN, gray,
                  gray, false);
    }

    constexpr int xW = 0;
    if (def.hasOpening[dirIdx(Direction::West)]) {
      generateBox(region, p, chunkBounds, xW, y, 2, xW, y + 2, 2, light, light,
                  false);
      generateBox(region, p, chunkBounds, xW, y, 5, xW, y + 2, 5, light, light,
                  false);
      generateBox(region, p, chunkBounds, xW, y + 2, 3, xW, y + 2, 4, light,
                  light, false);
    } else {
      generateBox(region, p, chunkBounds, xW, y, 0, xW, y + 2, 7, light, light,
                  false);
      generateBox(region, p, chunkBounds, xW, y + 1, 0, xW, y + 1, 7, gray,
                  gray, false);
    }

    constexpr int xE = 7;
    if (def.hasOpening[dirIdx(Direction::East)]) {
      generateBox(region, p, chunkBounds, xE, y, 2, xE, y + 2, 2, light, light,
                  false);
      generateBox(region, p, chunkBounds, xE, y, 5, xE, y + 2, 5, light, light,
                  false);
      generateBox(region, p, chunkBounds, xE, y + 2, 3, xE, y + 2, 4, light,
                  light, false);
    } else {
      generateBox(region, p, chunkBounds, xE, y, 0, xE, y + 2, 7, light, light,
                  false);
      generateBox(region, p, chunkBounds, xE, y + 1, 0, xE, y + 1, 7, gray,
                  gray, false);
    }

    def = above;
  }
}

void placeDoubleYZRoom(WorldGenRegion &region, const StructurePiece &p,
                       const BoundingBox &chunkBounds) {
  const UnpackedRoom south = readRoomSlot(p, 0);
  const UnpackedRoom north = readRoomSlot(p, 1);
  const UnpackedRoom southUp = readRoomSlot(p, 2);
  const UnpackedRoom northUp = readRoomSlot(p, 3);
  const BlockState gray = baseGray();
  const BlockState light = baseLight();
  const BlockState black = baseBlack();
  const BlockState lamp = lampBlock();

  if (south.index / 25 > 0) {
    generateDefaultFloor(region, p, chunkBounds, 0, 8,
                         north.hasOpening[dirIdx(Direction::Down)]);
    generateDefaultFloor(region, p, chunkBounds, 0, 0,
                         south.hasOpening[dirIdx(Direction::Down)]);
  }
  if (!southUp.hasConnection[dirIdx(Direction::Up)]) {
    generateBoxOnFillOnly(region, p, chunkBounds, 1, 8, 1, 6, 8, 7, gray);
  }
  if (!northUp.hasConnection[dirIdx(Direction::Up)]) {
    generateBoxOnFillOnly(region, p, chunkBounds, 1, 8, 8, 6, 8, 14, gray);
  }

  for (int y = 1; y <= 7; ++y) {
    const BlockState block = (y == 2 || y == 6) ? gray : light;
    generateBox(region, p, chunkBounds, 0, y, 0, 0, y, 15, block, block, false);
    generateBox(region, p, chunkBounds, 7, y, 0, 7, y, 15, block, block, false);
    generateBox(region, p, chunkBounds, 1, y, 0, 6, y, 0, block, block, false);
    generateBox(region, p, chunkBounds, 1, y, 15, 6, y, 15, block, block,
                false);
  }

  for (int y = 1; y <= 7; ++y) {
    const BlockState block = (y == 2 || y == 6) ? lamp : black;
    generateBox(region, p, chunkBounds, 3, y, 7, 4, y, 8, block, block, false);
  }

  if (south.hasOpening[dirIdx(Direction::South)]) {
    generateWaterBox(region, p, chunkBounds, 3, 1, 0, 4, 2, 0);
  }
  if (south.hasOpening[dirIdx(Direction::East)]) {
    generateWaterBox(region, p, chunkBounds, 7, 1, 3, 7, 2, 4);
  }
  if (south.hasOpening[dirIdx(Direction::West)]) {
    generateWaterBox(region, p, chunkBounds, 0, 1, 3, 0, 2, 4);
  }
  if (north.hasOpening[dirIdx(Direction::North)]) {
    generateWaterBox(region, p, chunkBounds, 3, 1, 15, 4, 2, 15);
  }
  if (north.hasOpening[dirIdx(Direction::West)]) {
    generateWaterBox(region, p, chunkBounds, 0, 1, 11, 0, 2, 12);
  }
  if (north.hasOpening[dirIdx(Direction::East)]) {
    generateWaterBox(region, p, chunkBounds, 7, 1, 11, 7, 2, 12);
  }

  if (southUp.hasOpening[dirIdx(Direction::South)]) {
    generateWaterBox(region, p, chunkBounds, 3, 5, 0, 4, 6, 0);
  }
  if (southUp.hasOpening[dirIdx(Direction::East)]) {
    generateWaterBox(region, p, chunkBounds, 7, 5, 3, 7, 6, 4);
    generateBox(region, p, chunkBounds, 5, 4, 2, 6, 4, 5, light, light, false);
    generateBox(region, p, chunkBounds, 6, 1, 2, 6, 3, 2, light, light, false);
    generateBox(region, p, chunkBounds, 6, 1, 5, 6, 3, 5, light, light, false);
  }
  if (southUp.hasOpening[dirIdx(Direction::West)]) {
    generateWaterBox(region, p, chunkBounds, 0, 5, 3, 0, 6, 4);
    generateBox(region, p, chunkBounds, 1, 4, 2, 2, 4, 5, light, light, false);
    generateBox(region, p, chunkBounds, 1, 1, 2, 1, 3, 2, light, light, false);
    generateBox(region, p, chunkBounds, 1, 1, 5, 1, 3, 5, light, light, false);
  }
  if (northUp.hasOpening[dirIdx(Direction::North)]) {
    generateWaterBox(region, p, chunkBounds, 3, 5, 15, 4, 6, 15);
  }
  if (northUp.hasOpening[dirIdx(Direction::West)]) {
    generateWaterBox(region, p, chunkBounds, 0, 5, 11, 0, 6, 12);
    generateBox(region, p, chunkBounds, 1, 4, 10, 2, 4, 13, light, light,
                false);
    generateBox(region, p, chunkBounds, 1, 1, 10, 1, 3, 10, light, light,
                false);
    generateBox(region, p, chunkBounds, 1, 1, 13, 1, 3, 13, light, light,
                false);
  }
  if (northUp.hasOpening[dirIdx(Direction::East)]) {
    generateWaterBox(region, p, chunkBounds, 7, 5, 11, 7, 6, 12);
    generateBox(region, p, chunkBounds, 5, 4, 10, 6, 4, 13, light, light,
                false);
    generateBox(region, p, chunkBounds, 6, 1, 10, 6, 3, 10, light, light,
                false);
    generateBox(region, p, chunkBounds, 6, 1, 13, 6, 3, 13, light, light,
                false);
  }
}

void placeDoubleZRoom(WorldGenRegion &region, const StructurePiece &p,
                      const BoundingBox &chunkBounds) {
  const UnpackedRoom south = readRoomSlot(p, 0);
  const UnpackedRoom north = readRoomSlot(p, 1);
  const BlockState gray = baseGray();
  const BlockState light = baseLight();
  const BlockState lamp = lampBlock();

  if (south.index / 25 > 0) {
    generateDefaultFloor(region, p, chunkBounds, 0, 8,
                         north.hasOpening[dirIdx(Direction::Down)]);
    generateDefaultFloor(region, p, chunkBounds, 0, 0,
                         south.hasOpening[dirIdx(Direction::Down)]);
  }
  if (!south.hasConnection[dirIdx(Direction::Up)]) {
    generateBoxOnFillOnly(region, p, chunkBounds, 1, 4, 1, 6, 4, 7, gray);
  }
  if (!north.hasConnection[dirIdx(Direction::Up)]) {
    generateBoxOnFillOnly(region, p, chunkBounds, 1, 4, 8, 6, 4, 14, gray);
  }

  generateBox(region, p, chunkBounds, 0, 3, 0, 0, 3, 15, light, light, false);
  generateBox(region, p, chunkBounds, 7, 3, 0, 7, 3, 15, light, light, false);
  generateBox(region, p, chunkBounds, 1, 3, 0, 7, 3, 0, light, light, false);
  generateBox(region, p, chunkBounds, 1, 3, 15, 6, 3, 15, light, light, false);
  generateBox(region, p, chunkBounds, 0, 2, 0, 0, 2, 15, gray, gray, false);
  generateBox(region, p, chunkBounds, 7, 2, 0, 7, 2, 15, gray, gray, false);
  generateBox(region, p, chunkBounds, 1, 2, 0, 7, 2, 0, gray, gray, false);
  generateBox(region, p, chunkBounds, 1, 2, 15, 6, 2, 15, gray, gray, false);
  generateBox(region, p, chunkBounds, 0, 1, 0, 0, 1, 15, light, light, false);
  generateBox(region, p, chunkBounds, 7, 1, 0, 7, 1, 15, light, light, false);
  generateBox(region, p, chunkBounds, 1, 1, 0, 7, 1, 0, light, light, false);
  generateBox(region, p, chunkBounds, 1, 1, 15, 6, 1, 15, light, light, false);
  generateBox(region, p, chunkBounds, 1, 1, 1, 1, 1, 2, light, light, false);
  generateBox(region, p, chunkBounds, 6, 1, 1, 6, 1, 2, light, light, false);
  generateBox(region, p, chunkBounds, 1, 3, 1, 1, 3, 2, light, light, false);
  generateBox(region, p, chunkBounds, 6, 3, 1, 6, 3, 2, light, light, false);
  generateBox(region, p, chunkBounds, 1, 1, 13, 1, 1, 14, light, light, false);
  generateBox(region, p, chunkBounds, 6, 1, 13, 6, 1, 14, light, light, false);
  generateBox(region, p, chunkBounds, 1, 3, 13, 1, 3, 14, light, light, false);
  generateBox(region, p, chunkBounds, 6, 3, 13, 6, 3, 14, light, light, false);
  generateBox(region, p, chunkBounds, 2, 1, 6, 2, 3, 6, light, light, false);
  generateBox(region, p, chunkBounds, 5, 1, 6, 5, 3, 6, light, light, false);
  generateBox(region, p, chunkBounds, 2, 1, 9, 2, 3, 9, light, light, false);
  generateBox(region, p, chunkBounds, 5, 1, 9, 5, 3, 9, light, light, false);
  generateBox(region, p, chunkBounds, 3, 2, 6, 4, 2, 6, light, light, false);
  generateBox(region, p, chunkBounds, 3, 2, 9, 4, 2, 9, light, light, false);
  generateBox(region, p, chunkBounds, 2, 2, 7, 2, 2, 8, light, light, false);
  generateBox(region, p, chunkBounds, 5, 2, 7, 5, 2, 8, light, light, false);
  placeBlock(region, p, lamp, 2, 2, 5, chunkBounds);
  placeBlock(region, p, lamp, 5, 2, 5, chunkBounds);
  placeBlock(region, p, lamp, 2, 2, 10, chunkBounds);
  placeBlock(region, p, lamp, 5, 2, 10, chunkBounds);
  placeBlock(region, p, light, 2, 3, 5, chunkBounds);
  placeBlock(region, p, light, 5, 3, 5, chunkBounds);
  placeBlock(region, p, light, 2, 3, 10, chunkBounds);
  placeBlock(region, p, light, 5, 3, 10, chunkBounds);

  if (south.hasOpening[dirIdx(Direction::South)]) {
    generateWaterBox(region, p, chunkBounds, 3, 1, 0, 4, 2, 0);
  }
  if (south.hasOpening[dirIdx(Direction::East)]) {
    generateWaterBox(region, p, chunkBounds, 7, 1, 3, 7, 2, 4);
  }
  if (south.hasOpening[dirIdx(Direction::West)]) {
    generateWaterBox(region, p, chunkBounds, 0, 1, 3, 0, 2, 4);
  }
  if (north.hasOpening[dirIdx(Direction::North)]) {
    generateWaterBox(region, p, chunkBounds, 3, 1, 15, 4, 2, 15);
  }
  if (north.hasOpening[dirIdx(Direction::West)]) {
    generateWaterBox(region, p, chunkBounds, 0, 1, 11, 0, 2, 12);
  }
  if (north.hasOpening[dirIdx(Direction::East)]) {
    generateWaterBox(region, p, chunkBounds, 7, 1, 11, 7, 2, 12);
  }
}

void placeEntryRoom(WorldGenRegion &region, const StructurePiece &p,
                    const BoundingBox &chunkBounds) {
  const UnpackedRoom def = readRoomSlot(p, 0);
  const BlockState light = baseLight();

  generateBox(region, p, chunkBounds, 0, 3, 0, 2, 3, 7, light, light, false);
  generateBox(region, p, chunkBounds, 5, 3, 0, 7, 3, 7, light, light, false);
  generateBox(region, p, chunkBounds, 0, 2, 0, 1, 2, 7, light, light, false);
  generateBox(region, p, chunkBounds, 6, 2, 0, 7, 2, 7, light, light, false);
  generateBox(region, p, chunkBounds, 0, 1, 0, 0, 1, 7, light, light, false);
  generateBox(region, p, chunkBounds, 7, 1, 0, 7, 1, 7, light, light, false);
  generateBox(region, p, chunkBounds, 0, 1, 7, 7, 3, 7, light, light, false);
  generateBox(region, p, chunkBounds, 1, 1, 0, 2, 3, 0, light, light, false);
  generateBox(region, p, chunkBounds, 5, 1, 0, 6, 3, 0, light, light, false);

  if (def.hasOpening[dirIdx(Direction::North)]) {
    generateWaterBox(region, p, chunkBounds, 3, 1, 7, 4, 2, 7);
  }
  if (def.hasOpening[dirIdx(Direction::West)]) {
    generateWaterBox(region, p, chunkBounds, 0, 1, 3, 1, 2, 4);
  }
  if (def.hasOpening[dirIdx(Direction::East)]) {
    generateWaterBox(region, p, chunkBounds, 6, 1, 3, 7, 2, 4);
  }
}

void placePenthouse(WorldGenRegion &region, const StructurePiece &p,
                    const BoundingBox &chunkBounds) {
  const BlockState gray = baseGray();
  const BlockState light = baseLight();
  const BlockState black = baseBlack();
  const BlockState lamp = lampBlock();

  generateBox(region, p, chunkBounds, 2, -1, 2, 11, -1, 11, light, light,
              false);
  generateBox(region, p, chunkBounds, 0, -1, 0, 1, -1, 11, gray, gray, false);
  generateBox(region, p, chunkBounds, 12, -1, 0, 13, -1, 11, gray, gray, false);
  generateBox(region, p, chunkBounds, 2, -1, 0, 11, -1, 1, gray, gray, false);
  generateBox(region, p, chunkBounds, 2, -1, 12, 11, -1, 13, gray, gray, false);
  generateBox(region, p, chunkBounds, 0, 0, 0, 0, 0, 13, light, light, false);
  generateBox(region, p, chunkBounds, 13, 0, 0, 13, 0, 13, light, light, false);
  generateBox(region, p, chunkBounds, 1, 0, 0, 12, 0, 0, light, light, false);
  generateBox(region, p, chunkBounds, 1, 0, 13, 12, 0, 13, light, light, false);

  for (int i = 2; i <= 11; i += 3) {
    placeBlock(region, p, lamp, 0, 0, i, chunkBounds);
    placeBlock(region, p, lamp, 13, 0, i, chunkBounds);
    placeBlock(region, p, lamp, i, 0, 0, chunkBounds);
  }

  generateBox(region, p, chunkBounds, 2, 0, 3, 4, 0, 9, light, light, false);
  generateBox(region, p, chunkBounds, 9, 0, 3, 11, 0, 9, light, light, false);
  generateBox(region, p, chunkBounds, 4, 0, 9, 9, 0, 11, light, light, false);
  placeBlock(region, p, light, 5, 0, 8, chunkBounds);
  placeBlock(region, p, light, 8, 0, 8, chunkBounds);
  placeBlock(region, p, light, 10, 0, 10, chunkBounds);
  placeBlock(region, p, light, 3, 0, 10, chunkBounds);
  generateBox(region, p, chunkBounds, 3, 0, 3, 3, 0, 7, black, black, false);
  generateBox(region, p, chunkBounds, 10, 0, 3, 10, 0, 7, black, black, false);
  generateBox(region, p, chunkBounds, 6, 0, 10, 7, 0, 10, black, black, false);

  int x = 3;
  for (int i = 0; i < 2; ++i) {
    for (int z = 2; z <= 8; z += 3) {
      generateBox(region, p, chunkBounds, x, 0, z, x, 2, z, light, light,
                  false);
    }
    x = 10;
  }

  generateBox(region, p, chunkBounds, 5, 0, 10, 5, 2, 10, light, light, false);
  generateBox(region, p, chunkBounds, 8, 0, 10, 8, 2, 10, light, light, false);
  generateBox(region, p, chunkBounds, 6, -1, 7, 7, -1, 8, black, black, false);
  generateWaterBox(region, p, chunkBounds, 6, -1, 3, 7, -1, 4);
  spawnElder(region, p, chunkBounds, 6, 1, 6);
}

void placeSimpleRoom(WorldGenRegion &region, const StructurePiece &p,
                     const BoundingBox &chunkBounds, RandomSource &rng) {
  const UnpackedRoom def = readRoomSlot(p, 0);
  const int mainDesign = p.variant;
  const BlockState gray = baseGray();
  const BlockState light = baseLight();
  const BlockState black = baseBlack();
  const BlockState lamp = lampBlock();

  if (def.index / 25 > 0) {
    generateDefaultFloor(region, p, chunkBounds, 0, 0,
                         def.hasOpening[dirIdx(Direction::Down)]);
  }
  if (!def.hasConnection[dirIdx(Direction::Up)]) {
    generateBoxOnFillOnly(region, p, chunkBounds, 1, 4, 1, 6, 4, 6, gray);
  }

  const bool centerPillar =
      mainDesign != 0 && rng.nextBoolean() &&
      !def.hasOpening[dirIdx(Direction::Down)] &&
      !def.hasOpening[dirIdx(Direction::Up)] && def.countOpenings() > 1;

  if (mainDesign == 0) {
    generateBox(region, p, chunkBounds, 0, 1, 0, 2, 1, 2, light, light, false);
    generateBox(region, p, chunkBounds, 0, 3, 0, 2, 3, 2, light, light, false);
    generateBox(region, p, chunkBounds, 0, 2, 0, 0, 2, 2, gray, gray, false);
    generateBox(region, p, chunkBounds, 1, 2, 0, 2, 2, 0, gray, gray, false);
    placeBlock(region, p, lamp, 1, 2, 1, chunkBounds);
    generateBox(region, p, chunkBounds, 5, 1, 0, 7, 1, 2, light, light, false);
    generateBox(region, p, chunkBounds, 5, 3, 0, 7, 3, 2, light, light, false);
    generateBox(region, p, chunkBounds, 7, 2, 0, 7, 2, 2, gray, gray, false);
    generateBox(region, p, chunkBounds, 5, 2, 0, 6, 2, 0, gray, gray, false);
    placeBlock(region, p, lamp, 6, 2, 1, chunkBounds);
    generateBox(region, p, chunkBounds, 0, 1, 5, 2, 1, 7, light, light, false);
    generateBox(region, p, chunkBounds, 0, 3, 5, 2, 3, 7, light, light, false);
    generateBox(region, p, chunkBounds, 0, 2, 5, 0, 2, 7, gray, gray, false);
    generateBox(region, p, chunkBounds, 1, 2, 7, 2, 2, 7, gray, gray, false);
    placeBlock(region, p, lamp, 1, 2, 6, chunkBounds);
    generateBox(region, p, chunkBounds, 5, 1, 5, 7, 1, 7, light, light, false);
    generateBox(region, p, chunkBounds, 5, 3, 5, 7, 3, 7, light, light, false);
    generateBox(region, p, chunkBounds, 7, 2, 5, 7, 2, 7, gray, gray, false);
    generateBox(region, p, chunkBounds, 5, 2, 7, 6, 2, 7, gray, gray, false);
    placeBlock(region, p, lamp, 6, 2, 6, chunkBounds);

    if (def.hasOpening[dirIdx(Direction::South)]) {
      generateBox(region, p, chunkBounds, 3, 3, 0, 4, 3, 0, light, light,
                  false);
    } else {
      generateBox(region, p, chunkBounds, 3, 3, 0, 4, 3, 1, light, light,
                  false);
      generateBox(region, p, chunkBounds, 3, 2, 0, 4, 2, 0, gray, gray, false);
      generateBox(region, p, chunkBounds, 3, 1, 0, 4, 1, 1, light, light,
                  false);
    }
    if (def.hasOpening[dirIdx(Direction::North)]) {
      generateBox(region, p, chunkBounds, 3, 3, 7, 4, 3, 7, light, light,
                  false);
    } else {
      generateBox(region, p, chunkBounds, 3, 3, 6, 4, 3, 7, light, light,
                  false);
      generateBox(region, p, chunkBounds, 3, 2, 7, 4, 2, 7, gray, gray, false);
      generateBox(region, p, chunkBounds, 3, 1, 6, 4, 1, 7, light, light,
                  false);
    }
    if (def.hasOpening[dirIdx(Direction::West)]) {
      generateBox(region, p, chunkBounds, 0, 3, 3, 0, 3, 4, light, light,
                  false);
    } else {
      generateBox(region, p, chunkBounds, 0, 3, 3, 1, 3, 4, light, light,
                  false);
      generateBox(region, p, chunkBounds, 0, 2, 3, 0, 2, 4, gray, gray, false);
      generateBox(region, p, chunkBounds, 0, 1, 3, 1, 1, 4, light, light,
                  false);
    }
    if (def.hasOpening[dirIdx(Direction::East)]) {
      generateBox(region, p, chunkBounds, 7, 3, 3, 7, 3, 4, light, light,
                  false);
    } else {
      generateBox(region, p, chunkBounds, 6, 3, 3, 7, 3, 4, light, light,
                  false);
      generateBox(region, p, chunkBounds, 7, 2, 3, 7, 2, 4, gray, gray, false);
      generateBox(region, p, chunkBounds, 6, 1, 3, 7, 1, 4, light, light,
                  false);
    }
  } else if (mainDesign == 1) {
    generateBox(region, p, chunkBounds, 2, 1, 2, 2, 3, 2, light, light, false);
    generateBox(region, p, chunkBounds, 2, 1, 5, 2, 3, 5, light, light, false);
    generateBox(region, p, chunkBounds, 5, 1, 5, 5, 3, 5, light, light, false);
    generateBox(region, p, chunkBounds, 5, 1, 2, 5, 3, 2, light, light, false);
    placeBlock(region, p, lamp, 2, 2, 2, chunkBounds);
    placeBlock(region, p, lamp, 2, 2, 5, chunkBounds);
    placeBlock(region, p, lamp, 5, 2, 5, chunkBounds);
    placeBlock(region, p, lamp, 5, 2, 2, chunkBounds);
    generateBox(region, p, chunkBounds, 0, 1, 0, 1, 3, 0, light, light, false);
    generateBox(region, p, chunkBounds, 0, 1, 1, 0, 3, 1, light, light, false);
    generateBox(region, p, chunkBounds, 0, 1, 7, 1, 3, 7, light, light, false);
    generateBox(region, p, chunkBounds, 0, 1, 6, 0, 3, 6, light, light, false);
    generateBox(region, p, chunkBounds, 6, 1, 7, 7, 3, 7, light, light, false);
    generateBox(region, p, chunkBounds, 7, 1, 6, 7, 3, 6, light, light, false);
    generateBox(region, p, chunkBounds, 6, 1, 0, 7, 3, 0, light, light, false);
    generateBox(region, p, chunkBounds, 7, 1, 1, 7, 3, 1, light, light, false);
    placeBlock(region, p, gray, 1, 2, 0, chunkBounds);
    placeBlock(region, p, gray, 0, 2, 1, chunkBounds);
    placeBlock(region, p, gray, 1, 2, 7, chunkBounds);
    placeBlock(region, p, gray, 0, 2, 6, chunkBounds);
    placeBlock(region, p, gray, 6, 2, 7, chunkBounds);
    placeBlock(region, p, gray, 7, 2, 6, chunkBounds);
    placeBlock(region, p, gray, 6, 2, 0, chunkBounds);
    placeBlock(region, p, gray, 7, 2, 1, chunkBounds);

    if (!def.hasOpening[dirIdx(Direction::South)]) {
      generateBox(region, p, chunkBounds, 1, 3, 0, 6, 3, 0, light, light,
                  false);
      generateBox(region, p, chunkBounds, 1, 2, 0, 6, 2, 0, gray, gray, false);
      generateBox(region, p, chunkBounds, 1, 1, 0, 6, 1, 0, light, light,
                  false);
    }
    if (!def.hasOpening[dirIdx(Direction::North)]) {
      generateBox(region, p, chunkBounds, 1, 3, 7, 6, 3, 7, light, light,
                  false);
      generateBox(region, p, chunkBounds, 1, 2, 7, 6, 2, 7, gray, gray, false);
      generateBox(region, p, chunkBounds, 1, 1, 7, 6, 1, 7, light, light,
                  false);
    }
    if (!def.hasOpening[dirIdx(Direction::West)]) {
      generateBox(region, p, chunkBounds, 0, 3, 1, 0, 3, 6, light, light,
                  false);
      generateBox(region, p, chunkBounds, 0, 2, 1, 0, 2, 6, gray, gray, false);
      generateBox(region, p, chunkBounds, 0, 1, 1, 0, 1, 6, light, light,
                  false);
    }
    if (!def.hasOpening[dirIdx(Direction::East)]) {
      generateBox(region, p, chunkBounds, 7, 3, 1, 7, 3, 6, light, light,
                  false);
      generateBox(region, p, chunkBounds, 7, 2, 1, 7, 2, 6, gray, gray, false);
      generateBox(region, p, chunkBounds, 7, 1, 1, 7, 1, 6, light, light,
                  false);
    }
  } else if (mainDesign == 2) {
    generateBox(region, p, chunkBounds, 0, 1, 0, 0, 1, 7, light, light, false);
    generateBox(region, p, chunkBounds, 7, 1, 0, 7, 1, 7, light, light, false);
    generateBox(region, p, chunkBounds, 1, 1, 0, 6, 1, 0, light, light, false);
    generateBox(region, p, chunkBounds, 1, 1, 7, 6, 1, 7, light, light, false);
    generateBox(region, p, chunkBounds, 0, 2, 0, 0, 2, 7, black, black, false);
    generateBox(region, p, chunkBounds, 7, 2, 0, 7, 2, 7, black, black, false);
    generateBox(region, p, chunkBounds, 1, 2, 0, 6, 2, 0, black, black, false);
    generateBox(region, p, chunkBounds, 1, 2, 7, 6, 2, 7, black, black, false);
    generateBox(region, p, chunkBounds, 0, 3, 0, 0, 3, 7, light, light, false);
    generateBox(region, p, chunkBounds, 7, 3, 0, 7, 3, 7, light, light, false);
    generateBox(region, p, chunkBounds, 1, 3, 0, 6, 3, 0, light, light, false);
    generateBox(region, p, chunkBounds, 1, 3, 7, 6, 3, 7, light, light, false);
    generateBox(region, p, chunkBounds, 0, 1, 3, 0, 2, 4, black, black, false);
    generateBox(region, p, chunkBounds, 7, 1, 3, 7, 2, 4, black, black, false);
    generateBox(region, p, chunkBounds, 3, 1, 0, 4, 2, 0, black, black, false);
    generateBox(region, p, chunkBounds, 3, 1, 7, 4, 2, 7, black, black, false);

    if (def.hasOpening[dirIdx(Direction::South)]) {
      generateWaterBox(region, p, chunkBounds, 3, 1, 0, 4, 2, 0);
    }
    if (def.hasOpening[dirIdx(Direction::North)]) {
      generateWaterBox(region, p, chunkBounds, 3, 1, 7, 4, 2, 7);
    }
    if (def.hasOpening[dirIdx(Direction::West)]) {
      generateWaterBox(region, p, chunkBounds, 0, 1, 3, 0, 2, 4);
    }
    if (def.hasOpening[dirIdx(Direction::East)]) {
      generateWaterBox(region, p, chunkBounds, 7, 1, 3, 7, 2, 4);
    }
  }

  if (centerPillar) {
    generateBox(region, p, chunkBounds, 3, 1, 3, 4, 1, 4, light, light, false);
    generateBox(region, p, chunkBounds, 3, 2, 3, 4, 2, 4, gray, gray, false);
    generateBox(region, p, chunkBounds, 3, 3, 3, 4, 3, 4, light, light, false);
  }
}

void placeSimpleTopRoom(WorldGenRegion &region, const StructurePiece &p,
                        const BoundingBox &chunkBounds, RandomSource &rng) {
  const UnpackedRoom def = readRoomSlot(p, 0);
  const BlockState gray = baseGray();
  const BlockState light = baseLight();
  const BlockState black = baseBlack();
  const BlockState wetSponge = Blocks::WET_SPONGE.defaultState();

  if (def.index / 25 > 0) {
    generateDefaultFloor(region, p, chunkBounds, 0, 0,
                         def.hasOpening[dirIdx(Direction::Down)]);
  }
  if (!def.hasConnection[dirIdx(Direction::Up)]) {
    generateBoxOnFillOnly(region, p, chunkBounds, 1, 4, 1, 6, 4, 6, gray);
  }

  for (int x = 1; x <= 6; ++x) {
    for (int z = 1; z <= 6; ++z) {
      if (rng.nextInt(3) != 0) {
        const int y0 = 2 + (rng.nextInt(4) == 0 ? 0 : 1);
        generateBox(region, p, chunkBounds, x, y0, z, x, 3, z, wetSponge,
                    wetSponge, false);
      }
    }
  }

  generateBox(region, p, chunkBounds, 0, 1, 0, 0, 1, 7, light, light, false);
  generateBox(region, p, chunkBounds, 7, 1, 0, 7, 1, 7, light, light, false);
  generateBox(region, p, chunkBounds, 1, 1, 0, 6, 1, 0, light, light, false);
  generateBox(region, p, chunkBounds, 1, 1, 7, 6, 1, 7, light, light, false);
  generateBox(region, p, chunkBounds, 0, 2, 0, 0, 2, 7, black, black, false);
  generateBox(region, p, chunkBounds, 7, 2, 0, 7, 2, 7, black, black, false);
  generateBox(region, p, chunkBounds, 1, 2, 0, 6, 2, 0, black, black, false);
  generateBox(region, p, chunkBounds, 1, 2, 7, 6, 2, 7, black, black, false);
  generateBox(region, p, chunkBounds, 0, 3, 0, 0, 3, 7, light, light, false);
  generateBox(region, p, chunkBounds, 7, 3, 0, 7, 3, 7, light, light, false);
  generateBox(region, p, chunkBounds, 1, 3, 0, 6, 3, 0, light, light, false);
  generateBox(region, p, chunkBounds, 1, 3, 7, 6, 3, 7, light, light, false);
  generateBox(region, p, chunkBounds, 0, 1, 3, 0, 2, 4, black, black, false);
  generateBox(region, p, chunkBounds, 7, 1, 3, 7, 2, 4, black, black, false);
  generateBox(region, p, chunkBounds, 3, 1, 0, 4, 2, 0, black, black, false);
  generateBox(region, p, chunkBounds, 3, 1, 7, 4, 2, 7, black, black, false);

  if (def.hasOpening[dirIdx(Direction::South)]) {
    generateWaterBox(region, p, chunkBounds, 3, 1, 0, 4, 2, 0);
  }
}

void placeWingRoom(WorldGenRegion &region, const StructurePiece &p,
                   const BoundingBox &chunkBounds) {
  const int mainDesign = p.variant;
  const BlockState light = baseLight();
  const BlockState black = baseBlack();
  const BlockState lamp = lampBlock();

  if (mainDesign == 0) {
    for (int i = 0; i < 4; ++i) {
      generateBox(region, p, chunkBounds, 10 - i, 3 - i, 20 - i, 12 + i, 3 - i,
                  20, light, light, false);
    }
    generateBox(region, p, chunkBounds, 7, 0, 6, 15, 0, 16, light, light,
                false);
    generateBox(region, p, chunkBounds, 6, 0, 6, 6, 3, 20, light, light, false);
    generateBox(region, p, chunkBounds, 16, 0, 6, 16, 3, 20, light, light,
                false);
    generateBox(region, p, chunkBounds, 7, 1, 7, 7, 1, 20, light, light, false);
    generateBox(region, p, chunkBounds, 15, 1, 7, 15, 1, 20, light, light,
                false);
    generateBox(region, p, chunkBounds, 7, 1, 6, 9, 3, 6, light, light, false);
    generateBox(region, p, chunkBounds, 13, 1, 6, 15, 3, 6, light, light,
                false);
    generateBox(region, p, chunkBounds, 8, 1, 7, 9, 1, 7, light, light, false);
    generateBox(region, p, chunkBounds, 13, 1, 7, 14, 1, 7, light, light,
                false);
    generateBox(region, p, chunkBounds, 9, 0, 5, 13, 0, 5, light, light, false);
    generateBox(region, p, chunkBounds, 10, 0, 7, 12, 0, 7, black, black,
                false);
    generateBox(region, p, chunkBounds, 8, 0, 10, 8, 0, 12, black, black,
                false);
    generateBox(region, p, chunkBounds, 14, 0, 10, 14, 0, 12, black, black,
                false);

    for (int z = 18; z >= 7; z -= 3) {
      placeBlock(region, p, lamp, 6, 3, z, chunkBounds);
      placeBlock(region, p, lamp, 16, 3, z, chunkBounds);
    }

    placeBlock(region, p, lamp, 10, 0, 10, chunkBounds);
    placeBlock(region, p, lamp, 12, 0, 10, chunkBounds);
    placeBlock(region, p, lamp, 10, 0, 12, chunkBounds);
    placeBlock(region, p, lamp, 12, 0, 12, chunkBounds);
    placeBlock(region, p, lamp, 8, 3, 6, chunkBounds);
    placeBlock(region, p, lamp, 14, 3, 6, chunkBounds);
    placeBlock(region, p, light, 4, 2, 4, chunkBounds);
    placeBlock(region, p, lamp, 4, 1, 4, chunkBounds);
    placeBlock(region, p, light, 4, 0, 4, chunkBounds);
    placeBlock(region, p, light, 18, 2, 4, chunkBounds);
    placeBlock(region, p, lamp, 18, 1, 4, chunkBounds);
    placeBlock(region, p, light, 18, 0, 4, chunkBounds);
    placeBlock(region, p, light, 4, 2, 18, chunkBounds);
    placeBlock(region, p, lamp, 4, 1, 18, chunkBounds);
    placeBlock(region, p, light, 4, 0, 18, chunkBounds);
    placeBlock(region, p, light, 18, 2, 18, chunkBounds);
    placeBlock(region, p, lamp, 18, 1, 18, chunkBounds);
    placeBlock(region, p, light, 18, 0, 18, chunkBounds);
    placeBlock(region, p, light, 9, 7, 20, chunkBounds);
    placeBlock(region, p, light, 13, 7, 20, chunkBounds);
    generateBox(region, p, chunkBounds, 6, 0, 21, 7, 4, 21, light, light,
                false);
    generateBox(region, p, chunkBounds, 15, 0, 21, 16, 4, 21, light, light,
                false);
    spawnElder(region, p, chunkBounds, 11, 2, 16);
  } else if (mainDesign == 1) {
    generateBox(region, p, chunkBounds, 9, 3, 18, 13, 3, 20, light, light,
                false);
    generateBox(region, p, chunkBounds, 9, 0, 18, 9, 2, 18, light, light,
                false);
    generateBox(region, p, chunkBounds, 13, 0, 18, 13, 2, 18, light, light,
                false);

    int x = 9;
    for (int i = 0; i < 2; ++i) {
      placeBlock(region, p, light, x, 6, 20, chunkBounds);
      placeBlock(region, p, lamp, x, 5, 20, chunkBounds);
      placeBlock(region, p, light, x, 4, 20, chunkBounds);
      x = 13;
    }

    generateBox(region, p, chunkBounds, 7, 3, 7, 15, 3, 14, light, light,
                false);
    int pillarX = 10;
    for (int i = 0; i < 2; ++i) {
      generateBox(region, p, chunkBounds, pillarX, 0, 10, pillarX, 6, 10, light,
                  light, false);
      generateBox(region, p, chunkBounds, pillarX, 0, 12, pillarX, 6, 12, light,
                  light, false);
      placeBlock(region, p, lamp, pillarX, 0, 10, chunkBounds);
      placeBlock(region, p, lamp, pillarX, 0, 12, chunkBounds);
      placeBlock(region, p, lamp, pillarX, 4, 10, chunkBounds);
      placeBlock(region, p, lamp, pillarX, 4, 12, chunkBounds);
      pillarX = 12;
    }

    pillarX = 8;
    for (int i = 0; i < 2; ++i) {
      generateBox(region, p, chunkBounds, pillarX, 0, 7, pillarX, 2, 7, light,
                  light, false);
      generateBox(region, p, chunkBounds, pillarX, 0, 14, pillarX, 2, 14, light,
                  light, false);
      pillarX = 14;
    }

    generateBox(region, p, chunkBounds, 8, 3, 8, 8, 3, 13, black, black, false);
    generateBox(region, p, chunkBounds, 14, 3, 8, 14, 3, 13, black, black,
                false);
    spawnElder(region, p, chunkBounds, 11, 5, 13);
  }
}

bool checkMonumentBiomes(const StructureDefinition &def,
                         const NoiseBasedChunkGenerator &gen, RandomState &rs,
                         std::int64_t worldSeed, ChunkTicketPos chunkPos) {
  const auto &regs = gen.registries();
  const auto &biomeSource = gen.biomeSource();
  const auto &sampler = rs.sampler();

  const int centerX9 = (chunkPos.x << 4) + 9;
  const int centerZ9 = (chunkPos.z << 4) + 9;
  const int seaY = gen.seaLevel();
  constexpr int kSurroundingRadius = 29;

  const int x0 = (centerX9 - kSurroundingRadius) >> 2;
  const int y0 = (seaY - kSurroundingRadius) >> 2;
  const int z0 = (centerZ9 - kSurroundingRadius) >> 2;
  const int x1 = (centerX9 + kSurroundingRadius) >> 2;
  const int y1 = (seaY + kSurroundingRadius) >> 2;
  const int z1 = (centerZ9 + kSurroundingRadius) >> 2;

  const std::vector<std::uint64_t> *surroundingMask =
      regs.findBiomeTagMask("#minecraft:required_ocean_monument_surrounding");
  if (!surroundingMask) {
    surroundingMask = regs.findBiomeTagMask("#minecraft:is_ocean");
  }

  for (int qz = z0; qz <= z1; ++qz) {
    for (int qx = x0; qx <= x1; ++qx) {
      for (int qy = y0; qy <= y1; ++qy) {
        const std::string_view biome =
            biomeSource.getNoiseBiome(qx, qy, qz, sampler);
        if (surroundingMask != nullptr) {
          const std::uint16_t bid = regs.findBiomeId(biome);
          if (!WorldgenRegistries::biomeMatchesMask(bid, *surroundingMask)) {
            return false;
          }
        } else if (!def.biomeSelectors.empty()) {
          bool matched = false;
          for (const auto &sel : def.biomeSelectors) {
            if (regs.biomeMatches(biome, sel)) {
              matched = true;
              break;
            }
          }
          if (!matched)
            return false;
        }
      }
    }
  }

  const int midX = (chunkPos.x << 4) + 8;
  const int midZ = (chunkPos.z << 4) + 8;
  const int midY =
      gen.getBaseHeight(midX, midZ, HeightmapType::OceanFloorWG, worldSeed) - 1;
  return structureBiomeMatches(def, gen, rs, midX, midY, midZ);
}

} // namespace

std::optional<StructureStart> generateOceanMonumentStart(
    const StructureDefinition &def, const NoiseBasedChunkGenerator &gen,
    RandomState &rs, const ChunkGeneratorStructureState &structState,
    std::int64_t worldSeed, ChunkTicketPos chunkPos, int minY, int height) {
  (void)structState;
  (void)minY;
  (void)height;

  if (!checkMonumentBiomes(def, gen, rs, worldSeed, chunkPos)) {
    return std::nullopt;
  }

  LegacyRandomSource random(0);
  worldgen_random::setLargeFeatureSeed(random, worldSeed, chunkPos.x,
                                       chunkPos.z);

  const int offsetX = (chunkPos.x << 4) - 29;
  const int offsetZ = (chunkPos.z << 4) - 29;
  const Direction orientation = getRandomHorizontalDirection(random);

  StructurePiece building;
  building.kind = StructurePiece::Kind::ProceduralPiece;
  building.proceduralType = ProceduralPieceType::MonumentBuilding;
  building.orientation = orientation;
  building.genDepth = 0;
  building.boundingBox =
      makePieceBoundingBox(offsetX, 39, offsetZ, orientation, 58, 23, 58);

  // Build 5x5x3 RoomDefinition graph matching MonumentBuilding.generateRoomGraph
  std::array<std::unique_ptr<RoomDefinition>, kGridSize> roomGrid;
  for (int x = 0; x < 5; ++x) {
    for (int z = 0; z < 4; ++z) {
      const int pos = getRoomIndex(x, 0, z);
      roomGrid[static_cast<std::size_t>(pos)] =
          std::make_unique<RoomDefinition>(pos);
    }
  }
  for (int x = 0; x < 5; ++x) {
    for (int z = 0; z < 4; ++z) {
      const int pos = getRoomIndex(x, 1, z);
      roomGrid[static_cast<std::size_t>(pos)] =
          std::make_unique<RoomDefinition>(pos);
    }
  }
  for (int x = 1; x < 4; ++x) {
    for (int z = 0; z < 2; ++z) {
      const int pos = getRoomIndex(x, 2, z);
      roomGrid[static_cast<std::size_t>(pos)] =
          std::make_unique<RoomDefinition>(pos);
    }
  }

  RoomDefinition *sourceRoom =
      roomGrid[static_cast<std::size_t>(kGridRoomSourceIndex)].get();

  for (int x = 0; x < 5; ++x) {
    for (int z = 0; z < 5; ++z) {
      for (int y = 0; y < 3; ++y) {
        const int pos = getRoomIndex(x, y, z);
        RoomDefinition *curr = roomGrid[static_cast<std::size_t>(pos)].get();
        if (!curr)
          continue;
        for (Direction dir : kAllDirections) {
          const int nx = x + stepX(dir);
          const int ny = y + stepY(dir);
          const int nz = z + stepZ(dir);
          if (nx >= 0 && nx < 5 && nz >= 0 && nz < 5 && ny >= 0 && ny < 3) {
            const int npos = getRoomIndex(nx, ny, nz);
            RoomDefinition *neigh =
                roomGrid[static_cast<std::size_t>(npos)].get();
            if (neigh != nullptr) {
              if (nz == z) {
                curr->setConnection(dir, neigh);
              } else {
                curr->setConnection(opposite(dir), neigh);
              }
            }
          }
        }
      }
    }
  }

  auto roofRoom = std::make_unique<RoomDefinition>(kPenthouseIndex);
  auto leftWingRoom = std::make_unique<RoomDefinition>(kLeftWingIndex);
  auto rightWingRoom = std::make_unique<RoomDefinition>(kRightWingIndex);

  roomGrid[static_cast<std::size_t>(kGridRoomTopConnectIndex)]->setConnection(
      Direction::Up, roofRoom.get());
  roomGrid[static_cast<std::size_t>(kGridRoomLeftWingConnectIndex)]
      ->setConnection(Direction::South, leftWingRoom.get());
  roomGrid[static_cast<std::size_t>(kGridRoomRightWingConnectIndex)]
      ->setConnection(Direction::South, rightWingRoom.get());

  roofRoom->claimed = true;
  leftWingRoom->claimed = true;
  rightWingRoom->claimed = true;

  sourceRoom->isSource = true;
  RoomDefinition *coreRoom =
      roomGrid[static_cast<std::size_t>(getRoomIndex(random.nextInt(4), 0, 2))]
          .get();

  constexpr int kEast = dirIdx(Direction::East);
  constexpr int kNorth = dirIdx(Direction::North);
  constexpr int kUp = dirIdx(Direction::Up);

  RoomDefinition *coreEast = coreRoom->connections[kEast];
  RoomDefinition *coreNorth = coreRoom->connections[kNorth];
  RoomDefinition *coreEastNorth = coreEast->connections[kNorth];
  RoomDefinition *coreUp = coreRoom->connections[kUp];
  RoomDefinition *coreEastUp = coreEast->connections[kUp];
  RoomDefinition *coreNorthUp = coreNorth->connections[kUp];
  RoomDefinition *coreEastNorthUp = coreEastNorth->connections[kUp];

  coreRoom->claimed = true;
  coreEast->claimed = true;
  coreNorth->claimed = true;
  coreEastNorth->claimed = true;
  coreUp->claimed = true;
  coreEastUp->claimed = true;
  coreNorthUp->claimed = true;
  coreEastNorthUp->claimed = true;

  std::vector<RoomDefinition *> roomDefs;
  roomDefs.reserve(kGridSize);
  for (auto &cell : roomGrid) {
    if (cell != nullptr) {
      cell->updateOpenings();
      roomDefs.push_back(cell.get());
    }
  }
  roofRoom->updateOpenings();

  javaShuffle(roomDefs, random);

  int scanIndex = 1;
  for (RoomDefinition *defPtr : roomDefs) {
    int closeCount = 0;
    int attemptCount = 0;
    while (closeCount < 2 && attemptCount < 5) {
      ++attemptCount;
      const int f = random.nextInt(6);
      if (defPtr->hasOpening[static_cast<std::size_t>(f)]) {
        const int of = dirIdx(opposite(static_cast<Direction>(f)));
        RoomDefinition *neighbor =
            defPtr->connections[static_cast<std::size_t>(f)];
        defPtr->hasOpening[static_cast<std::size_t>(f)] = false;
        neighbor->hasOpening[static_cast<std::size_t>(of)] = false;
        if (defPtr->findSource(scanIndex++) &&
            neighbor->findSource(scanIndex++)) {
          ++closeCount;
        } else {
          defPtr->hasOpening[static_cast<std::size_t>(f)] = true;
          neighbor->hasOpening[static_cast<std::size_t>(of)] = true;
        }
      }
    }
  }

  roomDefs.push_back(roofRoom.get());
  roomDefs.push_back(leftWingRoom.get());
  roomDefs.push_back(rightWingRoom.get());

  sourceRoom->claimed = true;

  building.flags = packRoomNode(*sourceRoom);
  building.extraData = {static_cast<int>(packRoomNode(*sourceRoom)),
                        static_cast<int>(packRoomNode(*coreRoom))};

  std::vector<StructurePiece> childPieces;
  childPieces.push_back(makeRoomPiece(ProceduralPieceType::MonumentEntryRoom,
                                      orientation, *sourceRoom, 1, 1, 1, 0,
                                      {sourceRoom}));
  childPieces.push_back(makeRoomPiece(
      ProceduralPieceType::MonumentCoreRoom, orientation, *coreRoom, 2, 2, 2, 0,
      {coreRoom, coreEast, coreNorth, coreEastNorth, coreUp, coreEastUp,
       coreNorthUp, coreEastNorthUp}));

  for (RoomDefinition *defPtr : roomDefs) {
    if (!defPtr->claimed && !defPtr->isSpecial()) {
      if (fitsDoubleXY(*defPtr)) {
        childPieces.push_back(createDoubleXY(orientation, *defPtr));
      } else if (fitsDoubleYZ(*defPtr)) {
        childPieces.push_back(createDoubleYZ(orientation, *defPtr));
      } else if (fitsDoubleZ(*defPtr)) {
        childPieces.push_back(createDoubleZ(orientation, *defPtr));
      } else if (fitsDoubleX(*defPtr)) {
        childPieces.push_back(createDoubleX(orientation, *defPtr));
      } else if (fitsDoubleY(*defPtr)) {
        childPieces.push_back(createDoubleY(orientation, *defPtr));
      } else if (fitsSimpleTop(*defPtr)) {
        childPieces.push_back(createSimpleTop(orientation, *defPtr));
      } else {
        childPieces.push_back(createSimple(orientation, *defPtr, random));
      }
    }
  }

  const Pos interiorOffset = getWorldPos(building, 9, 0, 22);
  for (StructurePiece &child : childPieces) {
    child.boundingBox = child.boundingBox.moved(
        interiorOffset.x, interiorOffset.y, interiorOffset.z);
  }

  const BoundingBox leftWingBB = BoundingBox::fromCorners(
      getWorldPos(building, 1, 1, 1), getWorldPos(building, 23, 8, 21));
  const BoundingBox rightWingBB = BoundingBox::fromCorners(
      getWorldPos(building, 34, 1, 1), getWorldPos(building, 56, 8, 21));
  const BoundingBox penthouseBB = BoundingBox::fromCorners(
      getWorldPos(building, 22, 13, 22), getWorldPos(building, 35, 17, 35));

  std::uint32_t wingRandom = static_cast<std::uint32_t>(random.nextInt());

  StructurePiece leftWingPiece;
  leftWingPiece.kind = StructurePiece::Kind::ProceduralPiece;
  leftWingPiece.proceduralType = ProceduralPieceType::MonumentWingRoom;
  leftWingPiece.orientation = orientation;
  leftWingPiece.genDepth = 1;
  leftWingPiece.boundingBox = leftWingBB;
  leftWingPiece.variant = static_cast<int>(wingRandom & 1u);
  leftWingPiece.flags = packRoomNode(*leftWingRoom);
  leftWingPiece.extraData = {static_cast<int>(packRoomNode(*leftWingRoom))};
  ++wingRandom;

  StructurePiece rightWingPiece;
  rightWingPiece.kind = StructurePiece::Kind::ProceduralPiece;
  rightWingPiece.proceduralType = ProceduralPieceType::MonumentWingRoom;
  rightWingPiece.orientation = orientation;
  rightWingPiece.genDepth = 1;
  rightWingPiece.boundingBox = rightWingBB;
  rightWingPiece.variant = static_cast<int>(wingRandom & 1u);
  rightWingPiece.flags = packRoomNode(*rightWingRoom);
  rightWingPiece.extraData = {static_cast<int>(packRoomNode(*rightWingRoom))};

  StructurePiece penthousePiece;
  penthousePiece.kind = StructurePiece::Kind::ProceduralPiece;
  penthousePiece.proceduralType = ProceduralPieceType::MonumentPenthouse;
  penthousePiece.orientation = orientation;
  penthousePiece.genDepth = 1;
  penthousePiece.boundingBox = penthouseBB;
  penthousePiece.flags = packRoomNode(*roofRoom);
  penthousePiece.extraData = {static_cast<int>(packRoomNode(*roofRoom))};

  StructureStart start;
  start.structureId = def.id;
  start.chunkPos = chunkPos;
  start.terrainAdjustment = def.terrainAdjustment;
  start.pieces.reserve(1 + childPieces.size() + 3);
  start.pieces.push_back(std::move(building));
  for (StructurePiece &child : childPieces) {
    start.pieces.push_back(std::move(child));
  }
  start.pieces.push_back(std::move(leftWingPiece));
  start.pieces.push_back(std::move(rightWingPiece));
  start.pieces.push_back(std::move(penthousePiece));
  return start;
}

void placeOceanMonumentPiece(const StructurePiece &piece,
                             const StructureTemplateCache &templates,
                             const WorldgenRegistries &registries,
                             WorldGenRegion &region,
                             const BoundingBox &chunkBounds,
                             RandomSource &rng) {
  (void)templates;
  (void)registries;

  switch (piece.proceduralType) {
  case ProceduralPieceType::MonumentBuilding:
    placeMonumentBuilding(region, piece, chunkBounds);
    return;
  case ProceduralPieceType::MonumentCoreRoom:
    placeCoreRoom(region, piece, chunkBounds);
    return;
  case ProceduralPieceType::MonumentDoubleXRoom:
    placeDoubleXRoom(region, piece, chunkBounds);
    return;
  case ProceduralPieceType::MonumentDoubleXYRoom:
    placeDoubleXYRoom(region, piece, chunkBounds);
    return;
  case ProceduralPieceType::MonumentDoubleYRoom:
    placeDoubleYRoom(region, piece, chunkBounds);
    return;
  case ProceduralPieceType::MonumentDoubleYZRoom:
    placeDoubleYZRoom(region, piece, chunkBounds);
    return;
  case ProceduralPieceType::MonumentDoubleZRoom:
    placeDoubleZRoom(region, piece, chunkBounds);
    return;
  case ProceduralPieceType::MonumentEntryRoom:
    placeEntryRoom(region, piece, chunkBounds);
    return;
  case ProceduralPieceType::MonumentPenthouse:
    placePenthouse(region, piece, chunkBounds);
    return;
  case ProceduralPieceType::MonumentSimpleRoom:
    placeSimpleRoom(region, piece, chunkBounds, rng);
    return;
  case ProceduralPieceType::MonumentSimpleTopRoom:
    placeSimpleTopRoom(region, piece, chunkBounds, rng);
    return;
  case ProceduralPieceType::MonumentWingRoom:
    placeWingRoom(region, piece, chunkBounds);
    return;
  default:
    return;
  }
}

} // namespace tuff::worldgen
