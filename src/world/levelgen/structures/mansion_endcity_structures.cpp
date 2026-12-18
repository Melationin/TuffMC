#include "tuff/world/entity/mob/illagers.hpp"
#include "tuff/world/levelgen/structures/mansion_endcity_structures.hpp"

#include "tuff/world/block/block.hpp"
#include "tuff/world/block/block_transform.hpp"
#include "tuff/world/entity/ai/navigation/path_navigation.hpp"
#include "tuff/world/entity/decorative_entities.hpp"
#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/entity/mob_base.hpp"
#include "tuff/world/item/enchantment.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_nbt_codec.hpp"
#include "tuff/world/levelgen/noise_chunk_generator.hpp"
#include "tuff/world/levelgen/noise_router.hpp"
#include "tuff/world/levelgen/proto_chunk.hpp"
#include "tuff/world/levelgen/random_source.hpp"
#include "tuff/world/levelgen/structure_pieces_common.hpp"
#include "tuff/world/loot/loot_context.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tuff::worldgen {
namespace {

constexpr std::array<Direction, 4> kHorizontalPlane{
    Direction::North, Direction::East, Direction::South, Direction::West};

Rotation rotateRotation(Rotation base, Rotation delta) noexcept {
  return static_cast<Rotation>(
      (static_cast<int>(base) + static_cast<int>(delta)) & 3);
}

Direction clockWise(Direction d) noexcept {
  switch (d) {
  case Direction::North:
    return Direction::East;
  case Direction::East:
    return Direction::South;
  case Direction::South:
    return Direction::West;
  case Direction::West:
    return Direction::North;
  default:
    return d;
  }
}

Direction counterClockWise(Direction d) noexcept {
  switch (d) {
  case Direction::North:
    return Direction::West;
  case Direction::West:
    return Direction::South;
  case Direction::South:
    return Direction::East;
  case Direction::East:
    return Direction::North;
  default:
    return d;
  }
}

int stepX(Direction d) noexcept {
  switch (d) {
  case Direction::West:
    return -1;
  case Direction::East:
    return 1;
  default:
    return 0;
  }
}

int stepZ(Direction d) noexcept {
  switch (d) {
  case Direction::North:
    return -1;
  case Direction::South:
    return 1;
  default:
    return 0;
  }
}

Pos relativePos(Pos p, Direction d, int steps = 1) noexcept {
  const int dy = (d == Direction::Up) ? steps
                                      : (d == Direction::Down ? -steps : 0);
  return Pos{p.x + stepX(d) * steps, p.y + dy, p.z + stepZ(d) * steps};
}

Pos abovePos(Pos p, int steps = 1) noexcept {
  return Pos{p.x, p.y + steps, p.z};
}

// 对应 `BlockPos.rotate(Rotation)`
Pos rotateBlockPos(Pos p, Rotation rot) noexcept {
  switch (rot) {
  case Rotation::Clockwise90:
    return Pos{-p.z, p.y, p.x};
  case Rotation::Clockwise180:
    return Pos{-p.x, p.y, -p.z};
  case Rotation::Counterclockwise90:
    return Pos{p.z, p.y, -p.x};
  case Rotation::None:
    return p;
  }
  return p;
}

// 对应 `Direction.from2DDataValue(int)`：S=0, W=1, N=2, E=3
Direction directionFrom2DDataValue(int data) noexcept {
  const int idx = ((data % 4) + 4) % 4;
  switch (idx) {
  case 0:
    return Direction::South;
  case 1:
    return Direction::West;
  case 2:
    return Direction::North;
  case 3:
    return Direction::East;
  default:
    return Direction::South;
  }
}

void attachChestLoot(WorldGenRegion &region, RandomSource &rng, Pos chestPos,
                     std::string_view lootTableId) {
  nbt::Tag chestTag = nbt::Tag::makeCompound();
  chestTag.put("id", nbt::Tag::makeString("minecraft:chest"));
  chestTag.put("x", nbt::Tag::makeInt(chestPos.x));
  chestTag.put("y", nbt::Tag::makeInt(chestPos.y));
  chestTag.put("z", nbt::Tag::makeInt(chestPos.z));
  chestTag.put("LootTable", nbt::Tag::makeString(lootTableId));
  chestTag.put("LootTableSeed", nbt::Tag::makeLong(rng.nextLong()));
  (void)region.addPendingBlockEntity(std::move(chestTag));
}

// ===========================================================================
// 1. EndCity (`EndCityStructure.java` + `EndCityPieces.java`)
// ===========================================================================

enum class EndCitySectionGen : std::uint8_t {
  HouseTower,
  Tower,
  TowerBridge,
  FatTower,
};

struct EndCityContext {
  const StructureTemplateCache &templates;
  bool shipCreated = false;
};

struct BridgeAnchor {
  Rotation rot;
  Pos offset;
};

constexpr std::array<BridgeAnchor, 4> kTowerBridges{{
    {Rotation::None, Pos{1, -1, 0}},
    {Rotation::Clockwise90, Pos{6, -1, 1}},
    {Rotation::Counterclockwise90, Pos{0, -1, 5}},
    {Rotation::Clockwise180, Pos{5, -1, 6}},
}};

constexpr std::array<BridgeAnchor, 4> kFatTowerBridges{{
    {Rotation::None, Pos{4, -1, 0}},
    {Rotation::Clockwise90, Pos{12, -1, 4}},
    {Rotation::Counterclockwise90, Pos{0, -1, 8}},
    {Rotation::Clockwise180, Pos{8, -1, 12}},
}};

StructurePiece makeEndCityPiece(const StructureTemplateCache &templates,
                                std::string_view templateName, Pos position,
                                Rotation rotation, bool overwrite) {
  StructurePiece piece;
  piece.kind = StructurePiece::Kind::ProceduralPiece;
  piece.proceduralType = ProceduralPieceType::EndCity;
  piece.templateId = "minecraft:end_city/" + std::string(templateName);
  piece.position = position;
  piece.pivot = Pos{0, 0, 0};
  piece.rotation = rotation;
  piece.mirror = Mirror::None;
  piece.liquidSettings = LiquidSettings::IgnoreWaterlogging;
  // 原版 `EndCityPiece.makeSettings`:
  //   overwrite=true  -> BlockIgnoreProcessor.STRUCTURE_BLOCK     (放置空气覆盖)
  //   overwrite=false -> BlockIgnoreProcessor.STRUCTURE_AND_AIR (忽略空气)
  piece.overwriteAirOnly = !overwrite;
  piece.ignoreEntities = true;
  piece.flags = overwrite ? 1u : 0u;
  if (const auto *tmpl = templates.getOrLoad(piece.templateId)) {
    piece.boundingBox =
        tmpl->boundingBox(position, rotation, Pos{0, 0, 0}, Mirror::None);
  } else {
    piece.boundingBox = BoundingBox{position.x, position.y, position.z,
                                    position.x, position.y, position.z};
  }
  return piece;
}

StructurePiece addEndCityChild(const StructureTemplateCache &templates,
                               const StructurePiece &parent, Pos offset,
                               std::string_view templateName, Rotation rotation,
                               bool overwrite) {
  // 对应 `parent.template().calculateConnectedPosition(parent.placeSettings(), offset, child.placeSettings(), BlockPos.ZERO)`
  const Pos origin = StructureTemplate::transformPos(
      offset, Mirror::None, parent.rotation, Pos{0, 0, 0});
  const Pos childPos{parent.position.x + origin.x,
                     parent.position.y + origin.y,
                     parent.position.z + origin.z};
  return makeEndCityPiece(templates, templateName, childPos, rotation,
                          overwrite);
}

StructurePiece addEndCityHelper(std::vector<StructurePiece> &pieces,
                                StructurePiece piece) {
  pieces.push_back(piece);
  return piece;
}

bool recursiveEndCityChildren(EndCityContext &ctx, EndCitySectionGen genKind,
                              int genDepth, const StructurePiece &parent,
                              Pos offset, std::vector<StructurePiece> &pieces,
                              RandomSource &rng);

bool runEndCityGenerator(EndCityContext &ctx, EndCitySectionGen genKind,
                         int genDepth, const StructurePiece &parent, Pos offset,
                         std::vector<StructurePiece> &pieces,
                         RandomSource &rng) {
  const Rotation rotation = parent.rotation;

  switch (genKind) {
  case EndCitySectionGen::HouseTower: {
    if (genDepth > 8)
      return false;
    StructurePiece lastPiece = addEndCityHelper(
        pieces, addEndCityChild(ctx.templates, parent, offset, "base_floor",
                                rotation, true));
    const int numFloors = rng.nextInt(3);
    if (numFloors == 0) {
      lastPiece = addEndCityHelper(
          pieces, addEndCityChild(ctx.templates, lastPiece, Pos{-1, 4, -1},
                                  "base_roof", rotation, true));
    } else if (numFloors == 1) {
      lastPiece = addEndCityHelper(
          pieces, addEndCityChild(ctx.templates, lastPiece, Pos{-1, 0, -1},
                                  "second_floor_2", rotation, false));
      lastPiece = addEndCityHelper(
          pieces, addEndCityChild(ctx.templates, lastPiece, Pos{-1, 8, -1},
                                  "second_roof", rotation, false));
      recursiveEndCityChildren(ctx, EndCitySectionGen::Tower, genDepth + 1,
                               lastPiece, Pos{0, 0, 0}, pieces, rng);
    } else if (numFloors == 2) {
      lastPiece = addEndCityHelper(
          pieces, addEndCityChild(ctx.templates, lastPiece, Pos{-1, 0, -1},
                                  "second_floor_2", rotation, false));
      lastPiece = addEndCityHelper(
          pieces, addEndCityChild(ctx.templates, lastPiece, Pos{-1, 4, -1},
                                  "third_floor_2", rotation, false));
      lastPiece = addEndCityHelper(
          pieces, addEndCityChild(ctx.templates, lastPiece, Pos{-1, 8, -1},
                                  "third_roof", rotation, true));
      recursiveEndCityChildren(ctx, EndCitySectionGen::Tower, genDepth + 1,
                               lastPiece, Pos{0, 0, 0}, pieces, rng);
    }
    return true;
  }

  case EndCitySectionGen::Tower: {
    const int ox = 3 + rng.nextInt(2);
    const int oz = 3 + rng.nextInt(2);
    StructurePiece lastPiece = addEndCityHelper(
        pieces, addEndCityChild(ctx.templates, parent, Pos{ox, -3, oz},
                                "tower_base", rotation, true));
    lastPiece = addEndCityHelper(
        pieces, addEndCityChild(ctx.templates, lastPiece, Pos{0, 7, 0},
                                "tower_piece", rotation, true));
    std::optional<StructurePiece> bridgePiece =
        (rng.nextInt(3) == 0) ? std::optional<StructurePiece>(lastPiece)
                              : std::nullopt;
    const int towerHeight = 1 + rng.nextInt(3);
    for (int i = 0; i < towerHeight; ++i) {
      lastPiece = addEndCityHelper(
          pieces, addEndCityChild(ctx.templates, lastPiece, Pos{0, 4, 0},
                                  "tower_piece", rotation, true));
      if (i < towerHeight - 1 && rng.nextBoolean()) {
        bridgePiece = lastPiece;
      }
    }

    if (bridgePiece.has_value()) {
      for (const BridgeAnchor &bridge : kTowerBridges) {
        if (rng.nextBoolean()) {
          StructurePiece bridgeStart = addEndCityHelper(
              pieces,
              addEndCityChild(ctx.templates, *bridgePiece, bridge.offset,
                              "bridge_end",
                              rotateRotation(rotation, bridge.rot), true));
          recursiveEndCityChildren(ctx, EndCitySectionGen::TowerBridge,
                                   genDepth + 1, bridgeStart, Pos{0, 0, 0},
                                   pieces, rng);
        }
      }
      lastPiece = addEndCityHelper(
          pieces, addEndCityChild(ctx.templates, lastPiece, Pos{-1, 4, -1},
                                  "tower_top", rotation, true));
    } else {
      if (genDepth != 7) {
        return recursiveEndCityChildren(ctx, EndCitySectionGen::FatTower,
                                        genDepth + 1, lastPiece, Pos{0, 0, 0},
                                        pieces, rng);
      }
      lastPiece = addEndCityHelper(
          pieces, addEndCityChild(ctx.templates, lastPiece, Pos{-1, 4, -1},
                                  "tower_top", rotation, true));
    }
    return true;
  }

  case EndCitySectionGen::TowerBridge: {
    const int bridgeLength = rng.nextInt(4) + 1;
    StructurePiece lastPiece = addEndCityHelper(
        pieces, addEndCityChild(ctx.templates, parent, Pos{0, 0, -4},
                                "bridge_piece", rotation, true));
    pieces.back().genDepth = -1;
    lastPiece.genDepth = -1;
    int nextY = 0;

    for (int i = 0; i < bridgeLength; ++i) {
      if (rng.nextBoolean()) {
        lastPiece = addEndCityHelper(
            pieces, addEndCityChild(ctx.templates, lastPiece, Pos{0, nextY, -4},
                                    "bridge_piece", rotation, true));
        nextY = 0;
      } else {
        if (rng.nextBoolean()) {
          lastPiece = addEndCityHelper(
              pieces,
              addEndCityChild(ctx.templates, lastPiece, Pos{0, nextY, -4},
                              "bridge_steep_stairs", rotation, true));
        } else {
          lastPiece = addEndCityHelper(
              pieces,
              addEndCityChild(ctx.templates, lastPiece, Pos{0, nextY, -8},
                              "bridge_gentle_stairs", rotation, true));
        }
        nextY = 4;
      }
    }

    if (!ctx.shipCreated && rng.nextInt(10 - genDepth) == 0) {
      const int sx = -8 + rng.nextInt(8);
      const int sz = -70 + rng.nextInt(10);
      addEndCityHelper(
          pieces, addEndCityChild(ctx.templates, lastPiece, Pos{sx, nextY, sz},
                                  "ship", rotation, true));
      ctx.shipCreated = true;
    } else if (!recursiveEndCityChildren(
                   ctx, EndCitySectionGen::HouseTower, genDepth + 1, lastPiece,
                   Pos{-3, nextY + 1, -11}, pieces, rng)) {
      return false;
    }

    lastPiece = addEndCityHelper(
        pieces, addEndCityChild(ctx.templates, lastPiece, Pos{4, nextY, 0},
                                "bridge_end",
                                rotateRotation(rotation, Rotation::Clockwise180),
                                true));
    pieces.back().genDepth = -1;
    lastPiece.genDepth = -1;
    return true;
  }

  case EndCitySectionGen::FatTower: {
    StructurePiece lastPiece = addEndCityHelper(
        pieces, addEndCityChild(ctx.templates, parent, Pos{-3, 4, -3},
                                "fat_tower_base", rotation, true));
    lastPiece = addEndCityHelper(
        pieces, addEndCityChild(ctx.templates, lastPiece, Pos{0, 4, 0},
                                "fat_tower_middle", rotation, true));
    for (int i = 0; i < 2 && rng.nextInt(3) != 0; ++i) {
      lastPiece = addEndCityHelper(
          pieces, addEndCityChild(ctx.templates, lastPiece, Pos{0, 8, 0},
                                  "fat_tower_middle", rotation, true));
      for (const BridgeAnchor &bridge : kFatTowerBridges) {
        if (rng.nextBoolean()) {
          StructurePiece bridgeStart = addEndCityHelper(
              pieces,
              addEndCityChild(ctx.templates, lastPiece, bridge.offset,
                              "bridge_end",
                              rotateRotation(rotation, bridge.rot), true));
          recursiveEndCityChildren(ctx, EndCitySectionGen::TowerBridge,
                                   genDepth + 1, bridgeStart, Pos{0, 0, 0},
                                   pieces, rng);
        }
      }
    }
    lastPiece = addEndCityHelper(
        pieces, addEndCityChild(ctx.templates, lastPiece, Pos{-2, 8, -2},
                                "fat_tower_top", rotation, true));
    return true;
  }
  }
  return false;
}

bool recursiveEndCityChildren(EndCityContext &ctx, EndCitySectionGen genKind,
                              int genDepth, const StructurePiece &parent,
                              Pos offset, std::vector<StructurePiece> &pieces,
                              RandomSource &rng) {
  if (genDepth > 8)
    return false;

  std::vector<StructurePiece> childPieces;
  if (runEndCityGenerator(ctx, genKind, genDepth, parent, offset, childPieces,
                          rng)) {
    bool collision = false;
    const std::int32_t childTag = rng.nextInt();
    for (StructurePiece &child : childPieces) {
      child.genDepth = childTag;
      const StructurePiece *collisionPiece =
          findCollisionPiece(pieces, child.boundingBox);
      if (collisionPiece != nullptr &&
          collisionPiece->genDepth != parent.genDepth) {
        collision = true;
        break;
      }
    }
    if (!collision) {
      pieces.insert(pieces.end(), std::make_move_iterator(childPieces.begin()),
                    std::make_move_iterator(childPieces.end()));
      return true;
    }
  }
  return false;
}

void startEndCityHouseTower(const StructureTemplateCache &templates, Pos origin,
                            Rotation rotation,
                            std::vector<StructurePiece> &pieces,
                            RandomSource &rng) {
  EndCityContext ctx{templates, false};
  StructurePiece lastPiece = addEndCityHelper(
      pieces, makeEndCityPiece(templates, "base_floor", origin, rotation, true));
  lastPiece = addEndCityHelper(
      pieces, addEndCityChild(templates, lastPiece, Pos{-1, 0, -1},
                              "second_floor_1", rotation, false));
  lastPiece = addEndCityHelper(
      pieces, addEndCityChild(templates, lastPiece, Pos{-1, 4, -1},
                              "third_floor_1", rotation, false));
  lastPiece = addEndCityHelper(
      pieces, addEndCityChild(templates, lastPiece, Pos{-1, 8, -1},
                              "third_roof", rotation, true));
  recursiveEndCityChildren(ctx, EndCitySectionGen::Tower, 1, lastPiece,
                           Pos{0, 0, 0}, pieces, rng);
}

std::optional<StructureStart>
generateEndCityStart(const StructureDefinition &def,
                     const NoiseBasedChunkGenerator &gen, RandomState &rs,
                     std::int64_t worldSeed, ChunkTicketPos chunkPos) {
  const auto *templates = gen.registries().templateCache();
  if (!templates)
    return std::nullopt;

  LegacyRandomSource random(0);
  worldgen_random::setLargeFeatureSeed(random, worldSeed, chunkPos.x,
                                       chunkPos.z);
  const Rotation rotation = static_cast<Rotation>(random.nextInt(4));
  const int y = getLowestYIn5by5BoxOffset7(gen, worldSeed, chunkPos, rotation);
  if (y < 60)
    return std::nullopt;

  const int bx = (chunkPos.x << 4) + 7;
  const int bz = (chunkPos.z << 4) + 7;
  if (!structureBiomeMatches(def, gen, rs, bx, y, bz))
    return std::nullopt;

  StructureStart start;
  start.structureId = def.id;
  start.chunkPos = chunkPos;
  start.terrainAdjustment = def.terrainAdjustment;
  startEndCityHouseTower(*templates, Pos{bx, y, bz}, rotation, start.pieces,
                         random);
  if (start.pieces.empty())
    return std::nullopt;
  return start;
}

// ===========================================================================
// 2. WoodlandMansion (`WoodlandMansionStructure.java` + `WoodlandMansionPieces.java`)
// ===========================================================================

enum class MansionFloorKind : std::uint8_t {
  First = 0,
  Second = 1,
  Third = 2,
};

std::string getRoom1x1(MansionFloorKind floor, RandomSource &rng) {
  const int idx = rng.nextInt(5) + 1;
  return (floor == MansionFloorKind::First ? "1x1_a" : "1x1_b") +
         std::to_string(idx);
}

std::string getRoom1x1Secret(RandomSource &rng) {
  return "1x1_as" + std::to_string(rng.nextInt(4) + 1);
}

std::string getRoom1x2SideEntrance(MansionFloorKind floor, RandomSource &rng,
                                   bool isStairsRoom) {
  if (floor == MansionFloorKind::First) {
    return "1x2_a" + std::to_string(rng.nextInt(9) + 1);
  }
  return isStairsRoom ? std::string("1x2_c_stairs")
                      : "1x2_c" + std::to_string(rng.nextInt(4) + 1);
}

std::string getRoom1x2FrontEntrance(MansionFloorKind floor, RandomSource &rng,
                                    bool isStairsRoom) {
  if (floor == MansionFloorKind::First) {
    return "1x2_b" + std::to_string(rng.nextInt(5) + 1);
  }
  return isStairsRoom ? std::string("1x2_d_stairs")
                      : "1x2_d" + std::to_string(rng.nextInt(5) + 1);
}

std::string getRoom1x2Secret(MansionFloorKind floor, RandomSource &rng) {
  if (floor == MansionFloorKind::First) {
    return "1x2_s" + std::to_string(rng.nextInt(2) + 1);
  }
  // 保持与原版 `random.nextInt(1) + 1` 完全一致的 RNG 消耗。
  return "1x2_se" + std::to_string(rng.nextInt(1) + 1);
}

std::string getRoom2x2(MansionFloorKind floor, RandomSource &rng) {
  if (floor == MansionFloorKind::First) {
    return "2x2_a" + std::to_string(rng.nextInt(4) + 1);
  }
  return "2x2_b" + std::to_string(rng.nextInt(5) + 1);
}

std::string getRoom2x2Secret(RandomSource &) { return "2x2_s1"; }

struct SimpleGrid {
  int width = 0;
  int height = 0;
  int valueIfOutside = 0;
  std::vector<int> grid;

  SimpleGrid() = default;
  SimpleGrid(int w, int h, int outside)
      : width(w), height(h), valueIfOutside(outside),
        grid(static_cast<std::size_t>(w * h), 0) {}

  void set(int x, int y, int value) {
    if (x >= 0 && x < width && y >= 0 && y < height) {
      grid[static_cast<std::size_t>(x * height + y)] = value;
    }
  }

  void set(int x0, int y0, int x1, int y1, int value) {
    for (int y = y0; y <= y1; ++y) {
      for (int x = x0; x <= x1; ++x) {
        set(x, y, value);
      }
    }
  }

  int get(int x, int y) const noexcept {
    return (x >= 0 && x < width && y >= 0 && y < height)
               ? grid[static_cast<std::size_t>(x * height + y)]
               : valueIfOutside;
  }

  void setif(int x, int y, int ifValue, int value) {
    if (get(x, y) == ifValue) {
      set(x, y, value);
    }
  }

  bool edgesTo(int x, int y, int ifValue) const noexcept {
    return get(x - 1, y) == ifValue || get(x + 1, y) == ifValue ||
           get(x, y + 1) == ifValue || get(x, y - 1) == ifValue;
  }
};

class MansionGrid {
public:
  static constexpr int kDefaultSize = 11;
  static constexpr int kClear = 0;
  static constexpr int kCorridor = 1;
  static constexpr int kRoom = 2;
  static constexpr int kStartRoom = 3;
  static constexpr int kTestRoom = 4;
  static constexpr int kBlocked = 5;
  static constexpr int kRoom1x1 = 65536;
  static constexpr int kRoom1x2 = 131072;
  static constexpr int kRoom2x2 = 262144;
  static constexpr int kRoomOriginFlag = 1048576;
  static constexpr int kRoomDoorFlag = 2097152;
  static constexpr int kRoomStairsFlag = 4194304;
  static constexpr int kRoomCorridorFlag = 8388608;
  static constexpr int kRoomTypeMask = 983040;
  static constexpr int kRoomIdMask = 65535;

  explicit MansionGrid(RandomSource &rng)
      : random_(rng), baseGrid_(kDefaultSize, kDefaultSize, kBlocked),
        thirdFloorGrid_(kDefaultSize, kDefaultSize, kBlocked),
        floorRooms_{{SimpleGrid(kDefaultSize, kDefaultSize, kBlocked),
                     SimpleGrid(kDefaultSize, kDefaultSize, kBlocked),
                     SimpleGrid(kDefaultSize, kDefaultSize, kBlocked)}} {
    baseGrid_.set(entranceX_, entranceY_, entranceX_ + 1, entranceY_ + 1,
                  kStartRoom);
    baseGrid_.set(entranceX_ - 1, entranceY_, entranceX_ - 1, entranceY_ + 1,
                  kRoom);
    baseGrid_.set(entranceX_ + 2, entranceY_ - 2, entranceX_ + 3,
                  entranceY_ + 3, kBlocked);
    baseGrid_.set(entranceX_ + 1, entranceY_ - 2, entranceX_ + 1,
                  entranceY_ - 1, kCorridor);
    baseGrid_.set(entranceX_ + 1, entranceY_ + 2, entranceX_ + 1,
                  entranceY_ + 3, kCorridor);
    baseGrid_.set(entranceX_ - 1, entranceY_ - 1, kCorridor);
    baseGrid_.set(entranceX_ - 1, entranceY_ + 2, kCorridor);
    baseGrid_.set(0, 0, 11, 1, kBlocked);
    baseGrid_.set(0, 9, 11, 11, kBlocked);

    recursiveCorridor(baseGrid_, entranceX_, entranceY_ - 2, Direction::West,
                      6);
    recursiveCorridor(baseGrid_, entranceX_, entranceY_ + 3, Direction::West,
                      6);
    recursiveCorridor(baseGrid_, entranceX_ - 2, entranceY_ - 1,
                      Direction::West, 3);
    recursiveCorridor(baseGrid_, entranceX_ - 2, entranceY_ + 2,
                      Direction::West, 3);

    while (cleanEdges(baseGrid_)) {
    }

    identifyRooms(baseGrid_, floorRooms_[0]);
    identifyRooms(baseGrid_, floorRooms_[1]);
    floorRooms_[0].set(entranceX_ + 1, entranceY_, entranceX_ + 1,
                       entranceY_ + 1, kRoomCorridorFlag);
    floorRooms_[1].set(entranceX_ + 1, entranceY_, entranceX_ + 1,
                       entranceY_ + 1, kRoomCorridorFlag);
    setupThirdFloor();
    identifyRooms(thirdFloorGrid_, floorRooms_[2]);
  }

  static bool isHouse(const SimpleGrid &grid, int x, int y) noexcept {
    const int value = grid.get(x, y);
    return value == kCorridor || value == kRoom || value == kStartRoom ||
           value == kTestRoom;
  }

  bool isRoomId(const SimpleGrid & /*grid*/, int x, int y, int floor,
                int roomId) const noexcept {
    return (floorRooms_[static_cast<std::size_t>(floor)].get(x, y) &
            kRoomIdMask) == roomId;
  }

  std::optional<Direction> get1x2RoomDirection(const SimpleGrid &grid, int x,
                                               int y, int floorNum,
                                               int roomId) const noexcept {
    for (Direction dir : kHorizontalPlane) {
      if (isRoomId(grid, x + stepX(dir), y + stepZ(dir), floorNum, roomId)) {
        return dir;
      }
    }
    return std::nullopt;
  }

  const SimpleGrid &baseGrid() const noexcept { return baseGrid_; }
  const SimpleGrid &thirdFloorGrid() const noexcept { return thirdFloorGrid_; }
  const SimpleGrid &floorRooms(int floor) const noexcept {
    return floorRooms_[static_cast<std::size_t>(floor)];
  }
  int entranceX() const noexcept { return entranceX_; }
  int entranceY() const noexcept { return entranceY_; }

private:
  void recursiveCorridor(SimpleGrid &grid, int x, int y, Direction heading,
                         int depth) {
    if (depth <= 0)
      return;
    grid.set(x, y, kCorridor);
    grid.setif(x + stepX(heading), y + stepZ(heading), kClear, kCorridor);

    for (int attempts = 0; attempts < 8; ++attempts) {
      const Direction nextDir = directionFrom2DDataValue(random_.nextInt(4));
      if (nextDir != opposite(heading) &&
          (nextDir != Direction::East || !random_.nextBoolean())) {
        const int nx = x + stepX(heading);
        const int ny = y + stepZ(heading);
        if (grid.get(nx + stepX(nextDir), ny + stepZ(nextDir)) == kClear &&
            grid.get(nx + stepX(nextDir) * 2, ny + stepZ(nextDir) * 2) ==
                kClear) {
          recursiveCorridor(grid, x + stepX(heading) + stepX(nextDir),
                            y + stepZ(heading) + stepZ(nextDir), nextDir,
                            depth - 1);
          break;
        }
      }
    }

    const Direction cw = clockWise(heading);
    const Direction ccw = counterClockWise(heading);
    grid.setif(x + stepX(cw), y + stepZ(cw), kClear, kRoom);
    grid.setif(x + stepX(ccw), y + stepZ(ccw), kClear, kRoom);
    grid.setif(x + stepX(heading) + stepX(cw), y + stepZ(heading) + stepZ(cw),
               kClear, kRoom);
    grid.setif(x + stepX(heading) + stepX(ccw),
               y + stepZ(heading) + stepZ(ccw), kClear, kRoom);
    grid.setif(x + stepX(heading) * 2, y + stepZ(heading) * 2, kClear, kRoom);
    grid.setif(x + stepX(cw) * 2, y + stepZ(cw) * 2, kClear, kRoom);
    grid.setif(x + stepX(ccw) * 2, y + stepZ(ccw) * 2, kClear, kRoom);
  }

  bool cleanEdges(SimpleGrid &grid) {
    bool touched = false;
    for (int y = 0; y < grid.height; ++y) {
      for (int x = 0; x < grid.width; ++x) {
        if (grid.get(x, y) == kClear) {
          int directNeighbors = 0;
          directNeighbors += isHouse(grid, x + 1, y) ? 1 : 0;
          directNeighbors += isHouse(grid, x - 1, y) ? 1 : 0;
          directNeighbors += isHouse(grid, x, y + 1) ? 1 : 0;
          directNeighbors += isHouse(grid, x, y - 1) ? 1 : 0;
          if (directNeighbors >= 3) {
            grid.set(x, y, kRoom);
            touched = true;
          } else if (directNeighbors == 2) {
            int diagonalNeighbors = 0;
            diagonalNeighbors += isHouse(grid, x + 1, y + 1) ? 1 : 0;
            diagonalNeighbors += isHouse(grid, x - 1, y + 1) ? 1 : 0;
            diagonalNeighbors += isHouse(grid, x + 1, y - 1) ? 1 : 0;
            diagonalNeighbors += isHouse(grid, x - 1, y - 1) ? 1 : 0;
            if (diagonalNeighbors <= 1) {
              grid.set(x, y, kRoom);
              touched = true;
            }
          }
        }
      }
    }
    return touched;
  }

  void setupThirdFloor() {
    std::vector<std::pair<int, int>> potentialRooms;
    SimpleGrid &floor = floorRooms_[1];

    for (int y = 0; y < thirdFloorGrid_.height; ++y) {
      for (int x = 0; x < thirdFloorGrid_.width; ++x) {
        const int roomData = floor.get(x, y);
        const int roomType = roomData & kRoomTypeMask;
        if (roomType == kRoom1x2 &&
            (roomData & kRoomDoorFlag) == kRoomDoorFlag) {
          potentialRooms.emplace_back(x, y);
        }
      }
    }

    if (potentialRooms.empty()) {
      thirdFloorGrid_.set(0, 0, thirdFloorGrid_.width, thirdFloorGrid_.height,
                          kBlocked);
      return;
    }

    const auto roomPos = potentialRooms[static_cast<std::size_t>(
        random_.nextInt(static_cast<std::int32_t>(potentialRooms.size())))];
    const int roomData = floor.get(roomPos.first, roomPos.second);
    floor.set(roomPos.first, roomPos.second, roomData | kRoomStairsFlag);
    const std::optional<Direction> roomDir =
        get1x2RoomDirection(baseGrid_, roomPos.first, roomPos.second, 1,
                            roomData & kRoomIdMask);
    if (!roomDir.has_value()) {
      thirdFloorGrid_.set(0, 0, thirdFloorGrid_.width, thirdFloorGrid_.height,
                          kBlocked);
      floor.set(roomPos.first, roomPos.second, roomData);
      return;
    }
    const int roomEndX = roomPos.first + stepX(*roomDir);
    const int roomEndY = roomPos.second + stepZ(*roomDir);

    for (int y = 0; y < thirdFloorGrid_.height; ++y) {
      for (int xx = 0; xx < thirdFloorGrid_.width; ++xx) {
        if (!isHouse(baseGrid_, xx, y)) {
          thirdFloorGrid_.set(xx, y, kBlocked);
        } else if (xx == roomPos.first && y == roomPos.second) {
          thirdFloorGrid_.set(xx, y, kStartRoom);
        } else if (xx == roomEndX && y == roomEndY) {
          thirdFloorGrid_.set(xx, y, kStartRoom);
          floorRooms_[2].set(xx, y, kRoomCorridorFlag);
        }
      }
    }

    std::vector<Direction> potentialCorridors;
    for (Direction dir : kHorizontalPlane) {
      if (thirdFloorGrid_.get(roomEndX + stepX(dir), roomEndY + stepZ(dir)) ==
          kClear) {
        potentialCorridors.push_back(dir);
      }
    }

    if (potentialCorridors.empty()) {
      thirdFloorGrid_.set(0, 0, thirdFloorGrid_.width, thirdFloorGrid_.height,
                          kBlocked);
      floor.set(roomPos.first, roomPos.second, roomData);
    } else {
      const Direction corridorDir =
          potentialCorridors[static_cast<std::size_t>(random_.nextInt(
              static_cast<std::int32_t>(potentialCorridors.size())))];
      recursiveCorridor(thirdFloorGrid_, roomEndX + stepX(corridorDir),
                        roomEndY + stepZ(corridorDir), corridorDir, 4);
      while (cleanEdges(thirdFloorGrid_)) {
      }
    }
  }

  void identifyRooms(const SimpleGrid &fromGrid, SimpleGrid &roomGrid) {
    std::vector<std::pair<int, int>> roomPos;
    for (int y = 0; y < fromGrid.height; ++y) {
      for (int x = 0; x < fromGrid.width; ++x) {
        if (fromGrid.get(x, y) == kRoom) {
          roomPos.emplace_back(x, y);
        }
      }
    }

    // 对应 `Util.shuffle(roomPos, this.random)`
    for (int i = static_cast<int>(roomPos.size()); i > 1; --i) {
      const int swapTo = random_.nextInt(i);
      std::swap(roomPos[static_cast<std::size_t>(i - 1)],
                roomPos[static_cast<std::size_t>(swapTo)]);
    }

    int roomId = 10;
    for (const auto &pos : roomPos) {
      const int xx = pos.first;
      const int y = pos.second;
      if (roomGrid.get(xx, y) != kClear)
        continue;

      int x0 = xx;
      int x1 = xx;
      int y0 = y;
      int y1 = y;
      int type = kRoom1x1;

      if (roomGrid.get(xx + 1, y) == 0 && roomGrid.get(xx, y + 1) == 0 &&
          roomGrid.get(xx + 1, y + 1) == 0 && fromGrid.get(xx + 1, y) == 2 &&
          fromGrid.get(xx, y + 1) == 2 && fromGrid.get(xx + 1, y + 1) == 2) {
        x1 = xx + 1;
        y1 = y + 1;
        type = kRoom2x2;
      } else if (roomGrid.get(xx - 1, y) == 0 &&
                 roomGrid.get(xx, y + 1) == 0 &&
                 roomGrid.get(xx - 1, y + 1) == 0 &&
                 fromGrid.get(xx - 1, y) == 2 && fromGrid.get(xx, y + 1) == 2 &&
                 fromGrid.get(xx - 1, y + 1) == 2) {
        x0 = xx - 1;
        y1 = y + 1;
        type = kRoom2x2;
      } else if (roomGrid.get(xx - 1, y) == 0 &&
                 roomGrid.get(xx, y - 1) == 0 &&
                 roomGrid.get(xx - 1, y - 1) == 0 &&
                 fromGrid.get(xx - 1, y) == 2 && fromGrid.get(xx, y - 1) == 2 &&
                 fromGrid.get(xx - 1, y - 1) == 2) {
        x0 = xx - 1;
        y0 = y - 1;
        type = kRoom2x2;
      } else if (roomGrid.get(xx + 1, y) == 0 &&
                 fromGrid.get(xx + 1, y) == 2) {
        x1 = xx + 1;
        type = kRoom1x2;
      } else if (roomGrid.get(xx, y + 1) == 0 &&
                 fromGrid.get(xx, y + 1) == 2) {
        y1 = y + 1;
        type = kRoom1x2;
      } else if (roomGrid.get(xx - 1, y) == 0 &&
                 fromGrid.get(xx - 1, y) == 2) {
        x0 = xx - 1;
        type = kRoom1x2;
      } else if (roomGrid.get(xx, y - 1) == 0 &&
                 fromGrid.get(xx, y - 1) == 2) {
        y0 = y - 1;
        type = kRoom1x2;
      }

      int doorX = random_.nextBoolean() ? x0 : x1;
      int doorY = random_.nextBoolean() ? y0 : y1;
      int doorFlag = kRoomDoorFlag;
      if (!fromGrid.edgesTo(doorX, doorY, kCorridor)) {
        doorX = (doorX == x0) ? x1 : x0;
        doorY = (doorY == y0) ? y1 : y0;
        if (!fromGrid.edgesTo(doorX, doorY, kCorridor)) {
          doorY = (doorY == y0) ? y1 : y0;
          if (!fromGrid.edgesTo(doorX, doorY, kCorridor)) {
            doorX = (doorX == x0) ? x1 : x0;
            doorY = (doorY == y0) ? y1 : y0;
            if (!fromGrid.edgesTo(doorX, doorY, kCorridor)) {
              doorFlag = 0;
              doorX = x0;
              doorY = y0;
            }
          }
        }
      }

      for (int ry = y0; ry <= y1; ++ry) {
        for (int rx = x0; rx <= x1; ++rx) {
          if (rx == doorX && ry == doorY) {
            roomGrid.set(rx, ry, kRoomOriginFlag | doorFlag | type | roomId);
          } else {
            roomGrid.set(rx, ry, type | roomId);
          }
        }
      }
      ++roomId;
    }
  }

  RandomSource &random_;
  SimpleGrid baseGrid_;
  SimpleGrid thirdFloorGrid_;
  std::array<SimpleGrid, 3> floorRooms_;
  int entranceX_ = 7;
  int entranceY_ = 4;
};

StructurePiece makeMansionPiece(const StructureTemplateCache &templates,
                                std::string_view templateName, Pos position,
                                Rotation rotation,
                                Mirror mirror = Mirror::None) {
  StructurePiece piece;
  piece.kind = StructurePiece::Kind::ProceduralPiece;
  piece.proceduralType = ProceduralPieceType::WoodlandMansion;
  piece.templateId =
      "minecraft:woodland_mansion/" + std::string(templateName);
  piece.position = position;
  piece.pivot = Pos{0, 0, 0};
  piece.rotation = rotation;
  piece.mirror = mirror;
  piece.liquidSettings = LiquidSettings::ApplyWaterlogging;
  // `WoodlandMansionPiece.makeSettings`: BlockIgnoreProcessor.STRUCTURE_BLOCK
  piece.overwriteAirOnly = false;
  piece.ignoreEntities = true;
  if (const auto *tmpl = templates.getOrLoad(piece.templateId)) {
    piece.boundingBox =
        tmpl->boundingBox(position, rotation, Pos{0, 0, 0}, mirror);
  } else {
    piece.boundingBox = BoundingBox{position.x, position.y, position.z,
                                    position.x, position.y, position.z};
  }
  return piece;
}

class MansionPiecePlacer {
public:
  MansionPiecePlacer(const StructureTemplateCache &templates, RandomSource &rng)
      : templates_(templates), random_(rng) {}

  void createMansion(Pos origin, Rotation rotation,
                     std::vector<StructurePiece> &pieces,
                     const MansionGrid &mansion) {
    PlacementData data{rotation, origin, "wall_flat"};
    entrance(pieces, data);
    PlacementData secondData{data.rotation, abovePos(data.position, 8),
                             "wall_window"};

    const SimpleGrid &baseGrid = mansion.baseGrid();
    const SimpleGrid &thirdGrid = mansion.thirdFloorGrid();
    startX_ = mansion.entranceX() + 1;
    startY_ = mansion.entranceY() + 1;
    const int endX = mansion.entranceX() + 1;
    const int endY = mansion.entranceY();

    traverseOuterWalls(pieces, data, baseGrid, Direction::South, startX_,
                       startY_, endX, endY);
    traverseOuterWalls(pieces, secondData, baseGrid, Direction::South, startX_,
                       startY_, endX, endY);

    PlacementData thirdData{data.rotation, abovePos(data.position, 19),
                            "wall_window"};
    bool done = false;
    for (int y = 0; y < thirdGrid.height && !done; ++y) {
      for (int x = thirdGrid.width - 1; x >= 0 && !done; --x) {
        if (MansionGrid::isHouse(thirdGrid, x, y)) {
          thirdData.position = relativePos(
              thirdData.position, rotateDirection(Direction::South, rotation),
              8 + (y - startY_) * 8);
          thirdData.position = relativePos(
              thirdData.position, rotateDirection(Direction::East, rotation),
              (x - startX_) * 8);
          traverseWallPiece(pieces, thirdData);
          traverseOuterWalls(pieces, thirdData, thirdGrid, Direction::South, x,
                             y, x, y);
          done = true;
        }
      }
    }

    createRoof(pieces, abovePos(origin, 16), rotation, baseGrid, &thirdGrid);
    createRoof(pieces, abovePos(origin, 27), rotation, thirdGrid, nullptr);

    constexpr std::array<MansionFloorKind, 3> kFloors{
        MansionFloorKind::First, MansionFloorKind::Second,
        MansionFloorKind::Third};
    for (int floorNum = 0; floorNum < 3; ++floorNum) {
      const MansionFloorKind floorKind = kFloors[static_cast<std::size_t>(floorNum)];
      const Pos floorOrigin =
          abovePos(origin, 8 * floorNum + (floorNum == 2 ? 3 : 0));
      const SimpleGrid &rooms = mansion.floorRooms(floorNum);
      const SimpleGrid &grid = (floorNum == 2) ? thirdGrid : baseGrid;
      const std::string_view southPiece =
          (floorNum == 0) ? "carpet_south_1" : "carpet_south_2";
      const std::string_view westPiece =
          (floorNum == 0) ? "carpet_west_1" : "carpet_west_2";

      for (int y = 0; y < grid.height; ++y) {
        for (int xx = 0; xx < grid.width; ++xx) {
          if (grid.get(xx, y) == MansionGrid::kCorridor) {
            Pos pos = relativePos(floorOrigin,
                                  rotateDirection(Direction::South, rotation),
                                  8 + (y - startY_) * 8);
            pos = relativePos(pos, rotateDirection(Direction::East, rotation),
                              (xx - startX_) * 8);
            pieces.push_back(
                makeMansionPiece(templates_, "corridor_floor", pos, rotation));

            if (grid.get(xx, y - 1) == 1 ||
                (rooms.get(xx, y - 1) & MansionGrid::kRoomCorridorFlag) ==
                    MansionGrid::kRoomCorridorFlag) {
              pieces.push_back(makeMansionPiece(
                  templates_, "carpet_north",
                  abovePos(relativePos(
                      pos, rotateDirection(Direction::East, rotation), 1)),
                  rotation));
            }
            if (grid.get(xx + 1, y) == 1 ||
                (rooms.get(xx + 1, y) & MansionGrid::kRoomCorridorFlag) ==
                    MansionGrid::kRoomCorridorFlag) {
              Pos cp = relativePos(
                  pos, rotateDirection(Direction::South, rotation), 1);
              cp = relativePos(cp, rotateDirection(Direction::East, rotation),
                               5);
              pieces.push_back(makeMansionPiece(templates_, "carpet_east",
                                                abovePos(cp), rotation));
            }
            if (grid.get(xx, y + 1) == 1 ||
                (rooms.get(xx, y + 1) & MansionGrid::kRoomCorridorFlag) ==
                    MansionGrid::kRoomCorridorFlag) {
              Pos cp = relativePos(
                  pos, rotateDirection(Direction::South, rotation), 5);
              cp = relativePos(cp, rotateDirection(Direction::West, rotation),
                               1);
              pieces.push_back(
                  makeMansionPiece(templates_, southPiece, cp, rotation));
            }
            if (grid.get(xx - 1, y) == 1 ||
                (rooms.get(xx - 1, y) & MansionGrid::kRoomCorridorFlag) ==
                    MansionGrid::kRoomCorridorFlag) {
              Pos cp = relativePos(
                  pos, rotateDirection(Direction::West, rotation), 1);
              cp = relativePos(
                  cp, rotateDirection(Direction::North, rotation), 1);
              pieces.push_back(
                  makeMansionPiece(templates_, westPiece, cp, rotation));
            }
          }
        }
      }

      const std::string_view wallPiece =
          (floorNum == 0) ? "indoors_wall_1" : "indoors_wall_2";
      const std::string_view doorPiece =
          (floorNum == 0) ? "indoors_door_1" : "indoors_door_2";
      std::vector<Direction> doorDirs;

      for (int y = 0; y < grid.height; ++y) {
        for (int xxx = 0; xxx < grid.width; ++xxx) {
          bool thirdFloorStartRoom =
              (floorNum == 2 && grid.get(xxx, y) == MansionGrid::kStartRoom);
          if (grid.get(xxx, y) == MansionGrid::kRoom || thirdFloorStartRoom) {
            const int roomData = rooms.get(xxx, y);
            const int roomType = roomData & MansionGrid::kRoomTypeMask;
            const int roomId = roomData & MansionGrid::kRoomIdMask;
            thirdFloorStartRoom =
                thirdFloorStartRoom &&
                (roomData & MansionGrid::kRoomCorridorFlag) ==
                    MansionGrid::kRoomCorridorFlag;

            doorDirs.clear();
            if ((roomData & MansionGrid::kRoomDoorFlag) ==
                MansionGrid::kRoomDoorFlag) {
              for (Direction dir : kHorizontalPlane) {
                if (grid.get(xxx + stepX(dir), y + stepZ(dir)) ==
                    MansionGrid::kCorridor) {
                  doorDirs.push_back(dir);
                }
              }
            }

            std::optional<Direction> doorDir;
            if (!doorDirs.empty()) {
              doorDir = doorDirs[static_cast<std::size_t>(
                  random_.nextInt(static_cast<std::int32_t>(doorDirs.size())))];
            } else if ((roomData & MansionGrid::kRoomOriginFlag) ==
                       MansionGrid::kRoomOriginFlag) {
              doorDir = Direction::Up;
            }

            Pos roomPos = relativePos(
                floorOrigin, rotateDirection(Direction::South, rotation),
                8 + (y - startY_) * 8);
            roomPos = relativePos(roomPos,
                                  rotateDirection(Direction::East, rotation),
                                  -1 + (xxx - startX_) * 8);

            if (MansionGrid::isHouse(grid, xxx - 1, y) &&
                !mansion.isRoomId(grid, xxx - 1, y, floorNum, roomId)) {
              pieces.push_back(makeMansionPiece(
                  templates_,
                  (doorDir == Direction::West) ? doorPiece : wallPiece, roomPos,
                  rotation));
            }
            if (grid.get(xxx + 1, y) == MansionGrid::kCorridor &&
                !thirdFloorStartRoom) {
              const Pos posx = relativePos(
                  roomPos, rotateDirection(Direction::East, rotation), 8);
              pieces.push_back(makeMansionPiece(
                  templates_,
                  (doorDir == Direction::East) ? doorPiece : wallPiece, posx,
                  rotation));
            }
            if (MansionGrid::isHouse(grid, xxx, y + 1) &&
                !mansion.isRoomId(grid, xxx, y + 1, floorNum, roomId)) {
              Pos posx = relativePos(
                  roomPos, rotateDirection(Direction::South, rotation), 7);
              posx = relativePos(
                  posx, rotateDirection(Direction::East, rotation), 7);
              pieces.push_back(makeMansionPiece(
                  templates_,
                  (doorDir == Direction::South) ? doorPiece : wallPiece, posx,
                  rotateRotation(rotation, Rotation::Clockwise90)));
            }
            if (grid.get(xxx, y - 1) == MansionGrid::kCorridor &&
                !thirdFloorStartRoom) {
              Pos posx = relativePos(
                  roomPos, rotateDirection(Direction::North, rotation), 1);
              posx = relativePos(
                  posx, rotateDirection(Direction::East, rotation), 7);
              pieces.push_back(makeMansionPiece(
                  templates_,
                  (doorDir == Direction::North) ? doorPiece : wallPiece, posx,
                  rotateRotation(rotation, Rotation::Clockwise90)));
            }

            if (roomType == MansionGrid::kRoom1x1) {
              addRoom1x1(pieces, roomPos, rotation, doorDir, floorKind);
            } else if (roomType == MansionGrid::kRoom1x2 &&
                       doorDir.has_value()) {
              const std::optional<Direction> roomDir =
                  mansion.get1x2RoomDirection(grid, xxx, y, floorNum, roomId);
              const bool isStairsRoom =
                  (roomData & MansionGrid::kRoomStairsFlag) ==
                  MansionGrid::kRoomStairsFlag;
              if (roomDir.has_value()) {
                addRoom1x2(pieces, roomPos, rotation, *roomDir, *doorDir,
                           floorKind, isStairsRoom);
              }
            }
            if (roomType == MansionGrid::kRoom2x2 && doorDir.has_value() &&
                *doorDir != Direction::Up) {
              Direction roomDir = clockWise(*doorDir);
              if (!mansion.isRoomId(grid, xxx + stepX(roomDir),
                                    y + stepZ(roomDir), floorNum, roomId)) {
                roomDir = opposite(roomDir);
              }
              addRoom2x2(pieces, roomPos, rotation, roomDir, *doorDir,
                         floorKind);
            } else if (roomType == MansionGrid::kRoom2x2 &&
                       doorDir == Direction::Up) {
              addRoom2x2Secret(pieces, roomPos, rotation, floorKind);
            }
          }
        }
      }
    }
  }

private:
  struct PlacementData {
    Rotation rotation = Rotation::None;
    Pos position{};
    std::string_view wallType;
  };

  void traverseOuterWalls(std::vector<StructurePiece> &pieces,
                          PlacementData &data, const SimpleGrid &grid,
                          Direction gridDirection, int sx, int sy, int endX,
                          int endY) {
    int gridX = sx;
    int gridY = sy;
    const Direction startDirection = gridDirection;

    do {
      if (!MansionGrid::isHouse(grid, gridX + stepX(gridDirection),
                                gridY + stepZ(gridDirection))) {
        traverseTurn(pieces, data);
        gridDirection = clockWise(gridDirection);
        if (gridX != endX || gridY != endY ||
            startDirection != gridDirection) {
          traverseWallPiece(pieces, data);
        }
      } else if (MansionGrid::isHouse(grid, gridX + stepX(gridDirection),
                                      gridY + stepZ(gridDirection)) &&
                 MansionGrid::isHouse(
                     grid,
                     gridX + stepX(gridDirection) +
                         stepX(counterClockWise(gridDirection)),
                     gridY + stepZ(gridDirection) +
                         stepZ(counterClockWise(gridDirection)))) {
        traverseInnerTurn(pieces, data);
        gridX += stepX(gridDirection);
        gridY += stepZ(gridDirection);
        gridDirection = counterClockWise(gridDirection);
      } else {
        gridX += stepX(gridDirection);
        gridY += stepZ(gridDirection);
        if (gridX != endX || gridY != endY ||
            startDirection != gridDirection) {
          traverseWallPiece(pieces, data);
        }
      }
    } while (gridX != endX || gridY != endY || startDirection != gridDirection);
  }

  void createRoof(std::vector<StructurePiece> &pieces, Pos roofOrigin,
                  Rotation rotation, const SimpleGrid &grid,
                  const SimpleGrid *aboveGrid) {
    for (int y = 0; y < grid.height; ++y) {
      for (int x = 0; x < grid.width; ++x) {
        Pos position =
            relativePos(roofOrigin, rotateDirection(Direction::South, rotation),
                        8 + (y - startY_) * 8);
        position = relativePos(
            position, rotateDirection(Direction::East, rotation),
            (x - startX_) * 8);
        const bool isAbove =
            aboveGrid != nullptr && MansionGrid::isHouse(*aboveGrid, x, y);
        if (MansionGrid::isHouse(grid, x, y) && !isAbove) {
          pieces.push_back(makeMansionPiece(templates_, "roof",
                                            abovePos(position, 3), rotation));
          if (!MansionGrid::isHouse(grid, x + 1, y)) {
            const Pos p2 = relativePos(
                position, rotateDirection(Direction::East, rotation), 6);
            pieces.push_back(
                makeMansionPiece(templates_, "roof_front", p2, rotation));
          }
          if (!MansionGrid::isHouse(grid, x - 1, y)) {
            Pos p2 = relativePos(
                position, rotateDirection(Direction::East, rotation), 0);
            p2 = relativePos(p2, rotateDirection(Direction::South, rotation),
                             7);
            pieces.push_back(makeMansionPiece(
                templates_, "roof_front", p2,
                rotateRotation(rotation, Rotation::Clockwise180)));
          }
          if (!MansionGrid::isHouse(grid, x, y - 1)) {
            const Pos p2 = relativePos(
                position, rotateDirection(Direction::West, rotation), 1);
            pieces.push_back(makeMansionPiece(
                templates_, "roof_front", p2,
                rotateRotation(rotation, Rotation::Counterclockwise90)));
          }
          if (!MansionGrid::isHouse(grid, x, y + 1)) {
            Pos p2 = relativePos(
                position, rotateDirection(Direction::East, rotation), 6);
            p2 = relativePos(p2, rotateDirection(Direction::South, rotation),
                             6);
            pieces.push_back(makeMansionPiece(
                templates_, "roof_front", p2,
                rotateRotation(rotation, Rotation::Clockwise90)));
          }
        }
      }
    }

    if (aboveGrid != nullptr) {
      for (int y = 0; y < grid.height; ++y) {
        for (int xx = 0; xx < grid.width; ++xx) {
          Pos var17 = relativePos(
              roofOrigin, rotateDirection(Direction::South, rotation),
              8 + (y - startY_) * 8);
          var17 = relativePos(var17,
                              rotateDirection(Direction::East, rotation),
                              (xx - startX_) * 8);
          const bool isAbove = MansionGrid::isHouse(*aboveGrid, xx, y);
          if (MansionGrid::isHouse(grid, xx, y) && isAbove) {
            if (!MansionGrid::isHouse(grid, xx + 1, y)) {
              const Pos p2 = relativePos(
                  var17, rotateDirection(Direction::East, rotation), 7);
              pieces.push_back(
                  makeMansionPiece(templates_, "small_wall", p2, rotation));
            }
            if (!MansionGrid::isHouse(grid, xx - 1, y)) {
              Pos p2 = relativePos(
                  var17, rotateDirection(Direction::West, rotation), 1);
              p2 = relativePos(p2, rotateDirection(Direction::South, rotation),
                               6);
              pieces.push_back(makeMansionPiece(
                  templates_, "small_wall", p2,
                  rotateRotation(rotation, Rotation::Clockwise180)));
            }
            if (!MansionGrid::isHouse(grid, xx, y - 1)) {
              Pos p2 = relativePos(
                  var17, rotateDirection(Direction::West, rotation), 0);
              p2 = relativePos(p2, rotateDirection(Direction::North, rotation),
                               1);
              pieces.push_back(makeMansionPiece(
                  templates_, "small_wall", p2,
                  rotateRotation(rotation, Rotation::Counterclockwise90)));
            }
            if (!MansionGrid::isHouse(grid, xx, y + 1)) {
              Pos p2 = relativePos(
                  var17, rotateDirection(Direction::East, rotation), 6);
              p2 = relativePos(p2, rotateDirection(Direction::South, rotation),
                               7);
              pieces.push_back(makeMansionPiece(
                  templates_, "small_wall", p2,
                  rotateRotation(rotation, Rotation::Clockwise90)));
            }

            if (!MansionGrid::isHouse(grid, xx + 1, y)) {
              if (!MansionGrid::isHouse(grid, xx, y - 1)) {
                Pos p2 = relativePos(
                    var17, rotateDirection(Direction::East, rotation), 7);
                p2 = relativePos(
                    p2, rotateDirection(Direction::North, rotation), 2);
                pieces.push_back(makeMansionPiece(
                    templates_, "small_wall_corner", p2, rotation));
              }
              if (!MansionGrid::isHouse(grid, xx, y + 1)) {
                Pos p2 = relativePos(
                    var17, rotateDirection(Direction::East, rotation), 8);
                p2 = relativePos(
                    p2, rotateDirection(Direction::South, rotation), 7);
                pieces.push_back(makeMansionPiece(
                    templates_, "small_wall_corner", p2,
                    rotateRotation(rotation, Rotation::Clockwise90)));
              }
            }

            if (!MansionGrid::isHouse(grid, xx - 1, y)) {
              if (!MansionGrid::isHouse(grid, xx, y - 1)) {
                Pos p2 = relativePos(
                    var17, rotateDirection(Direction::West, rotation), 2);
                p2 = relativePos(
                    p2, rotateDirection(Direction::North, rotation), 1);
                pieces.push_back(makeMansionPiece(
                    templates_, "small_wall_corner", p2,
                    rotateRotation(rotation, Rotation::Counterclockwise90)));
              }
              if (!MansionGrid::isHouse(grid, xx, y + 1)) {
                Pos p2 = relativePos(
                    var17, rotateDirection(Direction::West, rotation), 1);
                p2 = relativePos(
                    p2, rotateDirection(Direction::South, rotation), 8);
                pieces.push_back(makeMansionPiece(
                    templates_, "small_wall_corner", p2,
                    rotateRotation(rotation, Rotation::Clockwise180)));
              }
            }
          }
        }
      }
    }

    for (int y = 0; y < grid.height; ++y) {
      for (int xxx = 0; xxx < grid.width; ++xxx) {
        Pos var19 = relativePos(
            roofOrigin, rotateDirection(Direction::South, rotation),
            8 + (y - startY_) * 8);
        var19 = relativePos(var19, rotateDirection(Direction::East, rotation),
                            (xxx - startX_) * 8);
        const bool isAbove =
            aboveGrid != nullptr && MansionGrid::isHouse(*aboveGrid, xxx, y);
        if (MansionGrid::isHouse(grid, xxx, y) && !isAbove) {
          if (!MansionGrid::isHouse(grid, xxx + 1, y)) {
            const Pos p2 = relativePos(
                var19, rotateDirection(Direction::East, rotation), 6);
            if (!MansionGrid::isHouse(grid, xxx, y + 1)) {
              const Pos p3 = relativePos(
                  p2, rotateDirection(Direction::South, rotation), 6);
              pieces.push_back(
                  makeMansionPiece(templates_, "roof_corner", p3, rotation));
            } else if (MansionGrid::isHouse(grid, xxx + 1, y + 1)) {
              const Pos p3 = relativePos(
                  p2, rotateDirection(Direction::South, rotation), 5);
              pieces.push_back(makeMansionPiece(
                  templates_, "roof_inner_corner", p3, rotation));
            }

            if (!MansionGrid::isHouse(grid, xxx, y - 1)) {
              pieces.push_back(makeMansionPiece(
                  templates_, "roof_corner", p2,
                  rotateRotation(rotation, Rotation::Counterclockwise90)));
            } else if (MansionGrid::isHouse(grid, xxx + 1, y - 1)) {
              Pos p3 = relativePos(
                  var19, rotateDirection(Direction::East, rotation), 9);
              p3 = relativePos(p3, rotateDirection(Direction::North, rotation),
                               2);
              pieces.push_back(makeMansionPiece(
                  templates_, "roof_inner_corner", p3,
                  rotateRotation(rotation, Rotation::Clockwise90)));
            }
          }

          if (!MansionGrid::isHouse(grid, xxx - 1, y)) {
            Pos p2x = relativePos(
                var19, rotateDirection(Direction::East, rotation), 0);
            p2x = relativePos(
                p2x, rotateDirection(Direction::South, rotation), 0);
            if (!MansionGrid::isHouse(grid, xxx, y + 1)) {
              const Pos p3 = relativePos(
                  p2x, rotateDirection(Direction::South, rotation), 6);
              pieces.push_back(makeMansionPiece(
                  templates_, "roof_corner", p3,
                  rotateRotation(rotation, Rotation::Clockwise90)));
            } else if (MansionGrid::isHouse(grid, xxx - 1, y + 1)) {
              Pos p3 = relativePos(
                  p2x, rotateDirection(Direction::South, rotation), 8);
              p3 = relativePos(p3, rotateDirection(Direction::West, rotation),
                               3);
              pieces.push_back(makeMansionPiece(
                  templates_, "roof_inner_corner", p3,
                  rotateRotation(rotation, Rotation::Counterclockwise90)));
            }

            if (!MansionGrid::isHouse(grid, xxx, y - 1)) {
              pieces.push_back(makeMansionPiece(
                  templates_, "roof_corner", p2x,
                  rotateRotation(rotation, Rotation::Clockwise180)));
            } else if (MansionGrid::isHouse(grid, xxx - 1, y - 1)) {
              const Pos p3 = relativePos(
                  p2x, rotateDirection(Direction::South, rotation), 1);
              pieces.push_back(makeMansionPiece(
                  templates_, "roof_inner_corner", p3,
                  rotateRotation(rotation, Rotation::Clockwise180)));
            }
          }
        }
      }
    }
  }

  void entrance(std::vector<StructurePiece> &pieces, PlacementData &data) {
    const Direction west = rotateDirection(Direction::West, data.rotation);
    pieces.push_back(makeMansionPiece(
        templates_, "entrance", relativePos(data.position, west, 9),
        data.rotation));
    data.position = relativePos(
        data.position, rotateDirection(Direction::South, data.rotation), 16);
  }

  void traverseWallPiece(std::vector<StructurePiece> &pieces,
                         PlacementData &data) {
    pieces.push_back(makeMansionPiece(
        templates_, data.wallType,
        relativePos(data.position,
                    rotateDirection(Direction::East, data.rotation), 7),
        data.rotation));
    data.position = relativePos(
        data.position, rotateDirection(Direction::South, data.rotation), 8);
  }

  void traverseTurn(std::vector<StructurePiece> &pieces, PlacementData &data) {
    data.position = relativePos(
        data.position, rotateDirection(Direction::South, data.rotation), -1);
    pieces.push_back(makeMansionPiece(templates_, "wall_corner", data.position,
                                      data.rotation));
    data.position = relativePos(
        data.position, rotateDirection(Direction::South, data.rotation), -7);
    data.position = relativePos(
        data.position, rotateDirection(Direction::West, data.rotation), -6);
    data.rotation = rotateRotation(data.rotation, Rotation::Clockwise90);
  }

  void traverseInnerTurn(std::vector<StructurePiece> & /*pieces*/,
                         PlacementData &data) {
    data.position = relativePos(
        data.position, rotateDirection(Direction::South, data.rotation), 6);
    data.position = relativePos(
        data.position, rotateDirection(Direction::East, data.rotation), 8);
    data.rotation =
        rotateRotation(data.rotation, Rotation::Counterclockwise90);
  }

  void addRoom1x1(std::vector<StructurePiece> &pieces, Pos roomPos,
                  Rotation rotation, std::optional<Direction> doorDir,
                  MansionFloorKind floor) {
    Rotation pieceRot = Rotation::None;
    std::string roomType = getRoom1x1(floor, random_);
    if (doorDir != Direction::East) {
      if (doorDir == Direction::North) {
        pieceRot = rotateRotation(pieceRot, Rotation::Counterclockwise90);
      } else if (doorDir == Direction::West) {
        pieceRot = rotateRotation(pieceRot, Rotation::Clockwise180);
      } else if (doorDir == Direction::South) {
        pieceRot = rotateRotation(pieceRot, Rotation::Clockwise90);
      } else {
        roomType = getRoom1x1Secret(random_);
      }
    }

    Pos orientation = StructureTemplate::getZeroPositionWithTransform(
        Pos{1, 0, 0}, Mirror::None, pieceRot, 7, 7);
    pieceRot = rotateRotation(pieceRot, rotation);
    orientation = rotateBlockPos(orientation, rotation);
    const Pos pos{roomPos.x + orientation.x, roomPos.y,
                  roomPos.z + orientation.z};
    pieces.push_back(makeMansionPiece(templates_, roomType, pos, pieceRot));
  }

  void addRoom1x2(std::vector<StructurePiece> &pieces, Pos roomPos,
                  Rotation rotation, Direction roomDir, Direction doorDir,
                  MansionFloorKind floor, bool isStairsRoom) {
    if (doorDir == Direction::East && roomDir == Direction::South) {
      const Pos pos = relativePos(
          roomPos, rotateDirection(Direction::East, rotation), 1);
      pieces.push_back(makeMansionPiece(
          templates_, getRoom1x2SideEntrance(floor, random_, isStairsRoom), pos,
          rotation));
    } else if (doorDir == Direction::East && roomDir == Direction::North) {
      Pos pos = relativePos(
          roomPos, rotateDirection(Direction::East, rotation), 1);
      pos = relativePos(pos, rotateDirection(Direction::South, rotation), 6);
      pieces.push_back(makeMansionPiece(
          templates_, getRoom1x2SideEntrance(floor, random_, isStairsRoom), pos,
          rotation, Mirror::LeftRight));
    } else if (doorDir == Direction::West && roomDir == Direction::North) {
      Pos pos = relativePos(
          roomPos, rotateDirection(Direction::East, rotation), 7);
      pos = relativePos(pos, rotateDirection(Direction::South, rotation), 6);
      pieces.push_back(makeMansionPiece(
          templates_, getRoom1x2SideEntrance(floor, random_, isStairsRoom), pos,
          rotateRotation(rotation, Rotation::Clockwise180)));
    } else if (doorDir == Direction::West && roomDir == Direction::South) {
      const Pos pos = relativePos(
          roomPos, rotateDirection(Direction::East, rotation), 7);
      pieces.push_back(makeMansionPiece(
          templates_, getRoom1x2SideEntrance(floor, random_, isStairsRoom), pos,
          rotation, Mirror::FrontBack));
    } else if (doorDir == Direction::South && roomDir == Direction::East) {
      const Pos pos = relativePos(
          roomPos, rotateDirection(Direction::East, rotation), 1);
      pieces.push_back(makeMansionPiece(
          templates_, getRoom1x2SideEntrance(floor, random_, isStairsRoom), pos,
          rotateRotation(rotation, Rotation::Clockwise90), Mirror::LeftRight));
    } else if (doorDir == Direction::South && roomDir == Direction::West) {
      const Pos pos = relativePos(
          roomPos, rotateDirection(Direction::East, rotation), 7);
      pieces.push_back(makeMansionPiece(
          templates_, getRoom1x2SideEntrance(floor, random_, isStairsRoom), pos,
          rotateRotation(rotation, Rotation::Clockwise90)));
    } else if (doorDir == Direction::North && roomDir == Direction::West) {
      Pos pos = relativePos(
          roomPos, rotateDirection(Direction::East, rotation), 7);
      pos = relativePos(pos, rotateDirection(Direction::South, rotation), 6);
      pieces.push_back(makeMansionPiece(
          templates_, getRoom1x2SideEntrance(floor, random_, isStairsRoom), pos,
          rotateRotation(rotation, Rotation::Clockwise90), Mirror::FrontBack));
    } else if (doorDir == Direction::North && roomDir == Direction::East) {
      Pos pos = relativePos(
          roomPos, rotateDirection(Direction::East, rotation), 1);
      pos = relativePos(pos, rotateDirection(Direction::South, rotation), 6);
      pieces.push_back(makeMansionPiece(
          templates_, getRoom1x2SideEntrance(floor, random_, isStairsRoom), pos,
          rotateRotation(rotation, Rotation::Counterclockwise90)));
    } else if (doorDir == Direction::South && roomDir == Direction::North) {
      Pos pos = relativePos(
          roomPos, rotateDirection(Direction::East, rotation), 1);
      pos = relativePos(pos, rotateDirection(Direction::North, rotation), 8);
      pieces.push_back(makeMansionPiece(
          templates_, getRoom1x2FrontEntrance(floor, random_, isStairsRoom), pos,
          rotation));
    } else if (doorDir == Direction::North && roomDir == Direction::South) {
      Pos pos = relativePos(
          roomPos, rotateDirection(Direction::East, rotation), 7);
      pos = relativePos(pos, rotateDirection(Direction::South, rotation), 14);
      pieces.push_back(makeMansionPiece(
          templates_, getRoom1x2FrontEntrance(floor, random_, isStairsRoom), pos,
          rotateRotation(rotation, Rotation::Clockwise180)));
    } else if (doorDir == Direction::West && roomDir == Direction::East) {
      const Pos pos = relativePos(
          roomPos, rotateDirection(Direction::East, rotation), 15);
      pieces.push_back(makeMansionPiece(
          templates_, getRoom1x2FrontEntrance(floor, random_, isStairsRoom), pos,
          rotateRotation(rotation, Rotation::Clockwise90)));
    } else if (doorDir == Direction::East && roomDir == Direction::West) {
      Pos pos = relativePos(
          roomPos, rotateDirection(Direction::West, rotation), 7);
      pos = relativePos(pos, rotateDirection(Direction::South, rotation), 6);
      pieces.push_back(makeMansionPiece(
          templates_, getRoom1x2FrontEntrance(floor, random_, isStairsRoom), pos,
          rotateRotation(rotation, Rotation::Counterclockwise90)));
    } else if (doorDir == Direction::Up && roomDir == Direction::East) {
      const Pos pos = relativePos(
          roomPos, rotateDirection(Direction::East, rotation), 15);
      pieces.push_back(makeMansionPiece(
          templates_, getRoom1x2Secret(floor, random_), pos,
          rotateRotation(rotation, Rotation::Clockwise90)));
    } else if (doorDir == Direction::Up && roomDir == Direction::South) {
      Pos pos = relativePos(
          roomPos, rotateDirection(Direction::East, rotation), 1);
      pos = relativePos(pos, rotateDirection(Direction::North, rotation), 0);
      pieces.push_back(makeMansionPiece(
          templates_, getRoom1x2Secret(floor, random_), pos, rotation));
    }
  }

  void addRoom2x2(std::vector<StructurePiece> &pieces, Pos roomPos,
                  Rotation rotation, Direction roomDir, Direction doorDir,
                  MansionFloorKind floor) {
    int east = 0;
    int south = 0;
    Rotation rot = rotation;
    Mirror mirror = Mirror::None;

    if (doorDir == Direction::East && roomDir == Direction::South) {
      east = -7;
    } else if (doorDir == Direction::East && roomDir == Direction::North) {
      east = -7;
      south = 6;
      mirror = Mirror::LeftRight;
    } else if (doorDir == Direction::North && roomDir == Direction::East) {
      east = 1;
      south = 14;
      rot = rotateRotation(rotation, Rotation::Counterclockwise90);
    } else if (doorDir == Direction::North && roomDir == Direction::West) {
      east = 7;
      south = 14;
      rot = rotateRotation(rotation, Rotation::Counterclockwise90);
      mirror = Mirror::LeftRight;
    } else if (doorDir == Direction::South && roomDir == Direction::West) {
      east = 7;
      south = -8;
      rot = rotateRotation(rotation, Rotation::Clockwise90);
    } else if (doorDir == Direction::South && roomDir == Direction::East) {
      east = 1;
      south = -8;
      rot = rotateRotation(rotation, Rotation::Clockwise90);
      mirror = Mirror::LeftRight;
    } else if (doorDir == Direction::West && roomDir == Direction::North) {
      east = 15;
      south = 6;
      rot = rotateRotation(rotation, Rotation::Clockwise180);
    } else if (doorDir == Direction::West && roomDir == Direction::South) {
      east = 15;
      mirror = Mirror::FrontBack;
    }

    Pos pos = relativePos(
        roomPos, rotateDirection(Direction::East, rotation), east);
    pos = relativePos(pos, rotateDirection(Direction::South, rotation), south);
    pieces.push_back(makeMansionPiece(templates_, getRoom2x2(floor, random_),
                                      pos, rot, mirror));
  }

  void addRoom2x2Secret(std::vector<StructurePiece> &pieces, Pos roomPos,
                        Rotation rotation, MansionFloorKind /*floor*/) {
    const Pos pos =
        relativePos(roomPos, rotateDirection(Direction::East, rotation), 1);
    pieces.push_back(makeMansionPiece(templates_, getRoom2x2Secret(random_),
                                      pos, rotation, Mirror::None));
  }

  const StructureTemplateCache &templates_;
  RandomSource &random_;
  int startX_ = 0;
  int startY_ = 0;
};

std::optional<StructureStart>
generateWoodlandMansionStart(const StructureDefinition &def,
                             const NoiseBasedChunkGenerator &gen,
                             RandomState &rs, std::int64_t worldSeed,
                             ChunkTicketPos chunkPos) {
  const auto *templates = gen.registries().templateCache();
  if (!templates)
    return std::nullopt;

  LegacyRandomSource random(0);
  worldgen_random::setLargeFeatureSeed(random, worldSeed, chunkPos.x,
                                       chunkPos.z);
  const Rotation rotation = static_cast<Rotation>(random.nextInt(4));
  const int y = getLowestYIn5by5BoxOffset7(gen, worldSeed, chunkPos, rotation);
  if (y < 60)
    return std::nullopt;

  const int bx = (chunkPos.x << 4) + 7;
  const int bz = (chunkPos.z << 4) + 7;
  if (!structureBiomeMatches(def, gen, rs, bx, y, bz))
    return std::nullopt;

  StructureStart start;
  start.structureId = def.id;
  start.chunkPos = chunkPos;
  start.terrainAdjustment = def.terrainAdjustment;

  MansionGrid grid(random);
  MansionPiecePlacer placer(*templates, random);
  placer.createMansion(Pos{bx, y, bz}, rotation, start.pieces, grid);
  if (start.pieces.empty())
    return std::nullopt;

  // 在每件中记录整座府邸最低 Y（`pieces.calculateBoundingBox().minY()`），
  // 供 `postProcess` 执行 `WoodlandMansionStructure.afterPlace` 圆石地基填充。
  const BoundingBox totalBox = calculateBoundingBox(start.pieces);
  for (StructurePiece &p : start.pieces) {
    p.extraData = {totalBox.minY};
  }
  return start;
}

// ===========================================================================
// 3. postProcess 辅助函数
// ===========================================================================

// Matches Java 26.1 `WorldGenRegion.java:79,88,392-394`:
// `level.getRandom()` is created once per `WorldGenRegion` (seeded from
// `"minecraft:worldgen_region_random"` at the region center chunk's origin)
// and progresses continuously across all pieces & markers placed in the same chunk.
struct CachedWorldGenRegionRng {
  const WorldGenRegion *regionPtr = nullptr;
  const ProtoChunk *centerPtr = nullptr;
  std::int64_t seed = 0;
  ChunkTicketPos centerPos{};
  std::size_t lastEntityCount = 0;
  AnyRandomSource rng = AnyRandomSource::xoroshiro(0);
};

CachedWorldGenRegionRng &acquireWorldGenRegionRandom(const WorldGenRegion &region) {
  thread_local CachedWorldGenRegionRng cache;
  const ChunkTicketPos center = region.centerPos();
  const ProtoChunk *centerPtr = &region.centerChunk();
  const std::size_t curEntities = centerPtr->entities().size();
  const bool sameRegion =
      (cache.regionPtr == &region && cache.centerPtr == centerPtr &&
       cache.seed == region.seed() && cache.centerPos == center &&
       curEntities >= cache.lastEntityCount);
  if (!sameRegion) {
    cache.regionPtr = &region;
    cache.centerPtr = centerPtr;
    cache.seed = region.seed();
    cache.centerPos = center;
    cache.lastEntityCount = curEntities;
    cache.rng = XoroshiroRandomSource(region.seed())
                    .forkPositional()
                    .fromHashOf("minecraft:worldgen_region_random")
                    .forkPositional()
                    .at(center.x << 4, 0, center.z << 4);
  }
  return cache;
}

void spawnStructureMobAt(WorldGenRegion &region, const BoundingBox &chunkBounds,
                         Pos worldPos, std::string_view mobId,
                         RandomSource &rng, bool callFinalizeSpawn) {
  if (!chunkBounds.isInside(worldPos.x, worldPos.y, worldPos.z) ||
      worldPos.y < region.minY() || worldPos.y >= region.maxY()) {
    return;
  }
  std::shared_ptr<Mob> mob = createMob(mobId);
  if (!mob)
    return;
  mob->setPersistenceRequired();
  mob->setHealth(mob->maxHealth());
  mob->setPos(static_cast<double>(worldPos.x) + 0.5,
              static_cast<double>(worldPos.y),
              static_cast<double>(worldPos.z) + 0.5);
  mob->yaw = 0.0f;
  mob->pitch = 0.0f;
  mob->oldYaw = 0.0f;
  mob->oldPitch = 0.0f;
  mob->setYHeadRot(0.0f);
  mob->setSpawnReason(EntitySpawnReason::Structure);
  if (callFinalizeSpawn) {
    // Matches Java 26.1 `Mob.finalizeSpawn` (`Mob.java:1071-1082`) directly on
    // `level.getRandom()` (without seeding a separate per-mob sub-RNG).
    AttributeInstance &followRange =
        mob->attributes().ensure(AttributeId::FollowRange);
    if (!followRange.hasModifier(Mob::kRandomSpawnBonusId)) {
      const double triangle =
          (rng.nextDouble() - rng.nextDouble()) * 0.11485000000000001;
      followRange.addPermanentModifier(AttributeModifier{
          std::string(Mob::kRandomSpawnBonusId), triangle,
          AttributeOp::AddMultipliedBase, true});
    }
    mob->setLeftHanded(rng.nextFloat() < 0.05f);

    // Matches Java 26.1 `Vindicator.finalizeSpawn` (`Vindicator.java:127-143`)
    // and `Mob.populateDefaultEquipmentEnchantments` (`Mob.java:1042-1068`,
    // `VanillaEnchantmentProviders.MOB_SPAWN_EQUIPMENT`).
    if (auto *vindicator = dynamic_cast<Vindicator *>(mob.get())) {
      vindicator->navigation().setCanOpenDoors(true);
      vindicator->setItemSlot(EquipmentSlot::MainHand,
                              ItemStack(Items::IRON_AXE, 1));
      // TODO: Pass live WorldGenRegion difficulty/clockTime/moonBrightness once
      // WorldGenRegion tracks DifficultyInstance; fresh Normal day-0 gives 0.0f.
      const float specialMultiplier =
          DifficultyInstance::create(Difficulty::Normal, 0, 0, 1.0f)
              .getSpecialMultiplier();
      ItemStack mainHand = vindicator->getItemBySlot(EquipmentSlot::MainHand);
      if (!mainHand.empty() && rng.nextFloat() < 0.25f * specialMultiplier) {
        const int maxCostSpan = static_cast<int>(specialMultiplier * 17.0f);
        const int cost = 5 + rng.nextInt(maxCostSpan + 1);
        LootRng lootRng(&rng);
        ItemStack enchanted = EnchantmentHelper::enchantItem(
            lootRng, std::move(mainHand), cost,
            [](const EnchantmentSpec &spec) {
              return enchantmentInTag(spec, "minecraft:on_mob_spawn_equipment");
            });
        vindicator->setItemSlot(EquipmentSlot::MainHand, std::move(enchanted));
      }
    }
  }
  mob->uuid = generateEntityUuid();
  std::string error;
  nbt::Tag tag = entity_codec::encodeEntityNbt(*mob, error);
  if (tag.isCompound()) {
    (void)region.addFreshEntity(std::move(tag), &error);
  }
}

void placeEndCityPieceImpl(const StructurePiece &piece,
                           const StructureTemplateCache &templates,
                           const WorldgenRegistries &registries,
                           WorldGenRegion &region,
                           const BoundingBox &chunkBounds, RandomSource &rng) {
  (void)placeStructureTemplateWithCustomProcessors(
      piece.templateId, {}, piece.position, piece.rotation, piece.mirror,
      piece.pivot, chunkBounds, piece.liquidSettings, templates, registries,
      region, rng, piece.overwriteAirOnly, false, 2);

  forEachTemplateDataMarker(
      piece.templateId, piece.position, piece.rotation, piece.mirror,
      piece.pivot, chunkBounds, templates,
      [&](std::string_view metadata, Pos worldPos) {
        if (metadata.rfind("Chest", 0) == 0) {
          // 清理可能残留的数据标记格，避免原生 structure_block 留存。
          if (region.getBlockState(worldPos.x, worldPos.y, worldPos.z)
                  .is(Blocks::STRUCTURE_BLOCK)) {
            region.setBlockState(worldPos.x, worldPos.y, worldPos.z,
                                 Blocks::AIR.defaultState(), 2);
          }
          const Pos chestPos{worldPos.x, worldPos.y - 1, worldPos.z};
          if (chunkBounds.isInside(chestPos.x, chestPos.y, chestPos.z)) {
            if (region.getBlockState(chestPos.x, chestPos.y, chestPos.z)
                    .is(Blocks::CHEST)) {
              attachChestLoot(region, rng, chestPos,
                              "minecraft:chests/end_city_treasure");
            } else {
              (void)createChest(region, chunkBounds, rng, chestPos,
                                "minecraft:chests/end_city_treasure");
            }
          }
        } else if (metadata.rfind("Sentry", 0) == 0) {
          region.setBlockState(worldPos.x, worldPos.y, worldPos.z,
                               Blocks::AIR.defaultState(), 2);
          spawnStructureMobAt(region, chunkBounds, worldPos,
                              "minecraft:shulker", rng, false);
        } else if (metadata.rfind("Elytra", 0) == 0) {
          region.setBlockState(worldPos.x, worldPos.y, worldPos.z,
                               Blocks::AIR.defaultState(), 2);
          if (chunkBounds.isInside(worldPos.x, worldPos.y, worldPos.z) &&
              worldPos.y >= region.minY() && worldPos.y < region.maxY()) {
            ItemFrame frame(
                worldPos, rotateDirection(Direction::South, piece.rotation));
            frame.uuid = generateEntityUuid();
            std::string error;
            nbt::Tag tag = entity_codec::encodeEntityNbt(frame, error);
            if (tag.isCompound()) {
              tag.put("Item",
                      encodeItemStackNbt(itemStack("minecraft:elytra", 1),
                                         true));
              (void)region.addFreshEntity(std::move(tag), &error);
            }
          }
        }
      });
}

void placeWoodlandMansionPieceImpl(const StructurePiece &piece,
                                   const StructureTemplateCache &templates,
                                   const WorldgenRegistries &registries,
                                   WorldGenRegion &region,
                                   const BoundingBox &chunkBounds,
                                   RandomSource &rng) {
  (void)placeStructureTemplateWithCustomProcessors(
      piece.templateId, {}, piece.position, piece.rotation, piece.mirror,
      piece.pivot, chunkBounds, piece.liquidSettings, templates, registries,
      region, rng, piece.overwriteAirOnly, false, 2);

  CachedWorldGenRegionRng &regionRngCache = acquireWorldGenRegionRandom(region);
  AnyRandomSource &regionRng = regionRngCache.rng;

  forEachTemplateDataMarker(
      piece.templateId, piece.position, piece.rotation, piece.mirror,
      piece.pivot, chunkBounds, templates,
      [&](std::string_view metadata, Pos worldPos) {
        if (metadata.rfind("Chest", 0) == 0) {
          BlockState chestState = Blocks::CHEST.defaultState();
          if (metadata == "ChestWest") {
            chestState = chestState.with(
                "facing",
                directionName(rotateDirection(Direction::West, piece.rotation)));
          } else if (metadata == "ChestEast") {
            chestState = chestState.with(
                "facing",
                directionName(rotateDirection(Direction::East, piece.rotation)));
          } else if (metadata == "ChestSouth") {
            chestState = chestState.with(
                "facing", directionName(
                              rotateDirection(Direction::South, piece.rotation)));
          } else if (metadata == "ChestNorth") {
            chestState = chestState.with(
                "facing", directionName(
                              rotateDirection(Direction::North, piece.rotation)));
          }
          (void)createChest(region, chunkBounds, rng, worldPos,
                            "minecraft:chests/woodland_mansion", chestState);
        } else if (metadata == "Mage") {
          region.setBlockState(worldPos.x, worldPos.y, worldPos.z,
                               Blocks::AIR.defaultState(), 2);
          spawnStructureMobAt(region, chunkBounds, worldPos, "minecraft:evoker",
                              regionRng, true);
        } else if (metadata == "Warrior") {
          region.setBlockState(worldPos.x, worldPos.y, worldPos.z,
                               Blocks::AIR.defaultState(), 2);
          spawnStructureMobAt(region, chunkBounds, worldPos,
                              "minecraft:vindicator", regionRng, true);
        } else if (metadata == "Group of Allays") {
          region.setBlockState(worldPos.x, worldPos.y, worldPos.z,
                               Blocks::AIR.defaultState(), 2);
          const int allayCount = regionRng.nextInt(3) + 1;
          for (int i = 0; i < allayCount; ++i) {
            spawnStructureMobAt(region, chunkBounds, worldPos,
                                "minecraft:allay", regionRng, true);
          }
        } else if (metadata == "Allay") {
          region.setBlockState(worldPos.x, worldPos.y, worldPos.z,
                               Blocks::AIR.defaultState(), 2);
          spawnStructureMobAt(region, chunkBounds, worldPos, "minecraft:allay",
                              regionRng, true);
        }
      });
  regionRngCache.lastEntityCount = region.centerChunk().entities().size();

  // 对应 `WoodlandMansionStructure.afterPlace`：底层件下方一直填圆石到实心方块。
  const int yStart =
      piece.extraData.empty() ? piece.position.y : piece.extraData[0];
  if (piece.boundingBox.minY <= yStart && yStart <= piece.boundingBox.maxY &&
      yStart >= region.minY() && yStart < region.maxY()) {
    const int x0 = std::max(chunkBounds.minX, piece.boundingBox.minX);
    const int x1 = std::min(chunkBounds.maxX, piece.boundingBox.maxX);
    const int z0 = std::max(chunkBounds.minZ, piece.boundingBox.minZ);
    const int z1 = std::min(chunkBounds.maxZ, piece.boundingBox.maxZ);
    const int minWorldY = region.minY();
    const BlockState cobble = Blocks::COBBLESTONE.defaultState();
    for (int x = x0; x <= x1; ++x) {
      for (int z = z0; z <= z1; ++z) {
        if (!region.getBlockState(x, yStart, z).isAir()) {
          for (int y = yStart - 1; y > minWorldY; --y) {
            const BlockState below = region.getBlockState(x, y, z);
            if (!below.isAir() && !below.block().isLiquid())
              break;
            region.setBlockState(x, y, z, cobble, 2);
          }
        }
      }
    }
  }
}

} // namespace

std::optional<StructureStart> generateMansionOrEndCityStart(
    const StructureDefinition &def, const NoiseBasedChunkGenerator &gen,
    RandomState &rs, const ChunkGeneratorStructureState &structState,
    std::int64_t worldSeed, ChunkTicketPos chunkPos, int minY, int height) {
  (void)structState;
  (void)minY;
  (void)height;

  if (def.type == StructureType::EndCity) {
    return generateEndCityStart(def, gen, rs, worldSeed, chunkPos);
  }
  if (def.type == StructureType::WoodlandMansion) {
    return generateWoodlandMansionStart(def, gen, rs, worldSeed, chunkPos);
  }
  return std::nullopt;
}

void placeMansionOrEndCityPiece(const StructurePiece &piece,
                                const StructureTemplateCache &templates,
                                const WorldgenRegistries &registries,
                                WorldGenRegion &region,
                                const BoundingBox &chunkBounds,
                                RandomSource &rng) {
  if (piece.proceduralType == ProceduralPieceType::EndCity) {
    placeEndCityPieceImpl(piece, templates, registries, region, chunkBounds,
                          rng);
    return;
  }
  if (piece.proceduralType == ProceduralPieceType::WoodlandMansion) {
    placeWoodlandMansionPieceImpl(piece, templates, registries, region,
                                  chunkBounds, rng);
    return;
  }
}

} // namespace tuff::worldgen
