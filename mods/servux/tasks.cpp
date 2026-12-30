#include "tasks.hpp"
#include "codec.hpp"

#include <tuff/simulation/block_mutation.hpp>
#include <tuff/world/block/entity/containers.hpp>
#include <tuff/world/entity/entity.hpp>
#include <tuff/world/entity/entity_codec.hpp>
#include <tuff/world/fluid/fluid.hpp>
#include <tuff/world/level/world.hpp>
#include <tuff/world/level/world_border.hpp>
#include <tuff/world/level/world_chunk_manager.hpp>

#include <bit>
#include <cmath>
#include <map>
#include <stdexcept>

namespace tuff::servux {
namespace {
constexpr std::size_t maxBytes = 16u << 20;
constexpr std::size_t maxVolume = 64u << 20;
constexpr std::size_t maxChunks = 16384;
constexpr int cellsPerTick = 4096;

void check(bool ok, const char *error) {
  if (!ok)
    throw std::invalid_argument(error);
}
const Tag &need(const Tag &tag, std::string_view key) {
  auto *v = tag.get(key);
  if (!v)
    throw std::invalid_argument("missing " + std::string(key));
  return *v;
}
int number(const Tag &v) {
  check(v.isInteger() && v.asNumber() >= INT32_MIN && v.asNumber() <= INT32_MAX,
        "invalid integer");
  return int(v.asNumber());
}
int value(const Tag &t, std::string_view key, int fallback = 0) {
  return t.get(key) ? number(*t.get(key)) : fallback;
}
std::string str(const Tag &t, std::string_view key, std::string fallback = {}) {
  const auto *v = t.get(key);
  if (!v)
    return fallback;
  check(v->isString(), "expected string");
  return v->asString();
}
std::span<const Tag> list(const Tag &t, std::string_view key) {
  auto *v = t.get(key);
  if (!v)
    return {};
  check(v->isList(), "expected list");
  return v->asList();
}
Pos position(const Tag &t) {
  Pos p;
  if (t.isIntArray() && t.asInts().size() == 3) {
    auto &v = t.asInts();
    p = {v[0], v[1], v[2]};
  } else if (t.isList() && t.asList().size() == 3) {
    auto &v = t.asList();
    p = {number(v[0]), number(v[1]), number(v[2])};
  } else {
    p = {number(need(t, "x")), number(need(t, "y")), number(need(t, "z"))};
  }
  for (int v : {p.x, p.y, p.z})
    check(v >= -30000000 && v <= 30000000, "position out of range");
  return p;
}
BlockState parseState(const Tag &v) {
  auto name = str(v, "Name");
  auto *block = findBlockByName(name);
  check(block && block->supported(), "unknown or unsupported block");
  auto state = block->defaultState();
  if (auto *properties = v.get("Properties")) {
    check(properties->isCompound(), "bad block properties");
    for (auto &[key, entry] : properties->asCompound()) {
      auto *prop = block->stateDefinition().find(std::string_view(key));
      std::uint32_t index;
      check(prop && entry.isString() &&
                prop->indexOf(entry.asStringView(), index),
            "invalid block property");
      state = state.with(std::string_view(key), entry.asStringView());
    }
  }
  return state;
}
struct Box {
  Pos lo, hi;
  Box(Pos a, Pos b)
      : lo{std::min(a.x, b.x), std::min(a.y, b.y), std::min(a.z, b.z)},
        hi{std::max(a.x, b.x), std::max(a.y, b.y), std::max(a.z, b.z)} {}
  bool contains(Pos p) const {
    return lo.x <= p.x && p.x <= hi.x && lo.y <= p.y && p.y <= hi.y &&
           lo.z <= p.z && p.z <= hi.z;
  }
  std::size_t volume() const {
    std::size_t n = 1;
    for (int span : {hi.x - lo.x + 1, hi.y - lo.y + 1, hi.z - lo.z + 1}) {
      check(span > 0 && std::size_t(span) <= maxVolume / n, "volume too large");
      n *= span;
    }
    return n;
  }
  Pos at(std::size_t i) const {
    int width = hi.x - lo.x + 1, length = hi.z - lo.z + 1;
    return lo.offset(i % width, i / width / length, (i / width) % length);
  }
};
struct Transform {
  int rotation = 0, mirror = 0;
  explicit Transform(const Tag &t)
      : rotation(value(t, "Rotation")), mirror(value(t, "Mirror")) {
    check(rotation >= 0 && rotation <= 3 && mirror >= 0 && mirror <= 2,
          "bad transform");
  }
  Pos operator()(Pos p) const {
    if (mirror == 1)
      p.z = -p.z;
    if (mirror == 2)
      p.x = -p.x;
    for (int r = 0; r < rotation; ++r)
      p = {-p.z, p.y, p.x};
    return p;
  }
};
struct Region {
  Pos base{}, dx{1, 0, 0}, dz{0, 0, 1}, size{};
  std::vector<BlockState> palette;
  std::vector<std::int64_t> words;
  std::size_t volume = 0;
  unsigned bits = 0;
  PosMap<std::shared_ptr<BlockEntity>> tiles;

  Pos project(Pos p) const {
    return base.offset(p.x * dx.x + p.z * dz.x, p.y, p.x * dx.z + p.z * dz.z);
  }
  std::size_t index(Pos p) const {
    check(p.x >= 0 && p.x < size.x && p.y >= 0 && p.y < size.y && p.z >= 0 &&
              p.z < size.z,
          "record outside region");
    return (std::size_t(p.y) * size.z + p.z) * size.x + p.x;
  }
  unsigned paletteId(std::size_t i) const {
    if (!bits)
      return 0;
    auto bit = i * bits;
    auto shift = bit % 64;
    auto id = std::uint64_t(words[bit / 64]) >> shift;
    if (shift + bits > 64)
      id |= std::uint64_t(words[bit / 64 + 1]) << (64 - shift);
    id &= (1u << bits) - 1;
    check(id < palette.size(), "bad palette index");
    return unsigned(id);
  }
  BlockState at(Pos p) const {
    if (!bits)
      return palette.front();
    int x = p.x - base.x, z = p.z - base.z;
    return palette[paletteId(
        index({x * dx.x + z * dx.z, p.y - base.y, x * dz.x + z * dz.z}))];
  }
};
struct Pending {
  Pos pos;
  std::string id;
  int delay, priority;
  std::int64_t order;
  bool fluid;
};
struct Slice {
  std::size_t region;
  Box box;
  std::size_t cursor = 0;
  bool removed = false;
};
struct ChunkWork {
  std::vector<Slice> slices;
  std::vector<Pending> ticks;
  std::vector<entity_codec::DecodedGeneralEntity> entities;
  std::size_t slice = 0, tick = 0, entity = 0;
};
using ChunkKey = std::pair<int, int>;
ChunkKey key(Pos p) { return {p.x >> 4, p.z >> 4}; }

Box layerBounds(const Tag &task) {
  Box bounds({-30000000, -30000000, -30000000}, {30000000, 30000000, 30000000});
  const auto behavior = str(task, "PasteLayerBehavior", "all");
  if (behavior == "all" || behavior == "ALL")
    return bounds;
  check(behavior == "rendered_only" || behavior == "RENDERED_ONLY",
        "unknown layer behavior");
  const auto &range = need(task, "RenderLayerRange");
  auto mode = str(range, "mode"), axis = str(range, "axis");
  check(axis == "x" || axis == "y" || axis == "z", "bad layer axis");
  auto field = axis == "x" ? &Pos::x : axis == "y" ? &Pos::y : &Pos::z;
  if (mode == "single_layer")
    bounds.lo.*field = bounds.hi.*field = number(need(range, "layer_single"));
  else if (mode == "layer_range") {
    bounds.lo.*field = number(need(range, "layer_range_min"));
    bounds.hi.*field = number(need(range, "layer_range_max"));
  } else if (mode == "all_below")
    bounds.hi.*field = number(need(range, "layer_below"));
  else if (mode == "all_above")
    bounds.lo.*field = number(need(range, "layer_above"));
  else
    check(mode == "all", "bad layer mode");
  return bounds;
}
void validateBounds(World &world, Pos p) {
  check(p.x >= -30000000 && p.x < 30000000 && p.z >= -30000000 &&
            p.z < 30000000 && p.y >= world.minY() && p.y < world.maxY() &&
            world.worldBorder().isWithinBounds(p),
        "outside world bounds");
}
} // namespace

struct Job {
  World *world;
  bool modern;
  std::shared_ptr<Cancellation> cancel;
  Bytes bytes;
  std::size_t expected = 0, packets = 0;
  std::uint64_t next = 0, deadline = 0;
  bool ready = false, paste = false, changedOnly = false,
       removeEntities = false;
  int interval = 1;
  std::string replace;
  std::optional<BlockState> filter;
  std::vector<Region> regions;
  std::map<ChunkKey, ChunkWork> chunks;
  std::size_t total = 0, checkedRegion = 0, checkedCell = 0, slices = 0,
              records = 0, entityCount = 0;
  std::size_t placed = 0, spawned = 0, removed = 0, scheduled = 0;
  int waiting = 0;

  Job(World &level, bool current, const std::string &owner)
      : world(&level), modern(current),
        cancel(std::make_shared<Cancellation>()) {
    cancel->owner = owner;
    std::erase_if(cancellations, [](auto &c) { return c.expired(); });
    cancellations.push_back(cancel);
  }
  void partition(Box box, const Box &layers) {
    check(!regions.empty(), "no region");
    box.lo = {std::max(box.lo.x, layers.lo.x), std::max(box.lo.y, layers.lo.y),
              std::max(box.lo.z, layers.lo.z)};
    box.hi = {std::min(box.hi.x, layers.hi.x), std::min(box.hi.y, layers.hi.y),
              std::min(box.hi.z, layers.hi.z)};
    if (!box.contains(box.lo))
      return;
    validateBounds(*world, box.lo);
    validateBounds(*world, box.hi);
    for (int x = box.lo.x >> 4; x <= box.hi.x >> 4; ++x)
      for (int z = box.lo.z >> 4; z <= box.hi.z >> 4; ++z) {
        check(++slices <= maxChunks, "too many chunk slices");
        auto part = box;
        part.lo.x = std::max(box.lo.x, x * 16);
        part.lo.z = std::max(box.lo.z, z * 16);
        part.hi.x = std::min(box.hi.x, x * 16 + 15);
        part.hi.z = std::min(box.hi.z, z * 16 + 15);
        chunks[{x, z}].slices.push_back({regions.size() - 1, part});
      }
  }
  void parse(Tag &task);
  void parseRegion(const Tag &task, Tag &data, const Tag &sub,
                   const Box &layers);
  void write(Region &r, Pos p);
  bool step(WorldChunkManager *manager, std::uint64_t now);
  std::string counts() const {
    return "blocks=" + std::to_string(placed) +
           " entities=" + std::to_string(spawned) +
           " removed=" + std::to_string(removed) +
           " ticks=" + std::to_string(scheduled);
  }
};

namespace {
void moveEntity(Tag &tag, Pos origin, Pos dx, Pos dz, std::size_t &count,
                int depth = 0) {
  check(depth < 16 && ++count <= 4096, "too many entities or passengers");
  tag.erase("UUID");
  tag.erase("UUIDMost");
  tag.erase("UUIDLeast");
  auto coords = [&](const char *name, bool point) {
    auto *v = tag.get(name);
    if (!v && !point)
      return;
    check(v && v->isList() && v->asList().size() == 3,
          "bad entity coordinates");
    auto &a = v->asList();
    for (const auto &n : a)
      check(n.isDouble() && std::isfinite(n.asReal()) &&
                std::abs(n.asReal()) <= 30000000,
            "invalid entity vector");
    const double center = point ? 0.5 : 0;
    double x = a[0].asReal() - center, z = a[2].asReal() - center;
    a[0] =
        Tag::makeDouble(x * dx.x + z * dz.x + center + (point ? origin.x : 0));
    a[2] =
        Tag::makeDouble(x * dx.z + z * dz.z + center + (point ? origin.z : 0));
    if (point)
      a[1] = Tag::makeDouble(a[1].asReal() + origin.y);
  };
  coords("Pos", true);
  coords("Motion", false);
  auto type = str(tag, "id");
  if (type == "minecraft:item_frame" || type == "minecraft:glow_item_frame" ||
      type == "minecraft:painting") {
    auto &pos = need(tag, "Pos").asList();
    auto attach =
        Pos{int(std::floor(pos[0].asReal())), int(std::floor(pos[1].asReal())),
            int(std::floor(pos[2].asReal()))};
    if (auto *block = tag.get("block_pos")) {
      auto p = position(*block);
      attach =
          origin.offset(p.x * dx.x + p.z * dz.x, p.y, p.x * dx.z + p.z * dz.z);
    }
    tag.put("block_pos", Tag::makeIntArray({attach.x, attach.y, attach.z}));
    tag.erase("TileX");
    tag.erase("TileY");
    tag.erase("TileZ");
    auto facing = type == "minecraft:painting"
                      ? directionFromString(str(tag, "facing", "north"))
                      : Direction(value(tag, "Facing"));
    check(int(facing) >= 0 && int(facing) <= 5, "invalid hanging direction");
    if (int(facing) > 1) {
      auto step = Pos{}.relative(facing);
      int x = step.x * dx.x + step.z * dz.x, z = step.x * dx.z + step.z * dz.z;
      facing = x > 0   ? Direction::East
               : x < 0 ? Direction::West
               : z > 0 ? Direction::South
                       : Direction::North;
      tag.put("Facing", Tag::makeByte(int(facing)));
      if (type == "minecraft:painting")
        tag.put("facing", Tag::makeString(directionNameView(facing)));
    }
  }
  if (auto *rotation = tag.get("Rotation")) {
    check(rotation->isList() && rotation->asList().size() == 2,
          "invalid entity rotation");
    auto &yaw = rotation->asList()[0];
    check(yaw.isFloat() && std::isfinite(yaw.asReal()), "bad entity yaw");
    const int turn = dz.z == 1 ? 0 : dz.z == -1 ? 180 : dz.x == -1 ? 90 : -90;
    yaw = Tag::makeFloat(float(std::remainder(
        turn + (dx.x * dz.z - dx.z * dz.x) * yaw.asReal(), 360.0)));
  }
  if (auto *passengers = tag.get("Passengers")) {
    check(passengers->isList(), "invalid passenger list");
    for (auto &p : passengers->asList()) {
      // Rider locations can still be absolute in a Litematica file.
      p.put("Pos", Tag::makeList(6, {Tag::makeDouble(0.5), Tag::makeDouble(0),
                                     Tag::makeDouble(0.5)}));
      moveEntity(p, origin, dx, dz, count, depth + 1);
      p.put("Pos", need(tag, "Pos"));
    }
  }
}
} // namespace

void Job::parseRegion(const Tag &task, Tag &data, const Tag &sub,
                      const Box &layers) {
  check(data.isCompound() && sub.isCompound(), "invalid subregion");
  if (!value(sub, "Enabled", 1))
    return;
  auto &r = regions.emplace_back();
  auto origin = position(need(task, "Origin"));
  auto pos =
      position(sub.get("Pos") ? need(sub, "Pos") : need(data, "Position"));
  auto size = position(need(data, "Size"));
  check(size.x && size.y && size.z, "empty region");
  r.size = {std::abs(size.x), std::abs(size.y), std::abs(size.z)};
  r.volume = Box({}, r.size.offset(-1, -1, -1)).volume();
  total += r.volume;
  check(total <= maxVolume, "volume too large");

  Transform main(task), local(sub);
  Pos translated = main(pos);
  Pos anchor = origin.offset(translated.x, translated.y, translated.z);
  r.dx = local(main({1, 0, 0}));
  r.dz = local(main({0, 0, 1}));
  // Packed states, block entities and ticks use the minimum corner.
  // Entity positions are relative to the signed region's first corner.
  Pos delta = local(main({std::min(0, size.x + 1), std::min(0, size.y + 1),
                          std::min(0, size.z + 1)}));
  r.base = anchor.offset(delta.x, delta.y, delta.z);
  auto last = r.project(r.size.offset(-1, -1, -1));
  Box bounds(r.base, last);
  if (!value(task, "IgnoreBlocks"))
    partition(bounds, layers);

  auto palette = list(data, "BlockStatePalette");
  check(!palette.empty() && palette.size() <= 65536, "bad palette size");
  int mirror = local.mirror;
  if (mirror && main.rotation % 2)
    mirror = 3 - mirror;
  auto transformState = [&](BlockState state) {
    // Servux MixinChestBlock flips handedness on each reflection.
    const auto side = state.getView("type", "single");
    if ((main.mirror != 0) != (mirror != 0) &&
        (side == "left" || side == "right") &&
        state.nameView().ends_with("chest"))
      state = state.with("type", side == "left" ? "right" : "left");
    if (main.mirror)
      state = state.block().mirror(state, Mirror(main.mirror));
    if (mirror)
      state = state.block().mirror(state, Mirror(mirror));
    return state.block().rotate(state,
                                Rotation((main.rotation + local.rotation) % 4));
  };
  std::vector<BlockState> source;
  for (auto &entry : palette) {
    source.push_back(parseState(entry));
    r.palette.push_back(transformState(source.back()));
  }
  r.bits = std::max(2, int(std::bit_width(unsigned(r.palette.size() - 1))));
  auto *words = data.get("BlockStates");
  check(words && words->isLongArray() &&
            words->asLongs().size() == (r.volume * r.bits + 63) / 64,
        "invalid packed state length");
  r.words = std::move(words->asLongs());

  if (!value(task, "IgnoreBlocks")) {
    auto tiles = list(data, "TileEntities");
    records += tiles.size();
    check(records <= 131072, "too many records");
    PosMap<const Tag *> chests;
    if (main.mirror)
      for (const auto &tile : tiles)
        if (str(tile, "id") == "minecraft:chest")
          check(chests.emplace(position(tile), &tile).second,
                "duplicate chest");
    for (const auto &tile : tiles) {
      Pos offset = position(tile);
      auto state = r.palette[r.paletteId(r.index(offset))];
      Pos p = r.project(offset);
      if (!layers.contains(p))
        continue;
      check(state.block().hasBlockEntity() &&
                blockEntityTypeById(str(tile, "id")) ==
                    state.block().blockEntityType(),
            "block entity does not match block");
      // The main mirror swaps the inventories too, preserving menu slot
      // order. Look up the partner before layer or chunk clipping, and
      // require a reciprocal pair to avoid copying an unrelated inventory.
      const Tag *contents = &tile;
      if (main.mirror && state.nameView() == "minecraft:chest" &&
          state.getView("type", "single") != "single") {
        auto original = source[r.paletteId(r.index(offset))];
        auto other = chestConnectedBlockPos(offset, original);
        if (auto it = chests.find(other); it != chests.end()) {
          auto partner = source[r.paletteId(r.index(other))];
          if (partner.sameBlock(original) &&
              partner.getView("facing") == original.getView("facing") &&
              partner.getView("type") != "single" &&
              chestConnectedBlockPos(other, partner) == offset)
            contents = it->second;
        }
      }
      Tag full = *contents;
      full.put("x", Tag::makeInt(p.x));
      full.put("y", Tag::makeInt(p.y));
      full.put("z", Tag::makeInt(p.z));
      auto be = loadBlockEntityFromNbt(full, state);
      check(be && r.tiles.emplace(p, std::move(be)).second,
            "bad or duplicate block entity");
    }
    for (bool fluid : {false, true}) {
      for (auto &tick :
           list(data, fluid ? "PendingFluidTicks" : "PendingBlockTicks")) {
        check(++records <= 131072, "too many records");
        Pos offset = position(tick);
        r.index(offset);
        Pos p = r.project(offset);
        if (!layers.contains(p))
          continue;
        auto id = str(tick, fluid ? "Fluid" : "Block");
        check(fluid ? !FluidRef(id).empty() : isSupportedBlock(id),
              "bad scheduled tick type");
        int delay = number(need(tick, "Time")),
            priority = value(tick, "Priority");
        check(priority >= -3 && priority <= 3, "bad scheduled tick priority");
        auto *order = tick.get("SubTick");
        chunks[key(p)].ticks.push_back({p, id, std::max(0, delay), priority,
                                        order ? order->asNumber() : 0, fluid});
      }
    }
  }

  if (value(task, "IgnoreEntities") || value(sub, "IgnoreEntities"))
    return;
  for (auto &entry : list(data, "Entities")) {
    Tag tag = entry;
    std::size_t count = 0;
    moveEntity(tag, anchor, r.dx, r.dz, count);
    entityCount += count;
    check(entityCount <= 4096, "too many entities");
    records += count;
    check(records <= 131072 && count <= 128, "too many passengers or records");
    auto tree = entity_codec::decodeStoredEntity(*world, tag);
    if (!tree.detail.empty())
      throw std::invalid_argument(tree.detail);
    check(tree.status == entity_codec::DecodeStatus::Ok && tree.entity &&
              tree.entities.size() == count,
          "unsupported entity tree");
    // The chunk writer has specialized paths for these four root types.
    // Other serializable types also need to be supported by the region codec.
    const auto &id = tree.entity->typeName();
    check(entity_codec::isGeneralRoot(id) || id == "minecraft:item" ||
              id == "minecraft:minecart" || id == "minecraft:tnt" ||
              id == "minecraft:falling_block",
          "unsupported persistent entity type");
    Pos p = tree.entity->blockPosition();
    if (!layers.contains(p))
      continue;
    validateBounds(*world, p);
    check(bounds.contains(p), "entity outside region");
    chunks[key(p)].entities.push_back(std::move(tree));
  }
}

void Job::parse(Tag &task) {
  auto kind = str(task, "Task");
  interval = value(task, "Interval", 1);
  check(interval >= 1 && interval <= 1200, "invalid interval");
  if (kind == "LitematicaPaste") {
    paste = true;
    replace = str(task, "ReplaceMode", "none");
    check(replace == "none" || replace == "all" || replace == "with_non_air",
          "bad replacement mode");
    changedOnly = value(task, "ChangedBlocksOnly");
    auto *schematic = task.get("Schematics");
    check(schematic && value(*schematic, "Version") == 7 &&
              value(*schematic, "SubVersion") == 1,
          "expected 26.1 Litematica v7.1");
    auto *data = schematic->get("Regions");
    const auto &subs = need(task, "SubRegions");
    check(data && data->isCompound() && subs.isCompound() &&
              data->asCompound().size() <= 1024,
          "bad regions");
    auto bounds = layerBounds(task);
    for (auto &[name, region] : data->asCompound()) {
      auto *sub = subs.get(std::string_view(name));
      check(sub, "missing subregion transform");
      parseRegion(task, region, *sub, bounds);
    }
  } else {
    check(modern && (kind == "Fill" || kind == "Delete"), "unknown task");
    removeEntities = value(task, "RemoveEntities");
    auto &r = regions.emplace_back();
    r.palette.push_back(kind == "Fill" ? parseState(need(task, "FillState"))
                                       : defaultState("minecraft:air"));
    if (auto *v = task.get("ReplaceState"))
      filter = parseState(*v);
    auto boxes = list(task, "Boxes");
    check(!boxes.empty() && boxes.size() <= 1024, "bad selection");
    for (auto &v : boxes) {
      Box box(position(need(v, "pos1")), position(need(v, "pos2")));
      total += box.volume();
      check(total <= maxVolume, "volume too large");
      partition(box, box);
    }
  }
  check(!chunks.empty() && chunks.size() <= maxChunks,
        "empty or oversized selection");
  for (auto &[coord, c] : chunks)
    std::stable_sort(c.ticks.begin(), c.ticks.end(),
                     [](auto &a, auto &b) { return a.order < b.order; });
  ready = true;
}

void Job::write(Region &r, Pos p) {
  auto state = r.at(p);
  if (paste && (state.nameView() == "minecraft:structure_void" ||
                (replace == "with_non_air" && isAirState(state))))
    return;
  auto before = world->getBlock(p);
  if ((filter && *filter != before) ||
      (replace == "none" && !isAirState(before)))
    return;
  auto tile = r.tiles.find(p);
  if (state == before && (changedOnly || tile == r.tiles.end()))
    return;
  // Servux suppresses onPlace and drops during the write. Scope this to
  // each call so another player or the next world tick is never suppressed.
  using namespace BlockUpdateFlags;
  constexpr int quiet =
      kKnownShape | kSkipOnPlace | kSuppressDrops | kSkipBlockEntitySideEffects;
  if (before.block().hasBlockEntity()) {
    world->removeBlockEntity(p);
    if (state == before || state.sameBlock(before))
      world->setBlock(p, defaultState("minecraft:barrier"), quiet | kInvisible);
  }
  check(world->setBlock(p, state, quiet | kClients) ||
            world->getBlock(p) == state,
        "world refused block write");
  if (tile != r.tiles.end()) {
    world->setBlockEntity(std::move(tile->second));
    world->notifyBlockEntityUpdate(p);
  }
  ++placed;
}

bool Job::step(WorldChunkManager *manager, std::uint64_t now) {
  // Validate *all* packed indices before the first mutation, without
  // materializing a dense array of transformed block positions.
  std::size_t checks = 65536;
  while (checkedRegion < regions.size()) {
    auto &r = regions[checkedRegion];
    while (checkedCell < r.volume && checks) {
      r.paletteId(checkedCell++);
      --checks;
    }
    if (checkedCell < r.volume)
      return false;
    checkedCell = 0;
    ++checkedRegion;
  }

  if (next > now)
    return false;
  auto it = chunks.begin();
  auto [cx, cz] = it->first;
  auto &c = it->second;
  ChunkTicketPos cp{cx, cz};
  if (manager) {
    TicketSystemUpdate update;
    // Unknown tickets survive shutdown in TUFF. Use an expiring loading
    // ticket that gets deactivated on close and never persists in the save.
    static constexpr TicketType pasteTicket{
        "tuff:servux", 20,
        ticketFlag(TicketFlags::Loading) |
            ticketFlag(TicketFlags::CanExpireIfUnloaded)};
    manager->ticketSources().tickets().addTicket(
        cp, Ticket(pasteTicket, ticket_levels::FullChunkLevel), &update);
    manager->applyTicketUpdate(update);
  }
  if (!world->isLoaded({cx * 16, world->minY(), cz * 16}) ||
      (manager && !manager->isManaged(cp)) ||
      (manager && (removeEntities || !c.entities.empty()) &&
       !manager->tickReadiness(cp).entityDataReady)) {
    check(manager && ++waiting <= 600, "target chunk not ready");
    return false;
  }
  waiting = 0;
  int budget = cellsPerTick;
  while (c.slice < c.slices.size() && budget > 0) {
    auto &s = c.slices[c.slice];
    const auto &[lo, hi] = s.box;
    validateBounds(*world, lo);
    validateBounds(*world, hi);
    if (removeEntities && !s.removed) {
      for (auto *entity :
           world->entitiesIn({double(lo.x), double(lo.y), double(lo.z),
                              hi.x + 1.0, hi.y + 1.0, hi.z + 1.0})) {
        if (!entity->isPlayer() && !entity->isRemoved()) {
          entity->discard();
          ++removed;
        }
      }
      s.removed = true;
    }
    auto volume = s.box.volume();
    while (s.cursor < volume && budget > 0) {
      write(regions[s.region], s.box.at(s.cursor++));
      --budget;
    }
    if (s.cursor == volume)
      ++c.slice;
  }
  if (c.slice < c.slices.size())
    return false;
  while (c.tick < c.ticks.size() && budget > 0) {
    auto &tick = c.ticks[c.tick++];
    --budget;
    auto state = world->getBlock(tick.pos);
    if (tick.fluid) {
      FluidRef fluid(tick.id);
      if (fluidStateOf(state).is(*fluid.fluid()) &&
          world->scheduleFluidTick(tick.pos, fluid, tick.delay, tick.priority))
        ++scheduled;
    } else if (state.is(*findBlockByName(tick.id)) &&
               !world->hasScheduledTick(tick.pos, state.block())) {
      world->scheduleTick(tick.pos, state.block(), tick.delay, tick.priority);
      ++scheduled;
    }
  }
  while (c.entity < c.entities.size() && budget > 0) {
    auto &tree = c.entities[c.entity++];
    validateBounds(*world, tree.entity->blockPosition());
    entity_codec::addEntityTreeToWorld(*world, tree.entity);
    for (auto &node : tree.entities)
      check(node->id && !node->isRemoved(), "entity insertion failed");
    spawned += tree.entities.size();
    budget -= int(tree.entities.size()) * 64;
  }
  if (c.tick == c.ticks.size() && c.entity == c.entities.size()) {
    chunks.erase(it);
    next = now + interval;
  }
  return chunks.empty();
}

namespace {
TaskNotice finish(ActiveJob &job, std::string reason) {
  if (job && job->ready)
    reason += " " + job->counts();
  job.reset();
  return {std::move(reason), true};
}
} // namespace

TaskNotice upload(ActiveJob &job, World &world, const std::string &owner,
                  bool modern, int type, Reader &in, std::uint64_t now) {
  if (type == 17) {
    try {
      (void)readTag(in, true);
    } catch (const std::exception &) {
      return {};
    }
    return finish(job, "cancelled");
  }
  if (job && job->ready)
    return type == 13 ? TaskNotice{}
                      : TaskNotice{"task already running", false};
  try {
    if (!job)
      job = std::make_shared<Job>(world, modern, owner);
    check(job->modern == modern && job->world == &world &&
              !job->cancel->requested,
          "session changed");
    Tag data;
    if (type == 14) {
      check(modern && !job->expected, "unexpected task");
      data = readTag(in, true);
      check(str(data, "Task") == "Fill" || str(data, "Task") == "Delete",
            "invalid task type");
    } else {
      check(type == 13, "bad upload type");
      if (!job->expected) {
        int size = in.varInt();
        check(size > 0 && size <= int(maxBytes), "bad upload size");
        job->expected = size;
      }
      check(++job->packets <= 2048 && !in.empty() &&
                in.remaining() <= job->expected - job->bytes.size(),
            "invalid slice");
      auto part = in.raw(in.remaining());
      job->bytes.insert(job->bytes.end(), part.begin(), part.end());
      job->deadline = now + 200;
      if (job->bytes.size() < job->expected)
        return {};
      Bytes bytes = std::move(job->bytes);
      Reader stream(bytes);
      if (!modern)
        (void)stream.varInt();
      data = readTag(stream, modern, true);
      check(str(data, "Task") == "LitematicaPaste", "invalid paste type");
    }
    job->parse(data);
    job->next = now + 1;
    return {"queued chunks=" + std::to_string(job->chunks.size()), false, true};
  } catch (const std::exception &e) {
    return finish(job, "rejected: " + std::string(e.what()).substr(0, 160));
  }
}

TaskNotice advance(ActiveJob &job, World &world, WorldChunkManager *manager,
                   bool allowed, bool modern, std::uint64_t now) {
  if (!job)
    return {};
  if (!allowed || modern != job->modern || &world != job->world ||
      job->cancel->requested)
    return finish(job, "cancelled");
  if (!job->ready) {
    if (now >= job->deadline)
      return finish(job, "upload timed out");
    return {};
  }
  try {
    if (job->step(manager, now))
      return finish(job, "completed");
    if (now % 40 == 0)
      return {"remaining chunks=" + std::to_string(job->chunks.size()), false};
  } catch (const std::exception &e) {
    return finish(job, "stopped: " + std::string(e.what()).substr(0, 160));
  }
  return {};
}

} // namespace tuff::servux
