#include "tuff/world/entity/vehicles.hpp"
#include "tuff/world/entity/item/primed_tnt.hpp"
#include "tuff/world/entity/item/falling_block.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/chunk/storage.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/chunk/atomic_journal.hpp"
#include "tuff/world/chunk/data_fixer.hpp"
#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/item/item_nbt_codec.hpp"
#include "tuff/world/block/entity/piston.hpp"
#include "tuff/world/level/world_border.hpp"
#include "tuff/world/levelgen/generator_factory.hpp"
#include "tuff/world/levelgen/structure.hpp"
#include "tuff/world/storage/world_layout.hpp"
#include "tuff/world/storage/world_upgrader.hpp"
#include <algorithm>
#include <bit>
#include <climits>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iostream>
#include <limits>
#include <optional>
#include <lz4.h>
#include <regex>
#include <set>
#include <xxhash.h>
namespace tuff {
namespace {
using nbt::Tag;
std::vector<uint8_t> file(const std::filesystem::path &p,
                          size_t max = 512 * 1024 * 1024) {
  std::ifstream f(p, std::ios::binary | std::ios::ate);
  if (!f)
    throw nbt::Error("cannot open " + p.string());
  auto n = f.tellg();
  if (n < 0 || static_cast<uint64_t>(n) > max)
    throw nbt::Error("file too large: " + p.string());
  std::vector<uint8_t> v(static_cast<size_t>(n));
  f.seekg(0);
  if (!v.empty() && !f.read(reinterpret_cast<char *>(v.data()), v.size()))
    throw nbt::Error("cannot read " + p.string());
  return v;
}
// Minecraft uses lz4-java's legacy LZ4Block stream, not standard LZ4 frames.
std::vector<uint8_t> lz4Blocks(std::span<const uint8_t> input) {
  constexpr size_t limit = 128 * 1024 * 1024;
  size_t pos = 0;
  std::vector<uint8_t> out;
  auto le = [](const uint8_t *p) {
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 |
           uint32_t(p[3]) << 24;
  };
  for (;;) {
    if (input.size() - pos < 21 ||
        std::memcmp(input.data() + pos, "LZ4Block", 8) != 0)
      throw nbt::Error("invalid LZ4 block header");
    auto h = input.data() + pos;
    uint8_t token = h[8], method = token & 0xf0;
    uint32_t compressed = le(h + 9), original = le(h + 13), check = le(h + 17);
    pos += 21;
    if ((method != 0x10 && method != 0x20) ||
        original > (1u << (10 + (token & 15))) ||
        compressed > input.size() - pos ||
        (original == 0) != (compressed == 0) ||
        (method == 0x10 && original != compressed))
      throw nbt::Error("invalid LZ4 block length or method");
    if (!original) {
      if (check || pos != input.size())
        throw nbt::Error("invalid LZ4 terminator");
      return out;
    }
    if (original > limit - out.size() || compressed > INT_MAX)
      throw nbt::Error("LZ4 data exceeds limit");
    size_t start = out.size();
    out.resize(start + original);
    if (method == 0x10)
      std::copy_n(input.data() + pos, original, out.data() + start);
    else if (LZ4_decompress_safe(
                 reinterpret_cast<const char *>(input.data() + pos),
                 reinterpret_cast<char *>(out.data() + start),
                 static_cast<int>(compressed),
                 static_cast<int>(original)) != static_cast<int>(original))
      throw nbt::Error("invalid LZ4 compressed block");
    if ((XXH32(out.data() + start, original, 0x9747b28cU) & 0x0fffffffU) !=
        check)
      throw nbt::Error("LZ4 block checksum mismatch");
    pos += compressed;
  }
}
uint32_t be32(const uint8_t *p) {
  return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 |
         p[3];
}
const Tag &required(const Tag &t, const char *name, int type) {
  auto p = t.get(name);
  if (!p || p->type() != type)
    throw nbt::Error(std::string("missing or invalid ") + name);
  return *p;
}
int chunkCoord(int x) {
  int q = x / 16;
  return q - (x % 16 < 0);
}
int integer(const Tag &t, const char *n) {
  return static_cast<int>(required(t, n, 3).asNumber());
}
BlockState state(const Tag &t) {
  const std::string name = required(t, "Name", 8).asString();
  std::map<std::string, std::string> properties;
  if (auto p = t.get("Properties")) {
    if (!p->isCompound())
      throw nbt::Error("invalid block properties");
    for (const auto &[k, v] : p->asCompound()) {
      if (!v.isString())
        throw nbt::Error("invalid block property");
      properties.emplace(k, v.asStringView());
    }
  }
  return BlockState(name, std::move(properties));
}
double real(const Tag &t) {
  if (!t.isFloat() && !t.isDouble())
    throw nbt::Error("invalid real number");
  return t.asReal();
}
Vec3 vec3(const Tag &t, const char *name) {
  auto list = t.get(name);
  if (!list || !list->isList() || list->asList().size() != 3)
    throw nbt::Error(std::string("invalid or missing ") + name);
  const auto &elts = list->asList();
  return {real(elts[0]), real(elts[1]), real(elts[2])};
}
Vec3 entityPosition(const Tag &tag) {
  auto pos = vec3(tag, "Pos");
  // Entity.load clamps before checking finiteness. In particular, a finite
  // huge coordinate must never reach C++'s undefined double-to-int conversion.
  pos.x = std::clamp(pos.x, -3.0000512E7, 3.0000512E7);
  pos.y = std::clamp(pos.y, -2.0E7, 2.0E7);
  pos.z = std::clamp(pos.z, -3.0000512E7, 3.0000512E7);
  if (!std::isfinite(pos.x) || !std::isfinite(pos.y) || !std::isfinite(pos.z))
    throw nbt::Error("invalid entity position");
  return pos;
}
std::optional<Vec3> optionalVec3(const Tag &t, const char *name) {
  if (!t.get(name))
    return std::nullopt;
  return vec3(t, name);
}
int shortOr(const Tag &t, const char *name, int fallback) {
  auto value = t.get(name);
  if (!value)
    return fallback;
  if (!value->isShort())
    throw nbt::Error(std::string("invalid ") + name);
  return static_cast<int>(static_cast<std::int16_t>(value->asNumber()));
}
int intOr(const Tag &t, const char *name, int fallback) {
  auto value = t.get(name);
  if (!value)
    return fallback;
  if (!value->isInt())
    throw nbt::Error(std::string("invalid ") + name);
  return static_cast<int>(value->asNumber());
}
bool boolOr(const Tag &t, const char *name, bool fallback) {
  auto value = t.get(name);
  if (!value)
    return fallback;
  if (!value->isByte())
    throw nbt::Error(std::string("invalid ") + name);
  return value->asNumber() != 0;
}
float floatOr(const Tag &t, const char *name, float fallback) {
  auto value = t.get(name);
  if (!value)
    return fallback;
  if (!value->isFloat())
    throw nbt::Error(std::string("invalid ") + name);
  return static_cast<float>(value->asReal());
}
ItemStack itemStackTag(const Tag &t) {
  auto id = t.get("id");
  if (!id || !id->isString())
    throw nbt::Error("invalid item id");
  int count = 1;
  if (auto countTag = t.get("count")) {
    if (!countTag->isInt() && !countTag->isByte())
      throw nbt::Error("invalid item count");
    count = static_cast<int>(countTag->asNumber());
  } else if (auto legacyCount = t.get("Count")) {
    if (!legacyCount->isByte())
      throw nbt::Error("invalid item Count");
    count = static_cast<int>(legacyCount->asNumber());
  }
  if (auto decoded = decodeItemStackNbt(t))
    return *decoded;
  return itemStack(id->asString(), count);
}
void applyRotation(Entity &entity, const Tag &tag) {
  entity.yaw = entity.pitch = 0;
  if (auto rotation = tag.get("Rotation"); rotation) {
    if (!rotation->isList() || rotation->asList().size() != 2)
      throw nbt::Error("invalid entity rotation");
    const auto &rot = rotation->asList();
    entity.yaw = static_cast<float>(real(rot[0]));
    entity.pitch = static_cast<float>(real(rot[1]));
  }
  if (!std::isfinite(entity.yaw) || !std::isfinite(entity.pitch))
    throw nbt::Error("invalid entity rotation");
  auto motion = optionalVec3(tag, "Motion").value_or(Vec3{});
  auto component = [](double value) {
    if (std::abs(value) > 10.0)
      return 0.0; // Entity.load ignores each excessive component independently.
    if (!std::isfinite(value))
      // Unlike Java's floating-point math, C++ floor-to-int callers cannot
      // safely continue with NaN. Reject this malformed input at the boundary.
      throw nbt::Error("invalid entity motion");
    return value;
  };
  entity.deltaMovement = {component(motion.x), component(motion.y),
                          component(motion.z)};
  entity.onGround = boolOr(tag, "OnGround", false);
  entity.remainingFireTicks = shortOr(tag, "Fire", 0);
  entity.setOldPosAndRot();
}
void appendEntities(std::vector<nbt::Tag> &out, const Tag &list) {
  if (!list.isList())
    throw nbt::Error("invalid entities");
  for (const auto &entity : list.asList()) {
    if (!entity.isCompound())
      throw nbt::Error("invalid entity");
    out.push_back(entity);
  }
}
struct AnvilChunkSink {
  int minY = -64;
  int maxY = 320;
  bool skipNonFullChunks = false;
  std::size_t skippedNonFullChunks = 0;
  std::vector<std::pair<int, int>> &chunks;
  std::vector<SavedTickData> &ticks;
  std::vector<nbt::Tag> &blockEntities;
  std::vector<nbt::Tag> &entities;
  std::function<void(int cx, int cz)> onChunkStart;
  std::function<void(int cx, int cz, int sy, std::span<const BlockState> states,
                     std::span<const std::uint16_t, 4096> indices)>
      onSection;
  std::function<void(int cx, int cz, PersistedChunkLight &&light)>
      onPersistedLight;
  std::function<void(int cx, int cz, const Tag &structures)> onStructures;
};
void decodeAnvilChunk(AnvilChunkSink &sink, const Tag &root, int cx, int cz) {
  if (const auto dv = DataFixer::extractDataVersion(root, FixDomain::Chunk);
      dv && *dv < kCurrentDataVersion) {
    Tag upgraded = root;
    (void)DataFixer::upgradeChunkNbt(upgraded);
    decodeAnvilChunk(sink, upgraded, cx, cz);
    return;
  }
  if (integer(root, "xPos") != cx || integer(root, "zPos") != cz)
    throw nbt::Error("chunk coordinates do not match region location");
  if (integer(root, "DataVersion") != 4786)
    throw nbt::Error("unsupported chunk DataVersion (expected 26.1: 4786)");
  auto status = required(root, "Status", 8).asString();
  if (status != "minecraft:full" && status != "full") {
    if (sink.skipNonFullChunks) {
      ++sink.skippedNonFullChunks;
      return;
    }
    throw nbt::Error("chunk is not fully generated: " + status);
  }
  sink.chunks.emplace_back(cx, cz);
  if (sink.onChunkStart)
    sink.onChunkStart(cx, cz);
  const auto *lightOnTag = root.get("isLightOn");
  const bool isLightOn = lightOnTag && lightOnTag->isByte() && lightOnTag->asNumber() != 0;
  PersistedChunkLight persistedLight;
  persistedLight.isLightOn = isLightOn;
  std::array<std::uint16_t, 4096> indices{};
  if (auto sections = root.get("sections")) {
    if (!sections->isList())
      throw nbt::Error("invalid sections");
    for (auto &sec : sections->asList()) {
      if (!sec.isCompound())
        throw nbt::Error("invalid section");
      auto sy = required(sec, "Y", 1).asNumber();
      if (isLightOn) {
        auto readNibble = [&](const char *key)
            -> std::optional<std::array<std::uint8_t, 2048>> {
          const Tag *t = sec.get(key);
          if (!t)
            return std::nullopt;
          if (!t->isByteArray() || t->asBytes().size() != 2048)
            throw nbt::Error(std::string("invalid ") + key + " nibble array");
          const auto &src = t->asBytes();
          std::array<std::uint8_t, 2048> arr{};
          for (std::size_t i = 0; i < 2048; ++i)
            arr[i] = static_cast<std::uint8_t>(src[i]);
          return arr;
        };
        auto bl = readNibble("BlockLight");
        auto sl = readNibble("SkyLight");
        if (bl || sl) {
          PersistedLightSection pls;
          pls.sectionY = static_cast<int>(sy);
          pls.blockLight = bl;
          pls.skyLight = sl;
          persistedLight.sections.push_back(std::move(pls));
        }
      }
      auto bs = sec.get("block_states");
      if (!bs)
        continue;
      if (!bs->isCompound())
        throw nbt::Error("invalid block_states");
      const auto &pal = required(*bs, "palette", 9).asList();
      if (pal.empty() || pal.size() > 4096)
        throw nbt::Error("invalid block palette");
      std::vector<BlockState> states;
      states.reserve(pal.size());
      for (const auto &e : pal) {
        if (!e.isCompound())
          throw nbt::Error("invalid palette entry");
        states.push_back(state(e));
      }
      unsigned bits = std::max(4u, static_cast<unsigned>(std::bit_width(
                                       static_cast<unsigned>(pal.size() - 1))));
      unsigned per = 64 / bits;
      const Tag *data = bs->get("data");
      if (pal.size() > 1 && (!data || !data->isLongArray() ||
                             data->asLongs().size() != (4096 + per - 1) / per))
        throw nbt::Error("invalid block state data length");
      if (pal.size() == 1 && data && (!data->isLongArray() || !data->asLongs().empty()))
        throw nbt::Error("unexpected single palette data");
      if (pal.size() > 1) {
        const auto &longs = data->asLongs();
        const std::uint64_t mask = (std::uint64_t(1) << bits) - 1;
        for (int i = 0; i < 4096; i++) {
          const unsigned index =
              (static_cast<uint64_t>(longs[i / per]) >>
               ((i % per) * bits)) &
              mask;
          if (index >= states.size())
            throw nbt::Error("block palette index out of range");
          indices[static_cast<std::size_t>(i)] =
              static_cast<std::uint16_t>(index);
        }
      }
      if (sink.onSection)
        sink.onSection(cx, cz, static_cast<int>(sy), states, indices);
    }
  }
  if (isLightOn && sink.onPersistedLight)
    sink.onPersistedLight(cx, cz, std::move(persistedLight));
  if (sink.onStructures) {
    if (const Tag *structures = root.get("structures");
        structures && structures->isCompound()) {
      sink.onStructures(cx, cz, *structures);
    }
  }
  for (auto [name, fluid] :
       {std::pair{"block_ticks", false}, std::pair{"fluid_ticks", true}})
    if (auto ts = root.get(name)) {
      if (!ts->isList())
        throw nbt::Error("invalid ticks");
      for (const auto &t : ts->asList()) {
        if (!t.isCompound())
          throw nbt::Error("invalid tick");
        SavedTickData v{{integer(t, "x"), integer(t, "y"), integer(t, "z")},
                        required(t, "i", 8).asString(),
                        integer(t, "t"),
                        integer(t, "p"),
                        fluid};
        if (chunkCoord(v.pos.x) == cx && chunkCoord(v.pos.z) == cz)
          sink.ticks.push_back(std::move(v));
      }
    }
  if (auto es = root.get("block_entities")) {
    if (!es->isList())
      throw nbt::Error("invalid block entities");
    for (const auto &e : es->asList()) {
      if (!e.isCompound())
        throw nbt::Error("invalid block entity");
      sink.blockEntities.push_back(e);
    }
  }
  // SerializableChunkData's legacy terrain entities use lowercase. Keep the
  // former uppercase spelling as an alias, but never append both aliases.
  if (auto es = root.get("entities"))
    appendEntities(sink.entities, *es);
  else if (auto alias = root.get("Entities"))
    appendEntities(sink.entities, *alias);
}
std::string_view canonicalFunctionalMinecartId(std::string_view id) {
  if (id == "minecraft:chest_minecart" || id == "chest_minecart")
    return "minecraft:chest_minecart";
  if (id == "minecraft:hopper_minecart" || id == "hopper_minecart")
    return "minecraft:hopper_minecart";
  if (id == "minecraft:tnt_minecart" || id == "tnt_minecart")
    return "minecraft:tnt_minecart";
  if (id == "minecraft:furnace_minecart" || id == "furnace_minecart")
    return "minecraft:furnace_minecart";
  return {};
}

bool isSimpleEntity(std::string_view id) {
  return id == "minecraft:item" || id == "item" ||
         id == "minecraft:tnt" || id == "tnt" ||
         id == "minecraft:falling_block" || id == "falling_block" ||
         id == "minecraft:minecart" || id == "minecart" ||
         !canonicalFunctionalMinecartId(id).empty();
}
void importEntity(World &world, const Tag &tag) {
  auto id = tag.get("id");
  if (!id || !id->isString())
    throw nbt::Error("invalid entity id");
  const std::string_view idView = id->asStringView();
  if (!isSimpleEntity(idView))
    // TODO: import the remaining registered entity types (living entities,
    // boats, TNT minecarts, projectiles). They stay in LoadedWorld for
    // reporting and are not converted to entities.
    return;
  auto pos = entityPosition(tag);
  if (!world.isChunkLoaded(chunkCoord(static_cast<int>(std::floor(pos.x))),
                            chunkCoord(static_cast<int>(std::floor(pos.z)))))
    return; // Entity records never create/load terrain chunks.
  if (idView == "minecraft:item" || idView == "item") {
    auto itemTag = tag.get("Item");
    ItemStack stack;
    if (itemTag) {
      if (!itemTag->isCompound())
        throw nbt::Error("invalid item entity stack");
      stack = itemStackTag(*itemTag);
    }
    if (stack.empty())
      return;
    auto entity = std::make_shared<ItemEntity>(world, pos, stack);
    if (auto uuid = tag.get("UUID");
        uuid && uuid->isIntArray() && uuid->asInts().size() == 4) {
      const auto &u = uuid->asInts();
      entity->uuid = {u[0], u[1], u[2], u[3]};
    }
    entity->age = shortOr(tag, "Age", 0);
    entity->pickupDelay = shortOr(tag, "PickupDelay", 0);
    entity->health = shortOr(tag, "Health", 5);
    if (auto th = tag.get("Thrower");
        th && th->isIntArray() && th->asInts().size() == 4) {
      const auto &v = th->asInts();
      entity->thrower = std::array<std::int32_t, 4>{v[0], v[1], v[2], v[3]};
    }
    if (auto ow = tag.get("Owner");
        ow && ow->isIntArray() && ow->asInts().size() == 4) {
      const auto &v = ow->asInts();
      entity->owner = std::array<std::int32_t, 4>{v[0], v[1], v[2], v[3]};
    }
    applyRotation(*entity, tag);
    world.addEntity(entity);
    return;
  }
  if (idView == "minecraft:tnt" || idView == "tnt") {
    auto entity = std::make_shared<PrimedTnt>(world, pos);
    entity->fuse = shortOr(tag, "fuse", 80);
    if (auto block = tag.get("block_state")) {
      if (!block->isCompound())
        throw nbt::Error("invalid tnt block_state");
      entity->blockState = state(*block);
    }
    entity->explosionPower = std::clamp(floatOr(tag, "explosion_power", 4.0f),
                                        0.0f, 128.0f);
    applyRotation(*entity, tag);
    world.addEntity(entity);
    return;
  }
  if (idView == "minecraft:falling_block" ||
      idView == "falling_block") {
    auto block = tag.get("BlockState");
    if (!block || !block->isCompound())
      throw nbt::Error("invalid falling_block BlockState");
    // Use the common base reader so importing also restores tags, gravity,
    // UUID, rotation and passengers rather than only the block-specific fields.
    auto normalized = tag;
    normalized.put("id", Tag::makeString("minecraft:falling_block"));
    normalized.put("Pos", Tag::makeList(6, {Tag::makeDouble(pos.x),
                                            Tag::makeDouble(pos.y),
                                            Tag::makeDouble(pos.z)}));
    auto decoded = entity_codec::decodeEntityNbt(world, normalized);
    if (decoded.status != entity_codec::DecodeStatus::Ok || !decoded.entity)
      throw nbt::Error("invalid falling_block entity: " + decoded.detail);
    entity_codec::addEntityTreeToWorld(world, decoded.entity);
    return;
  }
  if (idView == "minecraft:minecart" || idView == "minecart") {
    auto entity = std::make_shared<Minecart>(world, pos);
    entity->flipped = boolOr(tag, "FlippedRotation", false);
    // AbstractMinecart reads/writes firstTick directly as HasTicked despite
    // the counterintuitive name. Do not invert it.
    entity->restoreFirstTick(boolOr(tag, "HasTicked", false));
    applyRotation(*entity, tag);
    world.addEntity(entity);
    return;
  }
  if (const std::string_view cartId = canonicalFunctionalMinecartId(idView);
      !cartId.empty()) {
    nbt::Tag normalized = tag;
    normalized.put("id", nbt::Tag::makeString(std::string(cartId)));
    nbt::Tag clampedPos = nbt::Tag::makeList(6);
    clampedPos.asList().push_back(nbt::Tag::makeDouble(pos.x));
    clampedPos.asList().push_back(nbt::Tag::makeDouble(pos.y));
    clampedPos.asList().push_back(nbt::Tag::makeDouble(pos.z));
    normalized.put("Pos", std::move(clampedPos));
    normalized.asCompound().erase("Motion");
    normalized.asCompound().erase("Rotation");
    entity_codec::DecodedGeneralEntity decoded =
        entity_codec::decodeEntityNbt(world, normalized);
    if (decoded.status != entity_codec::DecodeStatus::Ok || !decoded.entity)
      throw nbt::Error("invalid minecart entity: " + decoded.detail);
    decoded.entity->setPos(pos);
    applyRotation(*decoded.entity, tag);
    entity_codec::addEntityTreeToWorld(world, decoded.entity);
  }
}
template <class Keep, class Consume>
void readRegions(const std::filesystem::path &regionDir, Keep keep,
                 Consume consume) {
  std::regex pattern(R"(^r\.(-?[0-9]+)\.(-?[0-9]+)\.mca$)");
  std::vector<std::filesystem::path> paths;
  for (auto &entry : std::filesystem::directory_iterator(regionDir))
    if (entry.is_regular_file() &&
        std::regex_match(entry.path().filename().string(), pattern))
      paths.push_back(entry.path());
  std::sort(paths.begin(), paths.end());
  for (auto &path : paths) {
    std::smatch m;
    auto name = path.filename().string();
    std::regex_match(name, m, pattern);
    long long rx, rz;
    try {
      rx = std::stoll(m[1]);
      rz = std::stoll(m[2]);
    } catch (...) {
      throw nbt::Error("invalid region coordinates");
    }
    if (rx < -4194304 || rx > 4194303 || rz < -4194304 || rz > 4194303)
      throw nbt::Error("region coordinates outside block range");
    auto bytes = file(path);
    if (bytes.empty())
      continue;
    if (bytes.size() < 8192 || bytes.size() % 4096)
      throw nbt::Error("invalid region file size");
    std::set<size_t> occupied{0, 1};
    for (int slot = 0; slot < 1024; slot++) {
      auto location = be32(bytes.data() + slot * 4);
      if (!location)
        continue;
      size_t offset = location >> 8, sectors = location & 255;
      if (offset < 2 || !sectors || offset > bytes.size() / 4096 ||
          sectors > bytes.size() / 4096 - offset)
        throw nbt::Error("invalid region sector location");
      for (size_t k = offset; k < offset + sectors; k++)
        if (!occupied.insert(k).second)
          throw nbt::Error("overlapping region sectors");
      auto start = offset * 4096;
      uint32_t len = be32(bytes.data() + start);
      if (len < 1 || len > sectors * 4096 - 4)
        throw nbt::Error("invalid chunk length");
      uint8_t compression = bytes[start + 4];
      int cx = static_cast<int>(rx * 32 + (slot % 32)),
          cz = static_cast<int>(rz * 32 + (slot / 32));
      if (!keep(cx, cz))
        continue;
      std::vector<uint8_t> payload;
      if (compression & 128) {
        if (len != 1)
          throw nbt::Error("invalid external chunk marker");
        payload = file(regionDir / ("c." + std::to_string(cx) + "." +
                                    std::to_string(cz) + ".mcc"),
                       128 * 1024 * 1024);
        compression &= 127;
      } else
        payload.assign(bytes.begin() + start + 5,
                       bytes.begin() + start + 4 + len);
      if (compression == 1)
        payload = nbt::decompress(payload, 31);
      else if (compression == 2)
        payload = nbt::decompress(payload, 15);
      else if (compression == 4)
        payload = lz4Blocks(payload);
      else if (compression != 3)
        throw nbt::Error("unsupported chunk compression type " +
                         std::to_string(compression));
      consume(nbt::parse(payload), cx, cz);
    }
  }
}
} // namespace
std::filesystem::path ticketDataPath(const std::filesystem::path &regionDirectory) {
  return resolveDimensionDataDirectory(regionDirectory) / "data" / "minecraft" /
         "chunk_tickets.dat";
}

// 本文件中所有 SavedData 目标（level.dat、chunk_tickets、world_clocks、
// game_rules、world_gen_settings）的写盘统一走 level/saved_data.cpp 的
// `tuff::saved_data::writeGzipNbtAtomic`：同目录独占临时文件 + rename
// 原子替换 + 失败清理，不再各写一份。

namespace {
constexpr std::array<std::string_view, 2> kBuiltinClockNames = {
    "minecraft:overworld", "minecraft:the_end"};
bool isBuiltinClockName(std::string_view id) noexcept {
  return id == kBuiltinClockNames[0] || id == kBuiltinClockNames[1];
}
std::string normalizeClockId(std::string_view clockId) {
  if (clockId.empty())
    return {};
  if (clockId.find(':') == std::string_view::npos)
    return "minecraft:" + std::string(clockId);
  return std::string(clockId);
}
nbt::RootTag emptyWorldClockDocument() {
  nbt::RootTag root;
  root.name.clear();
  root.value = Tag::makeCompound();
  root.value.put("DataVersion", Tag::makeInt(4786));
  root.value.put("data", Tag::makeCompound());
  return root;
}
void eraseCompoundField(nbt::Tag &compound, std::string_view name) {
  compound.erase(name);
}
void setCompoundField(nbt::Tag &compound, std::string name,
                      nbt::Tag value) {
  compound.put(std::move(name), std::move(value));
}
std::int64_t wrappingClockAdd(std::int64_t value, int increment) {
  return static_cast<std::int64_t>(
      static_cast<std::uint64_t>(value) +
      static_cast<std::uint64_t>(static_cast<std::int64_t>(increment)));
}
} // namespace

WorldClocks::WorldClocks() : SavedData(emptyWorldClockDocument()) {
  for (std::string_view name : kBuiltinClockNames) {
    clocks_.emplace(std::string(name), WorldClockState{});
  }
  // Built-in Overworld day timeline supplies minecraft:wake_up_from_sleep (0, period 24000).
  wakeUpMarkers_.emplace("minecraft:overworld", ClockTimeMarkerSpec{0, 24000});
}

std::string_view WorldClocks::builtinClockId(BuiltinWorldClock clock) noexcept {
  return kBuiltinClockNames[static_cast<std::size_t>(clock)];
}

WorldClocks WorldClocks::load(const std::filesystem::path &path) {
  WorldClocks result;
  // 文件不存在时返回默认时钟；缺失 DataVersion 默认按 1343 升级；
  // gzip/裸 NBT 兼容与畸形输入报错由 SavedData::loadFile 统一承担。
  (void)result.loadFile(path);
  return result;
}

WorldClocks WorldClocks::loadOrDefault(const std::filesystem::path &path,
                                       std::string *outError) {
  WorldClocks candidate;
  try {
    (void)candidate.loadFile(path);
    return candidate;
  } catch (const std::exception &ex) {
    if (outError)
      *outError = ex.what();
    std::cerr << "Error loading saved data " << path << ": " << ex.what()
              << '\n';
    return WorldClocks{};
  }
}

void WorldClocks::loadFromDocument(const nbt::RootTag &root) {
  clocks_.clear();
  for (std::string_view name : kBuiltinClockNames) {
    clocks_.emplace(std::string(name), WorldClockState{});
  }
  const auto &data = required(root.value, "data", 10);
  for (const auto &[clockName, clockTag] : data.asCompound()) {
    const bool builtin = isBuiltinClockName(clockName);
    if (!clockTag.isCompound()) {
      if (builtin)
        throw nbt::Error(std::string("invalid world clock ") + clockName);
      continue;
    }
    if (!builtin && clockTag.get("total_ticks") == nullptr) {
      // Preserve unknown non-clock metadata compounds under `data`.
      continue;
    }
    WorldClockState state;
    state.totalTicks = required(clockTag, "total_ticks", 4).asNumber();
    if (const nbt::Tag *partial = clockTag.get("partial_tick")) {
      if (!partial->isFloat())
        throw nbt::Error(std::string("invalid partial_tick for ") + clockName);
      state.partialTick = static_cast<float>(partial->asReal());
      if (!std::isfinite(state.partialTick))
        throw nbt::Error(std::string("non-finite partial_tick for ") +
                         clockName);
    }
    if (const nbt::Tag *rate = clockTag.get("rate")) {
      if (!rate->isFloat())
        throw nbt::Error(std::string("invalid rate for ") + clockName);
      state.rate = static_cast<float>(rate->asReal());
      if (!std::isfinite(state.rate) || state.rate <= 0.0f)
        throw nbt::Error(std::string("non-positive rate for ") + clockName);
    }
    if (const nbt::Tag *paused = clockTag.get("paused")) {
      if (!paused->isByte() ||
          (paused->asNumber() != 0 && paused->asNumber() != 1))
        throw nbt::Error(std::string("invalid paused for ") + clockName);
      state.paused = paused->asNumber() != 0;
    }
    clocks_[clockName] = state;
  }
}

const WorldClockState &
WorldClocks::state(BuiltinWorldClock clock) const {
  const auto it = clocks_.find(builtinClockId(clock));
  if (it != clocks_.end())
    return it->second;
  static const WorldClockState kDefault{};
  return kDefault;
}

const WorldClockState *
WorldClocks::findClock(std::string_view clockId) const noexcept {
  if (clockId.empty())
    return nullptr;
  if (auto it = clocks_.find(clockId); it != clocks_.end())
    return &it->second;
  if (clockId.find(':') == std::string_view::npos) {
    const std::string canonical = "minecraft:" + std::string(clockId);
    if (auto it = clocks_.find(canonical); it != clocks_.end())
      return &it->second;
  }
  return nullptr;
}

void WorldClocks::ensureClock(std::string_view clockId,
                              const WorldClockState &initialState) {
  const std::string key = normalizeClockId(clockId);
  if (key.empty())
    return;
  if (!std::isfinite(initialState.partialTick) ||
      !std::isfinite(initialState.rate) || initialState.rate <= 0.0f)
    throw nbt::Error("invalid world clock state");
  clocks_.try_emplace(key, initialState);
}

bool WorldClocks::setClock(BuiltinWorldClock clock,
                           const WorldClockState &state) {
  return setClock(builtinClockId(clock), state);
}

bool WorldClocks::setClock(std::string_view clockId,
                           const WorldClockState &state) {
  const std::string key = normalizeClockId(clockId);
  if (key.empty() || !std::isfinite(state.partialTick) ||
      !std::isfinite(state.rate) || state.rate <= 0.0f)
    throw nbt::Error("invalid world clock state");
  auto [it, inserted] = clocks_.try_emplace(key, state);
  if (inserted) {
    dirty_ = true;
    return true;
  }
  auto &current = it->second;
  if (current.totalTicks == state.totalTicks &&
      current.partialTick == state.partialTick &&
      current.rate == state.rate && current.paused == state.paused)
    return false;
  current = state;
  dirty_ = true;
  return true;
}

void WorldClocks::registerWakeUpMarker(std::string_view clockId,
                                       ClockTimeMarkerSpec marker) {
  const std::string key = normalizeClockId(clockId);
  if (key.empty())
    return;
  wakeUpMarkers_[key] = marker;
}

void WorldClocks::clearWakeUpMarker(std::string_view clockId) {
  const std::string key = normalizeClockId(clockId);
  if (key.empty())
    return;
  wakeUpMarkers_.erase(key);
}

const ClockTimeMarkerSpec *
WorldClocks::findWakeUpMarker(std::string_view clockId) const noexcept {
  if (clockId.empty())
    return nullptr;
  if (auto it = wakeUpMarkers_.find(clockId); it != wakeUpMarkers_.end())
    return &it->second;
  if (clockId.find(':') == std::string_view::npos) {
    const std::string canonical = "minecraft:" + std::string(clockId);
    if (auto it = wakeUpMarkers_.find(canonical); it != wakeUpMarkers_.end())
      return &it->second;
  }
  return nullptr;
}

bool WorldClocks::skipToWakeUpFromSleep(BuiltinWorldClock clock) {
  return skipToWakeUpFromSleep(builtinClockId(clock));
}

bool WorldClocks::skipToWakeUpFromSleep(std::string_view clockId) {
  const std::string key = normalizeClockId(clockId);
  if (key.empty())
    return false;
  // Match vanilla ServerClockManager.moveToTimeMarker(clock, WAKE_UP_FROM_SLEEP):
  // if the clock does not exist or has no registered wake_up_from_sleep marker,
  // leave the clock untouched and return false.
  const WorldClockState *existing = findClock(key);
  const ClockTimeMarkerSpec *marker = findWakeUpMarker(key);
  if (!existing || !marker)
    return false;
  WorldClockState next = *existing;
  if (!marker->periodTicks.has_value() || *marker->periodTicks <= 0) {
    next.totalTicks = marker->ticks;
  } else {
    const std::int64_t period = *marker->periodTicks;
    const std::int64_t from = next.totalTicks % period;
    const std::int64_t forward = static_cast<std::int64_t>(marker->ticks) - from;
    const std::int64_t offset = forward > 0 ? forward : period + forward;
    next.totalTicks = static_cast<std::int64_t>(
        static_cast<std::uint64_t>(next.totalTicks) +
        static_cast<std::uint64_t>(offset));
  }
  next.partialTick = 0.0f;
  return setClock(key, next);
}

void WorldClocks::tick(bool runsNormally, bool advanceTime) {
  if (!runsNormally || !advanceTime)
    return;
  for (auto &[clockName, clock] : clocks_) {
    (void)clockName;
    if (clock.paused)
      continue;
    const WorldClockState before = clock;
    // ServerClockManager.ClockInstance.tick uses float for both operands,
    // then Mth.floor's float->int narrowing for the carry.
    const float partial = clock.partialTick + clock.rate;
    const double floored = std::floor(static_cast<double>(partial));
    int fullTicks = 0;
    if (std::isnan(floored))
      fullTicks = 0;
    else if (floored <= std::numeric_limits<int>::min())
      fullTicks = std::numeric_limits<int>::min();
    else if (floored >= std::numeric_limits<int>::max())
      fullTicks = std::numeric_limits<int>::max();
    else
      fullTicks = static_cast<int>(floored);
    clock.partialTick = partial - static_cast<float>(fullTicks);
    clock.totalTicks = wrappingClockAdd(clock.totalTicks, fullTicks);
    if (clock.totalTicks != before.totalTicks ||
        clock.partialTick != before.partialTick ||
        clock.rate != before.rate || clock.paused != before.paused)
      dirty_ = true;
  }
}

void WorldClocks::saveToDocument(nbt::RootTag &document) const {
  auto &root = document.value;
  auto &data = const_cast<nbt::Tag &>(required(root, "data", 10));
  for (const auto &[clockName, state] : clocks_) {
    nbt::Tag *clock = data.get(clockName);
    if (!clock) {
      setCompoundField(data, clockName, Tag::makeCompound());
      clock = data.get(clockName);
    }
    if (!clock->isCompound())
      throw nbt::Error(std::string("invalid world clock ") + clockName);
    setCompoundField(*clock, "total_ticks", Tag::makeLong(state.totalTicks));
    if (state.partialTick == 0.0f) {
      eraseCompoundField(*clock, "partial_tick");
    } else {
      setCompoundField(*clock, "partial_tick", Tag::makeFloat(state.partialTick));
    }
    if (state.rate == 1.0f) {
      eraseCompoundField(*clock, "rate");
    } else {
      setCompoundField(*clock, "rate", Tag::makeFloat(state.rate));
    }
    if (!state.paused) {
      eraseCompoundField(*clock, "paused");
    } else {
      setCompoundField(*clock, "paused", Tag::makeByte(1));
    }
  }
}

namespace {

bool readOptionalBoolTag(const Tag &compound, const char *key,
                         bool defaultValue) {
  const Tag *tag = compound.get(key);
  if (!tag)
    return defaultValue;
  if (!tag->isByte() || (tag->asNumber() != 0 && tag->asNumber() != 1))
    throw nbt::Error(std::string("invalid boolean tag ") + key);
  return tag->asNumber() != 0;
}

bool readRequiredBoolTag(const Tag &compound, const char *key) {
  const Tag &tag = required(compound, key, 1);
  if (tag.asNumber() != 0 && tag.asNumber() != 1)
    throw nbt::Error(std::string("invalid boolean tag ") + key);
  return tag.asNumber() != 0;
}

DimensionTypeSpec parseDimensionTypeCompound(const Tag &tag,
                                             const std::string &typeId) {
  DimensionTypeSpec spec;
  spec.id = typeId;
  spec.defaultClock.clear();
  spec.netherPortalSpawnsPiglins = false;
  spec.waterEvaporates = false;
  spec.fastLava = false;
  spec.bedRule = BedRuleSpec::canSleepWhenDark();
  spec.bedWorks = true;
  spec.respawnAnchorWorks = false;
  spec.canStartRaid = true;
  spec.skyLightFactor = 1.0f;
  spec.increasedFireBurnout = false;
  spec.snowGolemMelts = false;
  spec.piglinsZombify = true;
  spec.eyeblossomOpen = std::nullopt;
  spec.customSpawnersEnabled = (typeId == "minecraft:overworld");
  spec.hasFixedTime = readOptionalBoolTag(tag, "has_fixed_time", false);
  spec.hasSkyLight = readRequiredBoolTag(tag, "has_skylight");
  spec.hasCeiling = readRequiredBoolTag(tag, "has_ceiling");
  spec.hasEnderDragonFight = readRequiredBoolTag(tag, "has_ender_dragon_fight");
  spec.hasWeather =
      spec.hasSkyLight && !spec.hasCeiling && !spec.hasEnderDragonFight;
  if (const Tag *scale = tag.get("coordinate_scale"))
    spec.coordinateScale = real(*scale);
  else
    throw nbt::Error("missing or invalid coordinate_scale");
  spec.minY = integer(tag, "min_y");
  spec.height = integer(tag, "height");
  spec.logicalHeight = integer(tag, "logical_height");
  if (const Tag *infiniburn = tag.get("infiniburn")) {
    if (!infiniburn->isString())
      throw nbt::Error("invalid infiniburn");
    std::string_view rawTag = infiniburn->asStringView();
    if (rawTag.starts_with('#'))
      rawTag.remove_prefix(1);
    try {
      spec.infiniburn = normalizeDimensionId(rawTag);
    } catch (const std::invalid_argument &e) {
      throw nbt::Error(e.what());
    }
  }
  if (const Tag *ambient = tag.get("ambient_light"))
    spec.ambientLight = static_cast<float>(real(*ambient));
  else
    throw nbt::Error("missing or invalid ambient_light");
  if (const Tag *clock = tag.get("default_clock")) {
    if (!clock->isString())
      throw nbt::Error("invalid default_clock");
    try {
      spec.defaultClock = normalizeDimensionId(clock->asStringView());
    } catch (const std::invalid_argument &e) {
      throw nbt::Error(e.what());
    }
  }
  if (const Tag *attrs = tag.get("attributes")) {
    if (!attrs->isCompound())
      throw nbt::Error("invalid dimension attributes");
    const auto findAttr = [&](const char *namespaced, const char *bare,
                              const char *shortName) -> const Tag * {
      if (const Tag *t = attrs->get(namespaced))
        return t;
      if (const Tag *t = attrs->get(bare))
        return t;
      return attrs->get(shortName);
    };
    const auto readAttrBool = [&](const char *namespaced, const char *bare,
                                  const char *shortName, bool &out) {
      if (const Tag *t = findAttr(namespaced, bare, shortName)) {
        if (!t->isByte() || (t->asNumber() != 0 && t->asNumber() != 1))
          throw nbt::Error(std::string("invalid boolean attribute ") + shortName);
        out = t->asNumber() != 0;
      }
    };
    const auto parseBedCondition = [](std::string_view v) -> BedRuleCondition {
      if (v == "always")
        return BedRuleCondition::Always;
      if (v == "when_dark")
        return BedRuleCondition::WhenDark;
      if (v == "never")
        return BedRuleCondition::Never;
      throw nbt::Error("invalid bed_rule condition");
    };
    readAttrBool("minecraft:gameplay/water_evaporates",
                 "gameplay/water_evaporates", "water_evaporates",
                 spec.waterEvaporates);
    readAttrBool("minecraft:gameplay/fast_lava", "gameplay/fast_lava",
                 "fast_lava", spec.fastLava);
    readAttrBool("minecraft:gameplay/nether_portal_spawns_piglin",
                 "gameplay/nether_portal_spawns_piglin",
                 "nether_portal_spawns_piglin",
                 spec.netherPortalSpawnsPiglins);
    readAttrBool("minecraft:gameplay/respawn_anchor_works",
                 "gameplay/respawn_anchor_works", "respawn_anchor_works",
                 spec.respawnAnchorWorks);
    readAttrBool("minecraft:gameplay/can_start_raid", "gameplay/can_start_raid",
                 "can_start_raid", spec.canStartRaid);
    readAttrBool("minecraft:gameplay/increased_fire_burnout",
                 "gameplay/increased_fire_burnout", "increased_fire_burnout",
                 spec.increasedFireBurnout);
    readAttrBool("minecraft:gameplay/snow_golem_melts",
                 "gameplay/snow_golem_melts", "snow_golem_melts",
                 spec.snowGolemMelts);
    readAttrBool("minecraft:gameplay/piglins_zombify",
                 "gameplay/piglins_zombify", "piglins_zombify",
                 spec.piglinsZombify);
    if (const Tag *bedRuleTag = findAttr("minecraft:gameplay/bed_rule",
                                         "gameplay/bed_rule", "bed_rule")) {
      if (bedRuleTag->isCompound()) {
        if (const Tag *cs = bedRuleTag->get("can_sleep")) {
          if (!cs->isString())
            throw nbt::Error("invalid bed_rule.can_sleep");
          spec.bedRule.canSleep = parseBedCondition(cs->asStringView());
        }
        if (const Tag *css = bedRuleTag->get("can_set_spawn")) {
          if (!css->isString())
            throw nbt::Error("invalid bed_rule.can_set_spawn");
          spec.bedRule.canSetSpawn = parseBedCondition(css->asStringView());
        }
        spec.bedRule.explodes = readOptionalBoolTag(*bedRuleTag, "explodes", false);
        spec.bedWorks = !spec.bedRule.explodes &&
                        (spec.bedRule.canSleep != BedRuleCondition::Never ||
                         spec.bedRule.canSetSpawn != BedRuleCondition::Never);
      } else if (bedRuleTag->isString()) {
        const std::string_view mode = bedRuleTag->asStringView();
        if (mode == "explodes" || mode == "never") {
          spec.bedRule = BedRuleSpec::explodeRule();
          spec.bedWorks = false;
        } else if (mode == "can_sleep_when_dark" || mode == "when_dark") {
          spec.bedRule = BedRuleSpec::canSleepWhenDark();
          spec.bedWorks = true;
        } else if (mode == "always") {
          spec.bedRule = BedRuleSpec{BedRuleCondition::Always,
                                     BedRuleCondition::Always, false};
          spec.bedWorks = true;
        } else {
          throw nbt::Error("invalid bed_rule string");
        }
      } else {
        throw nbt::Error("invalid bed_rule attribute");
      }
    }
    if (const Tag *eyeTag = findAttr("minecraft:gameplay/eyeblossom_open",
                                     "gameplay/eyeblossom_open",
                                     "eyeblossom_open")) {
      if (eyeTag->isString()) {
        const std::string_view v = eyeTag->asStringView();
        if (v == "true")
          spec.eyeblossomOpen = true;
        else if (v == "false")
          spec.eyeblossomOpen = false;
        else if (v == "default")
          spec.eyeblossomOpen = std::nullopt;
        else
          throw nbt::Error("invalid eyeblossom_open attribute");
      } else if (eyeTag->isByte() &&
                 (eyeTag->asNumber() == 0 || eyeTag->asNumber() == 1)) {
        spec.eyeblossomOpen = eyeTag->asNumber() != 0;
      } else {
        throw nbt::Error("invalid eyeblossom_open attribute");
      }
    }
    if (const Tag *skyLight = findAttr("minecraft:gameplay/sky_light_level",
                                       "gameplay/sky_light_level",
                                       "sky_light_level")) {
      spec.defaultBaseSkyLightLevel = static_cast<float>(real(*skyLight));
    }
    if (const Tag *skyFactor = findAttr("minecraft:visual/sky_light_factor",
                                        "visual/sky_light_factor",
                                        "sky_light_factor")) {
      spec.skyLightFactor = static_cast<float>(real(*skyFactor));
    }
  }
  try {
    validateDimensionType(spec);
  } catch (const std::invalid_argument &e) {
    throw nbt::Error(e.what());
  }
  return spec;
}

std::vector<DimensionStem>
parseDimensionsCompound(const Tag &dimensionsTag,
                        worldgen::WorldGenSettingsSpec *outWorldGenSpec = nullptr) {
  if (!dimensionsTag.isCompound())
    throw nbt::Error("invalid dimensions compound");
  std::vector<DimensionStem> out;
  for (const auto &[rawKey, stemTag] : dimensionsTag.asCompound()) {
    if (!stemTag.isCompound())
      throw nbt::Error("invalid dimension entry " + rawKey);
    std::string dimId;
    try {
      dimId = normalizeDimensionId(rawKey);
    } catch (const std::invalid_argument &e) {
      throw nbt::Error(e.what());
    }
    const Tag *typeTag = stemTag.get("type");
    if (!typeTag)
      throw nbt::Error("missing dimension type for " + dimId);
    DimensionStem stem;
    stem.id = dimId;
    if (typeTag->isString()) {
      try {
        stem.typeId = normalizeDimensionId(typeTag->asStringView());
      } catch (const std::invalid_argument &e) {
        throw nbt::Error(e.what());
      }
      const auto builtin = findBuiltinDimensionType(stem.typeId);
      if (!builtin)
        throw nbt::Error("unsupported builtin dimension type " + stem.typeId);
      stem.type = *builtin;
    } else if (typeTag->isCompound()) {
      stem.typeId = dimId;
      stem.type = parseDimensionTypeCompound(*typeTag, dimId);
    } else {
      throw nbt::Error("invalid dimension type tag for " + dimId);
    }
    if (outWorldGenSpec != nullptr) {
      if (const Tag *genTag = stemTag.get("generator")) {
        if (auto genSpec = worldgen::parseGeneratorCompound(*genTag)) {
          outWorldGenSpec->dimensionGenerators[dimId] = std::move(*genSpec);
        }
      }
    }
    out.push_back(std::move(stem));
  }
  sortDimensionStems(out);
  return out;
}

std::vector<DimensionStem>
discoverFallbackDimensions(const std::filesystem::path &worldDir) {
  std::vector<DimensionStem> out;
  out.push_back(DimensionStem{"minecraft:overworld", "minecraft:overworld",
                              overworldDimensionType()});
  for (const auto &stem : defaultDimensionStems()) {
    if (stem.id == "minecraft:overworld")
      continue;
    if (std::filesystem::is_directory(dimensionRegionDirectory(worldDir, stem.id)))
      out.push_back(stem);
  }
  sortDimensionStems(out);
  return out;
}

} // namespace

const DimensionStem *
WorldMetadata::findDimension(std::string_view id) const {
  std::string normalized;
  try {
    normalized = normalizeDimensionId(id);
  } catch (const std::invalid_argument &) {
    return nullptr;
  }
  for (const auto &stem : dimensions) {
    if (stem.id == normalized)
      return &stem;
  }
  return nullptr;
}

std::filesystem::path defaultRegionDirectory(const std::filesystem::path &worldDir) {
  return dimensionRegionDirectory(worldDir, "minecraft:overworld");
}
namespace {

// `GameRuleRegistryFix` 把旧存档的规则值当成字符串读取：
// `Boolean.parseBoolean(oldValue.asString(""))`，因此除 "true" 外一律为 false。
// 少数手工存档会把布尔规则直接写成字节，这里同样接受。
bool readLegacyRuleBool(const Tag &rules,
                        std::initializer_list<const char *> names,
                        bool &value) {
  for (const char *name : names) {
    const Tag *tag = rules.get(name);
    if (!tag)
      continue;
    if (tag->isString()) {
      value = tag->asStringView() == "true";
      return true;
    }
    if (tag->isByte()) {
      if (tag->asNumber() != 0 && tag->asNumber() != 1)
        throw nbt::Error(std::string("invalid legacy game rule ") + name);
      value = tag->asNumber() != 0;
      return true;
    }
    throw nbt::Error(std::string("invalid legacy game rule ") + name);
  }
  return false;
}

bool readLegacyRuleInt(const Tag &rules,
                       std::initializer_list<const char *> names, int &value,
                       int minValue) {
  for (const char *name : names) {
    const Tag *tag = rules.get(name);
    if (!tag)
      continue;
    if (tag->isInt()) {
      value = std::max(minValue, static_cast<int>(tag->asNumber()));
      return true;
    }
    if (tag->isString()) {
      // `GameRuleRegistryFix.convertInteger` 的等价实现：旧存档把整数规则也存成字符串。
      // 解析失败视为存档畸形并报错（原版会保留旧字符串，导致随后 `Codec.INT` 解码失败）。
      try {
        value = std::max(minValue, std::stoi(tag->asString()));
      } catch (const std::exception &) {
        throw nbt::Error(std::string("invalid legacy game rule ") + name);
      }
      return true;
    }
    throw nbt::Error(std::string("invalid legacy game rule ") + name);
  }
  return false;
}

struct BoolRuleSpec {
  const char *id;
  const char *legacyId;
  bool WorldGameRules::*field;
};

struct IntRuleSpec {
  const char *id;
  const char *legacyId;
  int WorldGameRules::*field;
  int minValue;
  int maxValue;
};

constexpr BoolRuleSpec kBoolRuleSpecs[] = {
    {"minecraft:advance_time", "doDaylightCycle", &WorldGameRules::advanceTime},
    {"minecraft:advance_weather", "doWeatherCycle",
     &WorldGameRules::advanceWeather},
    {"minecraft:tnt_explodes", "tntExplodes", &WorldGameRules::tntExplodes},
    {"minecraft:mob_griefing", "mobGriefing", &WorldGameRules::mobGriefing},
    {"minecraft:water_source_conversion", "waterSourceConversion",
     &WorldGameRules::waterSourceConversion},
    {"minecraft:lava_source_conversion", "lavaSourceConversion",
     &WorldGameRules::lavaSourceConversion},
    {"minecraft:spread_vines", "doVinesSpread", &WorldGameRules::spreadVines},
    {"minecraft:spawn_mobs", "doMobSpawning", &WorldGameRules::spawnMobs},
    {"minecraft:spawn_monsters", "spawnMonsters",
     &WorldGameRules::spawnMonsters},
    {"minecraft:spawn_patrols", "doPatrolSpawning",
     &WorldGameRules::spawnPatrols},
    {"minecraft:spawn_phantoms", "doInsomnia", &WorldGameRules::spawnPhantoms},
    {"minecraft:spawn_wandering_traders", "doTraderSpawning",
     &WorldGameRules::spawnWanderingTraders},
    {"minecraft:spawn_wardens", "doWardenSpawning",
     &WorldGameRules::spawnWardens},
    {"minecraft:block_drops", "doTileDrops", &WorldGameRules::blockDrops},
    {"minecraft:mob_drops", "doMobLoot", &WorldGameRules::mobDrops},
    {"minecraft:entity_drops", "doEntityDrops", &WorldGameRules::entityDrops},
    {"minecraft:block_explosion_drop_decay", "blockExplosionDropDecay",
     &WorldGameRules::blockExplosionDropDecay},
    {"minecraft:mob_explosion_drop_decay", "mobExplosionDropDecay",
     &WorldGameRules::mobExplosionDropDecay},
    {"minecraft:tnt_explosion_drop_decay", "tntExplosionDropDecay",
     &WorldGameRules::tntExplosionDropDecay},
    {"minecraft:keep_inventory", "keepInventory",
     &WorldGameRules::keepInventory},
    {"minecraft:global_sound_events", "globalSoundEvents",
     &WorldGameRules::globalSoundEvents},
    {"minecraft:pvp", "pvp", &WorldGameRules::pvp},
    {"minecraft:natural_health_regeneration", "naturalRegeneration",
     &WorldGameRules::naturalHealthRegeneration},
    {"minecraft:fall_damage", "fallDamage", &WorldGameRules::fallDamage},
    {"minecraft:fire_damage", "fireDamage", &WorldGameRules::fireDamage},
    {"minecraft:drowning_damage", "drowningDamage",
     &WorldGameRules::drowningDamage},
    {"minecraft:freeze_damage", "freezeDamage", &WorldGameRules::freezeDamage},
    {"minecraft:reduced_debug_info", "reducedDebugInfo",
     &WorldGameRules::reducedDebugInfo},
    {"minecraft:universal_anger", "universalAnger",
     &WorldGameRules::universalAnger},
    {"minecraft:forgive_dead_players", "forgiveDeadPlayers",
     &WorldGameRules::forgiveDeadPlayers},
    {"minecraft:command_block_output", "commandBlockOutput",
     &WorldGameRules::commandBlockOutput},
    {"minecraft:spawner_blocks_work", "spawnerBlocksEnabled",
     &WorldGameRules::spawnerBlocksWork},
    {"minecraft:send_command_feedback", "sendCommandFeedback",
     &WorldGameRules::sendCommandFeedback},
    {"minecraft:allow_entering_nether_using_portals",
     "allowEnteringNetherUsingPortals",
     &WorldGameRules::allowEnteringNetherUsingPortals},
    {"minecraft:ender_pearls_vanish_on_death", "enderPearlsVanishOnDeath",
     &WorldGameRules::enderPearlsVanishOnDeath},
    {"minecraft:immediate_respawn", "doImmediateRespawn",
     &WorldGameRules::immediateRespawn},
    {"minecraft:limited_crafting", "doLimitedCrafting",
     &WorldGameRules::limitedCrafting},
    {"minecraft:locator_bar", "locatorBar", &WorldGameRules::locatorBar},
    {"minecraft:log_admin_commands", "logAdminCommands",
     &WorldGameRules::logAdminCommands},
    {"minecraft:projectiles_can_break_blocks", "projectilesCanBreakBlocks",
     &WorldGameRules::projectilesCanBreakBlocks},
    {"minecraft:show_advancement_messages", "announceAdvancements",
     &WorldGameRules::showAdvancementMessages},
    {"minecraft:show_death_messages", "showDeathMessages",
     &WorldGameRules::showDeathMessages},
    {"minecraft:spectators_generate_chunks", "spectatorsGenerateChunks",
     &WorldGameRules::spectatorsGenerateChunks},
};

constexpr IntRuleSpec kIntRuleSpecs[] = {
    {"minecraft:max_snow_accumulation_height", "snowAccumulationHeight",
     &WorldGameRules::maxSnowAccumulationHeight, 0, 8},
    {"minecraft:random_tick_speed", "randomTickSpeed",
     &WorldGameRules::randomTickSpeed, 0, std::numeric_limits<int>::max()},
    {"minecraft:max_entity_cramming", "maxEntityCramming",
     &WorldGameRules::maxEntityCramming, 0, std::numeric_limits<int>::max()},
    {"minecraft:players_nether_portal_default_delay",
     "playersNetherPortalDefaultDelay",
     &WorldGameRules::playersNetherPortalDefaultDelay, 0,
     std::numeric_limits<int>::max()},
    {"minecraft:players_nether_portal_creative_delay",
     "playersNetherPortalCreativeDelay",
     &WorldGameRules::playersNetherPortalCreativeDelay, 0,
     std::numeric_limits<int>::max()},
    {"minecraft:players_sleeping_percentage",
     "playersSleepingPercentage",
     &WorldGameRules::playersSleepingPercentage, 0,
     std::numeric_limits<int>::max()},
    {"minecraft:max_block_modifications", "commandModificationBlockLimit",
     &WorldGameRules::maxBlockModifications, 1,
     std::numeric_limits<int>::max()},
    {"minecraft:max_command_forks", "maxCommandForkCount",
     &WorldGameRules::maxCommandForks, 0, std::numeric_limits<int>::max()},
    {"minecraft:max_command_sequence_length", "maxCommandChainLength",
     &WorldGameRules::maxCommandChainLength, 0,
     std::numeric_limits<int>::max()},
    {"minecraft:respawn_radius", "spawnRadius", &WorldGameRules::respawnRadius,
     0, std::numeric_limits<int>::max()},
    {"minecraft:max_minecart_speed", "minecartMaxSpeed",
     &WorldGameRules::maxMinecartSpeed, 1, 1000},
};

} // namespace

std::filesystem::path gameRulesPath(const std::filesystem::path &worldDir) {
  return worldDir / "data" / "minecraft" / "game_rules.dat";
}

WorldGameRules loadWorldGameRulesFromLevel(const nbt::RootTag &levelRoot) {
  WorldGameRules result;
  const Tag *data = levelRoot.value.get("Data");
  if (!data || !data->isCompound())
    return result;
  // 26.1 filefix 之后的内联键是 `game_rules`（键名已命名空间化）；filefix 之前是 `GameRules`。
  const Tag *rules = data->get("game_rules");
  if (!rules || !rules->isCompound())
    rules = data->get("GameRules");
  if (!rules || !rules->isCompound())
    return result;
  for (const auto &spec : kBoolRuleSpecs) {
    (void)readLegacyRuleBool(*rules, {spec.id, spec.legacyId},
                             result.*(spec.field));
  }
  (void)readLegacyRuleBool(
      *rules,
      {"minecraft:command_blocks_work", "commandBlocksEnabled",
       "enableCommandBlocks"},
      result.commandBlocksWork);
  if (!readLegacyRuleBool(*rules, {"minecraft:raids"}, result.raids)) {
    bool disableRaids = false;
    if (readLegacyRuleBool(*rules, {"disableRaids"}, disableRaids))
      result.raids = !disableRaids;
  }
  if (!readLegacyRuleBool(*rules, {"minecraft:elytra_movement_check"},
                          result.elytraMovementCheck)) {
    bool disableElytra = false;
    if (readLegacyRuleBool(*rules, {"disableElytraMovementCheck"},
                           disableElytra)) {
      result.elytraMovementCheck = !disableElytra;
    }
  }
  if (!readLegacyRuleBool(*rules, {"minecraft:player_movement_check"},
                          result.playerMovementCheck)) {
    bool disablePlayer = false;
    if (readLegacyRuleBool(*rules, {"disablePlayerMovementCheck"},
                           disablePlayer)) {
      result.playerMovementCheck = !disablePlayer;
    }
  }
  for (const auto &spec : kIntRuleSpecs) {
    int val = result.*(spec.field);
    if (readLegacyRuleInt(*rules, {spec.id, spec.legacyId}, val,
                          spec.minValue)) {
      result.*(spec.field) = std::min(val, spec.maxValue);
    }
  }
  if (!readLegacyRuleInt(*rules, {"minecraft:fire_spread_radius_around_player"},
                         result.fireSpreadRadiusAroundPlayer, -1)) {
    bool doFireTick = true;
    bool allowAway = false;
    const bool hasFireTick = readLegacyRuleBool(*rules, {"doFireTick"}, doFireTick);
    const bool hasAllowAway =
        readLegacyRuleBool(*rules, {"allowFireTicksAwayFromPlayer"}, allowAway);
    if (hasFireTick || hasAllowAway) {
      if (!doFireTick)
        result.fireSpreadRadiusAroundPlayer = 0;
      else if (!allowAway)
        result.fireSpreadRadiusAroundPlayer = 128;
      else
        result.fireSpreadRadiusAroundPlayer = -1;
    }
  }
  return result;
}

WorldGameRules loadWorldGameRules(const std::filesystem::path &path,
                                 const nbt::RootTag &legacyLevelRoot) {
  if (std::filesystem::exists(path))
    return loadWorldGameRules(path);
  return loadWorldGameRulesFromLevel(legacyLevelRoot);
}

namespace {
bool tryReadNumericDataVersion(const Tag &tag,
                               std::int64_t &outVersion) noexcept {
  if (tag.isInteger()) {
    outVersion = tag.asNumber();
    return true;
  }
  if (tag.isFloat() || tag.isDouble()) {
    const double v = tag.asReal();
    if (!std::isfinite(v) ||
        v < static_cast<double>(std::numeric_limits<std::int32_t>::min()) ||
        v > static_cast<double>(std::numeric_limits<std::int32_t>::max())) {
      return false;
    }
    outVersion = static_cast<std::int64_t>(std::floor(v));
    return true;
  }
  return false;
}

void normalizeSavedDataVersion(Tag &root, std::string_view dataId,
                               const char *label) {
  if (!root.isCompound())
    throw nbt::Error(std::string(label) + " root must be a compound");
  std::int64_t dv = SavedData::kDefaultMissingDataVersion;
  if (const Tag *dvTag = root.get("DataVersion")) {
    if (tryReadNumericDataVersion(*dvTag, dv)) {
      if (!dvTag->isInt() && dv >= 0 && dv <= kCurrentDataVersion) {
        root.put("DataVersion", Tag::makeInt(static_cast<std::int32_t>(dv)));
      }
    } else if (!dvTag->isNumeric()) {
      dv = SavedData::kDefaultMissingDataVersion;
      root.put("DataVersion",
               Tag::makeInt(SavedData::kDefaultMissingDataVersion));
    } else {
      throw nbt::Error(std::string("invalid ") + label + " DataVersion");
    }
  } else {
    root.put("DataVersion",
             Tag::makeInt(SavedData::kDefaultMissingDataVersion));
  }
  if (dv < 0 || dv > kCurrentDataVersion)
    throw nbt::Error(std::string("unsupported ") + label +
                     " DataVersion (expected <= 26.1: 4786)");
  if (dv < kCurrentDataVersion)
    (void)DataFixer::upgradeSavedDataNbt(root, dataId);
}
} // namespace

WorldGameRules loadWorldGameRules(const std::filesystem::path &path) {
  WorldGameRules result;
  if (!std::filesystem::exists(path))
    return result;
  const auto bytes = file(path);
  const bool gzip = bytes.size() >= 2 && bytes[0] == 0x1f && bytes[1] == 0x8b;
  auto root = nbt::parse(gzip ? nbt::decompress(bytes, 31) : bytes);
  normalizeSavedDataVersion(root, "game_rules", "game_rules");
  const Tag &data = required(root, "data", 10);
  const auto readBool = [&](const char *name, bool &value) {
    const Tag *tag = data.get(name);
    if (!tag)
      return;
    if (!tag->isByte() || (tag->asNumber() != 0 && tag->asNumber() != 1))
      throw nbt::Error(std::string("invalid game rule ") + name);
    value = tag->asNumber() != 0;
  };
  for (const auto &spec : kBoolRuleSpecs)
    readBool(spec.id, result.*(spec.field));
  readBool("minecraft:raids", result.raids);
  readBool("minecraft:command_blocks_work", result.commandBlocksWork);
  readBool("minecraft:elytra_movement_check", result.elytraMovementCheck);
  readBool("minecraft:player_movement_check", result.playerMovementCheck);
  for (const auto &spec : kIntRuleSpecs) {
    if (const Tag *tag = data.get(spec.id)) {
      if (!tag->isInt() || tag->asNumber() < spec.minValue ||
          tag->asNumber() > spec.maxValue)
        throw nbt::Error(std::string("invalid game rule ") + spec.id);
      result.*(spec.field) = static_cast<int>(tag->asNumber());
    }
  }
  if (const Tag *fireSpread =
          data.get("minecraft:fire_spread_radius_around_player")) {
    if (!fireSpread->isInt() || fireSpread->asNumber() < -1)
      throw nbt::Error(
          "invalid game rule minecraft:fire_spread_radius_around_player");
    result.fireSpreadRadiusAroundPlayer = static_cast<int>(fireSpread->asNumber());
  }
  return result;
}

WorldMetadata loadWorldMetadata(const std::filesystem::path &worldDir,
                                bool restoreLevelDatFromOld) {
  WorldMetadata result;
  const storage::WorldLayout layout(worldDir);
  const storage::LevelDatReadResult levelRead =
      storage::readLevelDatWithFallback(layout, restoreLevelDatFromOld);
  if (!levelRead.root.has_value()) {
    throw nbt::Error("cannot read level.dat (" + levelRead.primaryError +
                     ") or level.dat_old (" + levelRead.fallbackError + ")");
  }
  result.levelRoot = *levelRead.root;
  result.usedLevelDatOld = levelRead.usedFallback;
  result.restoredLevelDatFromOld = levelRead.restoredPrimary;
  if (const auto dv = DataFixer::extractDataVersion(result.levelRoot.value,
                                                    FixDomain::LevelDat);
      dv && *dv < kCurrentDataVersion) {
    (void)DataFixer::upgradeLevelDatNbt(result.levelRoot);
  }
  auto &root = result.levelRoot;
  auto &data = root.value;
  auto &dataTag = const_cast<Tag &>(required(data, "Data", 10));
  if (integer(dataTag, "DataVersion") != 4786)
    throw nbt::Error("unsupported world DataVersion (expected 26.1: 4786)");
  result.gameTime = required(dataTag, "Time", 4).asNumber();
  if (const Tag *ds = dataTag.get("difficulty_settings");
      ds && ds->isCompound()) {
    if (const Tag *diff = ds->get("difficulty"); diff && diff->isString()) {
      const auto diffView = diff->asStringView();
      if (diffView == "peaceful")
        result.difficulty = Difficulty::Peaceful;
      else if (diffView == "easy")
        result.difficulty = Difficulty::Easy;
      else if (diffView == "hard")
        result.difficulty = Difficulty::Hard;
      else
        result.difficulty = Difficulty::Normal;
    }
    if (const Tag *locked = ds->get("locked"); locked && locked->isByte())
      result.difficultyLocked = locked->asNumber() != 0;
  } else if (const Tag *legacyDiff = dataTag.get("Difficulty");
             legacyDiff && legacyDiff->type() >= 1 && legacyDiff->type() <= 3) {
    const int id = std::clamp<int>(static_cast<int>(legacyDiff->asNumber()), 0, 3);
    result.difficulty = static_cast<Difficulty>(id);
    if (const Tag *locked = dataTag.get("DifficultyLocked");
        locked && locked->isByte())
      result.difficultyLocked = locked->asNumber() != 0;
  }
  if (const Tag *spawnTag = dataTag.get("spawn");
      spawnTag && spawnTag->isCompound()) {
    if (const Tag *posTag = spawnTag->get("pos");
        posTag && posTag->isIntArray() && posTag->asInts().size() == 3) {
      const auto &p = posTag->asInts();
      result.spawnPos = Pos{p[0], p[1], p[2]};
    }
    if (const Tag *dimTag = spawnTag->get("dimension");
        dimTag && dimTag->isString() && !dimTag->asStringView().empty()) {
      result.spawnDimension = normalizeDimensionId(dimTag->asStringView());
    }
    if (const Tag *yawTag = spawnTag->get("yaw");
        yawTag && yawTag->isNumeric()) {
      const float y = static_cast<float>(yawTag->asReal());
      if (std::isfinite(y))
        result.spawnYaw = y;
    } else if (const Tag *angleTag = spawnTag->get("angle");
               angleTag && angleTag->isNumeric()) {
      const float a = static_cast<float>(angleTag->asReal());
      if (std::isfinite(a))
        result.spawnYaw = a;
    }
    if (const Tag *pitchTag = spawnTag->get("pitch");
        pitchTag && pitchTag->isNumeric()) {
      const float p = static_cast<float>(pitchTag->asReal());
      if (std::isfinite(p))
        result.spawnPitch = std::clamp(p, -90.0f, 90.0f);
    }
  } else {
    const Tag *sx = dataTag.get("SpawnX");
    const Tag *sy = dataTag.get("SpawnY");
    const Tag *sz = dataTag.get("SpawnZ");
    if (sx && sy && sz && sx->isInt() && sy->isInt() && sz->isInt()) {
      result.spawnPos = Pos{static_cast<int>(sx->asNumber()),
                            static_cast<int>(sy->asNumber()),
                            static_cast<int>(sz->asNumber())};
    }
    if (const Tag *dimTag = dataTag.get("SpawnDimension");
        dimTag && dimTag->isString() && !dimTag->asStringView().empty()) {
      result.spawnDimension = normalizeDimensionId(dimTag->asStringView());
    }
    if (const Tag *angleTag = dataTag.get("SpawnAngle");
        angleTag && angleTag->isNumeric()) {
      const float a = static_cast<float>(angleTag->asReal());
      if (std::isfinite(a))
        result.spawnYaw = a;
    }
    result.spawnPitch = 0.0f;
  }
  const auto settingsPath =
      storage::WorldLayout(worldDir).globalSavedData("minecraft",
                                                     "world_gen_settings");
  worldgen::WorldGenSettingsSpec worldGenSpec;
  if (std::filesystem::exists(settingsPath)) {
    const auto bytes = file(settingsPath);
    const bool gzip = bytes.size() >= 2 && bytes[0] == 0x1f && bytes[1] == 0x8b;
    auto settings = nbt::parse(gzip ? nbt::decompress(bytes, 31) : bytes);
    normalizeSavedDataVersion(settings, "world_gen_settings",
                              "world generation");
    const Tag &settingsData = required(settings, "data", 10);
    result.seed = required(settingsData, "seed", 4).asNumber();
    if (settingsData.get("generate_structures")) {
      worldGenSpec.generateFeatures =
          boolOr(settingsData, "generate_structures", true);
    } else if (settingsData.get("generate_features")) {
      worldGenSpec.generateFeatures =
          boolOr(settingsData, "generate_features", true);
    }
    if (const Tag *dims = settingsData.get("dimensions"))
      result.dimensions = parseDimensionsCompound(*dims, &worldGenSpec);
  } else if (auto settings = dataTag.get("WorldGenSettings")) {
    result.seed = required(*settings, "seed", 4).asNumber();
    if (settings->get("generate_structures")) {
      worldGenSpec.generateFeatures =
          boolOr(*settings, "generate_structures", true);
    } else if (settings->get("generate_features")) {
      worldGenSpec.generateFeatures =
          boolOr(*settings, "generate_features", true);
    }
    if (const Tag *dims = settings->get("dimensions"))
      result.dimensions = parseDimensionsCompound(*dims, &worldGenSpec);
  }
  worldgen::registerParsedWorldGenSettings(worldDir, std::move(worldGenSpec));
  const auto weatherPath =
      storage::WorldLayout(worldDir).globalSavedData("minecraft", "weather");
  if (std::filesystem::exists(weatherPath)) {
    try {
      const auto bytes = file(weatherPath);
      const bool gzip =
          bytes.size() >= 2 && bytes[0] == 0x1f && bytes[1] == 0x8b;
      auto weatherRoot =
          nbt::parseRoot(gzip ? nbt::decompress(bytes, 31) : bytes);
      normalizeSavedDataVersion(weatherRoot.value, "weather", "weather");
      const Tag &wData = required(weatherRoot.value, "data", 10);
      result.clearWeatherTime = intOr(wData, "clear_weather_time", 0);
      result.rainTime = intOr(wData, "rain_time", 0);
      result.thunderTime = intOr(wData, "thunder_time", 0);
      result.raining = boolOr(wData, "raining", false);
      result.thundering = boolOr(wData, "thundering", false);
    } catch (const std::exception &ex) {
      std::cerr << "Error loading saved data " << weatherPath << ": "
                << ex.what() << '\n';
      result.clearWeatherTime = 0;
      result.rainTime = 0;
      result.thunderTime = 0;
      result.raining = false;
      result.thundering = false;
    }
  } else {
    result.clearWeatherTime = intOr(dataTag, "clearWeatherTime", 0);
    result.rainTime = intOr(dataTag, "rainTime", 0);
    result.thunderTime = intOr(dataTag, "thunderTime", 0);
    result.raining = boolOr(dataTag, "raining", false);
    result.thundering = boolOr(dataTag, "thundering", false);
  }
  if (result.dimensions.empty())
    result.dimensions = discoverFallbackDimensions(worldDir);
  if (const Tag *df = dataTag.get("DragonFight"); df && df->isCompound())
    result.dragonFight = *df;
  if (dataTag.get("world_border") || dataTag.get("BorderCenterX") ||
      dataTag.get("BorderCenterZ") || dataTag.get("BorderSize") ||
      dataTag.get("BorderSizeLerpTarget") ||
      dataTag.get("BorderSizeLerpTime") ||
      dataTag.get("BorderDamagePerBlock") || dataTag.get("BorderSafeZone") ||
      dataTag.get("BorderWarningBlocks") || dataTag.get("BorderWarningTime")) {
    WorldBorder wb;
    wb.loadFromLevelData(dataTag);
    result.worldBorder = wb.saveNbt();
  }
  const auto grPath = gameRulesPath(worldDir);
  if (std::filesystem::exists(grPath)) {
    try {
      result.gameRules = loadWorldGameRules(grPath);
    } catch (const std::exception &ex) {
      std::cerr << "Error loading saved data " << grPath << ": " << ex.what()
                << '\n';
      result.gameRules = WorldGameRules{};
    }
  } else {
    result.gameRules = loadWorldGameRulesFromLevel(root);
  }
  const auto clocksPath = worldDir / "data" / "minecraft" / "world_clocks.dat";
  if (std::filesystem::exists(clocksPath)) {
    result.worldClocks = WorldClocks::loadOrDefault(clocksPath);
  } else if (const Tag *wc = dataTag.get("world_clocks");
             wc && wc->isCompound()) {
    try {
      nbt::RootTag inlineDoc;
      inlineDoc.name.clear();
      inlineDoc.value = Tag::makeCompound();
      inlineDoc.value.put("DataVersion", Tag::makeInt(4786));
      inlineDoc.value.put("data", *wc);
      result.worldClocks.loadFromDocument(inlineDoc);
    } catch (const std::exception &ex) {
      std::cerr << "Error loading inline world_clocks from level.dat: "
                << ex.what() << '\n';
      result.worldClocks = WorldClocks{};
    }
  } else if (const Tag *dt = dataTag.get("DayTime"); dt && dt->isInteger()) {
    nbt::RootTag inlineDoc;
    inlineDoc.name.clear();
    inlineDoc.value = Tag::makeCompound();
    inlineDoc.value.put("DataVersion", Tag::makeInt(4786));
    Tag owClock = Tag::makeCompound();
    owClock.put("total_ticks", Tag::makeLong(dt->asNumber()));
    owClock.put("paused", Tag::makeByte(0));
    Tag clocks = Tag::makeCompound();
    clocks.put("minecraft:overworld", std::move(owClock));
    inlineDoc.value.put("data", std::move(clocks));
    result.worldClocks.loadFromDocument(inlineDoc);
  } else {
    result.worldClocks = WorldClocks::loadOrDefault(clocksPath);
  }
  return result;
}

WorldDataPackSelection selectWorldDataPacks(const std::filesystem::path &worldDir,
                                            const nbt::RootTag &levelRoot) {
  WorldDataPackSelection result;
  std::set<std::string> selectedIds;
  std::set<std::string> disabledIds;

  const Tag *data = levelRoot.value.get("Data");
  const Tag *packs = data && data->isCompound() ? data->get("DataPacks") : nullptr;
  if (packs) {
    const Tag *enabled = packs->isCompound() ? packs->get("Enabled") : nullptr;
    if (!enabled || !enabled->isList() ||
        (enabled->listElementType() != 8 && !enabled->asList().empty())) {
      // TODO: Match the codec's partial-error handling for malformed DataPacks.
      result.diagnostics.push_back("malformed level.dat DataPacks; using vanilla tags");
      return result;
    }
    for (const Tag &entry : enabled->asList()) {
      if (!entry.isString()) {
        result.diagnostics.push_back("malformed enabled data pack entry");
        continue;
      }
      const std::string_view id = entry.asStringView();
      if (id == "vanilla") continue; // Already included as the base layer.
      if (!id.starts_with("file/")) {
        // TODO: Discover built-in feature packs and other repository providers.
        result.diagnostics.push_back("unsupported enabled data pack provider: " + std::string(id));
        continue;
      }
      const std::string name(id.substr(5));
      if (name.empty() || name == "." || name == ".." ||
          name.find_first_of("/\\") != std::string::npos ||
          name.find(':') != std::string::npos) {
        result.diagnostics.push_back("invalid enabled data pack id: " + std::string(id));
        continue;
      }
      auto path = worldDir / "datapacks" / std::filesystem::u8path(name);
      if (!std::filesystem::exists(path)) {
        result.diagnostics.push_back("enabled data pack not found: " + std::string(id));
        continue;
      }
      if (selectedIds.emplace(id).second)
        result.paths.push_back(std::move(path));
    }
    const Tag *disabled = packs->isCompound() ? packs->get("Disabled") : nullptr;
    if (disabled && disabled->isList()) {
      for (const Tag &entry : disabled->asList()) {
        if (entry.isString())
          disabledIds.emplace(entry.asStringView());
      }
    }
  }

  // Aligns with 26.1 MinecraftServer.configurePackRepository (MinecraftServer.java:1619-1633):
  // automatically enable eligible newly discovered world datapacks in <world>/datapacks/
  // that are not listed in Disabled and not already selected.
  std::error_code ec;
  const std::filesystem::path dpDir = worldDir / "datapacks";
  if (!worldDir.empty() && std::filesystem::is_directory(dpDir, ec) && !ec) {
    std::vector<std::pair<std::string, std::filesystem::path>> discovered;
    for (const auto &entry : std::filesystem::directory_iterator(dpDir, ec)) {
      if (ec)
        break;
      std::error_code entryEc;
      const auto &entryPath = entry.path();
      if (!entry.is_directory(entryEc) || entryEc) {
        // TODO: Support .zip datapack archives in PackDetector/resource loaders.
        continue;
      }
      const bool hasMeta =
          std::filesystem::is_regular_file(entryPath / "pack.mcmeta", entryEc) &&
          !entryEc;
      entryEc.clear();
      const bool hasData =
          std::filesystem::is_directory(entryPath / "data", entryEc) && !entryEc;
      if (!hasMeta && !hasData)
        continue;
      const std::u8string u8Name = entryPath.filename().u8string();
      const std::string name(reinterpret_cast<const char *>(u8Name.data()),
                             u8Name.size());
      if (name.empty() || name == "." || name == ".." ||
          name.find_first_of("/\\") != std::string::npos ||
          name.find(':') != std::string::npos) {
        continue;
      }
      discovered.emplace_back("file/" + name, entryPath);
    }
    std::sort(discovered.begin(), discovered.end(),
              [](const auto &a, const auto &b) { return a.first < b.first; });
    for (auto &[packId, packPath] : discovered) {
      if (!disabledIds.contains(packId) && selectedIds.emplace(packId).second) {
        result.paths.push_back(std::move(packPath));
      }
    }
  }

  return result;
}

void setWorldMetadataTime(WorldMetadata &metadata, std::int64_t gameTime) {
  Tag *data = metadata.levelRoot.value.get("Data");
  if (!data || !data->isCompound())
    throw nbt::Error("level.dat Data root is missing");
  Tag *time = data->get("Time");
  if (!time || !time->isLong())
    throw nbt::Error("level.dat Data.Time is missing");
  time->numberRef() = gameTime;
  metadata.gameTime = gameTime;
}

void setWorldMetadataDragonFight(WorldMetadata &metadata,
                                 const nbt::Tag &dragonFight) {
  metadata.dragonFight = dragonFight;
  Tag *data = metadata.levelRoot.value.get("Data");
  if (!data || !data->isCompound())
    return;
  if (dragonFight.isCompound())
    setCompoundField(*data, "DragonFight", dragonFight);
}

void setWorldMetadataWorldBorder(WorldMetadata &metadata,
                                 const WorldBorder &border) {
  metadata.worldBorder = border.saveNbt();
  Tag *data = metadata.levelRoot.value.get("Data");
  if (!data || !data->isCompound())
    return;
  border.saveToLevelData(*data);
}

void setWorldMetadataDifficulty(WorldMetadata &metadata,
                                Difficulty difficulty) {
  metadata.difficulty = difficulty;
  Tag *data = metadata.levelRoot.value.get("Data");
  if (!data || !data->isCompound())
    return;
  Tag ds = Tag::makeCompound();
  if (const Tag *existing = data->get("difficulty_settings");
      existing && existing->isCompound()) {
    ds = *existing;
  }
  std::string_view diffName = "normal";
  switch (difficulty) {
  case Difficulty::Peaceful:
    diffName = "peaceful";
    break;
  case Difficulty::Easy:
    diffName = "easy";
    break;
  case Difficulty::Normal:
    diffName = "normal";
    break;
  case Difficulty::Hard:
    diffName = "hard";
    break;
  }
  setCompoundField(ds, "difficulty", Tag::makeString(diffName));
  if (!ds.get("locked")) {
    setCompoundField(ds, "locked",
                     Tag::makeByte(metadata.difficultyLocked ? 1 : 0));
  }
  setCompoundField(*data, "difficulty_settings", std::move(ds));
}

void setWorldMetadataSpawn(WorldMetadata &metadata, Pos pos,
                           std::string_view dimensionId,
                           std::optional<float> yaw,
                           std::optional<float> pitch) {
  metadata.spawnPos = pos;
  metadata.spawnDimension = dimensionId.empty()
                                ? std::string("minecraft:overworld")
                                : normalizeDimensionId(dimensionId);
  if (yaw.has_value() && std::isfinite(*yaw))
    metadata.spawnYaw = *yaw;
  if (pitch.has_value() && std::isfinite(*pitch))
    metadata.spawnPitch = std::clamp(*pitch, -90.0f, 90.0f);
  Tag *data = metadata.levelRoot.value.get("Data");
  if (!data || !data->isCompound())
    return;
  Tag spawnTag = Tag::makeCompound();
  if (const Tag *existing = data->get("spawn");
      existing && existing->isCompound()) {
    spawnTag = *existing;
  }
  setCompoundField(spawnTag, "pos", Tag::makeIntArray({pos.x, pos.y, pos.z}));
  setCompoundField(spawnTag, "dimension",
                   Tag::makeString(metadata.spawnDimension));
  if (yaw.has_value() || !spawnTag.get("yaw")) {
    setCompoundField(spawnTag, "yaw", Tag::makeFloat(metadata.spawnYaw));
  }
  if (pitch.has_value() || !spawnTag.get("pitch")) {
    setCompoundField(spawnTag, "pitch", Tag::makeFloat(metadata.spawnPitch));
  }
  setCompoundField(*data, "spawn", std::move(spawnTag));
}

void setWorldMetadataWeather(WorldMetadata &metadata, int clearWeatherTime,
                             int rainTime, int thunderTime, bool raining,
                             bool thundering) {
  metadata.clearWeatherTime = clearWeatherTime;
  metadata.rainTime = rainTime;
  metadata.thunderTime = thunderTime;
  metadata.raining = raining;
  metadata.thundering = thundering;
  Tag *data = metadata.levelRoot.value.get("Data");
  if (!data || !data->isCompound())
    return;
  setCompoundField(*data, "clearWeatherTime", Tag::makeInt(clearWeatherTime));
  setCompoundField(*data, "rainTime", Tag::makeInt(rainTime));
  setCompoundField(*data, "thunderTime", Tag::makeInt(thunderTime));
  setCompoundField(*data, "raining", Tag::makeByte(raining ? 1 : 0));
  setCompoundField(*data, "thundering", Tag::makeByte(thundering ? 1 : 0));
}

namespace {
struct AnvilLevelHeader {
  std::int64_t gameTime = 0;
  std::int64_t seed = 0;
};
AnvilLevelHeader readAnvilLevelHeader(const std::filesystem::path &worldDir) {
  AnvilLevelHeader header;
  const storage::WorldLayout layout(worldDir);
  const storage::LevelDatReadResult levelRead =
      storage::readLevelDatWithFallback(layout, false);
  if (!levelRead.root.has_value()) {
    throw nbt::Error("cannot read level.dat (" + levelRead.primaryError +
                     ") or level.dat_old (" + levelRead.fallbackError + ")");
  }
  Tag root = levelRead.root->value;
  if (const auto dv =
          DataFixer::extractDataVersion(root, FixDomain::LevelDat);
      dv && *dv < kCurrentDataVersion) {
    (void)DataFixer::upgradeLevelDatNbt(root);
  }
  auto &data = required(root, "Data", 10);
  if (integer(data, "DataVersion") != 4786)
    throw nbt::Error("unsupported world DataVersion (expected 26.1: 4786)");
  header.gameTime = required(data, "Time", 4).asNumber();
  // 26.1 moved WorldGenSettings into namespaced SavedData. The old embedded
  // compound is accepted as a compatibility fallback for synthetic fixtures.
  const auto settingsPath = worldDir / "data" / "minecraft" / "world_gen_settings.dat";
  if (std::filesystem::exists(settingsPath)) {
    auto settings = nbt::parse(nbt::decompress(file(settingsPath), 31));
    if (integer(settings, "DataVersion") != 4786)
      throw nbt::Error("unsupported world generation DataVersion (expected 26.1: 4786)");
    header.seed = required(required(settings, "data", 10), "seed", 4).asNumber();
  } else if (auto settings = data.get("WorldGenSettings"))
    header.seed = required(*settings, "seed", 4).asNumber();
  // TODO: vanilla falls back to random WorldOptions when SavedData cannot be
  // read. This deterministic simulator uses zero if both seed sources are
  // absent; malformed present sources are rejected instead of randomized.
  return header;
}
void readAnvilRegionsWithEntities(const std::filesystem::path &regionDir,
                                  const AnvilLoadOptions &options,
                                  AnvilChunkSink &sink) {
  readRegions(regionDir,
              [&](int x, int z) {
                return !options.chunkFilter || options.chunkFilter(x, z);
              },
              [&](const Tag &tag, int x, int z) {
                decodeAnvilChunk(sink, tag, x, z);
              });
  const std::set<std::pair<int, int>> loadedChunks(sink.chunks.begin(),
                                                   sink.chunks.end());
  const auto entityDir = regionDir.parent_path() / "entities";
  if (std::filesystem::exists(entityDir))
    readRegions(entityDir,
                [&](int x, int z) { return loadedChunks.contains({x, z}); },
                [&](const Tag &tag, int x, int z) {
                  if (const auto dv =
                          DataFixer::extractDataVersion(tag, FixDomain::Entity);
                      dv && *dv < kCurrentDataVersion) {
                    Tag upgraded = tag;
                    (void)DataFixer::upgradeEntityChunkNbt(upgraded);
                    if (integer(upgraded, "DataVersion") != 4786)
                      throw nbt::Error("unsupported entity DataVersion (expected 26.1: 4786)");
                    const auto &pos = required(upgraded, "Position", 11).asInts();
                    if (pos.size() != 2 || pos[0] != x || pos[1] != z)
                      throw nbt::Error("entity chunk Position does not match region location");
                    appendEntities(sink.entities, required(upgraded, "Entities", 9));
                    return;
                  }
                  if (integer(tag, "DataVersion") != 4786)
                    throw nbt::Error("unsupported entity DataVersion (expected 26.1: 4786)");
                  const auto &pos = required(tag, "Position", 11).asInts();
                  if (pos.size() != 2 || pos[0] != x || pos[1] != z)
                    throw nbt::Error("entity chunk Position does not match region location");
                  appendEntities(sink.entities, required(tag, "Entities", 9));
                });
}
// Java long addition wraps modulo 2^64 (SavedTick.java:49-51). Go through the
// unsigned type so the C++ side is defined behaviour instead of UB.
std::int64_t wrappingAdd(std::int64_t a, std::int64_t b) {
  return static_cast<std::int64_t>(static_cast<std::uint64_t>(a) +
                                   static_cast<std::uint64_t>(b));
}
// TickPriority.byValue: values below -3 clamp to EXTREMELY_HIGH and values
// above 3 clamp to EXTREMELY_LOW (TickPriority.java:21-29).
int tickPriorityByValue(int value) {
  if (value < -3)
    return -3;
  if (value > 3)
    return 3;
  return value;
}
void importWorldStateTail(World &world, std::int64_t gameTime,
                          std::span<const SavedTickData> ticks,
                          std::span<const nbt::Tag> blockEntities,
                          std::span<const nbt::Tag> entities,
                          AnvilWorldImportSummary *summary = nullptr) {
  // LevelChunkTicks.unpack assigns -N..-1 in saved-list order per chunk.
  // Its scheduleUnchecked path preserves duplicate saved entries. Unknown
  // vanilla block IDs cannot yet be validated against the complete registry.
  //
  // LevelChunk.java:639-641 unpacks blockTicks and fluidTicks as two separate
  // containers, so each family gets its OWN -N..-1 base: a chunk with two saved
  // block ticks and one saved fluid tick yields block orders {-2,-1} and a
  // fluid order {-1}, not one shared counter.
  const auto chunkOf = [](const SavedTickData &tick) {
    return std::make_pair(chunkCoord(tick.pos.x), chunkCoord(tick.pos.z));
  };
  std::map<std::pair<int, int>, std::int64_t> blockNext, fluidNext;
  for (const auto &tick : ticks) {
    if (!world.isLoaded(tick.pos))
      continue;
    auto &table = tick.fluid ? fluidNext : blockNext;
    ++table[chunkOf(tick)];
  }
  for (auto &[chunk, count] : blockNext)
    count = -count;
  for (auto &[chunk, count] : fluidNext)
    count = -count;
  for (const auto &tick : ticks) {
    if (!world.isLoaded(tick.pos))
      continue;
    const auto chunk = chunkOf(tick);
    const auto name = tick.type.find(':') == std::string::npos
                          ? "minecraft:" + tick.type
                          : tick.type;
    // SavedTick.unpack is `currentTick + delay` in Java's wrapping long
    // arithmetic (SavedTick.java:49-51), and 26.1 streams the delay as a
    // 32-bit int, so an extreme NBT Time must wrap exactly like the JVM
    // rather than trap on C++ signed overflow.
    const std::int64_t trigger = wrappingAdd(gameTime, tick.delay);
    // TickPriority.byValue clamps out-of-range values onto the nearest end
    // (TickPriority.java:21-29) instead of rejecting them.
    const int priority = tickPriorityByValue(tick.priority);
    // A schematic that recorded subTickOrder keeps its own order; vanilla
    // saves have none and use the per-family -N..-1 sequence instead.
    const std::int64_t order = tick.subTick.has_value()
                                   ? *tick.subTick
                                   : (tick.fluid ? fluidNext[chunk]
                                                 : blockNext[chunk])++;
    if (tick.fluid) {
      // ServerLevel.fluidTicks stores the Fluid identity itself, so an unknown
      // or empty name is a data error rather than a silent drop. The explicit
      // minecraft:empty entry is a real identity and is restored as one.
      const auto fluid = FluidRef(name);
      if (fluid.empty())
        throw nbt::Error("unknown fluid in fluid_ticks: " + name);
      world.restoreFluidTick({tick.pos, BlockRef{}, trigger, priority, order},
                             fluid);
      if (summary)
        ++summary->loadedFluidTicks;
      continue;
    }
    // LevelChunkTicks.unpack: scheduleUnchecked keeps duplicate saved entries.
    world.restoreScheduledTick({tick.pos, name, trigger, priority, order});
    if (summary)
      ++summary->loadedBlockTicks;
  }
  for (const auto &tag : blockEntities) {
    auto id = tag.get("id");
    if (!id || !id->isString() || id->asStringView().empty())
      continue;
    const Pos bePos{integer(tag, "x"), integer(tag, "y"), integer(tag, "z")};
    if (!world.isLoaded(bePos))
      continue;
    const BlockState currentState = world.getBlock(bePos);
    const BlockEntityType beType = blockEntityTypeById(id->asStringView());
    if (isContainerBlockEntityType(beType) &&
        blockEntityTypeForBlock(currentState) != beType) {
      continue;
    }
    if (beType == BlockEntityType::Comparator &&
        !currentState.is(Blocks::COMPARATOR)) {
      continue;
    }
    std::shared_ptr<BlockEntity> be = loadBlockEntityFromNbt(tag, currentState);
    if (!be)
      continue;
    world.setBlockEntity(std::move(be));
    if (summary)
      ++summary->loadedBlockEntities;
  }
  std::set<std::array<std::int32_t, 4>> importedUuids;
  for (const auto &tag : entities) {
    std::optional<std::array<std::int32_t, 4>> key;
    auto id = tag.get("id");
    if (id && id->isString() && isSimpleEntity(id->asStringView())) {
      if (auto uuid = tag.get("UUID"); uuid && uuid->isIntArray() && uuid->asInts().size() == 4) {
        const auto &u = uuid->asInts();
        key = std::array<std::int32_t, 4>{u[0], u[1], u[2], u[3]};
        if (importedUuids.contains(*key))
          continue; // Legacy terrain records precede modern entity storage.
      }
    }
    const auto before = world.entities.size();
    importEntity(world, tag);
    if (world.entities.size() != before) {
      if (summary)
        ++summary->loadedEntities;
      if (key)
        importedUuids.insert(*key);
    }
  }
}
} // namespace

LoadedWorld loadAnvilWorld(const std::filesystem::path &worldDir,
                           const std::filesystem::path &regionDir,
                           const AnvilLoadOptions &options) {
  if (options.minY >= options.maxY)
    throw nbt::Error("invalid world height");
  const AnvilLevelHeader header = readAnvilLevelHeader(worldDir);
  LoadedWorld w;
  w.minY = options.minY;
  w.maxY = options.maxY;
  w.gameTime = header.gameTime;
  w.seed = header.seed;
  AnvilChunkSink sink{
      .minY = options.minY,
      .maxY = options.maxY,
      .skipNonFullChunks = options.skipNonFullChunks,
      .chunks = w.chunks,
      .ticks = w.ticks,
      .blockEntities = w.blockEntities,
      .entities = w.entities,
      .onSection =
          [&](int cx, int cz, int sy, std::span<const BlockState> states,
              std::span<const std::uint16_t, 4096> indices) {
            const int secBaseY = sy * 16;
            for (int i = 0; i < 4096; ++i) {
              const int y = secBaseY + (i >> 8);
              if (y < w.minY || y >= w.maxY)
                continue;
              const BlockState &s =
                  states.size() == 1
                      ? states[0]
                      : states[indices[static_cast<std::size_t>(i)]];
              if (!s.isAir())
                w.blocks[{cx * 16 + (i & 15), y,
                          cz * 16 + ((i >> 4) & 15)}] = s;
            }
          },
      .onPersistedLight =
          [&](int cx, int cz, PersistedChunkLight &&light) {
            const std::uint64_t key =
                (static_cast<std::uint64_t>(static_cast<std::uint32_t>(cx))
                 << 32) |
                static_cast<std::uint32_t>(cz);
            w.persistedLights[key] = std::move(light);
          },
  };
  readAnvilRegionsWithEntities(regionDir, options, sink);
  return w;
}

LoadedWorld loadAnvilWorld(const std::filesystem::path &worldDir,
                           const std::filesystem::path &regionDir, int minY,
                           int maxY) {
  return loadAnvilWorld(worldDir, regionDir, AnvilLoadOptions{minY, maxY, false});
}

AnvilWorldImportSummary
loadAnvilWorldInto(const std::filesystem::path &worldDir,
                   const std::filesystem::path &regionDir, World &world,
                   const AnvilLoadOptions &options) {
  if (options.minY >= options.maxY)
    throw nbt::Error("invalid world height");
  const AnvilLevelHeader header = readAnvilLevelHeader(worldDir);
  world.setGameTime(header.gameTime);
  world.setSeed(static_cast<std::uint64_t>(header.seed));
  AnvilWorldImportSummary summary;
  std::vector<SavedTickData> ticks;
  std::vector<nbt::Tag> blockEntities;
  std::vector<nbt::Tag> entities;
  std::array<BlockState::Id, 4096> paletteIds{};
  AnvilChunkSink sink{
      .minY = options.minY,
      .maxY = options.maxY,
      .skipNonFullChunks = options.skipNonFullChunks,
      .chunks = summary.loadedChunks,
      .ticks = ticks,
      .blockEntities = blockEntities,
      .entities = entities,
      .onChunkStart = [&](int cx, int cz) { world.loadChunk(cx, cz); },
      .onSection =
          [&](int cx, int cz, int sy, std::span<const BlockState> states,
              std::span<const std::uint16_t, 4096> indices) {
            if (states.size() == 1 && states[0].isAir())
              return;
            bool hasContainer = false;
            for (std::size_t p = 0; p < states.size(); ++p) {
              paletteIds[p] = states[p].id();
              if (!hasContainer &&
                  isContainerBlockEntityType(blockEntityTypeForBlock(states[p])))
                hasContainer = true;
            }
            world.importSectionBlocks(cx, cz, sy,
                                      {paletteIds.data(), states.size()},
                                      indices);
            if (hasContainer) {
              const int secBaseY = sy * 16;
              for (int i = 0; i < 4096; ++i) {
                const int y = secBaseY + (i >> 8);
                if (y < world.minY() || y >= world.maxY())
                  continue;
                const BlockState &s =
                    states.size() == 1
                        ? states[0]
                        : states[indices[static_cast<std::size_t>(i)]];
                if (isContainerBlockEntityType(blockEntityTypeForBlock(s)))
                  ensureContainerBlockEntity(
                      world, {cx * 16 + (i & 15), y, cz * 16 + ((i >> 4) & 15)},
                      s);
              }
            }
          },
      .onPersistedLight =
          [&](int cx, int cz, PersistedChunkLight &&light) {
            world.setChunkPersistedLight(cx, cz, std::move(light));
          },
      .onStructures =
          [&](int cx, int cz, const Tag &structures) {
            if (WorldChunk *wc = world.chunkMap().findWorldChunk(cx, cz)) {
              worldgen::ChunkStructureData parsed =
                  worldgen::decodeChunkStructureDataTag(structures);
              if (!parsed.starts.empty() || !parsed.references.empty())
                worldgen::chunkStructureData(*wc) = std::move(parsed);
            }
          },
  };
  readAnvilRegionsWithEntities(regionDir, options, sink);
  summary.skippedNonFullChunks = sink.skippedNonFullChunks;
  world.primeHeightmaps();
  world.refreshLightSnapshots();
  importWorldStateTail(world, header.gameTime, ticks, blockEntities, entities,
                       &summary);
  return summary;
}

// TODO: unmodeled block entity simulation (e.g. furnaces, signs, spawners)
// is not implemented; their NBT is preserved via UnknownBlockEntity.
void importWorld(const LoadedWorld &input, World &world) {
  world.setGameTime(input.gameTime);
  world.setSeed(static_cast<std::uint64_t>(input.seed));
  for (auto [x, z] : input.chunks)
    world.loadChunk(x, z);
  for (auto &[pos, block] : input.blocks) {
    world.rawSetBlock(pos, block);
    if (isContainerBlockEntityType(blockEntityTypeForBlock(block)))
      ensureContainerBlockEntity(world, pos, block);
  }
  world.primeHeightmaps();
  for (auto [x, z] : input.chunks) {
    const std::uint64_t key =
        (static_cast<std::uint64_t>(static_cast<std::uint32_t>(x)) << 32) |
        static_cast<std::uint32_t>(z);
    if (auto it = input.persistedLights.find(key);
        it != input.persistedLights.end())
      world.setChunkPersistedLight(x, z, it->second);
  }
  // If lighting was enabled before import, loadChunk's pre-write snapshots are
  // superseded by one complete post-import snapshot per chunk (with persisted
  // Anvil light when isLightOn=true).
  world.refreshLightSnapshots();
  importWorldStateTail(world, input.gameTime, input.ticks, input.blockEntities,
                       input.entities);
}

std::vector<PersistentTicketRecord>
loadPersistentTickets(const std::filesystem::path &path) {
  std::vector<PersistentTicketRecord> result;
  if (!std::filesystem::exists(path))
    return result;
  const auto root = nbt::parseRoot(nbt::decompress(file(path), 31));
  if (integer(root.value, "DataVersion") != 4786)
    throw nbt::Error("unsupported chunk_tickets DataVersion");
  const Tag &data = required(root.value, "data", 10);
  if (const Tag *tickets = data.get("tickets")) {
    if (!tickets->isList())
      throw nbt::Error("chunk_tickets data.tickets is not a list");
    for (const Tag &entry : tickets->asList()) {
      if (!entry.isCompound())
        throw nbt::Error("chunk_tickets entry is not a compound");
      const auto &positions = required(entry, "chunk_pos", 11).asInts();
      if (positions.size() != 2)
        throw nbt::Error("chunk_tickets chunk_pos must be IntArray[2]");
      // Level.MAX_LEVEL_SIZE is 30,000,000. Flooring that inclusive block
      // range yields the asymmetric valid chunk range below.
      constexpr int kMinTicketChunkCoordinate = -1875000;
      constexpr int kMaxTicketChunkCoordinate = 1874999;
      if (positions[0] < kMinTicketChunkCoordinate ||
          positions[0] > kMaxTicketChunkCoordinate ||
          positions[1] < kMinTicketChunkCoordinate ||
          positions[1] > kMaxTicketChunkCoordinate)
        throw nbt::Error("chunk_tickets chunk_pos is outside world bounds");
      const auto type = required(entry, "type", 8).asString();
      const TicketType *ticketType = findTicketTypeByName(type);
      if (!ticketType || !ticketType->persist())
        throw nbt::Error("unsupported persistent ticket type: " + type);
      const auto level = required(entry, "level", 3).asNumber();
      if (level < 0 || level > std::numeric_limits<int>::max())
        throw nbt::Error("chunk_tickets level is out of range");
      std::int64_t ticksLeft = 0;
      if (const Tag *ticks = entry.get("ticks_left")) {
        if (!ticks->isLong())
          throw nbt::Error("chunk_tickets ticks_left is not a Long");
        // Persisted countdowns are non-negative in normal 26.1 saves. This
        // also rejects INT64_MIN before any countdown arithmetic.
        if (ticks->asNumber() < 0)
          throw nbt::Error("chunk_tickets ticks_left is negative");
        ticksLeft = ticks->asNumber();
      }
      result.push_back({positions[0], positions[1], type,
                        static_cast<int>(level), ticksLeft});
    }
  }
  // Validate all records before returning; callers can therefore apply as one
  // batch without leaving partially loaded demand.
  return result;
}

namespace {

nbt::RootTag encodePersistentTicketsRoot(
    std::span<const PersistentTicketRecord> tickets) {
  nbt::RootTag root;
  root.name = "";
  root.value = Tag::makeCompound();
  Tag data = Tag::makeCompound();
  std::vector<Tag> list;
  list.reserve(tickets.size());
  for (const PersistentTicketRecord &record : tickets) {
    Tag entry = Tag::makeCompound();
    entry.put("chunk_pos", Tag::makeIntArray({record.x, record.z}));
    entry.put("type", Tag::makeString(record.type));
    entry.put("level", Tag::makeInt(record.level));
    entry.put("ticks_left", Tag::makeLong(record.ticksLeft));
    list.push_back(std::move(entry));
  }
  data.put("tickets", Tag::makeList(10, std::move(list)));
  root.value.put("data", std::move(data));
  root.value.put("DataVersion", Tag::makeInt(4786));
  return root;
}

} // namespace

void savePersistentTickets(const std::filesystem::path &path,
                           std::span<const PersistentTicketRecord> tickets) {
  saved_data::writeGzipNbtAtomic(path, encodePersistentTicketsRoot(tickets));
}

void saveWorldMetadata(const std::filesystem::path &worldDir,
                       const WorldMetadata &metadata) {
  const storage::WorldLayout layout(worldDir);
  bool keepOldBackup = true;
  // Always probe on-disk level.dat before backup rotation so a corrupt primary
  // level.dat can never overwrite a good level.dat_old.
  const auto probe = storage::readLevelDatWithFallback(layout, false);
  if (probe.usedFallback) {
    std::string restoreErr;
    if (!storage::restoreLevelDataFromOld(layout, &restoreErr)) {
      std::cerr << "Warning: could not restore corrupt level.dat from "
                   "level.dat_old before save; preserving existing "
                   "level.dat_old ("
                << restoreErr << ")\n";
      keepOldBackup = false;
    }
  } else if (!probe.root.has_value()) {
    std::error_code ec;
    if (std::filesystem::exists(layout.levelDat(), ec) && !ec) {
      // Primary level.dat exists on disk but is corrupt/unreadable.
      keepOldBackup = false;
    }
  }
  nbt::RootTag rootToSave = metadata.levelRoot;
  if (Tag *data = rootToSave.value.get("Data"); data && data->isCompound()) {
    data->put("version", Tag::makeInt(storage::kRegionFormatAnvil));
  }
  // 先写同目录临时文件，再原子替换，并把替换前的有效 level.dat 保留为 level.dat_old。
  saved_data::writeGzipNbtAtomic(layout.levelDat(), rootToSave,
                                 /*keepOldBackup=*/keepOldBackup);
}

namespace {
Tag makeCompoundTag() { return Tag::makeCompound(); }
void setTag(Tag &parent, std::string key, Tag value) {
  parent.put(std::move(key), std::move(value));
}
Tag makeIntTag(std::int32_t v) { return Tag::makeInt(v); }
Tag makeLongTag(std::int64_t v) { return Tag::makeLong(v); }
Tag makeByteTag(std::int8_t v) { return Tag::makeByte(v); }
Tag makeStringTag(std::string_view s) { return Tag::makeString(s); }
} // namespace

namespace {
nbt::RootTag emptyGameRulesDocument() {
  nbt::RootTag root;
  root.name.clear();
  root.value = Tag::makeCompound();
  root.value.put("DataVersion", Tag::makeInt(4786));
  root.value.put("data", Tag::makeCompound());
  return root;
}
} // namespace

void saveWorldGameRules(const std::filesystem::path &worldDir,
                        const WorldGameRules &rules) {
  const std::filesystem::path path = gameRulesPath(worldDir);
  if (!path.parent_path().empty())
    std::filesystem::create_directories(path.parent_path());
  nbt::RootTag document;
  if (std::filesystem::exists(path)) {
    const auto bytes = file(path);
    const bool gzip =
        bytes.size() >= 2 && bytes[0] == 0x1f && bytes[1] == 0x8b;
    document = nbt::parseRoot(gzip ? nbt::decompress(bytes, 31) : bytes);
    if (integer(document.value, "DataVersion") != 4786)
      throw nbt::Error(
          "unsupported game_rules DataVersion (expected 26.1: 4786)");
  } else {
    document = emptyGameRulesDocument();
  }
  auto &data = const_cast<Tag &>(required(document.value, "data", 10));
  const auto writeBool = [&data](const char *name, bool value) {
    setCompoundField(data, name, makeByteTag(value ? 1 : 0));
  };
  for (const auto &spec : kBoolRuleSpecs)
    writeBool(spec.id, rules.*(spec.field));
  writeBool("minecraft:raids", rules.raids);
  writeBool("minecraft:command_blocks_work", rules.commandBlocksWork);
  writeBool("minecraft:elytra_movement_check", rules.elytraMovementCheck);
  writeBool("minecraft:player_movement_check", rules.playerMovementCheck);
  for (const auto &spec : kIntRuleSpecs) {
    setCompoundField(
        data, spec.id,
        makeIntTag(std::clamp(rules.*(spec.field), spec.minValue, spec.maxValue)));
  }
  setCompoundField(data, "minecraft:fire_spread_radius_around_player",
                   makeIntTag(std::max(-1, rules.fireSpreadRadiusAroundPlayer)));
  // game_rules.dat 是 SavedData：未建模的规则键与顶层未知字段原样保留，
  // 因此这里只覆盖已建模键，不做整体重写。
  saved_data::writeGzipNbtAtomic(path, document);
}

bool ensureWorldDirectory(const std::filesystem::path &worldDir,
                          std::int64_t seed) {
  const storage::WorldLayout layout(worldDir);
  const auto levelPath = layout.levelDat();
  if (std::filesystem::exists(levelPath) ||
      std::filesystem::exists(layout.levelDatOld()))
    return false;

  std::filesystem::create_directories(worldDir / "data" / "minecraft");
  std::filesystem::create_directories(layout.regionDir("minecraft:overworld"));
  std::filesystem::create_directories(layout.regionDir("minecraft:the_nether"));
  std::filesystem::create_directories(layout.regionDir("minecraft:the_end"));

  nbt::RootTag levelRoot;
  levelRoot.name = "";
  levelRoot.value = makeCompoundTag();
  Tag data = makeCompoundTag();
  setTag(data, "DataVersion", makeIntTag(4786));
  setTag(data, "version", makeIntTag(storage::kRegionFormatAnvil));
  setTag(data, "Time", makeLongTag(0));
  const std::string levelName = worldDir.filename().empty()
                                    ? std::string("world")
                                    : worldDir.filename().string();
  setTag(data, "LevelName", makeStringTag(levelName));

  Tag version = makeCompoundTag();
  setTag(version, "Id", makeIntTag(4786));
  setTag(version, "Name", makeStringTag("26.1"));
  setTag(version, "Series", makeStringTag("main"));
  setTag(version, "Snapshot", makeByteTag(0));
  setTag(data, "Version", std::move(version));

  Tag dataPacks = makeCompoundTag();
  Tag enabled = Tag::makeList(8, {makeStringTag("vanilla")});
  Tag disabled = Tag::makeList(8);
  setTag(dataPacks, "Enabled", std::move(enabled));
  setTag(dataPacks, "Disabled", std::move(disabled));
  setTag(data, "DataPacks", std::move(dataPacks));
  setTag(data, "enabled_features",
         Tag::makeList(8, {makeStringTag("minecraft:vanilla")}));

  setTag(levelRoot.value, "Data", std::move(data));
  saved_data::writeGzipNbtAtomic(levelPath, levelRoot);

  nbt::RootTag settingsRoot;
  settingsRoot.name = "";
  settingsRoot.value = makeCompoundTag();
  setTag(settingsRoot.value, "DataVersion", makeIntTag(4786));
  Tag settingsData = makeCompoundTag();
  setTag(settingsData, "seed", makeLongTag(seed));
  setTag(settingsData, "generate_structures", makeByteTag(1));
  setTag(settingsRoot.value, "data", std::move(settingsData));
  storage::normalizeWorldGenSettingsDocument(settingsRoot, seed);

  const auto settingsPath =
      layout.globalSavedData("minecraft", "world_gen_settings");
  saved_data::writeGzipNbtAtomic(settingsPath, settingsRoot);
  return true;
}

std::int64_t obfuscateSeed(std::int64_t seed) noexcept {
  static constexpr std::array<std::uint32_t, 64> kK = {
      0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu,
      0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u, 0xd807aa98u, 0x12835b01u,
      0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u,
      0xc19bf174u, 0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
      0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau, 0x983e5152u,
      0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u,
      0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu,
      0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
      0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u,
      0xd6990624u, 0xf40e3585u, 0x106aa070u, 0x19a4c116u, 0x1e376c08u,
      0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu,
      0x682e6ff3u, 0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
      0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u};

  std::array<std::uint8_t, 64> block{};
  const auto raw = static_cast<std::uint64_t>(seed);
  for (int i = 0; i < 8; ++i)
    block[i] = static_cast<std::uint8_t>((raw >> (8 * i)) & 0xffu);
  block[8] = 0x80u;
  block[63] = 64u; // message length = 64 bits (8 bytes)

  std::array<std::uint32_t, 64> w{};
  for (int i = 0; i < 16; ++i) {
    w[i] = (static_cast<std::uint32_t>(block[i * 4]) << 24) |
           (static_cast<std::uint32_t>(block[i * 4 + 1]) << 16) |
           (static_cast<std::uint32_t>(block[i * 4 + 2]) << 8) |
           static_cast<std::uint32_t>(block[i * 4 + 3]);
  }
  for (int i = 16; i < 64; ++i) {
    const std::uint32_t s0 =
        std::rotr(w[i - 15], 7) ^ std::rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
    const std::uint32_t s1 =
        std::rotr(w[i - 2], 17) ^ std::rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
    w[i] = w[i - 16] + s0 + w[i - 7] + s1;
  }

  std::uint32_t a = 0x6a09e667u;
  std::uint32_t b = 0xbb67ae85u;
  std::uint32_t c = 0x3c6ef372u;
  std::uint32_t d = 0xa54ff53au;
  std::uint32_t e = 0x510e527fu;
  std::uint32_t f = 0x9b05688cu;
  std::uint32_t g = 0x1f83d9abu;
  std::uint32_t h = 0x5be0cd19u;
  for (int i = 0; i < 64; ++i) {
    const std::uint32_t S1 = std::rotr(e, 6) ^ std::rotr(e, 11) ^ std::rotr(e, 25);
    const std::uint32_t ch = (e & f) ^ ((~e) & g);
    const std::uint32_t temp1 = h + S1 + ch + kK[i] + w[i];
    const std::uint32_t S0 = std::rotr(a, 2) ^ std::rotr(a, 13) ^ std::rotr(a, 22);
    const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
    const std::uint32_t temp2 = S0 + maj;
    h = g;
    g = f;
    f = e;
    e = d + temp1;
    d = c;
    c = b;
    b = a;
    a = temp1 + temp2;
  }
  const std::uint32_t h0 = 0x6a09e667u + a;
  const std::uint32_t h1 = 0xbb67ae85u + b;
  // SHA-256 outputs h0,h1 big-endian; Guava HashCode.asLong() reads first 8 bytes little-endian.
  std::uint8_t digest8[8] = {
      static_cast<std::uint8_t>((h0 >> 24) & 0xffu),
      static_cast<std::uint8_t>((h0 >> 16) & 0xffu),
      static_cast<std::uint8_t>((h0 >> 8) & 0xffu),
      static_cast<std::uint8_t>(h0 & 0xffu),
      static_cast<std::uint8_t>((h1 >> 24) & 0xffu),
      static_cast<std::uint8_t>((h1 >> 16) & 0xffu),
      static_cast<std::uint8_t>((h1 >> 8) & 0xffu),
      static_cast<std::uint8_t>(h1 & 0xffu),
  };
  std::uint64_t out = 0;
  for (int i = 0; i < 8; ++i)
    out |= static_cast<std::uint64_t>(digest8[i]) << (8 * i);
  return static_cast<std::int64_t>(out);
}

bool commitWorldSaveBatchAtomic(const std::filesystem::path &worldDir,
                                const AtomicWorldSaveBatch &batch,
                                const AtomicJournalCommitOptions &options) {
  AtomicJournal journal(worldDir);
  if (batch.metadata) {
    const auto raw = nbt::writeRoot(batch.metadata->levelRoot);
    journal.stageFile("level.dat", nbt::compress(raw, 15 + 16),
                      /*keepOldBackup=*/true);
  }
  if (batch.clocks) {
    const std::filesystem::path clocksRel =
        std::filesystem::path("data") / "minecraft" / "world_clocks.dat";
    nbt::RootTag doc;
    if (auto existing = saved_data::readGzipNbt(worldDir / clocksRel)) {
      doc = std::move(*existing);
    } else {
      doc.name.clear();
      doc.value = Tag::makeCompound();
      doc.value.put("DataVersion", Tag::makeInt(4786));
      doc.value.put("data", Tag::makeCompound());
    }
    batch.clocks->saveToDocument(doc);
    journal.stageFile(clocksRel, nbt::compress(nbt::writeRoot(doc), 15 + 16),
                      /*keepOldBackup=*/false);
  }
  if (batch.persistentTickets) {
    const std::filesystem::path ticketsRel =
        std::filesystem::path("data") / "chunk_tickets.dat";
    const auto doc = encodePersistentTicketsRoot(*batch.persistentTickets);
    journal.stageFile(ticketsRel, nbt::compress(nbt::writeRoot(doc), 15 + 16),
                      /*keepOldBackup=*/false);
  }
  for (const auto &fileEntry : batch.extraFiles) {
    journal.stageFile(fileEntry.relativePath, fileEntry.bytes,
                      fileEntry.keepOldBackup);
  }
  for (const auto &chunkEntry : batch.chunkWrites) {
    journal.stageRegionChunk(
        chunkEntry.relativeRegionDir, chunkEntry.chunkX, chunkEntry.chunkZ,
        chunkEntry.nbtBytes, chunkEntry.timestampSeconds, chunkEntry.compression);
  }
  return journal.commit(options);
}

AtomicJournalRecoveryReport
recoverWorldStorage(const std::filesystem::path &worldDir) {
  return AtomicJournal::recover(worldDir);
}

namespace {
std::string normalizeScheduledCallbackType(std::string_view raw) {
  if (raw.empty() || raw == "function" || raw == "minecraft:function")
    return "minecraft:function";
  if (raw == "function_tag" || raw == "minecraft:function_tag")
    return "minecraft:function_tag";
  if (raw.find(':') == std::string_view::npos)
    return "minecraft:" + std::string(raw);
  return std::string(raw);
}
class ScheduledEventsSavedData final : public SavedData {
public:
  std::vector<ScheduledEventEntry> entries;

  void loadFromDocument(const nbt::RootTag &root) override {
    entries.clear();
    const Tag &data = required(root.value, "data", 10);
    const Tag *events = data.get("events");
    if (!events)
      return;
    if (!events->isList())
      throw nbt::Error("scheduled_events data.events is not a list");

    for (const Tag &ev : events->asList()) {
      if (!ev.isCompound())
        throw nbt::Error("scheduled_events entry is not a compound");
      // Java 26.1 TimerQueue.Event.Packed codec uses `id`, `trigger_time`,
      // `callback: {type, id}` (TimerQueue.java:96-107, TimerCallbacks.java:16,
      // FunctionCallback.java:11, FunctionTagCallback.java:13).
      // Also tolerate legacy PascalCase fields if present.
      const Tag *idTag = ev.get("id") ? ev.get("id") : ev.get("Name");
      const Tag *timeTag =
          ev.get("trigger_time") ? ev.get("trigger_time") : ev.get("TriggerTime");
      const Tag *cbTag =
          ev.get("callback") ? ev.get("callback") : ev.get("Callback");
      if (!idTag || !idTag->isString() || !timeTag || !timeTag->isInteger() ||
          !cbTag || !cbTag->isCompound()) {
        throw nbt::Error("scheduled_events entry is missing required fields");
      }
      const Tag *cbTypeTag =
          cbTag->get("type") ? cbTag->get("type") : cbTag->get("Type");
      const Tag *cbIdTag =
          cbTag->get("id") ? cbTag->get("id") : cbTag->get("Name");
      if (!cbTypeTag || !cbTypeTag->isString() || !cbIdTag ||
          !cbIdTag->isString()) {
        throw nbt::Error("scheduled_events callback is missing type or id");
      }
      const std::string normalizedType =
          normalizeScheduledCallbackType(cbTypeTag->asStringView());
      if (normalizedType != "minecraft:function" &&
          normalizedType != "minecraft:function_tag") {
        throw nbt::Error("unsupported scheduled_events callback type: " +
                         normalizedType);
      }

      ScheduledEventEntry entry;
      entry.name = idTag->asString();
      entry.triggerTime = timeTag->asNumber();
      entry.callbackType = normalizedType;
      entry.callbackId = cbIdTag->asString();
      entries.push_back(std::move(entry));
    }
  }

  void saveToDocument(nbt::RootTag &) const override {}
};
} // namespace

bool loadScheduledEventsFile(const std::filesystem::path &worldDir,
                             std::vector<ScheduledEventEntry> &out,
                             std::string *errorOut) {
  out.clear();
  if (errorOut)
    errorOut->clear();
  if (worldDir.empty()) {
    if (errorOut)
      *errorOut = "worldDir is empty";
    return false;
  }
  const auto path = storage::WorldLayout(worldDir).globalSavedData(
      "minecraft", "scheduled_events");
  std::error_code ec;
  if (!std::filesystem::exists(path, ec))
    return true;
  if (ec) {
    if (errorOut)
      *errorOut = ec.message();
    return false;
  }

  try {
    // Route through SavedData::loadFile so missing DataVersion defaults to 1343,
    // numeric DataVersion tags (including DV 4772 from Java's
    // LevelDatToSavedDataFileFix) upgrade cleanly to 4786 via DataFixer, and
    // corrupt/unsupported files recover cleanly to an empty queue with warning.
    ScheduledEventsSavedData saved;
    (void)saved.loadFile(path);
    out = std::move(saved.entries);
    return true;
  } catch (const std::exception &ex) {
    out.clear();
    if (errorOut)
      *errorOut = ex.what();
    std::cerr << "Error loading saved data " << path << ": " << ex.what()
              << '\n';
    return false;
  }
}

bool saveScheduledEventsFile(const std::filesystem::path &worldDir,
                             const std::vector<ScheduledEventEntry> &entries,
                             std::string *errorOut) {
  if (errorOut)
    errorOut->clear();
  if (worldDir.empty()) {
    if (errorOut)
      *errorOut = "worldDir is empty";
    return false;
  }
  try {
    std::vector<Tag> eventTags;
    eventTags.reserve(entries.size());
    for (const ScheduledEventEntry &entry : entries) {
      const std::string normalizedType =
          normalizeScheduledCallbackType(entry.callbackType);
      if (normalizedType != "minecraft:function" &&
          normalizedType != "minecraft:function_tag") {
        throw nbt::Error("unsupported scheduled_events callback type: " +
                         normalizedType);
      }
      Tag callback = Tag::makeCompound();
      callback.put("type", Tag::makeString(normalizedType));
      callback.put("id", Tag::makeString(entry.callbackId));

      Tag ev = Tag::makeCompound();
      ev.put("id", Tag::makeString(entry.name));
      ev.put("trigger_time", Tag::makeLong(entry.triggerTime));
      ev.put("callback", std::move(callback));
      eventTags.push_back(std::move(ev));
    }

    Tag data = Tag::makeCompound();
    data.put("events", Tag::makeList(10, std::move(eventTags)));

    nbt::RootTag doc;
    doc.name.clear();
    doc.value = Tag::makeCompound();
    doc.value.put("DataVersion", Tag::makeInt(4786));
    doc.value.put("data", std::move(data));

    const auto path = storage::WorldLayout(worldDir).globalSavedData(
        "minecraft", "scheduled_events");
    saved_data::writeGzipNbtAtomic(path, doc, /*keepOldBackup=*/false);
    return true;
  } catch (const std::exception &ex) {
    if (errorOut)
      *errorOut = ex.what();
    return false;
  }
}
} // namespace tuff
