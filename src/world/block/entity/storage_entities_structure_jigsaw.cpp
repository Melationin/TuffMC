#include "tuff/world/entity/item/falling_block.hpp"
#ifdef TUFF_CARPET
#include "mods/carpet/building.hpp"
#endif
#include "tuff/world/entity/mob/creaking.hpp"
#include "tuff/world/entity/mob/golems.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/block/entity/containers.hpp"

#include "tuff/commands/builtin_commands.hpp"
#include "tuff/commands/command.hpp"
#include "tuff/commands/command_arguments.hpp"
#include "tuff/core/json.hpp"
#include "tuff/core/codec.hpp"
#include "tuff/core/shapes.hpp"
#include "tuff/world/block/block_drops.hpp"
#include "tuff/world/block/block_nbt_codec.hpp"
#include "tuff/world/block/block_tags.hpp"
#include "tuff/world/block/block_transform.hpp"
#include "tuff/world/block/redstone.hpp"
#include "tuff/world/chunk/data_fixer.hpp"
#include "tuff/world/entity/decoration/display_entities.hpp"
#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/mob_base.hpp"
#include "tuff/world/entity/mob/bee.hpp"
#include "tuff/world/entity/mob/illagers.hpp"
#include "tuff/world/entity/mob/piglin.hpp"
#include "tuff/world/entity/mob/villager.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectile/projectile.hpp"
#include "tuff/world/fluid/fluid.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_nbt_codec.hpp"
#include "tuff/world/item/item_tags.hpp"
#include "tuff/world/item/item_use.hpp"
#include "tuff/world/item/recipe.hpp"
#include "tuff/world/level/block_entity_tickers.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "tuff/world/level/spawning/natural_spawner.hpp"
#include "tuff/world/level/spawning/spawn_placement.hpp"
#include "tuff/world/chunk/heightmap.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_observers.hpp"
#include "tuff/world/levelgen/jigsaw.hpp"
#include "tuff/world/levelgen/noise_router.hpp"
#include "tuff/world/loot/loot_context.hpp"
#include "tuff/world/loot/loot_table.hpp"
#include "tuff/world/loot/loot_table_registry.hpp"
#include "tuff/world/scores/scoreboard.hpp"
#include "storage_entities_detail.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <map>
#include <mutex>
#include <numbers>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace tuff {

// ===========================================================================
// StructureBlockEntity（StructureBlockEntity.java + StructureBlock.java）
// ===========================================================================
namespace {

const char *structureModeNbtName(StructureMode mode) noexcept {
  switch (mode) {
  case StructureMode::Save:
    return "SAVE";
  case StructureMode::Load:
    return "LOAD";
  case StructureMode::Corner:
    return "CORNER";
  case StructureMode::Data:
    return "DATA";
  }
  return "DATA";
}

StructureMode structureModeFromNbt(std::string_view name) noexcept {
  if (name == "SAVE" || name == "save")
    return StructureMode::Save;
  if (name == "LOAD" || name == "load")
    return StructureMode::Load;
  if (name == "CORNER" || name == "corner")
    return StructureMode::Corner;
  return StructureMode::Data;
}

const char *structureMirrorNbtName(StructureMirror mirror) noexcept {
  switch (mirror) {
  case StructureMirror::LeftRight:
    return "LEFT_RIGHT";
  case StructureMirror::FrontBack:
    return "FRONT_BACK";
  case StructureMirror::None:
    break;
  }
  return "NONE";
}

StructureMirror structureMirrorFromNbt(std::string_view name) noexcept {
  if (name == "LEFT_RIGHT" || name == "left_right")
    return StructureMirror::LeftRight;
  if (name == "FRONT_BACK" || name == "front_back")
    return StructureMirror::FrontBack;
  return StructureMirror::None;
}

const char *structureRotationNbtName(StructureRotation rotation) noexcept {
  switch (rotation) {
  case StructureRotation::Clockwise90:
    return "CLOCKWISE_90";
  case StructureRotation::Clockwise180:
    return "CLOCKWISE_180";
  case StructureRotation::Counterclockwise90:
    return "COUNTERCLOCKWISE_90";
  case StructureRotation::None:
    break;
  }
  return "NONE";
}

StructureRotation structureRotationFromNbt(std::string_view name) noexcept {
  if (name == "CLOCKWISE_90" || name == "clockwise_90")
    return StructureRotation::Clockwise90;
  if (name == "CLOCKWISE_180" || name == "clockwise_180")
    return StructureRotation::Clockwise180;
  if (name == "COUNTERCLOCKWISE_90" || name == "counterclockwise_90")
    return StructureRotation::Counterclockwise90;
  return StructureRotation::None;
}

// 对应 StructureTemplate.transform(BlockPos, Mirror, Rotation, pivot=ZERO)。
Pos structureTransformPos(Pos p, StructureMirror mirror,
                          StructureRotation rotation) noexcept {
  int x = p.x;
  const int y = p.y;
  int z = p.z;
  bool wasMirrored = true;
  if (mirror == StructureMirror::LeftRight) {
    z = -z;
  } else if (mirror == StructureMirror::FrontBack) {
    x = -x;
  } else {
    wasMirrored = false;
  }
  switch (rotation) {
  case StructureRotation::Counterclockwise90:
    return Pos{z, y, -x};
  case StructureRotation::Clockwise90:
    return Pos{-z, y, x};
  case StructureRotation::Clockwise180:
    return Pos{-x, y, -z};
  case StructureRotation::None:
    return wasMirrored ? Pos{x, y, z} : p;
  }
  return p;
}

int clampStructureInt(std::int64_t value, int lo, int hi) noexcept {
  return static_cast<int>(std::clamp<std::int64_t>(value, lo, hi));
}

} // namespace

namespace storage_detail {

std::shared_ptr<BlockEntity> createStructureBlock(Pos pos,
                                                  const BlockState &state) {
  auto be = std::make_shared<StructureBlockEntity>(pos, state);
  be->cachedState = state;
  return be;
}

void structureBlockSave(const BlockEntity &be, nbt::Tag &out) {
  const auto &s = static_cast<const StructureBlockEntity &>(be);
  nbt_util::putTag(out, "name", nbt_util::strTag(s.structureName));
  nbt_util::putTag(out, "author", nbt_util::strTag(s.author));
  nbt_util::putTag(out, "metadata", nbt_util::strTag(s.metadata));
  nbt_util::putTag(out, "posX", nbt_util::int32Tag(s.structurePos.x));
  nbt_util::putTag(out, "posY", nbt_util::int32Tag(s.structurePos.y));
  nbt_util::putTag(out, "posZ", nbt_util::int32Tag(s.structurePos.z));
  nbt_util::putTag(out, "sizeX", nbt_util::int32Tag(s.structureSize.x));
  nbt_util::putTag(out, "sizeY", nbt_util::int32Tag(s.structureSize.y));
  nbt_util::putTag(out, "sizeZ", nbt_util::int32Tag(s.structureSize.z));
  nbt_util::putTag(out, "rotation",
                   nbt_util::strTag(structureRotationNbtName(s.rotation)));
  nbt_util::putTag(out, "mirror",
                   nbt_util::strTag(structureMirrorNbtName(s.mirror)));
  nbt_util::putTag(out, "mode", nbt_util::strTag(structureModeNbtName(s.mode)));
  nbt_util::putTag(out, "ignoreEntities",
                   nbt::Tag::makeByte(s.ignoreEntities ? 1 : 0));
  nbt_util::putTag(out, "strict", nbt::Tag::makeByte(s.strict ? 1 : 0));
  nbt_util::putTag(out, "powered", nbt::Tag::makeByte(s.powered ? 1 : 0));
  nbt_util::putTag(out, "showair", nbt::Tag::makeByte(s.showAir ? 1 : 0));
  nbt_util::putTag(out, "showboundingbox",
                   nbt::Tag::makeByte(s.showBoundingBox ? 1 : 0));
  nbt_util::putTag(out, "integrity", nbt::Tag::makeFloat(s.integrity));
  nbt_util::putTag(out, "seed", nbt::Tag::makeLong(s.seed));
}

void structureBlockLoad(BlockEntity &be, const nbt::Tag &in) {
  auto &s = static_cast<StructureBlockEntity &>(be);
  s.structureName =
      std::string(nbt_util::getString(in, "name").value_or(""));
  s.author = std::string(nbt_util::getString(in, "author").value_or(""));
  s.metadata = std::string(nbt_util::getString(in, "metadata").value_or(""));
#ifdef TUFF_CARPET
  const int axisLimit = carpet::structureBlockLimit;
#else
  constexpr int axisLimit = 48;
#endif
  s.structurePos = {
      clampStructureInt(nbt_util::getInt(in, "posX").value_or(0), -axisLimit, axisLimit),
      clampStructureInt(nbt_util::getInt(in, "posY").value_or(1), -axisLimit, axisLimit),
      clampStructureInt(nbt_util::getInt(in, "posZ").value_or(0), -axisLimit, axisLimit)};
  s.structureSize = {
      clampStructureInt(nbt_util::getInt(in, "sizeX").value_or(0), 0, axisLimit),
      clampStructureInt(nbt_util::getInt(in, "sizeY").value_or(0), 0, axisLimit),
      clampStructureInt(nbt_util::getInt(in, "sizeZ").value_or(0), 0, axisLimit)};
  s.rotation = structureRotationFromNbt(
      nbt_util::getString(in, "rotation").value_or("NONE"));
  s.mirror = structureMirrorFromNbt(
      nbt_util::getString(in, "mirror").value_or("NONE"));
  s.mode = structureModeFromNbt(
      nbt_util::getString(in, "mode").value_or("DATA"));
  s.ignoreEntities = nbt_util::getBool(in, "ignoreEntities").value_or(true);
  s.strict = nbt_util::getBool(in, "strict").value_or(false);
  s.powered = nbt_util::getBool(in, "powered").value_or(false);
  s.showAir = nbt_util::getBool(in, "showair").value_or(false);
  s.showBoundingBox =
      nbt_util::getBool(in, "showboundingbox").value_or(true);
  s.integrity = static_cast<float>(std::clamp(
      nbt_util::getReal(in, "integrity").value_or(1.0), 0.0, 1.0));
  s.seed = nbt_util::getInt(in, "seed").value_or(0);
}

bool structureBlockBuildUpdateTag(const BlockEntity &be, nbt::Tag &out) {
  // getUpdateTag = saveCustomOnly（本类型没有 metadata 键）。
  structureBlockSave(be, out);
  return true;
}

void structureBlockNeighborChanged(World &world, Pos pos,
                                   const BlockState &state,
                                   const BlockRef &, bool) {
  auto be = structureBlockEntityAt(world, pos);
  if (!be)
    return;
  const bool shouldTrigger = world.hasNeighborSignal(pos);
  if (shouldTrigger && !be->powered) {
    be->powered = true;
    // StructureBlock.trigger：SAVE / LOAD / CORNER 在上升沿分别执行保存、放置、卸载缓存。
    switch (be->mode) {
    case StructureMode::Save:
      (void)be->saveStructure(world, pos, false);
      break;
    case StructureMode::Load:
      (void)be->loadStructure(world, pos, true);
      break;
    case StructureMode::Corner:
      be->unloadStructure(world);
      break;
    case StructureMode::Data:
      break;
    }
  } else if (!shouldTrigger && be->powered) {
    be->powered = false;
  }
  (void)state;
}

} // namespace storage_detail

StructureBlockEntity::StructureBlockEntity(Pos pos, BlockState cachedState)
    : BlockEntity(BlockEntityType::StructureBlock, pos, cachedState) {
  // 对应 this.mode = blockState.getValue(StructureBlock.MODE)。非 STRUCTURE_BLOCK
  // 状态（例如注册表空状态测试的 air）没有 mode 属性，此时保留 Java
  // loadAdditional 的缺省值 DATA。
  if (cachedState.is(Blocks::STRUCTURE_BLOCK)) {
    const std::string_view modeName = cachedState.getView("mode");
    if (modeName == "save")
      mode = StructureMode::Save;
    else if (modeName == "load")
      mode = StructureMode::Load;
    else if (modeName == "corner")
      mode = StructureMode::Corner;
    else
      mode = StructureMode::Data;
  }
}

bool StructureBlockEntity::detectSize(World &world, Pos blockPos) {
  // 对齐 `StructureBlockEntity.detectSize` / `getRelatedCorners` /
  // `calculateEnclosingBoundingBox`：水平扫描 ±80，垂直扫描整个构建高度
  // `[world.minY(), world.maxY() - 1]`；仅找到 1 个同名 CORNER 时把 SAVE 自身作为第二角点。
  if (mode != StructureMode::Save)
    return false;
  if (structureName.empty())
    return false;
  const int range = kScanCornerBlocksRange;
  const int minX = blockPos.x - range;
  const int maxX = blockPos.x + range;
  const int minY = world.minY();
  const int maxY = world.maxY() - 1;
  const int minZ = blockPos.z - range;
  const int maxZ = blockPos.z + range;

  bool found = false;
  int count = 0;
  Pos minCorner{};
  Pos maxCorner{};
  const int minChunkX = minX >> 4;
  const int maxChunkX = maxX >> 4;
  const int minChunkZ = minZ >> 4;
  const int maxChunkZ = maxZ >> 4;
  for (int cx = minChunkX; cx <= maxChunkX; ++cx) {
    for (int cz = minChunkZ; cz <= maxChunkZ; ++cz) {
      world.forEachBlockEntityInChunk(
          cx, cz, [&](const Pos &p, const std::shared_ptr<BlockEntity> &be) {
            if (p.x < minX || p.x > maxX || p.y < minY || p.y > maxY ||
                p.z < minZ || p.z > maxZ) {
              return;
            }
            if (!world.getBlock(p).is(Blocks::STRUCTURE_BLOCK))
              return;
            const auto *corner = blockEntityCast<StructureBlockEntity>(be.get());
            if (!corner || corner->mode != StructureMode::Corner)
              return;
            if (corner->structureName != structureName)
              return;
            if (!found) {
              minCorner = maxCorner = p;
              found = true;
            } else {
              minCorner.x = std::min(minCorner.x, p.x);
              minCorner.y = std::min(minCorner.y, p.y);
              minCorner.z = std::min(minCorner.z, p.z);
              maxCorner.x = std::max(maxCorner.x, p.x);
              maxCorner.y = std::max(maxCorner.y, p.y);
              maxCorner.z = std::max(maxCorner.z, p.z);
            }
            ++count;
          });
    }
  }
  if (!found)
    return false;
  if (count == 1) {
    minCorner.x = std::min(minCorner.x, blockPos.x);
    minCorner.y = std::min(minCorner.y, blockPos.y);
    minCorner.z = std::min(minCorner.z, blockPos.z);
    maxCorner.x = std::max(maxCorner.x, blockPos.x);
    maxCorner.y = std::max(maxCorner.y, blockPos.y);
    maxCorner.z = std::max(maxCorner.z, blockPos.z);
  }
  const int deltaX = maxCorner.x - minCorner.x;
  const int deltaY = maxCorner.y - minCorner.y;
  const int deltaZ = maxCorner.z - minCorner.z;
  if (deltaX <= 1 || deltaY <= 1 || deltaZ <= 1)
    return false;
  structurePos = {minCorner.x - blockPos.x + 1, minCorner.y - blockPos.y + 1,
                  minCorner.z - blockPos.z + 1};
  structureSize = {deltaX - 1, deltaY - 1, deltaZ - 1};
  storageSetChanged(world, blockPos, BlockEntityType::StructureBlock);
  world.notifyBlockEntityUpdate(blockPos);
  return true;
}

namespace {

bool isValidStructureChar(unsigned char c) noexcept {
  return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' ||
         c == '_' || c == '-';
}

bool isValidStructureSegment(std::string_view seg) noexcept {
  if (seg.empty() || seg == "." || seg == "..")
    return false;
  for (unsigned char c : seg) {
    if (!isValidStructureChar(c))
      return false;
  }
  return true;
}

struct ParsedResourceId {
  std::string ns;
  std::string path;
};

std::optional<ParsedResourceId> parseStrictResourceId(std::string_view id) {
  if (id.empty() || id.find('\0') != std::string_view::npos ||
      id.find('\\') != std::string_view::npos) {
    return std::nullopt;
  }
  std::string_view ns = "minecraft";
  std::string_view path = id;
  const auto colon = id.find(':');
  if (colon != std::string_view::npos) {
    if (id.find(':', colon + 1) != std::string_view::npos)
      return std::nullopt;
    ns = id.substr(0, colon);
    path = id.substr(colon + 1);
  }
  if (ns.empty() || path.empty())
    return std::nullopt;
  for (unsigned char c : ns) {
    if (!isValidStructureChar(c))
      return std::nullopt;
  }
  if (path.front() == '/' || path.back() == '/')
    return std::nullopt;
  std::size_t pos = 0;
  while (pos <= path.size()) {
    const auto slash = path.find('/', pos);
    const std::string_view seg =
        slash == std::string_view::npos ? path.substr(pos)
                                        : path.substr(pos, slash - pos);
    if (!isValidStructureSegment(seg))
      return std::nullopt;
    if (slash == std::string_view::npos)
      break;
    pos = slash + 1;
  }
  return ParsedResourceId{std::string(ns), std::string(path)};
}

struct RichStructureBlock {
  Pos pos{};
  BlockState state;
  std::optional<nbt::Tag> nbt;
};

struct RichStructureEntity {
  Vec3 pos{};
  Pos blockPos{};
  nbt::Tag nbt;
};

struct RichStructureTemplate {
  Pos size{};
  std::string author;
  // 对齐 `StructureTemplate.palettes`：保留全部调色板变体。
  std::vector<std::vector<RichStructureBlock>> palettes;
  std::vector<RichStructureEntity> entities;
  std::size_t compatBlockCount = 0;
  BlockState compatFirstState;
  BlockState compatLastState;

  const std::vector<RichStructureBlock> &primaryBlocks() const noexcept {
    static const std::vector<RichStructureBlock> kEmpty;
    return palettes.empty() ? kEmpty : palettes.front();
  }
};

std::mutex gStructureIoMutex;
std::unordered_map<const World *, std::filesystem::path> gStructureRoots;
std::unordered_map<const World *, std::filesystem::path> gJigsawPoolRoots;
std::unordered_map<const World *,
                   std::unordered_map<std::string, RichStructureTemplate>>
    gRichStructures;

bool richMatchesCompat(const RichStructureTemplate &rich,
                       const SavedStructureTemplate &compat) noexcept {
  if (!(rich.size == compat.size) || rich.author != compat.author ||
      rich.compatBlockCount != compat.blocks.size()) {
    return false;
  }
  if (compat.blocks.empty())
    return true;
  return compat.blocks.front().state == rich.compatFirstState &&
         compat.blocks.back().state == rich.compatLastState;
}

bool isIgnoredStructureBlock(const BlockState &state,
                             const std::vector<BlockRef> &ignoreBlocks) {
  if (state.is(Blocks::STRUCTURE_VOID))
    return true;
  for (const BlockRef &ref : ignoreBlocks) {
    if (!ref.empty() && state.is(*ref))
      return true;
  }
  return false;
}

nbt::Tag makeIntList3(int x, int y, int z) {
  std::vector<nbt::Tag> vals;
  vals.reserve(3);
  vals.push_back(nbt::Tag::makeInt(x));
  vals.push_back(nbt::Tag::makeInt(y));
  vals.push_back(nbt::Tag::makeInt(z));
  return nbt::Tag::makeList(3, std::move(vals));
}

nbt::Tag makeDoubleList3(double x, double y, double z) {
  std::vector<nbt::Tag> vals;
  vals.reserve(3);
  vals.push_back(nbt::Tag::makeDouble(x));
  vals.push_back(nbt::Tag::makeDouble(y));
  vals.push_back(nbt::Tag::makeDouble(z));
  return nbt::Tag::makeList(6, std::move(vals));
}

nbt::RootTag encodeStructureTemplateNbt(
    const RichStructureTemplate &rich,
    const std::vector<BlockRef> &ignoreBlocks) {
  nbt::Tag root = nbt::Tag::makeCompound();
  std::vector<BlockState> paletteStates;
  std::unordered_map<BlockState::Id, int> paletteIndexById;
  const auto &primary = rich.primaryBlocks();
  std::vector<nbt::Tag> blockEntries;
  blockEntries.reserve(primary.size());

  for (const RichStructureBlock &b : primary) {
    if (isIgnoredStructureBlock(b.state, ignoreBlocks))
      continue;
    auto [it, inserted] =
        paletteIndexById.emplace(b.state.id(),
                                 static_cast<int>(paletteStates.size()));
    if (inserted)
      paletteStates.push_back(b.state);
    nbt::Tag entry = nbt::Tag::makeCompound();
    entry.put("pos", makeIntList3(b.pos.x, b.pos.y, b.pos.z));
    entry.put("state", nbt::Tag::makeInt(it->second));
    if (b.nbt && b.nbt->isCompound())
      entry.put("nbt", *b.nbt);
    blockEntries.push_back(std::move(entry));
  }

  std::vector<nbt::Tag> paletteEntries;
  paletteEntries.reserve(paletteStates.size());
  for (const BlockState &s : paletteStates)
    paletteEntries.push_back(codec::NbtCodec<BlockState>::encode(s));

  std::vector<nbt::Tag> entityEntries;
  entityEntries.reserve(rich.entities.size());
  for (const RichStructureEntity &e : rich.entities) {
    nbt::Tag entry = nbt::Tag::makeCompound();
    entry.put("pos", makeDoubleList3(e.pos.x, e.pos.y, e.pos.z));
    entry.put("blockPos",
              makeIntList3(e.blockPos.x, e.blockPos.y, e.blockPos.z));
    if (e.nbt.isCompound())
      entry.put("nbt", e.nbt);
    entityEntries.push_back(std::move(entry));
  }

  root.put("size", makeIntList3(rich.size.x, rich.size.y, rich.size.z));
  root.put("palette",
           nbt::Tag::makeList(paletteEntries.empty() ? 0 : 10,
                              std::move(paletteEntries)));
  root.put("blocks",
           nbt::Tag::makeList(blockEntries.empty() ? 0 : 10,
                              std::move(blockEntries)));
  root.put("entities",
           nbt::Tag::makeList(entityEntries.empty() ? 0 : 10,
                              std::move(entityEntries)));
  root.put("DataVersion", nbt::Tag::makeInt(kCurrentDataVersion));
  return nbt::RootTag{"", std::move(root)};
}

BlockState decodeStructurePaletteState(const nbt::Tag &entry) {
  auto decoded = codec::NbtCodec<BlockState>::decode(entry);
  if (decoded.hasValue())
    return decoded.value();
  // StructureTemplate / vanilla .nbt palette lookup allows any registered block
  // even before its `supported` flag is flipped in blocks_registry.inc.
  // Matches NbtUtils.readBlockState (NbtUtils.java:117-150): apply properties
  // one at a time, skipping unknown/non-string/invalid-enum properties while
  // preserving all valid properties.
  if (!entry.isCompound())
    return airState();
  const nbt::Tag *nameTag = nbt_util::getField(entry, "Name");
  if (!nameTag || !nameTag->isString() || nameTag->asStringView().empty())
    return airState();
  const Block *block = findBlockByName(nameTag->asStringView());
  if (!block)
    return airState();
  const StateDefinition &def = block->stateDefinition();
  std::uint32_t variant = block->defaultState().variant();
  if (const nbt::Tag *ptag = nbt_util::getField(entry, "Properties");
      ptag && ptag->isCompound()) {
    for (const auto &[key, value] : ptag->asCompound()) {
      if (!value.isString())
        continue;
      std::uint32_t nextVariant = variant;
      if (def.with(variant, key, value.asStringView(), nextVariant))
        variant = nextVariant;
    }
  }
  return BlockState::fromId(block->firstState() + variant);
}

std::optional<RichStructureTemplate>
decodeStructureTemplateNbt(const nbt::Tag &rootVal) {
  if (!rootVal.isCompound())
    return std::nullopt;
  RichStructureTemplate rich;
  if (const nbt::Tag *authorTag = rootVal.get("author");
      authorTag && authorTag->isString()) {
    rich.author = authorTag->asString();
  }
  const nbt::Tag *sizeTag = rootVal.get("size");
  if (!sizeTag || !sizeTag->isList() || sizeTag->asList().size() < 3)
    return std::nullopt;
  const auto &sz = sizeTag->asList();
  rich.size = {static_cast<int>(sz[0].asNumber()),
               static_cast<int>(sz[1].asNumber()),
               static_cast<int>(sz[2].asNumber())};

  std::vector<std::vector<BlockState>> rawPalettes;
  if (const nbt::Tag *palettesTag = rootVal.get("palettes");
      palettesTag && palettesTag->isList()) {
    rawPalettes.reserve(palettesTag->asList().size());
    for (const nbt::Tag &pListTag : palettesTag->asList()) {
      std::vector<BlockState> pal;
      if (pListTag.isList()) {
        pal.reserve(pListTag.asList().size());
        for (const nbt::Tag &entry : pListTag.asList())
          pal.push_back(decodeStructurePaletteState(entry));
      }
      rawPalettes.push_back(std::move(pal));
    }
  } else {
    std::vector<BlockState> pal;
    if (const nbt::Tag *paletteTag = rootVal.get("palette");
        paletteTag && paletteTag->isList()) {
      pal.reserve(paletteTag->asList().size());
      for (const nbt::Tag &entry : paletteTag->asList())
        pal.push_back(decodeStructurePaletteState(entry));
    }
    rawPalettes.push_back(std::move(pal));
  }

  const nbt::Tag *blocksTag = rootVal.get("blocks");
  rich.palettes.reserve(rawPalettes.size());
  for (const auto &palette : rawPalettes) {
    std::vector<RichStructureBlock> paletteBlocks;
    if (blocksTag && blocksTag->isList()) {
      paletteBlocks.reserve(blocksTag->asList().size());
      for (const nbt::Tag &bTag : blocksTag->asList()) {
        if (!bTag.isCompound())
          continue;
        const nbt::Tag *posTag = bTag.get("pos");
        const nbt::Tag *stateIdxTag = bTag.get("state");
        if (!posTag || !posTag->isList() || posTag->asList().size() < 3 ||
            !stateIdxTag || !stateIdxTag->isInteger()) {
          continue;
        }
        const auto idx = static_cast<std::size_t>(stateIdxTag->asNumber());
        if (idx >= palette.size())
          continue;
        const auto &p = posTag->asList();
        RichStructureBlock blk;
        blk.pos = {static_cast<int>(p[0].asNumber()),
                   static_cast<int>(p[1].asNumber()),
                   static_cast<int>(p[2].asNumber())};
        blk.state = palette[idx];
        if (const nbt::Tag *beTag = bTag.get("nbt");
            beTag && beTag->isCompound()) {
          blk.nbt = *beTag;
        }
        paletteBlocks.push_back(std::move(blk));
      }
    }
    rich.palettes.push_back(std::move(paletteBlocks));
  }

  if (const nbt::Tag *entitiesTag = rootVal.get("entities");
      entitiesTag && entitiesTag->isList()) {
    rich.entities.reserve(entitiesTag->asList().size());
    for (const nbt::Tag &eTag : entitiesTag->asList()) {
      if (!eTag.isCompound())
        continue;
      const nbt::Tag *posTag = eTag.get("pos");
      const nbt::Tag *nbtTag = eTag.get("nbt");
      if (!posTag || !posTag->isList() || posTag->asList().size() < 3 ||
          !nbtTag || !nbtTag->isCompound()) {
        continue;
      }
      const auto &ep = posTag->asList();
      RichStructureEntity ent;
      ent.pos = {ep[0].asReal(), ep[1].asReal(), ep[2].asReal()};
      if (const nbt::Tag *bpTag = eTag.get("blockPos");
          bpTag && bpTag->isList() && bpTag->asList().size() >= 3) {
        const auto &bp = bpTag->asList();
        ent.blockPos = {static_cast<int>(bp[0].asNumber()),
                        static_cast<int>(bp[1].asNumber()),
                        static_cast<int>(bp[2].asNumber())};
      } else {
        ent.blockPos = {static_cast<int>(std::floor(ent.pos.x)),
                        static_cast<int>(std::floor(ent.pos.y)),
                        static_cast<int>(std::floor(ent.pos.z))};
      }
      ent.nbt = *nbtTag;
      rich.entities.push_back(std::move(ent));
    }
  }
  return rich;
}

std::optional<RichStructureTemplate>
readStructureNbtFile(const std::filesystem::path &path) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec))
    return std::nullopt;
  std::ifstream in(path, std::ios::binary);
  if (!in)
    return std::nullopt;
  const std::vector<std::uint8_t> compressed(
      (std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  if (compressed.empty())
    return std::nullopt;
  try {
    const std::vector<std::uint8_t> plain = nbt::decompress(compressed, 31);
    const nbt::RootTag root = nbt::parseRoot(plain);
    return decodeStructureTemplateNbt(root.value);
  } catch (const std::exception &) {
    return std::nullopt;
  }
}

bool writeStructureNbtFile(const std::filesystem::path &path,
                           const RichStructureTemplate &rich,
                           const std::vector<BlockRef> &ignoreBlocks) {
  try {
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec)
      return false;
    const nbt::RootTag root = encodeStructureTemplateNbt(rich, ignoreBlocks);
    const std::vector<std::uint8_t> raw = nbt::writeRoot(root);
    const std::vector<std::uint8_t> gz = nbt::compress(raw, 31);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out)
      return false;
    out.write(reinterpret_cast<const char *>(gz.data()),
              static_cast<std::streamsize>(gz.size()));
    return out.good();
  } catch (const std::exception &) {
    return false;
  }
}

Vec3 structureTransformVec(Vec3 p, StructureMirror mirror,
                           StructureRotation rotation) noexcept {
  double x = p.x;
  const double y = p.y;
  double z = p.z;
  if (mirror == StructureMirror::LeftRight)
    z = 1.0 - z;
  else if (mirror == StructureMirror::FrontBack)
    x = 1.0 - x;
  switch (rotation) {
  case StructureRotation::Counterclockwise90:
    return {z, y, 1.0 - x};
  case StructureRotation::Clockwise90:
    return {1.0 - z, y, x};
  case StructureRotation::Clockwise180:
    return {1.0 - x, y, 1.0 - z};
  case StructureRotation::None:
    break;
  }
  return {x, y, z};
}

Pos structureRotateCenteredPos(Pos p, Pos size,
                               StructureRotation rotation) noexcept {
  switch (rotation) {
  case StructureRotation::Clockwise90:
    return {size.z - 1 - p.z, p.y, p.x};
  case StructureRotation::Clockwise180:
    return {size.x - 1 - p.x, p.y, size.z - 1 - p.z};
  case StructureRotation::Counterclockwise90:
    return {p.z, p.y, size.x - 1 - p.x};
  case StructureRotation::None:
    break;
  }
  return p;
}

Vec3 structureRotateCenteredVec(Vec3 p, Pos size,
                                StructureRotation rotation) noexcept {
  switch (rotation) {
  case StructureRotation::Clockwise90:
    return {static_cast<double>(size.z) - p.z, p.y, p.x};
  case StructureRotation::Clockwise180:
    return {static_cast<double>(size.x) - p.x, p.y,
            static_cast<double>(size.z) - p.z};
  case StructureRotation::Counterclockwise90:
    return {p.z, p.y, static_cast<double>(size.x) - p.x};
  case StructureRotation::None:
    break;
  }
  return p;
}

float wrapDegrees360(double deg) noexcept {
  double m = std::fmod(deg, 360.0);
  if (m >= 180.0)
    m -= 360.0;
  if (m < -180.0)
    m += 360.0;
  return static_cast<float>(m);
}

bool isRandomizableContainerBeType(BlockEntityType t) noexcept {
  return isRandomizableContainerBlockEntityType(t) ||
         t == BlockEntityType::DecoratedPot;
}

FluidState structureFluidStateOf(const BlockState &state) {
  FluidState fs = fluidStateOf(state);
  if (fs.isEmpty() && state.block().isWaterloggedHost() && waterloggedOf(state))
    fs = FluidState(Fluids::water(), 8, false);
  return fs;
}

bool structurePlaceLiquid(World &world, Pos pos, const BlockState &state,
                          const FluidState &fluid) {
  if (!state.block().isWaterloggedHost())
    return false;
  if (fluid.isEmpty() || !fluid.getType().isSame(Fluids::water()))
    return false;
  if (waterloggedOf(state))
    return false;
  const BlockState wet =
      state.with(PropertyKind::Waterlogged, std::uint8_t{1});
  world.setBlock(pos, wet, 3);
  world.scheduleFluidTick(pos, FluidRef(Fluids::water()),
                          Fluids::water().tickDelay());
  return true;
}

void placeBlockEntityFromStructureNbt(
    World &world, Pos dstPos, const BlockState &state,
    const nbt::Tag &savedBeNbt,
    worldgen::LegacyRandomSource *placementRandom = nullptr) {
  if (!state.block().hasBlockEntity())
    return;
  nbt::Tag patch = savedBeNbt;
  if (!patch.isCompound())
    return;
  const BlockEntityType beType = state.block().blockEntityType();
  if (!patch.contains("id")) {
    if (beType == BlockEntityType::Unknown)
      return;
    patch.put("id", nbt::Tag::makeString(blockEntityTypeDesc(beType).id));
  }
  // Matches StructureTemplate.placeInWorld (StructureTemplate.java:301-303):
  // assign a fresh random.nextLong() as LootTableSeed on each RandomizableContainer
  // before loading its NBT (when LootTable is present).
  if (placementRandom && isRandomizableContainerBeType(beType) &&
      patch.contains("LootTable")) {
    patch.put("LootTableSeed", nbt::Tag::makeLong(placementRandom->nextLong()));
  }
  patch.put("x", nbt::Tag::makeInt(dstPos.x));
  patch.put("y", nbt::Tag::makeInt(dstPos.y));
  patch.put("z", nbt::Tag::makeInt(dstPos.z));
  if (auto loaded = loadBlockEntityFromNbt(patch, state))
    world.setBlockEntity(std::move(loaded));
}

void spawnEntityFromStructureEntry(World &world, Pos origin, Pos size,
                                   const RichStructureEntity &entry,
                                   StructureMirror mirror,
                                   StructureRotation rotation,
                                   bool centeredRotation) {
  if (!entry.nbt.isCompound())
    return;
  nbt::Tag tag = entry.nbt;
  tag.erase("UUID");
  const Vec3 relPos = centeredRotation
                          ? structureRotateCenteredVec(entry.pos, size, rotation)
                          : structureTransformVec(entry.pos, mirror, rotation);
  const Vec3 worldPos{static_cast<double>(origin.x) + relPos.x,
                      static_cast<double>(origin.y) + relPos.y,
                      static_cast<double>(origin.z) + relPos.z};
  tag.put("Pos", makeDoubleList3(worldPos.x, worldPos.y, worldPos.z));
  if (nbt::Tag *rotTag = tag.get("Rotation");
      rotTag && rotTag->isList() && !rotTag->asList().empty()) {
    const double angle = wrapDegrees360(rotTag->asList()[0].asReal());
    double rotYaw = angle;
    if (rotation == StructureRotation::Clockwise90)
      rotYaw = angle + 90.0;
    else if (rotation == StructureRotation::Clockwise180)
      rotYaw = angle + 180.0;
    else if (rotation == StructureRotation::Counterclockwise90)
      rotYaw = angle + 270.0;
    double mirYaw = angle;
    if (mirror == StructureMirror::FrontBack)
      mirYaw = -angle;
    else if (mirror == StructureMirror::LeftRight)
      mirYaw = 180.0 - angle;
    rotTag->asList()[0] =
        nbt::Tag::makeFloat(wrapDegrees360(rotYaw + (mirYaw - angle)));
  }
  auto decoded = entity_codec::decodeEntityNbt(world, tag);
  if (decoded.entity)
    entity_codec::addEntityTreeToWorld(world, decoded.entity);
}

RichStructureTemplate convertWorldgenTemplate(
    const worldgen::StructureTemplate &wgTpl) {
  RichStructureTemplate out;
  out.size = wgTpl.size;
  out.palettes.reserve(wgTpl.palettes.size());
  for (const auto &wgPal : wgTpl.palettes) {
    std::vector<RichStructureBlock> blocks;
    blocks.reserve(wgPal.blocks.size());
    for (const auto &b : wgPal.blocks)
      blocks.push_back(RichStructureBlock{b.pos, b.state, b.nbt});
    out.palettes.push_back(std::move(blocks));
  }
  out.entities.reserve(wgTpl.entities.size());
  for (const auto &e : wgTpl.entities)
    out.entities.push_back(RichStructureEntity{{e.x, e.y, e.z}, e.blockPos, e.nbt});
  return out;
}

RichStructureTemplate
convertCompatTemplate(const SavedStructureTemplate &compat) {
  RichStructureTemplate out;
  out.size = compat.size;
  out.author = compat.author;
  std::vector<RichStructureBlock> blocks;
  blocks.reserve(compat.blocks.size());
  for (const SavedStructureBlock &b : compat.blocks)
    blocks.push_back(RichStructureBlock{b.pos, b.state, std::nullopt});
  out.palettes.push_back(std::move(blocks));
  return out;
}

std::int64_t createStructurePlacementSeed(std::int64_t seed) noexcept {
  if (seed != 0)
    return seed;
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

// 对应 `StructurePlaceSettings.getRandomPalette(palettes, pos)`：
// 存在显式随机源时取该源，否则用 `RandomSource.create(Mth.getSeed(pos))`。
const std::vector<RichStructureBlock> &
selectRichPalette(const RichStructureTemplate &rich, Pos origin,
                  worldgen::LegacyRandomSource *explicitRandom) {
  static const std::vector<RichStructureBlock> kEmpty;
  if (rich.palettes.empty())
    return kEmpty;
  if (rich.palettes.size() == 1)
    return rich.palettes.front();
  const int count = static_cast<int>(rich.palettes.size());
  if (explicitRandom != nullptr)
    return rich.palettes[static_cast<std::size_t>(explicitRandom->nextInt(count))];
  worldgen::LegacyRandomSource posRandom(
      worldgen::positionalSeedHash(origin.x, origin.y, origin.z));
  return rich.palettes[static_cast<std::size_t>(posRandom.nextInt(count))];
}

} // namespace

std::optional<std::filesystem::path>
resolveStructureNbtPath(const std::filesystem::path &worldDir,
                        std::string_view structureId) {
  if (worldDir.empty())
    return std::nullopt;
  const auto parsed = parseStrictResourceId(structureId);
  if (!parsed)
    return std::nullopt;
  const std::filesystem::path base =
      (worldDir / "generated" / parsed->ns / "structures").lexically_normal();
  const std::filesystem::path target =
      (base / (parsed->path + ".nbt")).lexically_normal();
  auto bi = base.begin();
  auto ti = target.begin();
  for (; bi != base.end() && ti != target.end(); ++bi, ++ti) {
    if (*bi != *ti)
      return std::nullopt;
  }
  if (bi != base.end() || ti == target.end())
    return std::nullopt;
  return target;
}

void setStructureStorageRoot(World &world,
                             std::optional<std::filesystem::path> root) {
  std::lock_guard<std::mutex> lock(gStructureIoMutex);
  if (root && !root->empty())
    gStructureRoots[&world] = *root;
  else
    gStructureRoots.erase(&world);
}

std::optional<std::filesystem::path> structureStorageRoot(const World &world) {
  std::lock_guard<std::mutex> lock(gStructureIoMutex);
  if (auto it = gStructureRoots.find(&world); it != gStructureRoots.end())
    return it->second;
  return std::nullopt;
}

void setJigsawTemplatePoolRoot(World &world,
                               std::optional<std::filesystem::path> root) {
  std::lock_guard<std::mutex> lock(gStructureIoMutex);
  if (root && !root->empty())
    gJigsawPoolRoots[&world] = *root;
  else
    gJigsawPoolRoots.erase(&world);
}

std::optional<std::filesystem::path>
jigsawTemplatePoolRoot(const World &world) {
  std::lock_guard<std::mutex> lock(gStructureIoMutex);
  if (auto it = gJigsawPoolRoots.find(&world); it != gJigsawPoolRoots.end())
    return it->second;
  return std::nullopt;
}

bool saveWorldStructureTemplate(World &world,
                                const StructureSaveOptions &opts) {
  if (opts.name.empty() || !parseStrictResourceId(opts.name))
    return false;
  RichStructureTemplate rich;
  rich.size = {(std::max)(0, opts.size.x), (std::max)(0, opts.size.y),
               (std::max)(0, opts.size.z)};
  rich.author = opts.author;

  SavedStructureTemplate compat;
  compat.size = rich.size;
  compat.author = opts.author;

  const std::size_t volume = static_cast<std::size_t>(rich.size.x) *
                             static_cast<std::size_t>(rich.size.y) *
                             static_cast<std::size_t>(rich.size.z);
  auto &richBlocks = rich.palettes.emplace_back();
  richBlocks.reserve(volume);
  compat.blocks.reserve(volume);

  for (int y = 0; y < rich.size.y; ++y) {
    for (int z = 0; z < rich.size.z; ++z) {
      for (int x = 0; x < rich.size.x; ++x) {
        const Pos wp{opts.origin.x + x, opts.origin.y + y, opts.origin.z + z};
        const BlockState state = world.getBlock(wp);
        bool explicitIgnored = false;
        for (const BlockRef &ref : opts.ignoreBlocks) {
          if (!ref.empty() && state.is(*ref)) {
            explicitIgnored = true;
            break;
          }
        }
        if (explicitIgnored)
          continue;
        std::optional<nbt::Tag> beTag;
        if (const auto be = world.getBlockEntity(wp)) {
          nbt::Tag raw = saveBlockEntityWithId(*be);
          if (raw.isCompound()) {
            raw.erase("x");
            raw.erase("y");
            raw.erase("z");
            beTag = std::move(raw);
          }
        }
        compat.blocks.push_back(SavedStructureBlock{Pos{x, y, z}, state});
        richBlocks.push_back(
            RichStructureBlock{Pos{x, y, z}, state, std::move(beTag)});
      }
    }
  }

  if (!opts.ignoreEntities && rich.size.x > 0 && rich.size.y > 0 &&
      rich.size.z > 0) {
    const Aabb bounds{
        static_cast<double>(opts.origin.x),
        static_cast<double>(opts.origin.y),
        static_cast<double>(opts.origin.z),
        static_cast<double>(opts.origin.x + rich.size.x),
        static_cast<double>(opts.origin.y + rich.size.y),
        static_cast<double>(opts.origin.z + rich.size.z),
    };
    std::set<int> seenIds;
    for (Entity *entity : world.entitiesIn(bounds)) {
      if (!entity || entity->isRemoved() || entity->isPlayer() ||
          !seenIds.insert(entity->id).second ||
          !entity->boundingBox().intersects(bounds)) {
        continue;
      }
      std::string err;
      nbt::Tag entityTag = entity_codec::encodeEntityNbt(*entity, err);
      if (!entityTag.isCompound())
        continue;
      const Vec3 relPos{
          entity->position.x - static_cast<double>(opts.origin.x),
          entity->position.y - static_cast<double>(opts.origin.y),
          entity->position.z - static_cast<double>(opts.origin.z)};
      const Pos relBlockPos{static_cast<int>(std::floor(relPos.x)),
                            static_cast<int>(std::floor(relPos.y)),
                            static_cast<int>(std::floor(relPos.z))};
      rich.entities.push_back(
          RichStructureEntity{relPos, relBlockPos, std::move(entityTag)});
    }
  }

  rich.compatBlockCount = compat.blocks.size();
  if (!compat.blocks.empty()) {
    rich.compatFirstState = compat.blocks.front().state;
    rich.compatLastState = compat.blocks.back().state;
  }

  world.savedStructureTemplates[opts.name] = std::move(compat);
  std::optional<std::filesystem::path> diskRoot;
  {
    std::lock_guard<std::mutex> lock(gStructureIoMutex);
    gRichStructures[&world][opts.name] = rich;
    if (auto it = gStructureRoots.find(&world); it != gStructureRoots.end())
      diskRoot = it->second;
  }

  if (opts.writeToDisk && diskRoot) {
    const auto nbtPath = resolveStructureNbtPath(*diskRoot, opts.name);
    if (!nbtPath || !writeStructureNbtFile(*nbtPath, rich, opts.ignoreBlocks))
      return false;
  }
  return true;
}

bool loadWorldStructureTemplate(World &world,
                                const StructureLoadOptions &opts) {
  if (opts.name.empty() || !parseStrictResourceId(opts.name))
    return false;

  std::optional<RichStructureTemplate> rich;
  const auto compatIt = world.savedStructureTemplates.find(opts.name);
  std::optional<std::filesystem::path> diskRoot;
  {
    std::lock_guard<std::mutex> lock(gStructureIoMutex);
    if (auto it = gStructureRoots.find(&world); it != gStructureRoots.end())
      diskRoot = it->second;
    if (compatIt != world.savedStructureTemplates.end()) {
      if (auto wit = gRichStructures.find(&world); wit != gRichStructures.end()) {
        if (auto rit = wit->second.find(opts.name);
            rit != wit->second.end() &&
            richMatchesCompat(rit->second, compatIt->second)) {
          rich = rit->second;
        }
      }
    }
  }

  if (!rich && diskRoot) {
    if (const auto nbtPath = resolveStructureNbtPath(*diskRoot, opts.name))
      rich = readStructureNbtFile(*nbtPath);
  }
  if (!rich && compatIt != world.savedStructureTemplates.end())
    rich = convertCompatTemplate(compatIt->second);
  if (!rich && world.spawnRegistries && world.spawnRegistries->templateCache()) {
    if (const auto *wg =
            world.spawnRegistries->templateCache()->getOrLoad(opts.name)) {
      rich = convertWorldgenTemplate(*wg);
    }
  }
  if (!rich)
    return false;

  if (opts.outAuthor)
    *opts.outAuthor = rich->author;
  if (opts.outSize)
    *opts.outSize = rich->size;
  if (!opts.placeBlocks)
    return true;

  if (rich->palettes.empty())
    return false;

  // 对齐 `StructureBlockEntity.placeStructure` + `StructurePlaceSettings.getRandomPalette`：
  // 仅当 `integrity < 1.0F` 时构造显式随机源 `createRandom(seed)` 并同时驱动调色板抽取与
  // `BlockRotProcessor`；否则使用 `Mth.getSeed(origin)` 选择调色板。
  // 同时独立构造放置随机源 `placementRandom`（StructureBlockEntity.java:431），
  // 用于为 RandomizableContainer 分配新的 LootTableSeed。
  std::optional<worldgen::LegacyRandomSource> settingsRandom;
  if (opts.integrity < 1.0F)
    settingsRandom.emplace(createStructurePlacementSeed(opts.seed));
  worldgen::LegacyRandomSource placementRandom(
      createStructurePlacementSeed(opts.seed));
  const auto &selectedBlocks = selectRichPalette(
      *rich, opts.origin, settingsRandom ? &*settingsRandom : nullptr);

  struct PlacedStructureBlock {
    Pos pos;
    bool hasNbt = false;
  };
  std::vector<PlacedStructureBlock> placed;
  placed.reserve(selectedBlocks.size());
  std::vector<Pos> toFill;
  std::set<Pos> lockedFluids;
  int minX = std::numeric_limits<int>::max();
  int minY = std::numeric_limits<int>::max();
  int minZ = std::numeric_limits<int>::max();
  int maxX = std::numeric_limits<int>::min();
  int maxY = std::numeric_limits<int>::min();
  int maxZ = std::numeric_limits<int>::min();

  for (const RichStructureBlock &saved : selectedBlocks) {
    if (saved.state.is(Blocks::STRUCTURE_VOID))
      continue;
    if (opts.integrity < 1.0F && settingsRandom->nextFloat() > opts.integrity)
      continue;
    const Pos transformed =
        opts.centeredRotation
            ? structureRotateCenteredPos(saved.pos, rich->size, opts.rotation)
            : structureTransformPos(saved.pos, opts.mirror, opts.rotation);
    const BlockState state = blockTransformApply(
        saved.state, static_cast<Mirror>(opts.mirror),
        static_cast<Rotation>(opts.rotation));
    const Pos dstPos{opts.origin.x + transformed.x,
                     opts.origin.y + transformed.y,
                     opts.origin.z + transformed.z};
    const std::optional<FluidState> previousFluidState =
        opts.applyWaterlogging
            ? std::optional<FluidState>(
                  structureFluidStateOf(world.getBlock(dstPos)))
            : std::nullopt;
    const bool hasNbt = saved.nbt && saved.nbt->isCompound();
    if (hasNbt) {
      // `StructureTemplate.placeInWorld`: 先以抑制掉落的 BARRIER(820) 清除原方块实体，
      // 防止原容器掉落物撒出，也保证同状态容器的 setBlock 能返回 true 并重新加载 NBT。
      world.setBlock(dstPos, Blocks::BARRIER.defaultState(), 820);
    }
    if (world.setBlock(dstPos, state, opts.setBlockFlags)) {
      minX = std::min(minX, dstPos.x);
      minY = std::min(minY, dstPos.y);
      minZ = std::min(minZ, dstPos.z);
      maxX = std::max(maxX, dstPos.x);
      maxY = std::max(maxY, dstPos.y);
      maxZ = std::max(maxZ, dstPos.z);
      placed.push_back(PlacedStructureBlock{dstPos, hasNbt});
      if (hasNbt) {
        placeBlockEntityFromStructureNbt(world, dstPos, state, *saved.nbt,
                                         &placementRandom);
      }
      if (previousFluidState.has_value()) {
        // Matches StructureTemplate.java:309-318 (APPLY_WATERLOGGING).
        if (structureFluidStateOf(state).isSource()) {
          lockedFluids.insert(dstPos);
        } else if (state.block().isWaterloggedHost()) {
          if (previousFluidState->isSource()) {
            structurePlaceLiquid(world, dstPos, state, *previousFluidState);
          } else {
            toFill.push_back(dstPos);
          }
        }
      }
    }
  }

  // Matches StructureTemplate.java:323-352: deferred source-neighbor pass for
  // waterloggable blocks placed where destination fluid was not a source.
  if (opts.applyWaterlogging && !toFill.empty()) {
    static constexpr std::array<Direction, 5> kFluidDirs{
        Direction::Up, Direction::North, Direction::East, Direction::South,
        Direction::West};
    bool filled = true;
    while (filled && !toFill.empty()) {
      filled = false;
      for (auto it = toFill.begin(); it != toFill.end();) {
        const Pos pos = *it;
        FluidState toPlace = structureFluidStateOf(world.getBlock(pos));
        for (std::size_t i = 0; i < kFluidDirs.size() && !toPlace.isSource();
             ++i) {
          const Pos neighborPos = pos.relative(kFluidDirs[i]);
          const FluidState neighbor =
              structureFluidStateOf(world.getBlock(neighborPos));
          if (neighbor.isSource() && !lockedFluids.contains(neighborPos))
            toPlace = neighbor;
        }
        if (toPlace.isSource()) {
          const BlockState cur = world.getBlock(pos);
          if (cur.block().isWaterloggedHost()) {
            structurePlaceLiquid(world, pos, cur, toPlace);
            filled = true;
            it = toFill.erase(it);
            continue;
          }
        }
        ++it;
      }
    }
  }

  const bool knownShape = opts.knownShape || ((opts.setBlockFlags & 16) != 0);
  if (minX <= maxX) {
    if (!knownShape) {
      // `StructureTemplate.updateShapeAtEdge`：沿已放置体素的边界面对双侧执行 updateShape。
      const int sx = maxX - minX + 1;
      const int sy = maxY - minY + 1;
      const int sz = maxZ - minZ + 1;
      const std::size_t total = static_cast<std::size_t>(sx) *
                                static_cast<std::size_t>(sy) *
                                static_cast<std::size_t>(sz);
      std::vector<std::uint8_t> filled(total, 0);
      auto cellIndex = [&](int x, int y, int z) -> std::size_t {
        return (static_cast<std::size_t>(y) * static_cast<std::size_t>(sz) +
                static_cast<std::size_t>(z)) *
                   static_cast<std::size_t>(sx) +
               static_cast<std::size_t>(x);
      };
      auto isFilled = [&](int x, int y, int z) -> bool {
        if (x < 0 || x >= sx || y < 0 || y >= sy || z < 0 || z >= sz)
          return false;
        return filled[cellIndex(x, y, z)] != 0;
      };
      for (const PlacedStructureBlock &entry : placed) {
        filled[cellIndex(entry.pos.x - minX, entry.pos.y - minY,
                         entry.pos.z - minZ)] = 1;
      }
      constexpr std::array<Direction, 6> kDirs{
          Direction::Down,  Direction::Up,   Direction::North,
          Direction::South, Direction::West, Direction::East};
      const auto updateEdgeShape = [&](Pos p, const BlockState &st,
                                       Direction dir, Pos np,
                                       const BlockState &nb) -> BlockState {
        if (st.isAir())
          return st;
        if (st.block().isWaterloggedHost() && st.getView("waterlogged") == "true")
          world.scheduleFluidTick(p, FluidRef(Fluids::water()),
                                  Fluids::water().tickDelay());
        return st.block().updateShape(world, p, st, dir, np, nb);
      };
      const int edgeFlags = opts.setBlockFlags & ~1;
      for (int y = 0; y < sy; ++y) {
        for (int z = 0; z < sz; ++z) {
          for (int x = 0; x < sx; ++x) {
            if (!isFilled(x, y, z))
              continue;
            const Pos pos{minX + x, minY + y, minZ + z};
            for (Direction dir : kDirs) {
              const Pos nPos = pos.relative(dir);
              if (isFilled(nPos.x - minX, nPos.y - minY, nPos.z - minZ))
                continue;
              const BlockState curState = world.getBlock(pos);
              const BlockState neighborState = world.getBlock(nPos);
              const BlockState newState =
                  updateEdgeShape(pos, curState, dir, nPos, neighborState);
              if (!(curState == newState))
                world.setBlock(pos, newState, edgeFlags);
              const BlockState newNeighborState = updateEdgeShape(
                  nPos, neighborState, opposite(dir), pos, newState);
              if (!(neighborState == newNeighborState))
                world.setBlock(nPos, newNeighborState, edgeFlags);
            }
          }
        }
      }
    }

    for (const PlacedStructureBlock &entry : placed) {
      const Pos blockPos = entry.pos;
      if (!knownShape) {
        const BlockState curState = world.getBlock(blockPos);
        const BlockState newState =
            world.updateFromNeighbourShapes(blockPos, curState);
        if (!(curState == newState))
          world.setBlock(blockPos, newState, (opts.setBlockFlags & ~1) | 16);
        world.updateNeighborsAt(blockPos, BlockRef(newState.block()));
      }
      if (entry.hasNbt) {
        if (auto be = world.getBlockEntity(blockPos))
          storageSetChanged(world, blockPos, be->type);
      }
    }
  }

  if (!opts.ignoreEntities) {
    for (const RichStructureEntity &entityInfo : rich->entities) {
      spawnEntityFromStructureEntry(world, opts.origin, rich->size, entityInfo,
                                    opts.mirror, opts.rotation,
                                    opts.centeredRotation);
    }
  }
  return true;
}

bool StructureBlockEntity::saveStructure(World &world, Pos blockPos,
                                         bool saveToDisk) {
  if (structureName.empty())
    return false;
  StructureSaveOptions opts;
  opts.name = structureName;
  opts.author = author;
  opts.origin = {blockPos.x + structurePos.x, blockPos.y + structurePos.y,
                 blockPos.z + structurePos.z};
  opts.size = structureSize;
  opts.ignoreEntities = ignoreEntities;
  opts.writeToDisk = saveToDisk;
#ifdef TUFF_CARPET
  if (carpet::structureBlockIgnored != "minecraft:structure_void")
    opts.ignoreBlocks.emplace_back(carpet::structureBlockIgnored);
#endif
  if (!saveWorldStructureTemplate(world, opts))
    return false;
  storageSetChanged(world, blockPos, BlockEntityType::StructureBlock);
  return true;
}

bool StructureBlockEntity::loadStructure(World &world, Pos blockPos,
                                         bool placeBlocks) {
  if (structureName.empty())
    return false;
  StructureLoadOptions opts;
  opts.name = structureName;
  opts.origin = {blockPos.x + structurePos.x, blockPos.y + structurePos.y,
                 blockPos.z + structurePos.z};
  opts.mirror = mirror;
  opts.rotation = rotation;
  opts.centeredRotation = false;
  opts.ignoreEntities = ignoreEntities;
  opts.placeBlocks = placeBlocks;
  opts.knownShape = strict;
  opts.integrity = integrity;
  opts.seed = seed;
  opts.setBlockFlags = 2 | (strict ? 816 : 0);
  opts.outAuthor = &author;
  opts.outSize = &structureSize;
  if (!loadWorldStructureTemplate(world, opts))
    return false;
  storageSetChanged(world, blockPos, BlockEntityType::StructureBlock);
  if (placeBlocks)
    world.notifyBlockEntityUpdate(blockPos);
  return true;
}

bool StructureBlockEntity::placeStructureIfSameSize(World &world,
                                                    Pos blockPos) {
  if (mode != StructureMode::Load || structureName.empty())
    return false;
  StructureLoadOptions probeOpts;
  probeOpts.name = structureName;
  probeOpts.placeBlocks = false;
  std::string probedAuthor;
  Pos probedSize{};
  probeOpts.outAuthor = &probedAuthor;
  probeOpts.outSize = &probedSize;
  if (!loadWorldStructureTemplate(world, probeOpts))
    return false;
  if (probedSize == structureSize)
    return loadStructure(world, blockPos, true);
  author = std::move(probedAuthor);
  structureSize = probedSize;
  storageSetChanged(world, blockPos, BlockEntityType::StructureBlock);
  return false;
}

void StructureBlockEntity::unloadStructure(World &world) {
  if (structureName.empty())
    return;
  std::vector<std::string> keys;
  keys.push_back(structureName);
  if (const auto parsed = parseStrictResourceId(structureName)) {
    const std::string full = parsed->ns + ":" + parsed->path;
    if (full != structureName)
      keys.push_back(full);
    if (parsed->ns == "minecraft" && parsed->path != structureName)
      keys.push_back(parsed->path);
  }
  for (const std::string &key : keys)
    world.savedStructureTemplates.erase(key);
  std::lock_guard<std::mutex> lock(gStructureIoMutex);
  if (auto wit = gRichStructures.find(&world); wit != gRichStructures.end()) {
    for (const std::string &key : keys)
      wit->second.erase(key);
  }
}

std::shared_ptr<StructureBlockEntity> structureBlockEntityAt(const World &world,
                                                             Pos pos) {
  return world.getBlockEntity<StructureBlockEntity>(pos);
}

// ===========================================================================
// JigsawBlockEntity（JigsawBlockEntity.java + JigsawBlock.java）
// ===========================================================================
namespace {

Direction jigsawFrontFromOrientation(std::string_view orientation) noexcept {
  const auto sep = orientation.find('_');
  const std::string_view front =
      sep == std::string_view::npos ? orientation : orientation.substr(0, sep);
  if (front == "down")
    return Direction::Down;
  if (front == "up")
    return Direction::Up;
  if (front == "north")
    return Direction::North;
  if (front == "south")
    return Direction::South;
  if (front == "west")
    return Direction::West;
  if (front == "east")
    return Direction::East;
  return Direction::North;
}

std::string_view trimStateToken(std::string_view text) noexcept {
  while (!text.empty() && (text.front() == ' ' || text.front() == '\t'))
    text.remove_prefix(1);
  while (!text.empty() && (text.back() == ' ' || text.back() == '\t'))
    text.remove_suffix(1);
  return text;
}

} // namespace

std::string_view jigsawJointTypeName(JigsawJointType type) noexcept {
  switch (type) {
  case JigsawJointType::Aligned:
    return "aligned";
  case JigsawJointType::Rollable:
    break;
  }
  return "rollable";
}

JigsawJointType jigsawJointTypeFromName(std::string_view name,
                                        JigsawJointType fallback) noexcept {
  if (name == "aligned")
    return JigsawJointType::Aligned;
  if (name == "rollable")
    return JigsawJointType::Rollable;
  return fallback;
}

BlockState blockStateFromString(std::string_view text) {
  text = trimStateToken(text);
  if (text.empty())
    return airState();
  const auto open = text.find('[');
  std::string_view name = text;
  std::string_view body;
  if (open != std::string_view::npos) {
    name = trimStateToken(text.substr(0, open));
    const auto close = text.rfind(']');
    const std::size_t end =
        (close != std::string_view::npos && close > open) ? close : text.size();
    body = text.substr(open + 1, end - (open + 1));
  }
  const Block *block = findBlockByName(name);
  if (block == nullptr)
    return airState();
  BlockState state = block->defaultState();
  if (!state.isSchemaState())
    return state;
  const StateDefinition &def = block->stateDefinition();
  while (!body.empty()) {
    const auto comma = body.find(',');
    const std::string_view entry = body.substr(0, comma);
    const auto eq = entry.find('=');
    if (eq != std::string_view::npos) {
      const std::string_view key = trimStateToken(entry.substr(0, eq));
      const std::string_view value = trimStateToken(entry.substr(eq + 1));
      std::uint32_t nextVariant = 0;
      if (def.with(state.variant(), key, value, nextVariant))
        state = BlockState::fromId(block->firstState() + nextVariant);
    }
    if (comma == std::string_view::npos)
      break;
    body.remove_prefix(comma + 1);
  }
  return state;
}

Direction JigsawBlockEntity::frontFacing(const BlockState &state) noexcept {
  return jigsawFrontFromOrientation(state.getView("orientation", "north_up"));
}

JigsawJointType
JigsawBlockEntity::defaultJointType(const BlockState &state) noexcept {
  const Direction front = frontFacing(state);
  return (front == Direction::Up || front == Direction::Down)
             ? JigsawJointType::Rollable
             : JigsawJointType::Aligned;
}

namespace {

void jigsawOrientationOf(const BlockState &state, Direction &front,
                         Direction &top) noexcept {
  const std::string_view ori = state.getView("orientation", "north_up");
  const auto sep = ori.find('_');
  if (sep == std::string_view::npos) {
    front = jigsawFrontFromOrientation(ori);
    top = Direction::Up;
    return;
  }
  front = jigsawFrontFromOrientation(ori.substr(0, sep));
  top = jigsawFrontFromOrientation(ori.substr(sep + 1));
}

bool jigsawJointMatches(const BlockState &srcState, JigsawJointType srcJoint,
                        std::string_view srcTarget, const BlockState &tgtState,
                        std::string_view tgtName) noexcept {
  Direction sf = Direction::North, st = Direction::Up;
  Direction tf = Direction::North, tt = Direction::Up;
  jigsawOrientationOf(srcState, sf, st);
  jigsawOrientationOf(tgtState, tf, tt);
  const bool rollable = srcJoint == JigsawJointType::Rollable;
  return sf == opposite(tf) && (rollable || st == tt) && srcTarget == tgtName;
}

std::optional<worldgen::StructureTemplatePool>
resolveWorldTemplatePool(const World &world, std::string_view poolId) {
  const auto parsed = parseStrictResourceId(poolId);
  if (!parsed)
    return std::nullopt;

  if (auto root = jigsawTemplatePoolRoot(world)) {
    const std::filesystem::path candidates[] = {
        *root / "data" / parsed->ns / "worldgen" / "template_pool" /
            (parsed->path + ".json"),
        *root / parsed->ns / "worldgen" / "template_pool" /
            (parsed->path + ".json"),
        *root / "worldgen" / "template_pool" / (parsed->path + ".json"),
        *root / (parsed->path + ".json"),
    };
    for (const auto &p : candidates) {
      std::error_code ec;
      if (!std::filesystem::is_regular_file(p, ec))
        continue;
      std::ifstream in(p);
      if (!in)
        continue;
      std::string jsonStr((std::istreambuf_iterator<char>(in)),
                          std::istreambuf_iterator<char>());
      const JsonDoc doc = JsonDoc::parse(jsonStr);
      if (!doc)
        continue;
      return worldgen::parseTemplatePoolJson(doc.root(), poolId);
    }
  }

  if (world.spawnRegistries) {
    if (const auto *found = world.spawnRegistries->findTemplatePool(poolId))
      return *found;
  }
  return std::nullopt;
}

std::optional<RichStructureTemplate>
resolvePoolElementTemplate(const World &world, std::string_view loc) {
  const auto parsed = parseStrictResourceId(loc);
  if (!parsed)
    return std::nullopt;

  if (auto root = jigsawTemplatePoolRoot(world)) {
    const std::filesystem::path candidates[] = {
        *root / "data" / parsed->ns / "structure" / (parsed->path + ".nbt"),
        *root / "data" / parsed->ns / "structures" / (parsed->path + ".nbt"),
        *root / parsed->ns / "structure" / (parsed->path + ".nbt"),
        *root / parsed->ns / "structures" / (parsed->path + ".nbt"),
        *root / "structure" / (parsed->path + ".nbt"),
        *root / "structures" / (parsed->path + ".nbt"),
        *root / (parsed->path + ".nbt"),
    };
    for (const auto &p : candidates) {
      if (auto loaded = readStructureNbtFile(p))
        return loaded;
    }
  }

  if (auto diskRoot = structureStorageRoot(world)) {
    if (auto p = resolveStructureNbtPath(*diskRoot, loc)) {
      if (auto loaded = readStructureNbtFile(*p))
        return loaded;
    }
  }

  if (world.spawnRegistries && world.spawnRegistries->templateCache()) {
    if (const auto *wg = world.spawnRegistries->templateCache()->getOrLoad(loc))
      return convertWorldgenTemplate(*wg);
  }

  const auto compatIt = world.savedStructureTemplates.find(std::string(loc));
  if (compatIt != world.savedStructureTemplates.end()) {
    std::lock_guard<std::mutex> lock(gStructureIoMutex);
    if (auto wit = gRichStructures.find(&world); wit != gRichStructures.end()) {
      if (auto rit = wit->second.find(std::string(loc));
          rit != wit->second.end() &&
          richMatchesCompat(rit->second, compatIt->second)) {
        return rit->second;
      }
    }
    return convertCompatTemplate(compatIt->second);
  }
  return std::nullopt;
}

// Matches BlockStateParser.parseForBlock(blocks, text, true) used by
// JigsawReplacementProcessor (JigsawReplacementProcessor.java:49-56):
// rejects unknown block IDs, malformed bracket syntax, unknown property keys,
// or invalid property values by returning std::nullopt.
std::optional<BlockState> parseStrictJigsawFinalState(std::string_view text) {
  text = trimStateToken(text);
  if (text.empty())
    return std::nullopt;
  const auto open = text.find('[');
  std::string_view name = text;
  std::string_view body;
  bool hasBrackets = false;
  if (open != std::string_view::npos) {
    hasBrackets = true;
    name = trimStateToken(text.substr(0, open));
    const auto close = text.find(']', open + 1);
    if (close == std::string_view::npos)
      return std::nullopt;
    if (!trimStateToken(text.substr(close + 1)).empty())
      return std::nullopt;
    body = trimStateToken(text.substr(open + 1, close - (open + 1)));
  } else if (text.find(']') != std::string_view::npos) {
    return std::nullopt;
  }
  const Block *block = findBlockByName(name);
  if (block == nullptr)
    return std::nullopt;
  BlockState state = block->defaultState();
  if (!hasBrackets || body.empty())
    return state;
  if (!state.isSchemaState())
    return std::nullopt;
  const StateDefinition &def = block->stateDefinition();
  while (!body.empty()) {
    const auto comma = body.find(',');
    const std::string_view entry = trimStateToken(body.substr(0, comma));
    const auto eq = entry.find('=');
    if (eq == std::string_view::npos)
      return std::nullopt;
    const std::string_view key = trimStateToken(entry.substr(0, eq));
    const std::string_view value = trimStateToken(entry.substr(eq + 1));
    if (key.empty() || value.empty())
      return std::nullopt;
    std::uint32_t nextVariant = 0;
    if (!def.with(state.variant(), key, value, nextVariant))
      return std::nullopt;
    state = BlockState::fromId(block->firstState() + nextVariant);
    if (comma == std::string_view::npos)
      break;
    body = trimStateToken(body.substr(comma + 1));
    if (body.empty())
      return std::nullopt;
  }
  return state;
}

StructureRotation toStructRotation(Rotation r) noexcept;

void placeJigsawTemplateInWorld(World &world, Pos origin, Rotation rotation,
                                const RichStructureTemplate &tpl,
                                bool keepJigsaws,
                                worldgen::LegacyRandomSource &placementRandom) {
  const StructureRotation srot = toStructRotation(rotation);
  const auto &paletteBlocks = selectRichPalette(tpl, origin, nullptr);
  for (const RichStructureBlock &pb : paletteBlocks) {
    if (pb.state.is(Blocks::STRUCTURE_VOID))
      continue;
    const Pos pLocal =
        structureTransformPos(pb.pos, StructureMirror::None, srot);
    const Pos dstPos{origin.x + pLocal.x, origin.y + pLocal.y,
                     origin.z + pLocal.z};
    BlockState pState = pb.state;
    const nbt::Tag *beNbt =
        (pb.nbt && pb.nbt->isCompound()) ? &*pb.nbt : nullptr;

    // Matches StructureTemplate.processBlockInfos -> JigsawReplacementProcessor.processBlock
    // (JigsawReplacementProcessor.java:38-57, StructureTemplate.java:278-285):
    // process before rotating/writing blocks; retain missing-NBT jigsaw as-is;
    // skip destination block completely if final_state fails to parse or is
    // minecraft:structure_void.
    if (!keepJigsaws && pState.is(Blocks::JIGSAW)) {
      if (beNbt != nullptr) {
        const std::string pFinal(
            nbt_util::getString(*beNbt, "final_state")
                .value_or(JigsawBlockEntity::kDefaultFinalState));
        const auto parsed = parseStrictJigsawFinalState(pFinal);
        if (!parsed.has_value() || parsed->is(Blocks::STRUCTURE_VOID))
          continue;
        pState = *parsed;
        beNbt = nullptr;
      }
    }
    pState = blockTransformApply(pState, Mirror::None, rotation);

    // Matches StructureTemplate.placeInWorld (StructureTemplate.java:286-306):
    // barrier-first placement with skip-side-effects flag 820 before NBT blocks
    // so replacing an existing container does not spill its old inventory.
    if (beNbt != nullptr) {
      world.setBlock(dstPos, Blocks::BARRIER.defaultState(), 820);
    }
    if (world.setBlock(dstPos, pState, 2) && beNbt != nullptr) {
      placeBlockEntityFromStructureNbt(world, dstPos, pState, *beNbt,
                                       &placementRandom);
    }
  }
  for (const RichStructureEntity &pe : tpl.entities) {
    spawnEntityFromStructureEntry(world, origin, tpl.size, pe,
                                  StructureMirror::None, srot, false);
  }
}

void collectElementLocations(const worldgen::StructurePoolElement &el,
                             std::vector<std::string> &out) {
  switch (el.kind) {
  case worldgen::StructurePoolElement::Kind::Single:
  case worldgen::StructurePoolElement::Kind::LegacySingle:
    if (!el.location.empty())
      out.push_back(el.location);
    break;
  case worldgen::StructurePoolElement::Kind::List:
    for (const auto &child : el.children)
      collectElementLocations(child, out);
    break;
  case worldgen::StructurePoolElement::Kind::Empty:
  case worldgen::StructurePoolElement::Kind::Feature:
    break;
  }
}

bool resolveElementTemplates(const World &world,
                             const worldgen::StructurePoolElement &el,
                             std::vector<RichStructureTemplate> &out) {
  std::vector<std::string> locs;
  collectElementLocations(el, locs);
  if (locs.empty())
    return false;
  out.clear();
  out.reserve(locs.size());
  for (const std::string &loc : locs) {
    auto tpl = resolvePoolElementTemplate(world, loc);
    if (!tpl || tpl->palettes.empty())
      return false;
    out.push_back(std::move(*tpl));
  }
  return !out.empty();
}

StructureRotation toStructRotation(Rotation r) noexcept {
  switch (r) {
  case Rotation::Clockwise90:
    return StructureRotation::Clockwise90;
  case Rotation::Clockwise180:
    return StructureRotation::Clockwise180;
  case Rotation::Counterclockwise90:
    return StructureRotation::Counterclockwise90;
  case Rotation::None:
    break;
  }
  return StructureRotation::None;
}

struct PieceBounds {
  int minX = 0, minY = 0, minZ = 0;
  int maxX = 0, maxY = 0, maxZ = 0;
  bool intersects(const PieceBounds &o) const noexcept {
    return maxX >= o.minX && minX <= o.maxX && maxY >= o.minY &&
           minY <= o.maxY && maxZ >= o.minZ && minZ <= o.maxZ;
  }
};

PieceBounds computeRotatedPieceBounds(Pos anchor, Pos size, Rotation rot) {
  const int sx = (std::max)(1, size.x) - 1;
  const int sy = (std::max)(1, size.y) - 1;
  const int sz = (std::max)(1, size.z) - 1;
  const StructureRotation srot = toStructRotation(rot);
  const Pos c0 = structureTransformPos({0, 0, 0}, StructureMirror::None, srot);
  const Pos c1 =
      structureTransformPos({sx, sy, sz}, StructureMirror::None, srot);
  return {
      anchor.x + (std::min)(c0.x, c1.x), anchor.y + (std::min)(c0.y, c1.y),
      anchor.z + (std::min)(c0.z, c1.z), anchor.x + (std::max)(c0.x, c1.x),
      anchor.y + (std::max)(c0.y, c1.y), anchor.z + (std::max)(c0.z, c1.z)};
}

PieceBounds computeCombinedPieceBounds(
    Pos anchor, const std::vector<RichStructureTemplate> &templates,
    Rotation rot) {
  PieceBounds combined =
      computeRotatedPieceBounds(anchor, templates.front().size, rot);
  for (std::size_t i = 1; i < templates.size(); ++i) {
    const PieceBounds childBox =
        computeRotatedPieceBounds(anchor, templates[i].size, rot);
    combined.minX = (std::min)(combined.minX, childBox.minX);
    combined.minY = (std::min)(combined.minY, childBox.minY);
    combined.minZ = (std::min)(combined.minZ, childBox.minZ);
    combined.maxX = (std::max)(combined.maxX, childBox.maxX);
    combined.maxY = (std::max)(combined.maxY, childBox.maxY);
    combined.maxZ = (std::max)(combined.maxZ, childBox.maxZ);
  }
  return combined;
}

} // namespace

bool JigsawBlockEntity::generate(World &world, Pos pos, int levels,
                                 bool keepJigsaws) {
  if (levels < 0 || pool.empty() || pool == kEmptyId)
    return false;

  const BlockState liveState = world.getBlock(pos);
  const BlockState &opState =
      liveState.is(Blocks::JIGSAW) ? liveState : cachedState;
  const Pos startPosition = pos.relative(frontFacing(opState));
  worldgen::LegacyRandomSource placementRandom(
      createStructurePlacementSeed(0));

  if (auto startPool = resolveWorldTemplatePool(world, pool)) {
    // 对齐 `JigsawBlockEntity.generate` -> `JigsawPlacement.generateJigsaw` ->
    // `JigsawPlacement.addPieces` + `ListPoolElement` (ListPoolElement.java:53-92):
    // 1. 允许 `levels == 0`（仍放置根拼图件）；
    // 2. 保持 ListPoolElement 为单个池条目（单一权重），仅从首个子模板读连接器、
    //    合并所有子模板包围盒，并在同一锚点放置所有子模板；
    // 3. `keepJigsaws == false` 在写入方块前执行 JigsawReplacementProcessor，
    //    绝不替换操作者方块自身。
    struct GeneratedPiece {
      Pos origin{};
      Rotation rotation = Rotation::None;
      std::vector<RichStructureTemplate> templates;
      PieceBounds box{};
      std::vector<PieceBounds> insideChildrenBoxes;
    };
    struct PendingPiece {
      std::size_t pieceIdx = 0;
      int depth = 0;
      int placementPriority = 0;
    };

    auto shuffledJigsawsOf = [&](const RichStructureTemplate &tpl, Pos origin) {
      std::vector<RichStructureBlock> jigsaws;
      for (const RichStructureBlock &blk :
           selectRichPalette(tpl, origin, nullptr)) {
        if (blk.state.is(Blocks::JIGSAW) && blk.nbt && blk.nbt->isCompound())
          jigsaws.push_back(blk);
      }
      for (std::size_t i = jigsaws.size(); i > 1; --i) {
        const std::size_t j = static_cast<std::size_t>(
            world.random.nextInt(static_cast<int>(i)));
        std::swap(jigsaws[i - 1], jigsaws[j]);
      }
      std::stable_sort(
          jigsaws.begin(), jigsaws.end(),
          [](const RichStructureBlock &a, const RichStructureBlock &b) {
            const int pa = static_cast<int>(
                nbt_util::getInt(*a.nbt, "selection_priority").value_or(0));
            const int pb = static_cast<int>(
                nbt_util::getInt(*b.nbt, "selection_priority").value_or(0));
            return pa > pb;
          });
      return jigsaws;
    };

    // 1. 随机选择中心旋转与起始池元素（`Rotation.getRandom` + `centerPool.getRandomTemplate`）。
    constexpr std::array<Rotation, 4> kAllRotations = {
        Rotation::None, Rotation::Clockwise90, Rotation::Clockwise180,
        Rotation::Counterclockwise90};
    const Rotation centerRotation =
        kAllRotations[static_cast<std::size_t>(world.random.nextInt(4))];

    int startTotalWeight = 0;
    for (const auto &we : startPool->elements)
      startTotalWeight += (std::max)(1, we.weight);
    if (startTotalWeight <= 0)
      return false;
    int startPick = world.random.nextInt(startTotalWeight);
    const worldgen::StructurePoolElement *centerElement = nullptr;
    for (const auto &we : startPool->elements) {
      startPick -= (std::max)(1, we.weight);
      if (startPick < 0) {
        centerElement = &we.element;
        break;
      }
    }
    if (!centerElement ||
        centerElement->kind == worldgen::StructurePoolElement::Kind::Empty) {
      return false;
    }
    std::vector<RichStructureTemplate> centerTemplates;
    if (!resolveElementTemplates(world, *centerElement, centerTemplates))
      return false;

    // 2. `getRandomNamedJigsaw`：仅按名称 `target` 在起始件首模板内寻找锚点拼图方块。
    const auto centerJigsaws =
        shuffledJigsawsOf(centerTemplates.front(), startPosition);
    const RichStructureBlock *anchorBlk = nullptr;
    for (const RichStructureBlock &blk : centerJigsaws) {
      const std::string_view jName =
          nbt_util::getString(*blk.nbt, "name").value_or(kEmptyId);
      if (jName == target) {
        anchorBlk = &blk;
        break;
      }
    }
    if (!anchorBlk)
      return false;

    const StructureRotation centerSRot = toStructRotation(centerRotation);
    const Pos localAnchor = structureTransformPos(
        anchorBlk->pos, StructureMirror::None, centerSRot);
    const Pos adjustedPos{startPosition.x - localAnchor.x,
                          startPosition.y - localAnchor.y,
                          startPosition.z - localAnchor.z};
    const PieceBounds centerBox = computeCombinedPieceBounds(
        adjustedPos, centerTemplates, centerRotation);

    std::vector<GeneratedPiece> pieces;
    pieces.push_back(GeneratedPiece{adjustedPos, centerRotation,
                                    std::move(centerTemplates), centerBox, {}});

    // 3. `maxDepth > 0` 时按正常拼图展开规则扩展子件。
    if (levels > 0) {
      const int centerX = (centerBox.minX + centerBox.maxX) / 2;
      const int centerY = adjustedPos.y + localAnchor.y;
      const int centerZ = (centerBox.minZ + centerBox.maxZ) / 2;
      const PieceBounds maxBox{
          centerX - 128, (std::max)(centerY - 128, world.minY()), centerZ - 128,
          centerX + 128, (std::min)(centerY + 128, world.maxY() - 1),
          centerZ + 128};

      std::vector<PendingPiece> worklist;
      worklist.push_back({0, 0, 0});

      auto appendPoolElements =
          [&](const worldgen::StructureTemplatePool &p,
              std::vector<std::optional<worldgen::StructurePoolElement>> &out) {
            std::vector<
                std::pair<int, std::optional<worldgen::StructurePoolElement>>>
                weighted;
            for (const auto &we : p.elements) {
              if (we.element.kind ==
                  worldgen::StructurePoolElement::Kind::Empty) {
                weighted.emplace_back((std::max)(1, we.weight), std::nullopt);
                continue;
              }
              weighted.emplace_back((std::max)(1, we.weight), we.element);
            }
            while (!weighted.empty()) {
              int total = 0;
              for (const auto &[w, _] : weighted)
                total += w;
              int pick = world.random.nextInt(total);
              std::size_t chosen = 0;
              for (std::size_t i = 0; i < weighted.size(); ++i) {
                pick -= weighted[i].first;
                if (pick < 0) {
                  chosen = i;
                  break;
                }
              }
              out.push_back(std::move(weighted[chosen].second));
              weighted.erase(weighted.begin() +
                             static_cast<std::ptrdiff_t>(chosen));
            }
          };

      while (!worklist.empty()) {
        // 按 `placementPriority` 降序、同优先级 FIFO 弹出（对应 `SequencedPriorityIterator`）。
        std::size_t bestIdx = 0;
        for (std::size_t i = 1; i < worklist.size(); ++i) {
          if (worklist[i].placementPriority >
              worklist[bestIdx].placementPriority) {
            bestIdx = i;
          }
        }
        const PendingPiece cur = worklist[bestIdx];
        worklist.erase(worklist.begin() + static_cast<std::ptrdiff_t>(bestIdx));

        const Pos srcOrigin = pieces[cur.pieceIdx].origin;
        const Rotation srcRot = pieces[cur.pieceIdx].rotation;
        const StructureRotation srcSRot = toStructRotation(srcRot);
        const PieceBounds srcBox = pieces[cur.pieceIdx].box;
        const auto srcJigsaws =
            shuffledJigsawsOf(pieces[cur.pieceIdx].templates.front(), srcOrigin);

        for (const RichStructureBlock &srcBlk : srcJigsaws) {
          const std::string srcPoolId(
              nbt_util::getString(*srcBlk.nbt, "pool").value_or(kEmptyId));
          if (srcPoolId.empty() || srcPoolId == kEmptyId)
            continue;
          auto tgtPool = resolveWorldTemplatePool(world, srcPoolId);
          if (!tgtPool)
            continue;

          const BlockState srcState =
              blockTransformApply(srcBlk.state, Mirror::None, srcRot);
          const Pos srcLocal = structureTransformPos(
              srcBlk.pos, StructureMirror::None, srcSRot);
          const Pos srcWorldPos{srcOrigin.x + srcLocal.x,
                                srcOrigin.y + srcLocal.y,
                                srcOrigin.z + srcLocal.z};
          const Pos targetWorldPos =
              srcWorldPos.relative(frontFacing(srcState));
          const std::string srcTarget(
              nbt_util::getString(*srcBlk.nbt, "target").value_or(kEmptyId));
          const JigsawJointType srcFallback = defaultJointType(srcState);
          const auto srcJointName = nbt_util::getString(*srcBlk.nbt, "joint");
          const JigsawJointType srcJoint =
              srcJointName ? jigsawJointTypeFromName(*srcJointName, srcFallback)
                           : srcFallback;
          const int srcPlacementPriority = static_cast<int>(
              nbt_util::getInt(*srcBlk.nbt, "placement_priority").value_or(0));

          const bool attachInsideSource =
              targetWorldPos.x >= srcBox.minX &&
              targetWorldPos.x <= srcBox.maxX &&
              targetWorldPos.y >= srcBox.minY &&
              targetWorldPos.y <= srcBox.maxY &&
              targetWorldPos.z >= srcBox.minZ &&
              targetWorldPos.z <= srcBox.maxZ;

          std::vector<std::optional<worldgen::StructurePoolElement>> candidates;
          if (cur.depth != levels)
            appendPoolElements(*tgtPool, candidates);
          if (!tgtPool->fallback.empty() && tgtPool->fallback != kEmptyId) {
            if (auto fbPool = resolveWorldTemplatePool(world, tgtPool->fallback))
              appendPoolElements(*fbPool, candidates);
          }

          std::array<Rotation, 4> rotations = kAllRotations;
          for (int i = 3; i > 0; --i) {
            const int j = world.random.nextInt(i + 1);
            std::swap(rotations[static_cast<std::size_t>(i)],
                      rotations[static_cast<std::size_t>(j)]);
          }

          bool attached = false;
          for (const auto &maybeElem : candidates) {
            if (!maybeElem.has_value())
              break; // EmptyPoolElement 终止该连接器尝试。
            std::vector<RichStructureTemplate> elemTemplates;
            if (!resolveElementTemplates(world, *maybeElem, elemTemplates))
              continue;

            for (Rotation rot : rotations) {
              const StructureRotation srot = toStructRotation(rot);
              const auto tgtJigsaws =
                  shuffledJigsawsOf(elemTemplates.front(), {0, 0, 0});
              for (const RichStructureBlock &blk : tgtJigsaws) {
                const BlockState tgtState =
                    blockTransformApply(blk.state, Mirror::None, rot);
                const std::string_view tgtName =
                    nbt_util::getString(*blk.nbt, "name").value_or(kEmptyId);
                if (!jigsawJointMatches(srcState, srcJoint, srcTarget, tgtState,
                                        tgtName)) {
                  continue;
                }
                const Pos tgtLocalPos = structureTransformPos(
                    blk.pos, StructureMirror::None, srot);
                const Pos anchor{targetWorldPos.x - tgtLocalPos.x,
                                 targetWorldPos.y - tgtLocalPos.y,
                                 targetWorldPos.z - tgtLocalPos.z};
                const PieceBounds pieceBox =
                    computeCombinedPieceBounds(anchor, elemTemplates, rot);

                bool fits = true;
                if (attachInsideSource) {
                  if (pieceBox.minX < srcBox.minX ||
                      pieceBox.maxX > srcBox.maxX ||
                      pieceBox.minY < srcBox.minY ||
                      pieceBox.maxY > srcBox.maxY ||
                      pieceBox.minZ < srcBox.minZ ||
                      pieceBox.maxZ > srcBox.maxZ) {
                    fits = false;
                  }
                  for (const PieceBounds &existing :
                       pieces[cur.pieceIdx].insideChildrenBoxes) {
                    if (pieceBox.intersects(existing)) {
                      fits = false;
                      break;
                    }
                  }
                } else {
                  if (pieceBox.minX < maxBox.minX ||
                      pieceBox.maxX > maxBox.maxX ||
                      pieceBox.minY < maxBox.minY ||
                      pieceBox.maxY > maxBox.maxY ||
                      pieceBox.minZ < maxBox.minZ ||
                      pieceBox.maxZ > maxBox.maxZ) {
                    fits = false;
                  }
                  for (const GeneratedPiece &existing : pieces) {
                    if (pieceBox.intersects(existing.box)) {
                      fits = false;
                      break;
                    }
                  }
                }
                if (!fits)
                  continue;

                if (attachInsideSource)
                  pieces[cur.pieceIdx].insideChildrenBoxes.push_back(pieceBox);
                const std::size_t newIdx = pieces.size();
                pieces.push_back(GeneratedPiece{anchor, rot,
                                                std::move(elemTemplates),
                                                pieceBox, {}});
                if (cur.depth + 1 <= levels) {
                  worklist.push_back(
                      {newIdx, cur.depth + 1, srcPlacementPriority});
                }
                attached = true;
                break;
              }
              if (attached)
                break;
            }
            if (attached)
              break;
          }
        }
      }
    }

    // 4. 放置全部生成件；ListPoolElement 在同一锚点依次放置所有子模板。
    for (const GeneratedPiece &piece : pieces) {
      for (const RichStructureTemplate &tpl : piece.templates) {
        placeJigsawTemplateInWorld(world, piece.origin, piece.rotation, tpl,
                                   keepJigsaws, placementRandom);
      }
    }
    return true;
  }

  // 回退路径：pool 未命中模板池 JSON / WorldgenRegistries 时，与直接模板名放置兼容；
  // 同样允许 `levels == 0`，且在写入前执行 JigsawReplacementProcessor 与 barrier-first 放置。
  if (auto fallbackTpl = resolvePoolElementTemplate(world, pool);
      fallbackTpl && !fallbackTpl->palettes.empty()) {
    placeJigsawTemplateInWorld(world, startPosition, Rotation::None,
                               *fallbackTpl, keepJigsaws, placementRandom);
    return true;
  }
  return false;
}

std::shared_ptr<JigsawBlockEntity> jigsawEntityAt(const World &world, Pos pos) {
  return world.getBlockEntity<JigsawBlockEntity>(pos);
}

namespace storage_detail {

std::shared_ptr<BlockEntity> createJigsaw(Pos pos, const BlockState &state) {
  auto be = std::make_shared<JigsawBlockEntity>(pos, state);
  be->cachedState = state;
  return be;
}

void jigsawSave(const BlockEntity &be, nbt::Tag &out) {
  const auto &j = static_cast<const JigsawBlockEntity &>(be);
  nbt_util::putTag(out, "name", nbt_util::strTag(j.name));
  nbt_util::putTag(out, "target", nbt_util::strTag(j.target));
  nbt_util::putTag(out, "pool", nbt_util::strTag(j.pool));
  nbt_util::putTag(out, "final_state", nbt_util::strTag(j.finalState));
  nbt_util::putTag(out, "joint",
                   nbt_util::strTag(jigsawJointTypeName(j.joint)));
  nbt_util::putTag(out, "placement_priority",
                   nbt_util::int32Tag(j.placementPriority));
  nbt_util::putTag(out, "selection_priority",
                   nbt_util::int32Tag(j.selectionPriority));
}

void jigsawLoad(BlockEntity &be, const nbt::Tag &in) {
  auto &j = static_cast<JigsawBlockEntity &>(be);
  j.name = std::string(nbt_util::getString(in, "name")
                           .value_or(JigsawBlockEntity::kEmptyId));
  j.target = std::string(nbt_util::getString(in, "target")
                             .value_or(JigsawBlockEntity::kEmptyId));
  j.pool = std::string(nbt_util::getString(in, "pool")
                           .value_or(JigsawBlockEntity::kEmptyId));
  j.finalState = std::string(nbt_util::getString(in, "final_state")
                                 .value_or(JigsawBlockEntity::kDefaultFinalState));
  const JigsawJointType fallback =
      JigsawBlockEntity::defaultJointType(be.cachedState);
  if (const auto jointName = nbt_util::getString(in, "joint")) {
    j.joint = jigsawJointTypeFromName(*jointName, fallback);
  } else {
    j.joint = fallback;
  }
  j.placementPriority = nbt_util::getInt(in, "placement_priority").value_or(0);
  j.selectionPriority = nbt_util::getInt(in, "selection_priority").value_or(0);
}

bool jigsawBuildUpdateTag(const BlockEntity &be, nbt::Tag &out) {
  // getUpdateTag = saveCustomOnly（7 个字段全部同步）。
  jigsawSave(be, out);
  return true;
}

} // namespace storage_detail


} // namespace tuff
