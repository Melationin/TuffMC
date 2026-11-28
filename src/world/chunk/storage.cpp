#include "redstone/world/chunk/storage.hpp"
#include "redstone/world/block/entity/containers.hpp"
#include "redstone/world/entity/entity.hpp"
#include "redstone/world/block/entity/piston.hpp"
#include "redstone/world/levelgen/structure.hpp"
#include <algorithm>
#include <atomic>
#include <bit>
#include <climits>
#include <cmath>
#include <cerrno>
#include <cstring>
#include <cstdio>
#include <fstream>
#include <limits>
#include <optional>
#include <lz4.h>
#include <regex>
#include <set>
#include <xxhash.h>
namespace redstone {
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
  if (!p || p->type != type)
    throw nbt::Error(std::string("missing or invalid ") + name);
  return *p;
}
int chunkCoord(int x) {
  int q = x / 16;
  return q - (x % 16 < 0);
}
int integer(const Tag &t, const char *n) {
  return static_cast<int>(required(t, n, 3).number);
}
BlockState state(const Tag &t) {
  const std::string name = required(t, "Name", 8).text;
  std::map<std::string, std::string> properties;
  if (auto p = t.get("Properties")) {
    if (p->type != 10)
      throw nbt::Error("invalid block properties");
    for (auto &[k, v] : p->compound) {
      if (v.type != 8)
        throw nbt::Error("invalid block property");
      properties[k] = v.text;
    }
  }
  return BlockState(name, std::move(properties));
}
double real(const Tag &t) {
  if (t.type != 5 && t.type != 6)
    throw nbt::Error("invalid real number");
  return t.real;
}
Vec3 vec3(const Tag &t, const char *name) {
  auto list = t.get(name);
  if (!list || list->type != 9 || list->list.size() != 3)
    throw nbt::Error(std::string("invalid or missing ") + name);
  return {real(list->list[0]), real(list->list[1]), real(list->list[2])};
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
  if (value->type != 2)
    throw nbt::Error(std::string("invalid ") + name);
  return static_cast<int>(static_cast<std::int16_t>(value->number));
}
int intOr(const Tag &t, const char *name, int fallback) {
  auto value = t.get(name);
  if (!value)
    return fallback;
  if (value->type != 3)
    throw nbt::Error(std::string("invalid ") + name);
  return static_cast<int>(value->number);
}
bool boolOr(const Tag &t, const char *name, bool fallback) {
  auto value = t.get(name);
  if (!value)
    return fallback;
  if (value->type != 1)
    throw nbt::Error(std::string("invalid ") + name);
  return value->number != 0;
}
float floatOr(const Tag &t, const char *name, float fallback) {
  auto value = t.get(name);
  if (!value)
    return fallback;
  if (value->type != 5)
    throw nbt::Error(std::string("invalid ") + name);
  return static_cast<float>(value->real);
}
ItemStack itemStackTag(const Tag &t) {
  auto id = t.get("id");
  if (!id || id->type != 8)
    throw nbt::Error("invalid item id");
  int count = 1;
  if (auto countTag = t.get("count")) {
    if (countTag->type != 3 && countTag->type != 1)
      throw nbt::Error("invalid item count");
    count = static_cast<int>(countTag->number);
  } else if (auto legacyCount = t.get("Count")) {
    if (legacyCount->type != 1)
      throw nbt::Error("invalid item Count");
    count = static_cast<int>(legacyCount->number);
  }
  return itemStack(id->text, count);
}
void applyRotation(Entity &entity, const Tag &tag) {
  entity.yaw = entity.pitch = 0;
  if (auto rotation = tag.get("Rotation"); rotation) {
    if (rotation->type != 9 || rotation->list.size() != 2)
      throw nbt::Error("invalid entity rotation");
    entity.yaw = static_cast<float>(real(rotation->list[0]));
    entity.pitch = static_cast<float>(real(rotation->list[1]));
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
  if (list.type != 9)
    throw nbt::Error("invalid entities");
  for (const auto &entity : list.list) {
    if (entity.type != 10)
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
  if (integer(root, "xPos") != cx || integer(root, "zPos") != cz)
    throw nbt::Error("chunk coordinates do not match region location");
  if (integer(root, "DataVersion") != 4786)
    throw nbt::Error("unsupported chunk DataVersion (expected 26.1: 4786)");
  auto status = required(root, "Status", 8).text;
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
  const bool isLightOn = lightOnTag && lightOnTag->type == 1 && lightOnTag->number != 0;
  PersistedChunkLight persistedLight;
  persistedLight.isLightOn = isLightOn;
  std::array<std::uint16_t, 4096> indices{};
  if (auto sections = root.get("sections")) {
    if (sections->type != 9)
      throw nbt::Error("invalid sections");
    for (auto &sec : sections->list) {
      if (sec.type != 10)
        throw nbt::Error("invalid section");
      auto sy = required(sec, "Y", 1).number;
      if (isLightOn) {
        auto readNibble = [&](const char *key)
            -> std::optional<std::array<std::uint8_t, 2048>> {
          const Tag *t = sec.get(key);
          if (!t)
            return std::nullopt;
          if (t->type != 7 || t->bytes.size() != 2048)
            throw nbt::Error(std::string("invalid ") + key + " nibble array");
          std::array<std::uint8_t, 2048> arr{};
          for (std::size_t i = 0; i < 2048; ++i)
            arr[i] = static_cast<std::uint8_t>(t->bytes[i]);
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
      if (bs->type != 10)
        throw nbt::Error("invalid block_states");
      auto &pal = required(*bs, "palette", 9).list;
      if (pal.empty() || pal.size() > 4096)
        throw nbt::Error("invalid block palette");
      std::vector<BlockState> states;
      states.reserve(pal.size());
      for (auto &e : pal) {
        if (e.type != 10)
          throw nbt::Error("invalid palette entry");
        states.push_back(state(e));
      }
      unsigned bits = std::max(4u, static_cast<unsigned>(std::bit_width(
                                       static_cast<unsigned>(pal.size() - 1))));
      unsigned per = 64 / bits;
      const Tag *data = bs->get("data");
      if (pal.size() > 1 && (!data || data->type != 12 ||
                             data->longs.size() != (4096 + per - 1) / per))
        throw nbt::Error("invalid block state data length");
      if (pal.size() == 1 && data && (data->type != 12 || !data->longs.empty()))
        throw nbt::Error("unexpected single palette data");
      if (pal.size() > 1) {
        const std::uint64_t mask = (std::uint64_t(1) << bits) - 1;
        for (int i = 0; i < 4096; i++) {
          const unsigned index =
              (static_cast<uint64_t>(data->longs[i / per]) >>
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
        structures && structures->type == 10) {
      sink.onStructures(cx, cz, *structures);
    }
  }
  for (auto [name, fluid] :
       {std::pair{"block_ticks", false}, std::pair{"fluid_ticks", true}})
    if (auto ts = root.get(name)) {
      if (ts->type != 9)
        throw nbt::Error("invalid ticks");
      for (auto &t : ts->list) {
        if (t.type != 10)
          throw nbt::Error("invalid tick");
        SavedTickData v{{integer(t, "x"), integer(t, "y"), integer(t, "z")},
                        required(t, "i", 8).text,
                        integer(t, "t"),
                        integer(t, "p"),
                        fluid};
        if (chunkCoord(v.pos.x) == cx && chunkCoord(v.pos.z) == cz)
          sink.ticks.push_back(std::move(v));
      }
    }
  if (auto es = root.get("block_entities")) {
    if (es->type != 9)
      throw nbt::Error("invalid block entities");
    for (auto &e : es->list) {
      if (e.type != 10)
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
bool isSimpleEntity(const std::string &id) {
  auto name = id.find(':') == std::string::npos ? "minecraft:" + id : id;
  return name == "minecraft:item" || name == "minecraft:tnt" ||
         name == "minecraft:falling_block" || name == "minecraft:minecart";
}
void importEntity(World &world, const Tag &tag) {
  auto id = tag.get("id");
  if (!id || id->type != 8)
    throw nbt::Error("invalid entity id");
  if (!isSimpleEntity(id->text))
    // TODO: import the remaining registered entity types (living entities,
    // boats, TNT minecarts, projectiles). They stay in LoadedWorld for
    // reporting and are not converted to entities.
    return;
  auto pos = entityPosition(tag);
  if (!world.isChunkLoaded(chunkCoord(static_cast<int>(std::floor(pos.x))),
                            chunkCoord(static_cast<int>(std::floor(pos.z)))))
    return; // Entity records never create/load terrain chunks.
  if (id->text == "minecraft:item" || id->text == "item") {
    auto itemTag = tag.get("Item");
    ItemStack stack;
    if (itemTag) {
      if (itemTag->type != 10)
        throw nbt::Error("invalid item entity stack");
      stack = itemStackTag(*itemTag);
    }
    if (stack.empty())
      return;
    auto entity = std::make_shared<ItemEntity>(world, pos, stack);
    if (auto uuid = tag.get("UUID");
        uuid && uuid->type == 11 && uuid->ints.size() == 4)
      entity->uuid = {uuid->ints[0], uuid->ints[1], uuid->ints[2],
                      uuid->ints[3]};
    entity->age = shortOr(tag, "Age", 0);
    entity->pickupDelay = shortOr(tag, "PickupDelay", 0);
    entity->health = shortOr(tag, "Health", 5);
    if (auto th = tag.get("Thrower");
        th && th->type == 11 && th->ints.size() == 4)
      entity->thrower = std::array<std::int32_t, 4>{
          th->ints[0], th->ints[1], th->ints[2], th->ints[3]};
    if (auto ow = tag.get("Owner");
        ow && ow->type == 11 && ow->ints.size() == 4)
      entity->owner = std::array<std::int32_t, 4>{
          ow->ints[0], ow->ints[1], ow->ints[2], ow->ints[3]};
    applyRotation(*entity, tag);
    world.addEntity(entity);
    return;
  }
  if (id->text == "minecraft:tnt" || id->text == "tnt") {
    auto entity = std::make_shared<PrimedTnt>(world, pos);
    entity->fuse = shortOr(tag, "fuse", 80);
    if (auto block = tag.get("block_state")) {
      if (block->type != 10)
        throw nbt::Error("invalid tnt block_state");
      entity->blockState = state(*block);
    }
    entity->explosionPower = std::clamp(floatOr(tag, "explosion_power", 4.0f),
                                        0.0f, 128.0f);
    applyRotation(*entity, tag);
    world.addEntity(entity);
    return;
  }
  if (id->text == "minecraft:falling_block" ||
      id->text == "falling_block") {
    auto block = tag.get("BlockState");
    if (!block || block->type != 10)
      throw nbt::Error("invalid falling_block BlockState");
    auto entity =
        std::make_shared<FallingBlockEntity>(world, pos, state(*block));
    entity->time = intOr(tag, "Time", 0);
    entity->dropItem = boolOr(tag, "DropItem", true);
    entity->hurtEntities = boolOr(tag, "HurtEntities", false);
    entity->fallDamagePerDistance = floatOr(tag, "FallHurtAmount", 0.0f);
    entity->fallDamageMax = intOr(tag, "FallHurtMax", 40);
    entity->cancelDrop = boolOr(tag, "CancelDrop", false);
    applyRotation(*entity, tag);
    world.addEntity(entity);
    return;
  }
  if (id->text == "minecraft:minecart" || id->text == "minecart") {
    auto entity = std::make_shared<Minecart>(world, pos);
    entity->flipped = boolOr(tag, "FlippedRotation", false);
    // AbstractMinecart reads/writes firstTick directly as HasTicked despite
    // the counterintuitive name. Do not invert it.
    entity->firstTick = boolOr(tag, "HasTicked", false);
    applyRotation(*entity, tag);
    world.addEntity(entity);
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

namespace {
class TemporaryPath {
public:
  explicit TemporaryPath(std::filesystem::path path)
      : path_(std::move(path)) {}
  ~TemporaryPath() {
    if (!active_)
      return;
    std::error_code ignored;
    std::filesystem::remove(path_, ignored);
  }
  TemporaryPath(const TemporaryPath &) = delete;
  TemporaryPath &operator=(const TemporaryPath &) = delete;
  const std::filesystem::path &path() const { return path_; }
  void release() { active_ = false; }
private:
  std::filesystem::path path_;
  bool active_ = true;
};

TemporaryPath createExclusiveTemp(const std::filesystem::path &target,
                                  std::span<const std::uint8_t> bytes) {
  static std::atomic<std::uint64_t> serial{0};
  const auto base = target.filename().string();
  for (int attempt = 0; attempt < 100; ++attempt) {
    const auto candidate =
        target.parent_path() /
        (base + ".tmp." + std::to_string(serial.fetch_add(1)));
    std::FILE *out = std::fopen(candidate.string().c_str(), "wbx");
    if (!out) {
      if (errno == EEXIST)
        continue;
      throw nbt::Error("cannot create temporary for " + target.string());
    }
    const std::size_t written =
        std::fwrite(bytes.data(), 1, bytes.size(), out);
    const bool flushed = std::fflush(out) == 0;
    const bool closed = std::fclose(out) == 0;
    if (written != bytes.size() || !flushed || !closed) {
      std::error_code ignored;
      std::filesystem::remove(candidate, ignored);
      throw nbt::Error("cannot write temporary for " + target.string());
    }
    return TemporaryPath(candidate);
  }
  throw nbt::Error("cannot allocate exclusive temporary for " +
                   target.string());
}

// The target is never removed before the replacement file is complete.
// Existing temporary names are never truncated or followed: fopen "x" creates
// a fresh same-directory file and fails if the candidate already exists.
void replaceWithGzip(const std::filesystem::path &target,
                     std::span<const std::uint8_t> bytes,
                     const std::filesystem::path *backup = nullptr) {
  TemporaryPath temp = createExclusiveTemp(target, bytes);
  std::error_code ec;
  if (backup && std::filesystem::exists(target)) {
    const auto backupBytes = file(target);
    TemporaryPath backupTemp = createExclusiveTemp(*backup, backupBytes);
    std::filesystem::rename(backupTemp.path(), *backup, ec);
    if (ec)
      throw nbt::Error("cannot replace backup " + backup->string() + ": " +
                       ec.message());
    backupTemp.release();
  }
  std::filesystem::rename(temp.path(), target, ec);
  if (ec)
    throw nbt::Error("cannot replace " + target.string() + ": " +
                     ec.message());
  temp.release();
}
} // namespace

namespace {
constexpr std::array<const char *, 2> kClockNames = {
    "minecraft:overworld", "minecraft:the_end"};
nbt::RootTag emptyWorldClockDocument() {
  nbt::RootTag root;
  root.name.clear();
  root.value.type = 10;
  nbt::Tag version;
  version.type = 3;
  version.number = 4786;
  root.value.compound["DataVersion"] = version;
  root.value.compoundOrder.push_back("DataVersion");
  nbt::Tag data;
  data.type = 10;
  root.value.compound["data"] = std::move(data);
  root.value.compoundOrder.push_back("data");
  return root;
}
void eraseCompoundField(nbt::Tag &compound, const std::string &name) {
  compound.compound.erase(name);
  std::erase(compound.compoundOrder, name);
}
void setCompoundField(nbt::Tag &compound, const std::string &name,
                      nbt::Tag value) {
  if (!compound.compound.contains(name))
    compound.compoundOrder.push_back(name);
  compound.compound[name] = std::move(value);
}
std::int64_t wrappingClockAdd(std::int64_t value, int increment) {
  return static_cast<std::int64_t>(
      static_cast<std::uint64_t>(value) +
      static_cast<std::uint64_t>(static_cast<std::int64_t>(increment)));
}
} // namespace

WorldClocks::WorldClocks() : document_(emptyWorldClockDocument()) {}

WorldClocks WorldClocks::load(const std::filesystem::path &path) {
  WorldClocks result;
  if (!std::filesystem::exists(path))
    return result;
  const auto bytes = file(path);
  const bool gzip =
      bytes.size() >= 2 && bytes[0] == 0x1f && bytes[1] == 0x8b;
  // SavedDataStorage accepts both a compressed SavedData stream and an
  // uncompressed NBT stream. New writes always use the official gzip form.
  const auto raw = gzip ? nbt::decompress(bytes, 31) : bytes;
  result.document_ = nbt::parseRoot(raw);
  const auto &root = result.document_.value;
  if (integer(root, "DataVersion") != 4786)
    throw nbt::Error(
        "unsupported world_clocks DataVersion (expected 26.1: 4786)");
  auto &data = const_cast<nbt::Tag &>(required(root, "data", 10));
  for (std::size_t i = 0; i < kClockNames.size(); ++i) {
    const nbt::Tag *clock = data.get(kClockNames[i]);
    if (!clock)
      continue;
    if (clock->type != 10)
      throw nbt::Error(std::string("invalid world clock ") + kClockNames[i]);
    WorldClockState state;
    state.totalTicks = required(*clock, "total_ticks", 4).number;
    if (const nbt::Tag *partial = clock->get("partial_tick")) {
      if (partial->type != 5)
        throw nbt::Error(std::string("invalid partial_tick for ") +
                         kClockNames[i]);
      state.partialTick = static_cast<float>(partial->real);
      if (!std::isfinite(state.partialTick))
        throw nbt::Error(std::string("non-finite partial_tick for ") +
                         kClockNames[i]);
    }
    if (const nbt::Tag *rate = clock->get("rate")) {
      if (rate->type != 5)
        throw nbt::Error(std::string("invalid rate for ") + kClockNames[i]);
      state.rate = static_cast<float>(rate->real);
      if (!std::isfinite(state.rate) || state.rate <= 0.0f)
        throw nbt::Error(std::string("non-positive rate for ") +
                         kClockNames[i]);
    }
    if (const nbt::Tag *paused = clock->get("paused")) {
      if (paused->type != 1 ||
          (paused->number != 0 && paused->number != 1))
        throw nbt::Error(std::string("invalid paused for ") + kClockNames[i]);
      state.paused = paused->number != 0;
    }
    result.states_[i] = state;
  }
  return result;
}

const WorldClockState &
WorldClocks::state(BuiltinWorldClock clock) const {
  return states_[static_cast<std::size_t>(clock)];
}

bool WorldClocks::setClock(BuiltinWorldClock clock,
                           const WorldClockState &state) {
  if (!std::isfinite(state.partialTick) ||
      !std::isfinite(state.rate) || state.rate <= 0.0f)
    throw nbt::Error("invalid world clock state");
  auto &current = states_[static_cast<std::size_t>(clock)];
  if (current.totalTicks == state.totalTicks &&
      current.partialTick == state.partialTick &&
      current.rate == state.rate && current.paused == state.paused)
    return false;
  current = state;
  dirty_ = true;
  return true;
}

void WorldClocks::tick(bool runsNormally, bool advanceTime) {
  if (!runsNormally || !advanceTime)
    return;
  for (WorldClockState &clock : states_) {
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

bool WorldClocks::saveIfDirty(const std::filesystem::path &path) {
  if (!dirty_)
    return false;
  auto &root = document_.value;
  auto &data = const_cast<nbt::Tag &>(required(root, "data", 10));
  for (std::size_t i = 0; i < kClockNames.size(); ++i) {
    nbt::Tag *clock = data.get(kClockNames[i]);
    if (!clock) {
      nbt::Tag created;
      created.type = 10;
      setCompoundField(data, kClockNames[i], std::move(created));
      clock = data.get(kClockNames[i]);
    }
    if (clock->type != 10)
      throw nbt::Error(std::string("invalid world clock ") + kClockNames[i]);
    const WorldClockState &state = states_[i];
    nbt::Tag total;
    total.type = 4;
    total.number = state.totalTicks;
    setCompoundField(*clock, "total_ticks", std::move(total));
    if (state.partialTick == 0.0f) {
      eraseCompoundField(*clock, "partial_tick");
    } else {
      nbt::Tag partial;
      partial.type = 5;
      partial.real = static_cast<double>(state.partialTick);
      setCompoundField(*clock, "partial_tick", std::move(partial));
    }
    if (state.rate == 1.0f) {
      eraseCompoundField(*clock, "rate");
    } else {
      nbt::Tag rate;
      rate.type = 5;
      rate.real = static_cast<double>(state.rate);
      setCompoundField(*clock, "rate", std::move(rate));
    }
    if (!state.paused) {
      eraseCompoundField(*clock, "paused");
    } else {
      nbt::Tag paused;
      paused.type = 1;
      paused.number = 1;
      setCompoundField(*clock, "paused", std::move(paused));
    }
  }
  const auto encoded = nbt::compress(nbt::writeRoot(document_), 31);
  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);
  if (ec)
    throw nbt::Error("cannot create world_clocks directory: " + ec.message());
  replaceWithGzip(path, encoded);
  dirty_ = false;
  return true;
}

namespace {

bool readOptionalBoolTag(const Tag &compound, const char *key,
                         bool defaultValue) {
  const Tag *tag = compound.get(key);
  if (!tag)
    return defaultValue;
  if (tag->type != 1 || (tag->number != 0 && tag->number != 1))
    throw nbt::Error(std::string("invalid boolean tag ") + key);
  return tag->number != 0;
}

bool readRequiredBoolTag(const Tag &compound, const char *key) {
  const Tag &tag = required(compound, key, 1);
  if (tag.number != 0 && tag.number != 1)
    throw nbt::Error(std::string("invalid boolean tag ") + key);
  return tag.number != 0;
}

DimensionTypeSpec parseDimensionTypeCompound(const Tag &tag,
                                             const std::string &typeId) {
  DimensionTypeSpec spec;
  spec.id = typeId;
  spec.defaultClock.clear();
  spec.netherPortalSpawnsPiglins = false;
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
    if (infiniburn->type != 8)
      throw nbt::Error("invalid infiniburn");
    std::string_view rawTag = infiniburn->text;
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
    if (clock->type != 8)
      throw nbt::Error("invalid default_clock");
    try {
      spec.defaultClock = normalizeDimensionId(clock->text);
    } catch (const std::invalid_argument &e) {
      throw nbt::Error(e.what());
    }
  }
  if (const Tag *attrs = tag.get("attributes")) {
    if (attrs->type != 10)
      throw nbt::Error("invalid dimension attributes");
    const auto readAttrBool = [&](const char *namespaced, const char *bare,
                                  bool &out) {
      if (attrs->get(namespaced))
        out = readOptionalBoolTag(*attrs, namespaced, out);
      else if (attrs->get(bare))
        out = readOptionalBoolTag(*attrs, bare, out);
    };
    readAttrBool("minecraft:gameplay/water_evaporates",
                 "gameplay/water_evaporates", spec.waterEvaporates);
    readAttrBool("minecraft:gameplay/fast_lava", "gameplay/fast_lava",
                 spec.fastLava);
    readAttrBool("minecraft:gameplay/nether_portal_spawns_piglin",
                 "gameplay/nether_portal_spawns_piglin",
                 spec.netherPortalSpawnsPiglins);
    if (const Tag *skyLight = attrs->get("minecraft:gameplay/sky_light_level"))
      spec.defaultBaseSkyLightLevel = static_cast<float>(real(*skyLight));
    else if (const Tag *skyLightBare = attrs->get("gameplay/sky_light_level"))
      spec.defaultBaseSkyLightLevel = static_cast<float>(real(*skyLightBare));
  }
  try {
    validateDimensionType(spec);
  } catch (const std::invalid_argument &e) {
    throw nbt::Error(e.what());
  }
  return spec;
}

std::vector<DimensionStem>
parseDimensionsCompound(const Tag &dimensionsTag) {
  if (dimensionsTag.type != 10)
    throw nbt::Error("invalid dimensions compound");
  std::vector<DimensionStem> out;
  for (const auto &[rawKey, stemTag] : dimensionsTag.compound) {
    if (stemTag.type != 10)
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
    if (typeTag->type == 8) {
      try {
        stem.typeId = normalizeDimensionId(typeTag->text);
      } catch (const std::invalid_argument &e) {
        throw nbt::Error(e.what());
      }
      const auto builtin = findBuiltinDimensionType(stem.typeId);
      if (!builtin)
        throw nbt::Error("unsupported builtin dimension type " + stem.typeId);
      stem.type = *builtin;
    } else if (typeTag->type == 10) {
      stem.typeId = dimId;
      stem.type = parseDimensionTypeCompound(*typeTag, dimId);
    } else {
      throw nbt::Error("invalid dimension type tag for " + dimId);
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
    if (tag->type == 8) {
      value = tag->text == "true";
      return true;
    }
    if (tag->type == 1) {
      if (tag->number != 0 && tag->number != 1)
        throw nbt::Error(std::string("invalid legacy game rule ") + name);
      value = tag->number != 0;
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
    if (tag->type == 3) {
      value = std::max(minValue, static_cast<int>(tag->number));
      return true;
    }
    if (tag->type == 8) {
      // `GameRuleRegistryFix.convertInteger` 的等价实现：旧存档把整数规则也存成字符串。
      // 解析失败视为存档畸形并报错（原版会保留旧字符串，导致随后 `Codec.INT` 解码失败）。
      try {
        value = std::max(minValue, std::stoi(tag->text));
      } catch (const std::exception &) {
        throw nbt::Error(std::string("invalid legacy game rule ") + name);
      }
      return true;
    }
    throw nbt::Error(std::string("invalid legacy game rule ") + name);
  }
  return false;
}

} // namespace

std::filesystem::path gameRulesPath(const std::filesystem::path &worldDir) {
  return worldDir / "data" / "minecraft" / "game_rules.dat";
}

WorldGameRules loadWorldGameRulesFromLevel(const nbt::RootTag &levelRoot) {
  WorldGameRules result;
  const Tag *data = levelRoot.value.get("Data");
  if (!data || data->type != 10)
    return result;
  // 26.1 filefix 之后的内联键是 `game_rules`（键名已命名空间化）；filefix 之前是 `GameRules`。
  const Tag *rules = data->get("game_rules");
  if (!rules || rules->type != 10)
    rules = data->get("GameRules");
  if (!rules || rules->type != 10)
    return result;
  (void)readLegacyRuleBool(*rules, {"minecraft:advance_time", "doDaylightCycle"},
                           result.advanceTime);
  (void)readLegacyRuleBool(*rules,
                           {"minecraft:advance_weather", "doWeatherCycle"},
                           result.advanceWeather);
  if (readLegacyRuleInt(
          *rules,
          {"minecraft:max_snow_accumulation_height", "snowAccumulationHeight"},
          result.maxSnowAccumulationHeight, 0)) {
    result.maxSnowAccumulationHeight =
        std::min(result.maxSnowAccumulationHeight, 8);
  }
  (void)readLegacyRuleBool(*rules, {"minecraft:tnt_explodes", "tntExplodes"},
                           result.tntExplodes);
  (void)readLegacyRuleBool(
      *rules, {"minecraft:water_source_conversion", "waterSourceConversion"},
      result.waterSourceConversion);
  (void)readLegacyRuleBool(
      *rules, {"minecraft:lava_source_conversion", "lavaSourceConversion"},
      result.lavaSourceConversion);
  (void)readLegacyRuleInt(*rules,
                          {"minecraft:random_tick_speed", "randomTickSpeed"},
                          result.randomTickSpeed, 0);
  (void)readLegacyRuleBool(*rules, {"minecraft:spawn_mobs", "doMobSpawning"},
                           result.spawnMobs);
  (void)readLegacyRuleBool(*rules,
                           {"minecraft:spawn_monsters", "spawnMonsters"},
                           result.spawnMonsters);
  // GameRuleRegistryFix：doPatrolSpawning -> minecraft:spawn_patrols、
  // doInsomnia -> minecraft:spawn_phantoms、doTraderSpawning ->
  // minecraft:spawn_wandering_traders。
  (void)readLegacyRuleBool(*rules,
                           {"minecraft:spawn_patrols", "doPatrolSpawning"},
                           result.spawnPatrols);
  (void)readLegacyRuleBool(*rules,
                           {"minecraft:spawn_phantoms", "doInsomnia"},
                           result.spawnPhantoms);
  (void)readLegacyRuleBool(
      *rules, {"minecraft:spawn_wandering_traders", "doTraderSpawning"},
      result.spawnWanderingTraders);
  (void)readLegacyRuleInt(
      *rules,
      {"minecraft:players_nether_portal_default_delay",
       "playersNetherPortalDefaultDelay"},
      result.playersNetherPortalDefaultDelay, 0);
  (void)readLegacyRuleInt(
      *rules,
      {"minecraft:players_nether_portal_creative_delay",
       "playersNetherPortalCreativeDelay"},
      result.playersNetherPortalCreativeDelay, 0);
  (void)readLegacyRuleBool(*rules, {"minecraft:block_drops", "doTileDrops"},
                           result.blockDrops);
  (void)readLegacyRuleBool(*rules, {"minecraft:mob_drops", "doMobLoot"},
                           result.mobDrops);
  (void)readLegacyRuleBool(
      *rules,
      {"minecraft:block_explosion_drop_decay", "blockExplosionDropDecay"},
      result.blockExplosionDropDecay);
  (void)readLegacyRuleBool(
      *rules, {"minecraft:keep_inventory", "keepInventory"},
      result.keepInventory);
  return result;
}

WorldGameRules loadWorldGameRules(const std::filesystem::path &path,
                                 const nbt::RootTag &legacyLevelRoot) {
  if (std::filesystem::exists(path))
    return loadWorldGameRules(path);
  return loadWorldGameRulesFromLevel(legacyLevelRoot);
}

WorldGameRules loadWorldGameRules(const std::filesystem::path &path) {
  WorldGameRules result;
  if (!std::filesystem::exists(path))
    return result;
  auto root = nbt::parse(nbt::decompress(file(path), 31));
  if (integer(root, "DataVersion") != 4786)
    throw nbt::Error(
        "unsupported game_rules DataVersion (expected 26.1: 4786)");
  const Tag &data = required(root, "data", 10);
  const auto readBool = [&](const char *name, bool &value) {
    const Tag *tag = data.get(name);
    if (!tag)
      return;
    if (tag->type != 1 || (tag->number != 0 && tag->number != 1))
      throw nbt::Error(std::string("invalid game rule ") + name);
    value = tag->number != 0;
  };
  readBool("minecraft:advance_time", result.advanceTime);
  readBool("minecraft:advance_weather", result.advanceWeather);
  if (const Tag *snowHeight =
          data.get("minecraft:max_snow_accumulation_height")) {
    if (snowHeight->type != 3 || snowHeight->number < 0 ||
        snowHeight->number > 8)
      throw nbt::Error(
          "invalid game rule minecraft:max_snow_accumulation_height");
    result.maxSnowAccumulationHeight = static_cast<int>(snowHeight->number);
  }
  readBool("minecraft:tnt_explodes", result.tntExplodes);
  readBool("minecraft:water_source_conversion",
           result.waterSourceConversion);
  readBool("minecraft:lava_source_conversion",
           result.lavaSourceConversion);
  readBool("minecraft:spawn_mobs", result.spawnMobs);
  readBool("minecraft:spawn_monsters", result.spawnMonsters);
  readBool("minecraft:spawn_patrols", result.spawnPatrols);
  readBool("minecraft:spawn_phantoms", result.spawnPhantoms);
  readBool("minecraft:spawn_wandering_traders",
           result.spawnWanderingTraders);
  readBool("minecraft:keep_inventory", result.keepInventory);
  if (const Tag *tickSpeed = data.get("minecraft:random_tick_speed")) {
    if (tickSpeed->type != 3 || tickSpeed->number < 0)
      throw nbt::Error("invalid game rule minecraft:random_tick_speed");
    result.randomTickSpeed = static_cast<int>(tickSpeed->number);
  }
  if (const Tag *portalDefaultDelay =
          data.get("minecraft:players_nether_portal_default_delay")) {
    if (portalDefaultDelay->type != 3 || portalDefaultDelay->number < 0)
      throw nbt::Error(
          "invalid game rule minecraft:players_nether_portal_default_delay");
    result.playersNetherPortalDefaultDelay =
        static_cast<int>(portalDefaultDelay->number);
  }
  if (const Tag *portalCreativeDelay =
          data.get("minecraft:players_nether_portal_creative_delay")) {
    if (portalCreativeDelay->type != 3 || portalCreativeDelay->number < 0)
      throw nbt::Error(
          "invalid game rule minecraft:players_nether_portal_creative_delay");
    result.playersNetherPortalCreativeDelay =
        static_cast<int>(portalCreativeDelay->number);
  }
  return result;
}

WorldMetadata loadWorldMetadata(const std::filesystem::path &worldDir) {
  WorldMetadata result;
  auto level = file(worldDir / "level.dat");
  result.levelRoot = nbt::parseRoot(nbt::decompress(level, 15 + 16));
  auto &root = result.levelRoot;
  auto &data = root.value;
  auto &dataTag = const_cast<Tag &>(required(data, "Data", 10));
  if (integer(dataTag, "DataVersion") != 4786)
    throw nbt::Error("unsupported world DataVersion (expected 26.1: 4786)");
  result.gameTime = required(dataTag, "Time", 4).number;
  if (const Tag *ds = dataTag.get("difficulty_settings");
      ds && ds->type == 10) {
    if (const Tag *diff = ds->get("difficulty"); diff && diff->type == 8) {
      if (diff->text == "peaceful")
        result.difficulty = Difficulty::Peaceful;
      else if (diff->text == "easy")
        result.difficulty = Difficulty::Easy;
      else if (diff->text == "hard")
        result.difficulty = Difficulty::Hard;
      else
        result.difficulty = Difficulty::Normal;
    }
    if (const Tag *locked = ds->get("locked"); locked && locked->type == 1)
      result.difficultyLocked = locked->number != 0;
  } else if (const Tag *legacyDiff = dataTag.get("Difficulty");
             legacyDiff && legacyDiff->type >= 1 && legacyDiff->type <= 3) {
    const int id = std::clamp<int>(static_cast<int>(legacyDiff->number), 0, 3);
    result.difficulty = static_cast<Difficulty>(id);
    if (const Tag *locked = dataTag.get("DifficultyLocked");
        locked && locked->type == 1)
      result.difficultyLocked = locked->number != 0;
  }
  if (const Tag *spawnTag = dataTag.get("spawn");
      spawnTag && spawnTag->type == 10) {
    if (const Tag *posTag = spawnTag->get("pos");
        posTag && posTag->type == 11 && posTag->ints.size() == 3) {
      result.spawnPos =
          Pos{posTag->ints[0], posTag->ints[1], posTag->ints[2]};
    }
    if (const Tag *dimTag = spawnTag->get("dimension");
        dimTag && dimTag->type == 8 && !dimTag->text.empty()) {
      result.spawnDimension = normalizeDimensionId(dimTag->text);
    }
  } else {
    const Tag *sx = dataTag.get("SpawnX");
    const Tag *sy = dataTag.get("SpawnY");
    const Tag *sz = dataTag.get("SpawnZ");
    if (sx && sy && sz && sx->type == 3 && sy->type == 3 && sz->type == 3) {
      result.spawnPos = Pos{static_cast<int>(sx->number),
                            static_cast<int>(sy->number),
                            static_cast<int>(sz->number)};
    }
    if (const Tag *dimTag = dataTag.get("SpawnDimension");
        dimTag && dimTag->type == 8 && !dimTag->text.empty()) {
      result.spawnDimension = normalizeDimensionId(dimTag->text);
    }
  }
  const auto settingsPath =
      worldDir / "data" / "minecraft" / "world_gen_settings.dat";
  if (std::filesystem::exists(settingsPath)) {
    auto settings = nbt::parse(nbt::decompress(file(settingsPath), 31));
    if (integer(settings, "DataVersion") != 4786)
      throw nbt::Error(
          "unsupported world generation DataVersion (expected 26.1: 4786)");
    const Tag &settingsData = required(settings, "data", 10);
    result.seed = required(settingsData, "seed", 4).number;
    if (const Tag *dims = settingsData.get("dimensions"))
      result.dimensions = parseDimensionsCompound(*dims);
  } else if (auto settings = dataTag.get("WorldGenSettings")) {
    result.seed = required(*settings, "seed", 4).number;
    if (const Tag *dims = settings->get("dimensions"))
      result.dimensions = parseDimensionsCompound(*dims);
  }
  result.clearWeatherTime = intOr(dataTag, "clearWeatherTime", 0);
  result.rainTime = intOr(dataTag, "rainTime", 0);
  result.thunderTime = intOr(dataTag, "thunderTime", 0);
  result.raining = boolOr(dataTag, "raining", false);
  result.thundering = boolOr(dataTag, "thundering", false);
  const bool hasLevelWeather =
      dataTag.get("clearWeatherTime") || dataTag.get("rainTime") ||
      dataTag.get("thunderTime") || dataTag.get("raining") ||
      dataTag.get("thundering");
  const auto weatherPath = worldDir / "data" / "minecraft" / "weather.dat";
  if (!hasLevelWeather && std::filesystem::exists(weatherPath)) {
    const auto bytes = file(weatherPath);
    const bool gzip = bytes.size() >= 2 && bytes[0] == 0x1f && bytes[1] == 0x8b;
    auto weatherRoot =
        nbt::parseRoot(gzip ? nbt::decompress(bytes, 31) : bytes);
    if (integer(weatherRoot.value, "DataVersion") != 4786)
      throw nbt::Error("unsupported weather DataVersion (expected 26.1: 4786)");
    const Tag &wData = required(weatherRoot.value, "data", 10);
    result.clearWeatherTime = intOr(wData, "clear_weather_time", 0);
    result.rainTime = intOr(wData, "rain_time", 0);
    result.thunderTime = intOr(wData, "thunder_time", 0);
    result.raining = boolOr(wData, "raining", false);
    result.thundering = boolOr(wData, "thundering", false);
  }
  if (result.dimensions.empty())
    result.dimensions = discoverFallbackDimensions(worldDir);
  result.gameRules = loadWorldGameRules(gameRulesPath(worldDir), root);
  result.worldClocks =
      WorldClocks::load(worldDir / "data" / "minecraft" / "world_clocks.dat");
  return result;
}

WorldDataPackSelection selectWorldDataPacks(const std::filesystem::path &worldDir,
                                            const nbt::RootTag &levelRoot) {
  WorldDataPackSelection result;
  const Tag *data = levelRoot.value.get("Data");
  const Tag *packs = data && data->type == 10 ? data->get("DataPacks") : nullptr;
  if (!packs) return result; // DataPackConfig.DEFAULT enables only vanilla.
  const Tag *enabled = packs->type == 10 ? packs->get("Enabled") : nullptr;
  if (!enabled || enabled->type != 9 ||
      (enabled->listElementType != 8 && !enabled->list.empty())) {
    // TODO: Match the codec's partial-error handling for malformed DataPacks.
    result.diagnostics.push_back("malformed level.dat DataPacks; using vanilla tags");
    return result;
  }
  for (const Tag &entry : enabled->list) {
    if (entry.type != 8) {
      result.diagnostics.push_back("malformed enabled data pack entry");
      continue;
    }
    const std::string &id = entry.text;
    if (id == "vanilla") continue; // Already included as the base layer.
    if (!id.starts_with("file/")) {
      // TODO: Discover built-in feature packs and other repository providers.
      result.diagnostics.push_back("unsupported enabled data pack provider: " + id);
      continue;
    }
    const std::string name = id.substr(5);
    if (name.empty() || name == "." || name == ".." ||
        name.find_first_of("/\\") != std::string::npos ||
        name.find(':') != std::string::npos) {
      result.diagnostics.push_back("invalid enabled data pack id: " + id);
      continue;
    }
    auto path = worldDir / "datapacks" / std::filesystem::u8path(name);
    if (!std::filesystem::exists(path)) {
      result.diagnostics.push_back("enabled data pack not found: " + id);
      continue;
    }
    result.paths.push_back(std::move(path));
  }
  return result;
}

void setWorldMetadataTime(WorldMetadata &metadata, std::int64_t gameTime) {
  Tag *data = metadata.levelRoot.value.get("Data");
  if (!data || data->type != 10)
    throw nbt::Error("level.dat Data root is missing");
  Tag *time = data->get("Time");
  if (!time || time->type != 4)
    throw nbt::Error("level.dat Data.Time is missing");
  time->number = gameTime;
  metadata.gameTime = gameTime;
}

void setWorldMetadataDifficulty(WorldMetadata &metadata,
                                Difficulty difficulty) {
  metadata.difficulty = difficulty;
  Tag *data = metadata.levelRoot.value.get("Data");
  if (!data || data->type != 10)
    return;
  Tag ds;
  ds.type = 10;
  if (const Tag *existing = data->get("difficulty_settings");
      existing && existing->type == 10) {
    ds = *existing;
  }
  Tag diffTag;
  diffTag.type = 8;
  switch (difficulty) {
  case Difficulty::Peaceful:
    diffTag.text = "peaceful";
    break;
  case Difficulty::Easy:
    diffTag.text = "easy";
    break;
  case Difficulty::Normal:
    diffTag.text = "normal";
    break;
  case Difficulty::Hard:
    diffTag.text = "hard";
    break;
  }
  setCompoundField(ds, "difficulty", std::move(diffTag));
  if (!ds.get("locked")) {
    Tag lockedTag;
    lockedTag.type = 1;
    lockedTag.number = metadata.difficultyLocked ? 1 : 0;
    setCompoundField(ds, "locked", std::move(lockedTag));
  }
  setCompoundField(*data, "difficulty_settings", std::move(ds));
}

void setWorldMetadataSpawn(WorldMetadata &metadata, Pos pos,
                           std::string_view dimensionId) {
  metadata.spawnPos = pos;
  metadata.spawnDimension = dimensionId.empty()
                                ? std::string("minecraft:overworld")
                                : normalizeDimensionId(dimensionId);
  Tag *data = metadata.levelRoot.value.get("Data");
  if (!data || data->type != 10)
    return;
  Tag spawnTag;
  spawnTag.type = 10;
  if (const Tag *existing = data->get("spawn");
      existing && existing->type == 10) {
    spawnTag = *existing;
  }
  Tag posTag;
  posTag.type = 11;
  posTag.ints = {pos.x, pos.y, pos.z};
  setCompoundField(spawnTag, "pos", std::move(posTag));
  Tag dimTag;
  dimTag.type = 8;
  dimTag.text = metadata.spawnDimension;
  setCompoundField(spawnTag, "dimension", std::move(dimTag));
  if (!spawnTag.get("yaw")) {
    Tag yawTag;
    yawTag.type = 5;
    yawTag.real = 0.0;
    setCompoundField(spawnTag, "yaw", std::move(yawTag));
  }
  if (!spawnTag.get("pitch")) {
    Tag pitchTag;
    pitchTag.type = 5;
    pitchTag.real = 0.0;
    setCompoundField(spawnTag, "pitch", std::move(pitchTag));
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
  if (!data || data->type != 10)
    return;
  Tag clearTag;
  clearTag.type = 3;
  clearTag.number = clearWeatherTime;
  setCompoundField(*data, "clearWeatherTime", std::move(clearTag));
  Tag rainTimeTag;
  rainTimeTag.type = 3;
  rainTimeTag.number = rainTime;
  setCompoundField(*data, "rainTime", std::move(rainTimeTag));
  Tag thunderTimeTag;
  thunderTimeTag.type = 3;
  thunderTimeTag.number = thunderTime;
  setCompoundField(*data, "thunderTime", std::move(thunderTimeTag));
  Tag rainingTag;
  rainingTag.type = 1;
  rainingTag.number = raining ? 1 : 0;
  setCompoundField(*data, "raining", std::move(rainingTag));
  Tag thunderingTag;
  thunderingTag.type = 1;
  thunderingTag.number = thundering ? 1 : 0;
  setCompoundField(*data, "thundering", std::move(thunderingTag));
}

namespace {
struct AnvilLevelHeader {
  std::int64_t gameTime = 0;
  std::int64_t seed = 0;
};
AnvilLevelHeader readAnvilLevelHeader(const std::filesystem::path &worldDir) {
  AnvilLevelHeader header;
  auto level = file(worldDir / "level.dat");
  auto root = nbt::parse(nbt::decompress(level, 15 + 16));
  auto &data = required(root, "Data", 10);
  if (integer(data, "DataVersion") != 4786)
    throw nbt::Error("unsupported world DataVersion (expected 26.1: 4786)");
  header.gameTime = required(data, "Time", 4).number;
  // 26.1 moved WorldGenSettings into namespaced SavedData. The old embedded
  // compound is accepted as a compatibility fallback for synthetic fixtures.
  const auto settingsPath = worldDir / "data" / "minecraft" / "world_gen_settings.dat";
  if (std::filesystem::exists(settingsPath)) {
    auto settings = nbt::parse(nbt::decompress(file(settingsPath), 31));
    if (integer(settings, "DataVersion") != 4786)
      throw nbt::Error("unsupported world generation DataVersion (expected 26.1: 4786)");
    header.seed = required(required(settings, "data", 10), "seed", 4).number;
  } else if (auto settings = data.get("WorldGenSettings"))
    header.seed = required(*settings, "seed", 4).number;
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
                  if (integer(tag, "DataVersion") != 4786)
                    throw nbt::Error("unsupported entity DataVersion (expected 26.1: 4786)");
                  const auto &pos = required(tag, "Position", 11).ints;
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
    if (!id || id->type != 8 || id->text.empty())
      continue;
    const Pos bePos{integer(tag, "x"), integer(tag, "y"), integer(tag, "z")};
    if (!world.isLoaded(bePos))
      continue;
    const BlockState currentState = world.getBlock(bePos);
    const BlockEntityType beType = blockEntityTypeById(id->text);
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
    if (id && id->type == 8 && isSimpleEntity(id->text)) {
      if (auto uuid = tag.get("UUID"); uuid && uuid->type == 11 && uuid->ints.size() == 4) {
        key = std::array<std::int32_t, 4>{uuid->ints[0], uuid->ints[1],
                                        uuid->ints[2], uuid->ints[3]};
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
    if (tickets->type != 9)
      throw nbt::Error("chunk_tickets data.tickets is not a list");
    for (const Tag &entry : tickets->list) {
      if (entry.type != 10)
        throw nbt::Error("chunk_tickets entry is not a compound");
      const auto &positions = required(entry, "chunk_pos", 11).ints;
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
      const auto &type = required(entry, "type", 8).text;
      const TicketType *ticketType = findTicketTypeByName(type);
      if (!ticketType || !ticketType->persist())
        throw nbt::Error("unsupported persistent ticket type: " + type);
      const auto level = required(entry, "level", 3).number;
      if (level < 0 || level > std::numeric_limits<int>::max())
        throw nbt::Error("chunk_tickets level is out of range");
      std::int64_t ticksLeft = 0;
      if (const Tag *ticks = entry.get("ticks_left")) {
        if (ticks->type != 4)
          throw nbt::Error("chunk_tickets ticks_left is not a Long");
        // Persisted countdowns are non-negative in normal 26.1 saves. This
        // also rejects INT64_MIN before any countdown arithmetic.
        if (ticks->number < 0)
          throw nbt::Error("chunk_tickets ticks_left is negative");
        ticksLeft = ticks->number;
      }
      result.push_back({positions[0], positions[1], type,
                        static_cast<int>(level), ticksLeft});
    }
  }
  // Validate all records before returning; callers can therefore apply as one
  // batch without leaving partially loaded demand.
  return result;
}

void savePersistentTickets(const std::filesystem::path &path,
                           std::span<const PersistentTicketRecord> tickets) {
  nbt::RootTag root;
  root.name = "";
  root.value.type = 10;
  Tag &data = root.value.compound["data"];
  data.type = 10;
  root.value.compoundOrder.push_back("data");
  Tag version;
  version.type = 3;
  version.number = 4786;
  root.value.compound["DataVersion"] = std::move(version);
  root.value.compoundOrder.push_back("DataVersion");
  Tag list;
  list.type = 9;
  list.listElementType = 10;
  for (const PersistentTicketRecord &record : tickets) {
    Tag entry;
    entry.type = 10;
    Tag pos;
    pos.type = 11;
    pos.ints = {record.x, record.z};
    entry.compound["chunk_pos"] = std::move(pos);
    entry.compoundOrder.push_back("chunk_pos");
    Tag type;
    type.type = 8;
    type.text = record.type;
    entry.compound["type"] = std::move(type);
    entry.compoundOrder.push_back("type");
    Tag level;
    level.type = 3;
    level.number = record.level;
    entry.compound["level"] = std::move(level);
    entry.compoundOrder.push_back("level");
    Tag ticksLeft;
    ticksLeft.type = 4;
    ticksLeft.number = record.ticksLeft;
    entry.compound["ticks_left"] = std::move(ticksLeft);
    entry.compoundOrder.push_back("ticks_left");
    list.list.push_back(std::move(entry));
  }
  data.compound["tickets"] = std::move(list);
  data.compoundOrder.push_back("tickets");
  const auto encoded = nbt::compress(nbt::writeRoot(root), 31);
  std::filesystem::create_directories(path.parent_path());
  replaceWithGzip(path, encoded);
}

void saveWorldMetadata(const std::filesystem::path &worldDir,
                       const WorldMetadata &metadata) {
  const auto encoded = nbt::compress(nbt::writeRoot(metadata.levelRoot), 31);
  const auto current = worldDir / "level.dat";
  const auto old = worldDir / "level.dat_old";
  replaceWithGzip(current, encoded, &old);
}

namespace {
Tag makeCompoundTag() {
  Tag t;
  t.type = 10;
  return t;
}
void setTag(Tag &parent, const std::string &key, Tag value) {
  parent.compound[key] = std::move(value);
  if (std::find(parent.compoundOrder.begin(), parent.compoundOrder.end(),
                key) == parent.compoundOrder.end())
    parent.compoundOrder.push_back(key);
}
Tag makeIntTag(std::int32_t v) {
  Tag t;
  t.type = 3;
  t.number = v;
  return t;
}
Tag makeLongTag(std::int64_t v) {
  Tag t;
  t.type = 4;
  t.number = v;
  return t;
}
Tag makeByteTag(std::int8_t v) {
  Tag t;
  t.type = 1;
  t.number = v;
  return t;
}
Tag makeStringTag(std::string s) {
  Tag t;
  t.type = 8;
  t.text = std::move(s);
  return t;
}
} // namespace

namespace {
nbt::RootTag emptyGameRulesDocument() {
  nbt::RootTag root;
  root.name.clear();
  root.value.type = 10;
  nbt::Tag version;
  version.type = 3;
  version.number = 4786;
  root.value.compound["DataVersion"] = version;
  root.value.compoundOrder.push_back("DataVersion");
  nbt::Tag data;
  data.type = 10;
  root.value.compound["data"] = std::move(data);
  root.value.compoundOrder.push_back("data");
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
  writeBool("minecraft:advance_time", rules.advanceTime);
  writeBool("minecraft:advance_weather", rules.advanceWeather);
  setCompoundField(
      data, "minecraft:max_snow_accumulation_height",
      makeIntTag(std::clamp(rules.maxSnowAccumulationHeight, 0, 8)));
  writeBool("minecraft:tnt_explodes", rules.tntExplodes);
  writeBool("minecraft:water_source_conversion", rules.waterSourceConversion);
  writeBool("minecraft:lava_source_conversion", rules.lavaSourceConversion);
  setCompoundField(data, "minecraft:random_tick_speed",
                   makeIntTag(rules.randomTickSpeed));
  writeBool("minecraft:spawn_mobs", rules.spawnMobs);
  writeBool("minecraft:spawn_monsters", rules.spawnMonsters);
  writeBool("minecraft:spawn_patrols", rules.spawnPatrols);
  writeBool("minecraft:spawn_phantoms", rules.spawnPhantoms);
  writeBool("minecraft:spawn_wandering_traders",
            rules.spawnWanderingTraders);
  setCompoundField(data, "minecraft:players_nether_portal_default_delay",
                   makeIntTag(std::max(0, rules.playersNetherPortalDefaultDelay)));
  setCompoundField(data, "minecraft:players_nether_portal_creative_delay",
                   makeIntTag(std::max(0, rules.playersNetherPortalCreativeDelay)));
  writeBool("minecraft:block_drops", rules.blockDrops);
  writeBool("minecraft:mob_drops", rules.mobDrops);
  writeBool("minecraft:block_explosion_drop_decay",
            rules.blockExplosionDropDecay);
  writeBool("minecraft:keep_inventory", rules.keepInventory);
  // game_rules.dat 是 SavedData：未建模的规则键与顶层未知字段原样保留，
  // 因此这里只覆盖已建模键，不做整体重写。
  replaceWithGzip(path, nbt::compress(nbt::writeRoot(document), 31));
}

bool ensureWorldDirectory(const std::filesystem::path &worldDir,
                          std::int64_t seed) {
  const auto levelPath = worldDir / "level.dat";
  if (std::filesystem::exists(levelPath))
    return false;

  std::filesystem::create_directories(worldDir / "data" / "minecraft");
  std::filesystem::create_directories(worldDir / "dimensions" / "minecraft" /
                                      "overworld" / "region");
  std::filesystem::create_directories(worldDir / "dimensions" / "minecraft" /
                                      "the_nether" / "region");
  std::filesystem::create_directories(worldDir / "dimensions" / "minecraft" /
                                      "the_end" / "region");

  nbt::RootTag levelRoot;
  levelRoot.name = "";
  levelRoot.value = makeCompoundTag();
  Tag data = makeCompoundTag();
  setTag(data, "DataVersion", makeIntTag(4786));
  setTag(data, "Time", makeLongTag(0));
  setTag(data, "clearWeatherTime", makeIntTag(0));
  setTag(data, "rainTime", makeIntTag(0));
  setTag(data, "thunderTime", makeIntTag(0));
  setTag(data, "raining", makeByteTag(0));
  setTag(data, "thundering", makeByteTag(0));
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
  Tag enabled;
  enabled.type = 9;
  enabled.listElementType = 8;
  enabled.list.push_back(makeStringTag("vanilla"));
  Tag disabled;
  disabled.type = 9;
  disabled.listElementType = 8;
  setTag(dataPacks, "Enabled", std::move(enabled));
  setTag(dataPacks, "Disabled", std::move(disabled));
  setTag(data, "DataPacks", std::move(dataPacks));

  setTag(levelRoot.value, "Data", std::move(data));
  replaceWithGzip(levelPath, nbt::compress(nbt::writeRoot(levelRoot), 31));

  nbt::RootTag settingsRoot;
  settingsRoot.name = "";
  settingsRoot.value = makeCompoundTag();
  setTag(settingsRoot.value, "DataVersion", makeIntTag(4786));
  Tag settingsData = makeCompoundTag();
  setTag(settingsData, "seed", makeLongTag(seed));
  setTag(settingsData, "generate_features", makeByteTag(1));

  Tag dims = makeCompoundTag();
  const struct {
    const char *id;
    const char *type;
    const char *settings;
  } builtinDims[] = {
      {"minecraft:overworld", "minecraft:overworld", "minecraft:overworld"},
      {"minecraft:the_nether", "minecraft:the_nether", "minecraft:nether"},
      {"minecraft:the_end", "minecraft:the_end", "minecraft:end"},
  };
  for (const auto &spec : builtinDims) {
    Tag entry = makeCompoundTag();
    setTag(entry, "type", makeStringTag(spec.type));
    Tag gen = makeCompoundTag();
    setTag(gen, "type", makeStringTag("minecraft:noise"));
    setTag(gen, "settings", makeStringTag(spec.settings));
    setTag(entry, "generator", std::move(gen));
    setTag(dims, spec.id, std::move(entry));
  }
  setTag(settingsData, "dimensions", std::move(dims));
  setTag(settingsRoot.value, "data", std::move(settingsData));

  const auto settingsPath =
      worldDir / "data" / "minecraft" / "world_gen_settings.dat";
  replaceWithGzip(settingsPath,
                  nbt::compress(nbt::writeRoot(settingsRoot), 31));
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
} // namespace redstone
