#include "tuff/world/block/entity/piston.hpp"
#include "tuff/world/chunk/data_fixer.hpp"
#include "tuff/world/chunk/region.hpp"
#include "tuff/world/chunk/terrain_codec.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/chunk/storage.hpp"
#include "tuff/world/level/player_data_storage.hpp"
#include "tuff/world/level/poi.hpp"
#include "tuff/world/level/world_border.hpp"
#include "tuff/world/levelgen/density_function.hpp"
#include "tuff/world/levelgen/proto_chunk.hpp"
#include "tuff/world/storage/world_compat.hpp"
#include "tuff/world/storage/world_upgrader.hpp"
#include <algorithm>
#include <array>
#include <cassert>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <limits>
#include <lz4.h>
#include <xxhash.h>
#include <zlib.h>
using namespace tuff;
using Bytes = std::vector<uint8_t>;
static void u32(Bytes &b, uint32_t v) {
  for (int i = 3; i >= 0; --i)
    b.push_back(uint8_t(v >> (i * 8)));
}
static void str(Bytes &b, const std::string &s) {
  b.push_back(uint8_t(s.size() >> 8));
  b.push_back(uint8_t(s.size()));
  b.insert(b.end(), s.begin(), s.end());
}
static void tag(Bytes &b, int t, const std::string &n) {
  b.push_back(uint8_t(t));
  str(b, n);
}
static void integer(Bytes &b, const std::string &n, int v) {
  tag(b, 3, n);
  u32(b, uint32_t(v));
}
static void stringtag(Bytes &b, const std::string &n, const std::string &v) {
  tag(b, 8, n);
  str(b, v);
}
static Bytes root() { return {10, 0, 0}; }
static void write(const std::filesystem::path &p, const Bytes &b) {
  std::ofstream f(p, std::ios::binary);
  f.write(reinterpret_cast<const char *>(b.data()), b.size());
}
static Bytes compressed(const Bytes &b, int bits) {
  z_stream z{};
  if (deflateInit2(&z, Z_DEFAULT_COMPRESSION, Z_DEFLATED, bits, 8,
                   Z_DEFAULT_STRATEGY) != Z_OK)
    throw std::runtime_error("deflate init");
  Bytes out(4096);
  z.next_in = (Bytef *)b.data();
  z.avail_in = (uInt)b.size();
  z.next_out = out.data();
  z.avail_out = (uInt)out.size();
  if (deflate(&z, Z_FINISH) != Z_STREAM_END)
    throw std::runtime_error("deflate");
  out.resize(z.total_out);
  deflateEnd(&z);
  return out;
}
static void le32(Bytes &b, uint32_t v) {
  for (int i = 0; i < 4; i++)
    b.push_back(uint8_t(v >> (i * 8)));
}
static Bytes lz4(const Bytes &input, bool raw) {
  Bytes packed(LZ4_compressBound((int)input.size()));
  int n =
      LZ4_compress_default((const char *)input.data(), (char *)packed.data(),
                           (int)input.size(), (int)packed.size());
  if (n <= 0)
    throw std::runtime_error("LZ4 compression failed");
  packed.resize(n);
  if (raw)
    packed = input;
  Bytes b;
  auto header = [&](int method, uint32_t clen, uint32_t olen, uint32_t hash) {
    for (char ch : std::string("LZ4Block"))
      b.push_back(ch);
    b.push_back(uint8_t(method | 6));
    le32(b, clen);
    le32(b, olen);
    le32(b, hash);
  };
  header(raw ? 0x10 : 0x20, (uint32_t)packed.size(), (uint32_t)input.size(),
         XXH32(input.data(), input.size(), 0x9747b28cU) & 0x0fffffffU);
  b.insert(b.end(), packed.begin(), packed.end());
  header(0x10, 0, 0, 0);
  return b;
}
static void u64(Bytes &b, uint64_t value) {
  for (int i = 7; i >= 0; --i)
    b.push_back(uint8_t(value >> (8 * i)));
}
static void longtag(Bytes &b, const std::string &name, int64_t value) {
  tag(b, 4, name);
  u64(b, uint64_t(value));
}
static void doubles(Bytes &b, const std::string &name,
                    std::initializer_list<double> values) {
  tag(b, 9, name);
  b.push_back(6);
  u32(b, uint32_t(values.size()));
  for (auto value : values)
    u64(b, std::bit_cast<uint64_t>(value));
}
static Bytes itemTag(int uuid, int count, bool motion = false) {
  Bytes b;
  stringtag(b, "id", "minecraft:item");
  doubles(b, "Pos", {-8.5, 64, -8.5});
  tag(b, 11, "UUID");
  u32(b, 4);
  for (int value : {0, 0, 0, uuid})
    u32(b, value);
  tag(b, 10, "Item");
  stringtag(b, "id", "minecraft:white_carpet");
  integer(b, "count", count);
  b.push_back(0);
  if (motion)
    doubles(b, "Motion", {11, -11, 0.3});
  b.push_back(0);
  return b;
}
static void entities(Bytes &b, const std::string &name,
                     const std::vector<Bytes> &values) {
  tag(b, 9, name);
  b.push_back(10);
  u32(b, uint32_t(values.size()));
  for (const auto &value : values)
    b.insert(b.end(), value.begin(), value.end());
}
static Bytes terrainNbt(const std::vector<Bytes> &legacy = {},
                         const std::vector<Bytes> &alias = {}) {
  auto b = root();
  integer(b, "DataVersion", 4786);
  integer(b, "xPos", -1);
  integer(b, "zPos", -1);
  stringtag(b, "Status", "minecraft:full");
  if (!legacy.empty()) entities(b, "entities", legacy);
  if (!alias.empty()) entities(b, "Entities", alias);
  b.push_back(0);
  return b;
}
static Bytes entityChunk(const std::vector<Bytes> &values, int version = 4786,
                         int x = -1, int z = -1) {
  auto b = root();
  integer(b, "DataVersion", version);
  tag(b, 11, "Position");
  u32(b, 2); u32(b, x); u32(b, z);
  entities(b, "Entities", values);
  b.push_back(0);
  return b;
}
static void regionFixture(const std::filesystem::path &directory,
                          const Bytes &nbt, int compression = 2,
                          bool external = false, bool orphan = false) {
  std::filesystem::create_directories(directory);
  Bytes payload = compression == 1 ? compressed(nbt, 31)
                   : compression == 2 ? compressed(nbt, 15)
                   : compression == 4 ? lz4(nbt, false) : nbt;
  assert(payload.size() < 4091);
  Bytes region(12288);
  const int slot = orphan ? 0 : 1023;
  region[slot * 4 + 2] = 2;
  region[slot * 4 + 3] = 1;
  auto length = uint32_t(external ? 1 : payload.size() + 1);
  region[8192] = uint8_t(length >> 24);
  region[8193] = uint8_t(length >> 16);
  region[8194] = uint8_t(length >> 8);
  region[8195] = uint8_t(length);
  region[8196] = uint8_t(compression | (external ? 128 : 0));
  if (external)
    write(directory / "c.-1.-1.mcc", payload);
  else
    std::copy(payload.begin(), payload.end(), region.begin() + 8197);
  write(directory / (orphan ? "r.0.0.mca" : "r.-1.-1.mca"), region);
}
static void metadataFixture(const std::filesystem::path &directory) {
  std::filesystem::create_directories(directory);
  auto b = root();
  tag(b, 10, "Data");
  integer(b, "DataVersion", 4786);
  longtag(b, "Time", 42);
  tag(b, 10, "WorldGenSettings");
  longtag(b, "seed", 77);
  b.push_back(0);
  b.push_back(0);
  b.push_back(0);
  write(directory / "level.dat", compressed(b, 31));
  WorldMetadata metadata = loadWorldMetadata(directory);
  assert(metadata.gameTime == 42 && metadata.seed == 77);
  const auto original = defaultRegionDirectory(directory);
  assert(ticketDataPath(original) ==
         directory / "dimensions" / "minecraft" / "overworld" / "data" /
             "minecraft" / "chunk_tickets.dat");
  const auto unchanged = metadata.levelRoot;
  setWorldMetadataTime(metadata, 84);
  saveWorldMetadata(directory, metadata);
  assert(unchanged.value.get("Data") &&
         unchanged.value.get("Data")->get("Time")->asNumber() == 42);
  WorldMetadata saved = loadWorldMetadata(directory);
  assert(saved.gameTime == 84 && saved.seed == 77);
  assert(std::filesystem::exists(directory / "level.dat_old"));
  assert(loadWorldMetadata(directory).gameTime == 84);
  // Normal save retains the untouched Data subfields and an existing backup
  // is the prior readable level.dat, rather than a new ad-hoc format.
  assert(std::filesystem::exists(directory / "level.dat_old"));

  const auto ticketPath = ticketDataPath(original);
  const std::vector<PersistentTicketRecord> tickets{
      {-13, -16, "minecraft:forced", 31, 0},
      {-14, -16, "minecraft:portal", 33, 257}};
  savePersistentTickets(ticketPath, tickets);
  const auto stableBytes = [&] {
    std::ifstream in(ticketPath, std::ios::binary);
    return Bytes(std::istreambuf_iterator<char>(in),
                 std::istreambuf_iterator<char>());
  }();
  auto roundTrip = loadPersistentTickets(ticketPath);
  savePersistentTickets(ticketPath, roundTrip);
  const auto rewrittenBytes = [&] {
    std::ifstream in(ticketPath, std::ios::binary);
    return Bytes(std::istreambuf_iterator<char>(in),
                 std::istreambuf_iterator<char>());
  }();
  assert(stableBytes == rewrittenBytes);
  assert(roundTrip.size() == 2 && roundTrip[0].x == -13 &&
         roundTrip[1].ticksLeft == 257);
  Bytes malformed;
  {
    std::ifstream in(ticketPath, std::ios::binary);
    malformed.assign(std::istreambuf_iterator<char>(in),
                     std::istreambuf_iterator<char>());
  }
  malformed.at(malformed.size() / 2) ^= 0x5a;
  write(ticketPath, malformed);
  const auto corruptBytes = malformed;
  bool rejectedTickets = false;
  try {
    (void)loadPersistentTickets(ticketPath);
  } catch (const nbt::Error &) {
    rejectedTickets = true;
  }
  assert(rejectedTickets && [&] {
    std::ifstream in(ticketPath, std::ios::binary);
    return Bytes(std::istreambuf_iterator<char>(in),
                 std::istreambuf_iterator<char>()) == corruptBytes;
  }());

  const auto badVersionPath =
      ticketPath.parent_path() / "bad-version" / "chunk_tickets.dat";
  std::filesystem::create_directories(badVersionPath.parent_path());
  auto badVersion = root();
  tag(badVersion, 10, "data");
  stringtag(badVersion, "DataVersion", "wrong-type");
  badVersion.push_back(0);
  badVersion.push_back(0);
  write(badVersionPath, compressed(badVersion, 31));
  bool rejectedVersion = false;
  try {
    (void)loadPersistentTickets(badVersionPath);
  } catch (const nbt::Error &) {
    rejectedVersion = true;
  }
  assert(rejectedVersion);

  const auto noTemporaryFiles = [](const std::filesystem::path &directory) {
    for (const auto &entry : std::filesystem::directory_iterator(directory))
      if (entry.path().filename().string().find(".tmp.") != std::string::npos)
        return false;
    return true;
  };
  assert(noTemporaryFiles(ticketPath.parent_path()));

  const auto boundsPath =
      ticketPath.parent_path() / "bounds" / "chunk_tickets.dat";
  savePersistentTickets(
      boundsPath,
      std::vector<PersistentTicketRecord>{
          {-1875000, 1874999, "minecraft:forced", 31, 0},
          {1874999, -1875000, "minecraft:portal", 33,
           std::numeric_limits<std::int64_t>::max()}});
  const auto bounds = loadPersistentTickets(boundsPath);
  assert(bounds.size() == 2 && bounds[0].x == -1875000 &&
         bounds[1].ticksLeft == std::numeric_limits<std::int64_t>::max());
  const auto rejectsTicketRecord = [&](std::vector<PersistentTicketRecord> bad) {
    savePersistentTickets(boundsPath, bad);
    try {
      (void)loadPersistentTickets(boundsPath);
    } catch (const nbt::Error &) {
      return true;
    }
    return false;
  };
  assert(rejectsTicketRecord(
      {{-1875001, 0, "minecraft:forced", 31, 0}}));
  assert(rejectsTicketRecord(
      {{1875000, 0, "minecraft:forced", 31, 0}}));
  assert(rejectsTicketRecord({{0, 0, "minecraft:portal", 33,
                               std::numeric_limits<std::int64_t>::min()}}));

  const auto renameTarget =
      ticketPath.parent_path() / "rename-failure" / "chunk_tickets.dat";
  std::filesystem::create_directories(renameTarget);
  bool rejectedRename = false;
  try {
    savePersistentTickets(renameTarget, tickets);
  } catch (const nbt::Error &) {
    rejectedRename = true;
  }
  assert(rejectedRename && std::filesystem::is_directory(renameTarget));
  assert(noTemporaryFiles(renameTarget.parent_path()));
}

static void levelFixture(const std::filesystem::path &directory,
                         bool embedded = true) {
  std::filesystem::create_directories(directory);
  auto b = root();
  tag(b, 10, "Data");
  integer(b, "DataVersion", 4786);
  longtag(b, "Time", 42);
  longtag(b, "RandomSeed", 999); // Deliberately obsolete and ignored.
  if (embedded) {
    tag(b, 10, "WorldGenSettings");
    longtag(b, "seed", 77);
    b.push_back(0);
  }
  b.push_back(0); b.push_back(0);
  write(directory / "level.dat", compressed(b, 31));
}
static void entityStorageFixtures(const std::filesystem::path &directory) {
  levelFixture(directory);
  const auto canonicalRegion = directory / "dimensions" / "minecraft" / "overworld" / "region";
  assert(defaultRegionDirectory(directory) == canonicalRegion);
  std::filesystem::create_directories(directory / "region");
  assert(defaultRegionDirectory(directory) == directory / "region");
  std::filesystem::create_directories(canonicalRegion);
  assert(defaultRegionDirectory(directory) == canonicalRegion);
  const auto dimension = directory / "DIM-1";
  const auto settings = directory / "data" / "minecraft";
  std::filesystem::create_directories(settings);
  auto seed = root();
  integer(seed, "DataVersion", 4786);
  tag(seed, 10, "data"); longtag(seed, "seed", -123456789012345LL);
  seed.push_back(0); seed.push_back(0);
  write(settings / "world_gen_settings.dat", compressed(seed, 31));
  regionFixture(dimension / "region", terrainNbt({itemTag(1, 2)}, {itemTag(9, 9)}));
  Bytes unknown;
  stringtag(unknown, "id", "example:unknown_without_position");
  unknown.push_back(0);
  const auto modern = entityChunk({itemTag(1, 63), itemTag(2, 3, true), unknown});
  // Unselected entity records (and even another dimension's entity directory)
  // must not create terrain chunks or be interpreted as this dimension.
  regionFixture(dimension / "entities", entityChunk({}, 1, 0, 0), 3, false, true);
  regionFixture(directory / "entities", entityChunk({}, 1));
  for (int compression : {1, 2, 3, 4}) {
    for (bool external : {false, true}) {
      regionFixture(dimension / "entities", modern, compression, external);
      auto loaded = loadAnvilWorld(directory, dimension / "region");
      assert(loaded.seed == -123456789012345LL);
      assert((loaded.chunks == std::vector<std::pair<int, int>>({{-1, -1}})));
      assert(loaded.entities.size() == 4); // Raw records retain UUID duplicates.
      World world;
      importWorld(loaded, world);
      assert(world.entities.size() == 2 && !world.isChunkLoaded(0, 0));
      auto first = dynamic_cast<ItemEntity *>(world.entities[0].get());
      auto second = dynamic_cast<ItemEntity *>(world.entities[1].get());
      assert(first && first->item.count == 2); // First UUID wins, not modern 63.
      assert(first->deltaMovement.lengthSqr() == 0 && first->yaw == 0);
      assert(second && second->item.count == 3);
      assert(second->deltaMovement.x == 0 && second->deltaMovement.y == 0 &&
             std::abs(second->deltaMovement.z - .3) < 1.0e-9);
    }
  }
  for (auto bad : {entityChunk({}, 4787), entityChunk({}, 4786, 0, -1)}) {
    regionFixture(dimension / "entities", bad);
    bool rejected = false;
    try { (void)loadAnvilWorld(directory, dimension / "region"); }
    catch (const nbt::Error &) { rejected = true; }
    assert(rejected);
  }
  regionFixture(dimension / "entities", modern);
  std::filesystem::remove(settings / "world_gen_settings.dat");
  assert(loadAnvilWorld(directory, dimension / "region").seed == 77);
  levelFixture(directory, false);
  assert(loadAnvilWorld(directory, dimension / "region").seed == 0);
}
static void entityNumericImport() {
  auto bytes = root();
  auto payload = itemTag(1, 1);
  bytes.insert(bytes.end(), payload.begin(), payload.end());
  auto tag = nbt::parse(bytes);
  auto rejects = [&](nbt::Tag value) {
    LoadedWorld loaded;
    loaded.chunks = {{-1, -1}};
    loaded.entities = {std::move(value)};
    World world;
    bool rejected = false;
    try { importWorld(loaded, world); }
    catch (const nbt::Error &) { rejected = true; }
    assert(rejected);
  };
  auto bad = tag;
  bad.get("Pos")->asList()[0].realRef() = std::numeric_limits<double>::quiet_NaN();
  rejects(bad);
  bad = tag;
  bad.put("Motion", *bad.get("Pos"));
  bad.get("Motion")->asList()[1].realRef() = std::numeric_limits<double>::quiet_NaN();
  rejects(bad);
  bad = tag;
  bad.put("Rotation", *bad.get("Pos"));
  bad.get("Rotation")->asList().resize(2);
  bad.get("Rotation")->asList()[0].realRef() = std::numeric_limits<double>::infinity();
  rejects(bad);
  for (bool hasTicked : {false, true}) {
    auto cart = tag;
    cart.put("id", nbt::Tag::makeString("minecraft:minecart"));
    cart.put("HasTicked", nbt::Tag::makeByte(hasTicked ? 1 : 0));
    LoadedWorld loaded;
    loaded.chunks = {{-1, -1}};
    loaded.entities = {cart};
    World world;
    importWorld(loaded, world);
    auto minecart = dynamic_cast<Minecart *>(world.entities[0].get());
    assert(minecart && minecart->firstTick == hasTicked);
  }
  for (double x : {1.0e300, -1.0e300}) {
    auto far = tag;
    far.get("Pos")->asList()[0].realRef() = x;
    LoadedWorld loaded;
    loaded.chunks = {{x > 0 ? 1875032 : -1875032, -1}};
    loaded.entities = {far};
    World world;
    importWorld(loaded, world);
    assert(world.entities.size() == 1);
    assert(world.entities[0]->position.x == (x > 0 ? 30000512 : -30000512));
    // A record whose position points at absent terrain is retained only as NBT.
    loaded.chunks = {{-1, -1}};
    World absent;
    importWorld(loaded, absent);
    assert(absent.entities.empty() && !absent.isChunkLoaded(1875032, -1));
  }
}
class StorageFixture {
public:
  StorageFixture() {
    // CTest runs in the writable build directory. Own a fresh directory so
    // parallel runs and fixtures left by interrupted runs cannot collide.
    const auto base = std::filesystem::current_path() /
                      ("redstone_storage_fixture-" +
                       std::to_string(std::chrono::steady_clock::now()
                                          .time_since_epoch().count()));
    for (unsigned suffix = 0;; ++suffix) {
      path = base;
      path += "-" + std::to_string(suffix);
      if (std::filesystem::create_directory(path))
        break;
    }
  }

  ~StorageFixture() {
    std::error_code error;
    std::filesystem::remove_all(path, error);
  }

  StorageFixture(const StorageFixture &) = delete;
  StorageFixture &operator=(const StorageFixture &) = delete;

  std::filesystem::path path;
};

int main() try {
  {
    const auto dir = std::filesystem::temp_directory_path() /
                     "redstone-selected-data-packs-test";
    std::filesystem::create_directories(dir / "datapacks" / "first");
    std::filesystem::create_directories(dir / "datapacks" / "second");
    nbt::RootTag root;
    root.value = nbt::Tag::makeCompound();
    auto &data = root.value.put("Data", nbt::Tag::makeCompound());
    auto &packs = data.put("DataPacks", nbt::Tag::makeCompound());
    auto &enabled = packs.put("Enabled", nbt::Tag::makeList(8));
    for (const char *id : {"vanilla", "file/first", "file/missing", "file/second",
                           "file/../escape", "custom:provider"}) {
      enabled.asList().push_back(nbt::Tag::makeString(id));
    }
    auto selected = selectWorldDataPacks(dir, root);
    assert((selected.paths == std::vector<std::filesystem::path>{
                                  dir / "datapacks" / "first",
                                  dir / "datapacks" / "second"}));
    assert(selected.diagnostics.size() == 3);
    enabled = nbt::Tag::makeInt(0);
    selected = selectWorldDataPacks(dir, root);
    assert(selected.paths.empty() && selected.diagnostics.size() == 1);
    std::filesystem::remove(dir / "datapacks" / "first");
    std::filesystem::remove(dir / "datapacks" / "second");
    std::filesystem::remove(dir / "datapacks");
    std::filesystem::remove(dir);
  }
  const StorageFixture fixture;
  const auto &p = fixture.path;
  {
    const auto metadataOnly = p / "metadata-only";
    std::filesystem::create_directories(metadataOnly);
    metadataFixture(metadataOnly);
  }
  std::filesystem::create_directories(p / "region");
  Bytes level = root();
  tag(level, 10, "Data");
  integer(level, "DataVersion", 4786);
  tag(level, 4, "Time");
  for (int i = 0; i < 7; i++)
    level.push_back(0);
  level.push_back(42);
  level.push_back(0);
  level.push_back(0);
  write(p / "level.dat", compressed(level, 31));
  Bytes c = root();
  integer(c, "DataVersion", 4786);
  integer(c, "xPos", -1);
  integer(c, "zPos", -1);
  stringtag(c, "Status", "minecraft:full");
  tag(c, 9, "sections");
  c.push_back(10);
  u32(c, 2);
  tag(c, 1, "Y");
  c.push_back(255);
  tag(c, 10, "block_states");
  tag(c, 9, "palette");
  c.push_back(10);
  u32(c, 1);
  stringtag(c, "Name", "example:unknown");
  tag(c, 10, "Properties");
  stringtag(c, "foo", "bar");
  c.push_back(0);
  c.push_back(0);
  c.push_back(0);
  c.push_back(0);
  tag(c, 1, "Y");
  c.push_back(0);
  tag(c, 10, "block_states");
  tag(c, 9, "palette");
  c.push_back(10);
  u32(c, 17);
  for (int i = 0; i < 17; i++) {
    stringtag(c, "Name",
              i == 0 ? std::string("minecraft:moving_piston")
                     : "example:block_" + std::to_string(i));
    c.push_back(0);
  }
  tag(c, 12, "data");
  u32(c, 342);
  for (int i = 0; i < 342; i++) {
    uint64_t value = i == 0 ? (uint64_t(16) << 55) : (i == 1 ? 1 : 0);
    for (int j = 7; j >= 0; j--)
      c.push_back(uint8_t(value >> (j * 8)));
  }
  c.push_back(0);
  c.push_back(0);
  tag(c, 9, "block_entities");
  c.push_back(10);
  u32(c, 1);
  stringtag(c, "id", "minecraft:piston");
  integer(c, "x", -16);
  integer(c, "y", 0);
  integer(c, "z", -16);
  tag(c, 10, "blockState");
  stringtag(c, "Name", "minecraft:stone");
  c.push_back(0);
  tag(c, 1, "facing");
  c.push_back(5);
  tag(c, 5, "progress");
  u32(c, 0x3f000000);
  tag(c, 1, "extending");
  c.push_back(1);
  tag(c, 1, "source");
  c.push_back(0);
  c.push_back(0);
  // The real .mca payload carries the tick lists, so the disk reader path is
  // exercised rather than only the in-memory restore function. They are
  // siblings of block_entities inside the chunk compound.
  {
    auto tick = [&](const char *type, int x, int y, int z, int delay,
                    int priority) {
      stringtag(c, "i", type);
      integer(c, "x", x);
      integer(c, "y", y);
      integer(c, "z", z);
      integer(c, "t", delay);
      integer(c, "p", priority);
      c.push_back(0);
    };
    tag(c, 9, "block_ticks");
    c.push_back(10);
    u32(c, 1);
    tick("minecraft:smooth_stone", -16, -16, -16, 5, 0);
    tag(c, 9, "fluid_ticks");
    c.push_back(10);
    u32(c, 6);
    // A future source tick and its flowing counterpart at the same cell: the
    // two identities must both survive and stay distinct.
    tick("minecraft:water", -8, -16, -8, 5, 0);
    tick("minecraft:flowing_water", -8, -16, -8, 7, -2);
    // An already-overdue entry (negative delay) in the same chunk.
    tick("minecraft:flowing_lava", -7, -16, -8, -9, 0);
    // Duplicate (pos, fluid) pairs are kept, exactly like scheduleUnchecked.
    tick("minecraft:water", -6, -16, -8, 3, 0);
    tick("minecraft:water", -6, -16, -8, 3, 0);
    // An out-of-range priority must clamp, not fail the load.
    tick("minecraft:lava", -5, -16, -8, 1, 9);
  }
  c.push_back(0); // closes the chunk compound
  auto data = compressed(c, 15);
  Bytes region(12288);
  int slot = 1023;
  region[slot * 4 + 2] = 2;
  region[slot * 4 + 3] = 1;
  auto len = uint32_t(data.size() + 1);
  region[8192] = uint8_t(len >> 24);
  region[8193] = uint8_t(len >> 16);
  region[8194] = uint8_t(len >> 8);
  region[8195] = uint8_t(len);
  region[8196] = 2;
  std::copy(data.begin(), data.end(), region.begin() + 8197);
  write(p / "region" / "r.-1.-1.mca", region);
  auto w = loadAnvilWorld(p, p / "region");
  assert(w.gameTime == 42);
  // The disk reader must surface both tick lists with their exact types.
  assert(w.ticks.size() == 7);
  {
    auto countFluid = 0;
    for (const auto &tick : w.ticks)
      if (tick.fluid)
        ++countFluid;
    assert(countFluid == 6);
    assert(w.ticks[0].type == "minecraft:smooth_stone" && !w.ticks[0].fluid);
    assert(w.ticks[1].type == "minecraft:water" && w.ticks[1].delay == 5);
    assert(w.ticks[2].type == "minecraft:flowing_water" &&
           w.ticks[2].priority == -2);
    assert(w.ticks[3].type == "minecraft:flowing_lava" &&
           w.ticks[3].delay == -9);
  }
  assert(w.chunks.size() == 1 && w.chunks[0] == std::make_pair(-1, -1));
  assert(w.blocks.at({-16, -16, -16}).name() == "example:unknown");
  assert(w.blocks.at({-1, -1, -1}).properties().at("foo") == "bar");
  assert(w.blocks.at({-5, 0, -16}).name() == "example:block_16");
  assert(w.blocks.at({-4, 0, -16}).name() == "example:block_1");
  World world;
  importWorld(w, world);
  {
    const auto moving = world.pistonEntityAt({-16, 0, -16});
    assert(moving != nullptr);
    assert(moving->movedState.name() == "minecraft:stone" &&
           moving->direction == Direction::East && moving->progress == 0.5f &&
           moving->extending);
  }
  // End-to-end: the same .mca bytes go through importWorld and land in the
  // dispatch queues, so a regression in the disk reader is caught here rather
  // than only in the in-memory restore path.
  assert(world.scheduledTickCount() == 1);
  assert(world.fluidTickCount() == 6);
  assert(world.gameTime() == 42);
  // Distinct exact identities at the same cell coexist.
  assert(world.hasFluidTick({-8, -16, -8}, FluidRef(Fluids::water())));
  assert(world.hasFluidTick({-8, -16, -8}, FluidRef(Fluids::flowingWater())));
  // Overdue (negative delay) and future entries both survive the restore.
  for (const auto &entry : world.fluidTicks()) {
    if (entry.first.pos == Pos{-7, -16, -8})
      assert(entry.first.trigger == 42 - 9);
    if (entry.first.pos == Pos{-8, -16, -8} &&
        entry.second.fluid() == &Fluids::water())
      assert(entry.first.trigger == 42 + 5);
    if (entry.first.pos == Pos{-5, -16, -8})
      // TickPriority.byValue clamps 9 onto EXTREMELY_LOW.
      assert(entry.first.priority == 3);
  }
  // Duplicate saved entries are kept, keyed apart only by their subTick.
  {
    auto duplicates = 0;
    for (const auto &entry : world.fluidTicks())
      if (entry.first.pos == Pos{-6, -16, -8}) {
        ++duplicates;
        assert(entry.first.trigger == 42 + 3);
      }
    assert(duplicates == 2);
  }
  // Keep the saved ticks and isolate the two target cells from propagation.
  {
    const Pos overdue{-7, -16, -8};
    const Pos future{-8, -16, -8};
    const auto water = Blocks::WATER.defaultState();
    world.rawSetBlock(overdue, water);
    world.rawSetBlock(future, water);
    for (auto direction : {Direction::Down, Direction::North, Direction::South,
                           Direction::West})
      world.rawSetBlock(future.relative(direction), Blocks::STONE.defaultState());

    const auto survives = [&](Pos pos, std::int64_t trigger) {
      return std::ranges::any_of(world.fluidTicks(), [&](const auto &entry) {
        return entry.first.pos == pos && entry.first.trigger == trigger;
      });
    };
    world.traceUpdates = true;
    world.tick();
    assert(world.gameTime() == 43);
    assert(!survives(overdue, 33));
    assert(std::ranges::any_of(world.log, [&](const auto &entry) {
      return entry.pos == overdue && entry.kind == "fluid_tick_skipped" &&
             entry.detail == "minecraft:flowing_lava";
    }));
    assert(world.getBlock(overdue) == water);
    assert(survives(future, 47));
    for (int tick = 44; tick <= 46; ++tick) {
      world.tick();
      assert(world.gameTime() == tick);
      assert(survives(future, 47));
    }

    world.log.clear();
    world.tick();
    assert(world.gameTime() == 47);
    assert(!survives(future, 47));
    assert(survives(future, 49));
    assert(std::ranges::any_of(world.log, [&](const auto &entry) {
      return entry.pos == future && entry.kind == "fluid_tick" &&
             entry.detail == "minecraft:water";
    }));
  }
  LoadedWorld saved;
  saved.gameTime = 100;
  saved.chunks = {{-1, 0}, {0, 0}, {1, 0}};
  saved.ticks = {{{0, 82, 5}, "minecraft:smooth_stone", 2, 0, false},
                 {{-1, 82, 5}, "minecraft:smooth_stone", 2, 0, false},
                 {{1, 82, 5}, "minecraft:smooth_stone", 2, 0, false},
                 {{0, 82, 5}, "minecraft:smooth_stone", 2, 0, false},
                 {{2, 82, 5}, "minecraft:water", 2, 0, true},
                 {{16, 82, 5}, "minecraft:smooth_stone", 2, 0, false}};
  World restored;
  importWorld(saved, restored);
  assert(restored.scheduledTickCount() == 5);
  // A-02: the fluid queue is a SEPARATE LevelTicks container, so the saved
  // fluid_ticks entry above (chunk 0) restores with its own -N..-1 base and
  // keeps its exact fluid identity instead of being dropped.
  assert(restored.fluidTickCount() == 1);
  assert(restored.hasFluidTick({2, 82, 5}, FluidRef(Fluids::water())));
  // Exact identity: water and flowing_water never match each other.
  assert(!restored.hasFluidTick({2, 82, 5}, FluidRef(Fluids::flowingWater())));
  {
    const auto fluidTicks = restored.fluidTicks();
    assert(fluidTicks.size() == 1);
    assert(fluidTicks[0].first.trigger == 102);
    assert(fluidTicks[0].first.order == -1);
  }
  // LevelChunkTicks.unpack gives each chunk -N..-1 in saved-list order, so the
  // restored subTickOrders are negative and chunk 0 keeps both duplicates.
  std::vector<std::int64_t> restoredOrders;
  for (const auto &tick : restored.scheduledTicks()) {
    assert(tick.trigger == 102);
    restoredOrders.push_back(tick.order);
  }
  std::sort(restoredOrders.begin(), restoredOrders.end());
  assert((restoredOrders ==
          std::vector<std::int64_t>{-3, -2, -1, -1, -1}));
  restored.scheduleTick({17, 82, 5}, "minecraft:smooth_stone", 2, 0);
  assert(restored.scheduledTickCount() == 6);
  std::optional<ScheduledTick> fresh;
  for (const auto &tick : restored.scheduledTicks())
    if (tick.pos == Pos{17, 82, 5})
      fresh = tick;
  assert(fresh && fresh->order == 0);
  restored.traceUpdates = true;
  restored.tick();
  restored.tick();
  std::vector<Pos> restoredOrder;
  for (const auto &entry : restored.log)
    if (entry.kind == "scheduled_tick")
      restoredOrder.push_back(entry.pos);
  assert(restoredOrder.size() == 6);
  assert((restoredOrder[0] == Pos{0, 82, 5}));
  assert((restoredOrder[1] == Pos{1, 82, 5}));
  assert((restoredOrder[5] == Pos{17, 82, 5}));
  for (bool raw : {false, true}) {
    auto l = lz4(c, raw);
    assert(l.size() < 4091);
    Bytes r(12288);
    r[slot * 4 + 2] = 2;
    r[slot * 4 + 3] = 1;
    auto length = uint32_t(l.size() + 1);
    r[8192] = uint8_t(length >> 24);
    r[8193] = uint8_t(length >> 16);
    r[8194] = uint8_t(length >> 8);
    r[8195] = uint8_t(length);
    r[8196] = 4;
    std::copy(l.begin(), l.end(), r.begin() + 8197);
    write(p / "region" / "r.-1.-1.mca", r);
    auto loaded = loadAnvilWorld(p, p / "region");
    assert(loaded.blocks.at({-5, 0, -16}).name() == "example:block_16");
    r[8197 + 17] ^= 1;
    write(p / "region" / "r.-1.-1.mca", r);
    bool bad = false;
    try {
      loadAnvilWorld(p, p / "region");
    } catch (const nbt::Error &) {
      bad = true;
    }
    assert(bad);
  }
  region[8195] = 255;
  write(p / "region" / "r.-1.-1.mca", region);
  bool failed = false;
  try {
    loadAnvilWorld(p, p / "region");
  } catch (const nbt::Error &) {
    failed = true;
  }
  assert(failed);
  failed = false;
  try {
    nbt::parse(Bytes{10, 0, 0, 3, 0, 1, 'x', 0});
  } catch (const nbt::Error &) {
    failed = true;
  }
  assert(failed);
  // A-02: the two tick families get independent -N..-1 bases per saved list.
  {
    LoadedWorld mixed;
    mixed.gameTime = 100;
    mixed.chunks = {{0, 0}};
    mixed.ticks = {
        {{1, 70, 1}, "minecraft:smooth_stone", 3, 0, false},
        {{2, 70, 1}, "minecraft:smooth_stone", 4, 0, false},
        {{3, 70, 1}, "minecraft:water", 5, 0, true},
        {{4, 70, 1}, "minecraft:flowing_lava", 6, 1, true},
    };
    World world2;
    importWorld(mixed, world2);
    assert(world2.scheduledTickCount() == 2);
    assert(world2.fluidTickCount() == 2);
    // Block ticks are {-2,-1}; fluid ticks restart at {-2,-1} in their own
    // container rather than continuing the block counter.
    std::vector<std::int64_t> blockOrders, fluidOrders;
    for (const auto &tick : world2.scheduledTicks())
      blockOrders.push_back(tick.order);
    for (const auto &entry : world2.fluidTicks())
      fluidOrders.push_back(entry.first.order);
    std::sort(blockOrders.begin(), blockOrders.end());
    std::sort(fluidOrders.begin(), fluidOrders.end());
    assert((blockOrders == std::vector<std::int64_t>{-2, -1}));
    assert((fluidOrders == std::vector<std::int64_t>{-2, -1}));
    // Each entry keeps its own exact fluid and delay.
    assert(world2.hasFluidTick({3, 70, 1}, FluidRef(Fluids::water())));
    assert(world2.hasFluidTick({4, 70, 1}, FluidRef(Fluids::flowingLava())));
    assert(!world2.hasFluidTick({3, 70, 1}, FluidRef(Fluids::flowingWater())));
    for (const auto &entry : world2.fluidTicks()) {
      const auto delay = entry.first.trigger - 100;
      if (entry.first.pos == Pos{3, 70, 1})
        assert(delay == 5);
      else
        assert(delay == 6);
    }
  }
  // An explicit minecraft:empty saved entry is a real identity and restores.
  {
    LoadedWorld empties;
    empties.gameTime = 7;
    empties.chunks = {{0, 0}};
    empties.ticks = {{{5, 70, 5}, "minecraft:empty", 1, 0, true}};
    World world3;
    importWorld(empties, world3);
    assert(world3.fluidTickCount() == 1);
    assert(world3.hasFluidTick({5, 70, 5}, FluidRef(Fluids::empty())));
  }
  // SavedTick.unpack is Java wrapping arithmetic: an extreme delay must not be
  // C++ signed-overflow UB, and TickPriority.byValue clamps instead of failing.
  {
    LoadedWorld extreme;
    extreme.gameTime = std::numeric_limits<std::int64_t>::max() - 1;
    extreme.chunks = {{0, 0}};
    extreme.ticks = {
        {{1, 70, 1}, "minecraft:water", 5, 0, true},
        {{2, 70, 1}, "minecraft:flowing_water",
         std::numeric_limits<int>::max(), 99, true},
        {{3, 70, 1}, "minecraft:smooth_stone", 4, -99, false},
    };
    World wrapped;
    importWorld(extreme, wrapped);
    for (const auto &entry : wrapped.fluidTicks()) {
      if (entry.first.pos == Pos{1, 70, 1})
        assert(entry.first.priority == 0);
      // max-1 + INT_MAX wraps past INT64_MAX into the negative half.
      if (entry.first.pos == Pos{2, 70, 1}) {
        assert(entry.first.trigger < 0);
        assert(entry.first.priority == 3);
      }
    }
    for (const auto &tick : wrapped.scheduledTicks())
      if (tick.pos == Pos{3, 70, 1})
        assert(tick.priority == -3);
  }
  // Unknown and empty fluid names are data errors, not silent drops.
  for (const char *bad : {"minecraft:not_a_fluid", ""}) {
    LoadedWorld rejects;
    rejects.gameTime = 7;
    rejects.chunks = {{0, 0}};
    rejects.ticks = {{{5, 70, 5}, bad, 1, 0, true}};
    World world4;
    bool rejected = false;
    try {
      importWorld(rejects, world4);
    } catch (const nbt::Error &) {
      rejected = true;
    }
    assert(rejected);
  }
  entityStorageFixtures(p / "entity_world");
  entityNumericImport();
  {
    const auto exportDir = std::filesystem::path{
        "/home/zhddsj/.local/state/redstone-cpp/wsl-w3c1-export/cpp"};
    std::filesystem::remove_all(exportDir);
    std::filesystem::create_directories(exportDir);
    auto exportedMetadata = root();
    tag(exportedMetadata, 10, "Data");
    integer(exportedMetadata, "DataVersion", 4786);
    longtag(exportedMetadata, "Time", 42);
    tag(exportedMetadata, 10, "WorldGenSettings");
    longtag(exportedMetadata, "seed", 77);
    exportedMetadata.push_back(0);
    exportedMetadata.push_back(0);
    exportedMetadata.push_back(0);
    write(exportDir / "level.dat", compressed(exportedMetadata, 31));
    WorldMetadata metadata = loadWorldMetadata(exportDir);
    setWorldMetadataTime(metadata, 84);
    saveWorldMetadata(exportDir, metadata);
    const auto ticketPath = ticketDataPath(exportDir / "region");
    savePersistentTickets(
        ticketPath,
        std::vector<PersistentTicketRecord>{
            {-13, -16, "minecraft:forced", 31, 0},
            {-14, -16, "minecraft:portal", 33, 257}});
  }
  {
    // Non-full border chunk configuration + streaming loadAnvilWorldInto parity.
    const auto borderDir = p / "border_skip_world";
    std::filesystem::create_directories(borderDir / "region");
    Bytes lv = root();
    tag(lv, 10, "Data");
    integer(lv, "DataVersion", 4786);
    longtag(lv, "Time", 100);
    lv.push_back(0);
    lv.push_back(0);
    write(borderDir / "level.dat", compressed(lv, 31));

    // Chunk (0, 0): minecraft:full with section Y=0 all smooth_stone and Y=4 mixed with chest.
    Bytes fullChunk = root();
    integer(fullChunk, "DataVersion", 4786);
    integer(fullChunk, "xPos", 0);
    integer(fullChunk, "zPos", 0);
    stringtag(fullChunk, "Status", "minecraft:full");
    tag(fullChunk, 9, "sections");
    fullChunk.push_back(10);
    u32(fullChunk, 2);
    // Section Y=0: single palette smooth_stone
    tag(fullChunk, 1, "Y");
    fullChunk.push_back(0);
    tag(fullChunk, 10, "block_states");
    tag(fullChunk, 9, "palette");
    fullChunk.push_back(10);
    u32(fullChunk, 1);
    stringtag(fullChunk, "Name", "minecraft:smooth_stone");
    fullChunk.push_back(0);
    fullChunk.push_back(0);
    fullChunk.push_back(0);
    // Section Y=4: air (idx 0) + chest (idx 1) at local slot 0 ({0, 64, 0})
    tag(fullChunk, 1, "Y");
    fullChunk.push_back(4);
    tag(fullChunk, 10, "block_states");
    tag(fullChunk, 9, "palette");
    fullChunk.push_back(10);
    u32(fullChunk, 2);
    stringtag(fullChunk, "Name", "minecraft:air");
    fullChunk.push_back(0);
    stringtag(fullChunk, "Name", "minecraft:chest");
    tag(fullChunk, 10, "Properties");
    stringtag(fullChunk, "facing", "north");
    stringtag(fullChunk, "type", "single");
    fullChunk.push_back(0);
    fullChunk.push_back(0);
    tag(fullChunk, 12, "data");
    u32(fullChunk, 256);
    for (int i = 0; i < 256; ++i) {
      const uint64_t val = (i == 0) ? 1ULL : 0ULL;
      for (int b = 7; b >= 0; --b)
        fullChunk.push_back(uint8_t(val >> (b * 8)));
    }
    fullChunk.push_back(0);
    fullChunk.push_back(0);
    fullChunk.push_back(0);

    // Chunk (1, 0): incomplete border proto-chunk (minecraft:structure_starts).
    Bytes protoChunk = root();
    integer(protoChunk, "DataVersion", 4786);
    integer(protoChunk, "xPos", 1);
    integer(protoChunk, "zPos", 0);
    stringtag(protoChunk, "Status", "minecraft:structure_starts");
    protoChunk.push_back(0);

    Bytes rgn(8192, 0);
    auto appendChunk = [&](int slot, const Bytes &raw) {
      const Bytes z = compressed(raw, 15);
      Bytes payload;
      u32(payload, uint32_t(z.size() + 1));
      payload.push_back(2);
      payload.insert(payload.end(), z.begin(), z.end());
      while (payload.size() % 4096)
        payload.push_back(0);
      const uint32_t off = uint32_t(rgn.size() / 4096);
      const uint32_t sec = uint32_t(payload.size() / 4096);
      rgn[slot * 4] = uint8_t(off >> 16);
      rgn[slot * 4 + 1] = uint8_t(off >> 8);
      rgn[slot * 4 + 2] = uint8_t(off);
      rgn[slot * 4 + 3] = uint8_t(sec);
      rgn.insert(rgn.end(), payload.begin(), payload.end());
    };
    appendChunk(0, fullChunk);
    appendChunk(1, protoChunk);
    write(borderDir / "region" / "r.0.0.mca", rgn);
    // Vanilla/Chunky also create 0-byte .mca files for empty regions.
    write(borderDir / "region" / "r.2.0.mca", Bytes{});

    // Default behavior (skipNonFullChunks = false) rejects incomplete border chunk.
    bool threwLoaded = false;
    try {
      (void)loadAnvilWorld(borderDir, borderDir / "region");
    } catch (const nbt::Error &) {
      threwLoaded = true;
    }
    assert(threwLoaded);

    bool threwInto = false;
    try {
      World strictWorld;
      (void)loadAnvilWorldInto(borderDir, borderDir / "region", strictWorld);
    } catch (const nbt::Error &) {
      threwInto = true;
    }
    assert(threwInto);

    // Configurable skipNonFullChunks = true skips (1, 0) and streams (0, 0).
    AnvilLoadOptions skipOpts;
    skipOpts.skipNonFullChunks = true;
    LoadedWorld legacySkipped =
        loadAnvilWorld(borderDir, borderDir / "region", skipOpts);
    assert(legacySkipped.chunks == (std::vector<std::pair<int, int>>{{0, 0}}));
    World legacyWorld;
    importWorld(legacySkipped, legacyWorld);

    World streamedWorld;
    AnvilWorldImportSummary summary = loadAnvilWorldInto(
        borderDir, borderDir / "region", streamedWorld, skipOpts);
    assert(summary.loadedChunks == (std::vector<std::pair<int, int>>{{0, 0}}));
    assert(summary.skippedNonFullChunks == 1);
    assert(streamedWorld.isChunkLoaded(0, 0));
    assert(!streamedWorld.isChunkLoaded(1, 0));
    assert(streamedWorld.getBlock({5, 10, 5}) == legacyWorld.getBlock({5, 10, 5}));
    assert(streamedWorld.getBlock({0, 64, 0}).is(Blocks::CHEST));
    assert(streamedWorld.containerEntity({0, 64, 0}) != nullptr);
    assert(streamedWorld.allBlocks() == legacyWorld.allBlocks());
  }

  {
    const auto freshDir = std::filesystem::temp_directory_path() /
                          "redstone-fresh-seeded-world";
    std::filesystem::remove_all(freshDir);
    assert(ensureWorldDirectory(freshDir, -88273645123456789LL));
    assert(!ensureWorldDirectory(freshDir, 999LL)); // Must not overwrite existing level.dat
    const WorldMetadata meta = loadWorldMetadata(freshDir);
    assert(meta.seed == -88273645123456789LL);
    assert(meta.gameTime == 0);
    assert(meta.dimensions.size() == 3);
    assert(meta.findDimension("minecraft:overworld") != nullptr);
    assert(std::filesystem::is_directory(
        freshDir / "dimensions" / "minecraft" / "overworld" / "region"));
    std::filesystem::remove_all(freshDir);
    // Verify obfuscateSeed matches Guava Hashing.sha256().hashLong(0).asLong().
    // SHA-256 of 8 zero bytes starts with af5570f5 a1810b7a -> LE int64 0x7a0b81a1f57055af.
    assert(obfuscateSeed(0) == static_cast<std::int64_t>(0x7a0b81a1f57055afLL));
  }

  {
    // Round-trip players_nether_portal_default_delay & creative_delay in game_rules.dat and legacy level.dat.
    const auto rulesDir = std::filesystem::temp_directory_path() /
                          "redstone-portal-gamerules-roundtrip";
    std::error_code ec;
    std::filesystem::remove_all(rulesDir, ec);
    std::filesystem::create_directories(rulesDir);

    const WorldGameRules defaults = loadWorldGameRules(gameRulesPath(rulesDir));
    assert(defaults.playersNetherPortalDefaultDelay == 80);
    assert(defaults.playersNetherPortalCreativeDelay == 0);

    WorldGameRules custom;
    custom.playersNetherPortalDefaultDelay = 45;
    custom.playersNetherPortalCreativeDelay = 3;
    saveWorldGameRules(rulesDir, custom);

    const WorldGameRules reloaded = loadWorldGameRules(gameRulesPath(rulesDir));
    assert(reloaded.playersNetherPortalDefaultDelay == 45);
    assert(reloaded.playersNetherPortalCreativeDelay == 3);

    nbt::RootTag legacy;
    legacy.value = nbt::Tag::makeCompound();
    nbt::Tag dataTag = nbt::Tag::makeCompound();
    nbt::Tag rulesTag = nbt::Tag::makeCompound();
    rulesTag.put("playersNetherPortalDefaultDelay", nbt::Tag::makeString("120"));
    rulesTag.put("playersNetherPortalCreativeDelay", nbt::Tag::makeString("5"));
    dataTag.put("GameRules", std::move(rulesTag));
    legacy.value.put("Data", std::move(dataTag));
    const WorldGameRules migrated = loadWorldGameRulesFromLevel(legacy);
    assert(migrated.playersNetherPortalDefaultDelay == 120);
    assert(migrated.playersNetherPortalCreativeDelay == 5);

    std::filesystem::remove_all(rulesDir, ec);
  }

  // S4C-P1-4: Unified level.dat_old fallback across assessWorld,
  // loadWorldMetadata (read-only vs restore), and WorldUpgrader::run.
  {
    const auto dir =
        std::filesystem::temp_directory_path() / "redstone-s4c-p1-4-fallback";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    assert(ensureWorldDirectory(dir, 12345LL));
    WorldMetadata meta = loadWorldMetadata(dir);
    setWorldMetadataTime(meta, 321);
    saveWorldMetadata(dir, meta); // writes level.dat (and level.dat_old)
    // Save again so level.dat_old also has gameTime == 321.
    saveWorldMetadata(dir, meta);

    const Bytes corruptPayload{'b', 'a', 'd', '_', 'l', 'e', 'v', 'e', 'l'};
    write(dir / "level.dat", corruptPayload);

    auto readFileBytes = [](const std::filesystem::path &p) {
      std::ifstream in(p, std::ios::binary);
      assert(static_cast<bool>(in));
      return Bytes(std::istreambuf_iterator<char>(in),
                   std::istreambuf_iterator<char>());
    };

    // 1) assessWorld falls back purely read-only.
    const auto rep = storage::assessWorld(
        storage::WorldLayout::detect(dir), nullptr,
        storage::AccessIntent::CheckOnly);
    assert(rep.tier == storage::CompatTier::A_ReadWrite);
    assert(rep.usedLevelDatOld);
    assert(readFileBytes(dir / "level.dat") == corruptPayload);

    // 2) loadWorldMetadata default is strictly read-only and falls back.
    const WorldMetadata roMeta = loadWorldMetadata(dir);
    assert(roMeta.gameTime == 321);
    assert(roMeta.usedLevelDatOld);
    assert(!roMeta.restoredLevelDatFromOld);
    assert(readFileBytes(dir / "level.dat") == corruptPayload);

    // 3) loadWorldMetadata(..., restoreLevelDatFromOld=true) restores level.dat
    // and moves corrupt level.dat to level.dat_corrupted_*.
    const WorldMetadata rwMeta = loadWorldMetadata(dir, true);
    assert(rwMeta.gameTime == 321);
    assert(rwMeta.usedLevelDatOld);
    assert(rwMeta.restoredLevelDatFromOld);
    assert(readFileBytes(dir / "level.dat") != corruptPayload);
    bool foundCorruptedBackup = false;
    for (const auto &entry : std::filesystem::directory_iterator(dir)) {
      if (entry.path().filename().string().starts_with("level.dat_corrupted_"))
        foundCorruptedBackup = true;
    }
    assert(foundCorruptedBackup);
    const WorldMetadata afterRestore = loadWorldMetadata(dir);
    assert(afterRestore.gameTime == 321);
    assert(!afterRestore.usedLevelDatOld);

    // 4) WorldUpgrader::run on already-26.1 world with corrupt level.dat restores it.
    write(dir / "level.dat", corruptPayload);
    {
      storage::WorldUpgradeOptions opts;
      opts.worldRoot = dir;
      opts.createBackup = false;
      const auto upRes = storage::WorldUpgrader::run(opts);
      assert(upRes.ok && !upRes.rolledBack);
      const WorldMetadata healed = loadWorldMetadata(dir);
      assert(healed.gameTime == 321);
      assert(!healed.usedLevelDatOld);
    }

    // 5) WorldUpgrader::run on legacy world with corrupt level.dat + valid legacy level.dat_old
    // must not abort when reading level.dat throws and must preserve valid level.dat_old.
    const auto legacyDir = std::filesystem::temp_directory_path() /
                           "redstone-s4c-p1-4-legacy-upgrader";
    std::filesystem::remove_all(legacyDir, ec);
    std::filesystem::create_directories(legacyDir / "region");
    {
      nbt::RootTag oldLevel;
      oldLevel.value = nbt::Tag::makeCompound();
      nbt::Tag data = nbt::Tag::makeCompound();
      data.put("DataVersion", nbt::Tag::makeInt(2230));
      data.put("version", nbt::Tag::makeInt(19133));
      data.put("Time", nbt::Tag::makeLong(777));
      data.put("LevelName", nbt::Tag::makeString("LegacyFallback"));
      oldLevel.value.put("Data", std::move(data));
      saved_data::writeGzipNbtAtomic(legacyDir / "level.dat_old", oldLevel,
                                     false);
      write(legacyDir / "level.dat", corruptPayload);
    }
    {
      storage::WorldUpgradeOptions opts;
      opts.worldRoot = legacyDir;
      opts.createBackup = false;
      const auto upRes = storage::WorldUpgrader::run(opts);
      assert(upRes.ok && !upRes.rolledBack);
      const WorldMetadata upgraded = loadWorldMetadata(legacyDir);
      assert(upgraded.gameTime == 777);
      assert(!upgraded.usedLevelDatOld);
      // level.dat_old must remain valid NBT (not overwritten with corruptPayload).
      const auto oldDoc = saved_data::readGzipNbt(legacyDir / "level.dat_old");
      assert(oldDoc.has_value() && oldDoc->value.isCompound());
    }
    std::filesystem::remove_all(dir, ec);
    std::filesystem::remove_all(legacyDir, ec);
  }

  // S4C-P1-8: WorldUpgrader eraseCache strips Heightmaps, isLightOn,
  // section BlockLight & SkyLight and rewrites already-current-DV chunks.
  {
    const auto dir =
        std::filesystem::temp_directory_path() / "redstone-s4c-p1-8-erase-cache";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    assert(ensureWorldDirectory(dir, 42LL));
    const auto regDir =
        storage::WorldLayout(dir).regionDir("minecraft:overworld");
    std::filesystem::create_directories(regDir);

    nbt::RootTag chunkDoc;
    chunkDoc.value = nbt::Tag::makeCompound();
    chunkDoc.value.put("DataVersion", nbt::Tag::makeInt(4786));
    chunkDoc.value.put("xPos", nbt::Tag::makeInt(0));
    chunkDoc.value.put("zPos", nbt::Tag::makeInt(0));
    chunkDoc.value.put("yPos", nbt::Tag::makeInt(-4));
    chunkDoc.value.put("Status", nbt::Tag::makeString("minecraft:full"));
    chunkDoc.value.put("isLightOn", nbt::Tag::makeByte(1));
    nbt::Tag hm = nbt::Tag::makeCompound();
    hm.put("WORLD_SURFACE", nbt::Tag::makeLongArray({1, 2, 3}));
    chunkDoc.value.put("Heightmaps", std::move(hm));
    nbt::Tag sec = nbt::Tag::makeCompound();
    sec.put("Y", nbt::Tag::makeByte(0));
    sec.put("BlockLight", nbt::Tag::makeByteArray(std::vector<std::int8_t>(2048, 0x11)));
    sec.put("SkyLight", nbt::Tag::makeByteArray(std::vector<std::int8_t>(2048, 0x77)));
    std::vector<nbt::Tag> secList;
    secList.push_back(std::move(sec));
    chunkDoc.value.put("sections", nbt::Tag::makeList(10, std::move(secList)));
    assert(region::writeChunkNbt(regDir, 0, 0, nbt::writeRoot(chunkDoc)).wrote);

    storage::WorldUpgradeOptions opts;
    opts.worldRoot = dir;
    opts.createBackup = false;
    opts.eraseCache = true;
    const auto res1 = storage::WorldUpgrader::run(opts);
    assert(res1.ok && !res1.rolledBack);
    assert(res1.upgradedChunks == 1);
    assert(res1.skippedChunks == 0);

    const auto rr = region::readChunkNbt(regDir, 0, 0);
    assert(rr.status == region::ReadStatus::Found);
    const nbt::RootTag stripped = nbt::parseRoot(rr.nbt);
    assert(!stripped.value.contains("Heightmaps"));
    assert(!stripped.value.contains("isLightOn"));
    const nbt::Tag *sections = stripped.value.get("sections");
    assert(sections && sections->isList() && sections->asList().size() == 1);
    const nbt::Tag &sec0 = sections->asList()[0];
    assert(!sec0.contains("BlockLight"));
    assert(!sec0.contains("SkyLight"));

    // Second pass with eraseCache=true on already-erased DV 4786 chunk skips rewrite.
    const auto res2 = storage::WorldUpgrader::run(opts);
    assert(res2.ok && !res2.rolledBack);
    assert(res2.upgradedChunks == 0);
    assert(res2.skippedChunks == 1);

    std::filesystem::remove_all(dir, ec);
  }

  // S4C-P1-9: SavedData missing DataVersion defaults to 1343, and corrupt
  // SavedData files recover to defaults without stopping world load.
  {
    const auto dir =
        std::filesystem::temp_directory_path() / "redstone-s4c-p1-9-saveddata";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    assert(ensureWorldDirectory(dir, 9999LL));

    // 1) world_clocks.dat missing DataVersion defaults to 1343 and upgrades cleanly.
    const auto clocksPath = dir / "data" / "minecraft" / "world_clocks.dat";
    {
      nbt::RootTag doc;
      doc.value = nbt::Tag::makeCompound();
      nbt::Tag data = nbt::Tag::makeCompound();
      nbt::Tag ow = nbt::Tag::makeCompound();
      ow.put("total_ticks", nbt::Tag::makeLong(9876));
      ow.put("paused", nbt::Tag::makeByte(0));
      data.put("minecraft:overworld", std::move(ow));
      doc.value.put("data", std::move(data));
      saved_data::writeGzipNbtAtomic(clocksPath, doc, false);
    }
    const WorldClocks clocksNoDv = WorldClocks::load(clocksPath);
    assert(clocksNoDv.state(BuiltinWorldClock::Overworld).totalTicks == 9876);

    // 2) game_rules.dat missing DataVersion defaults to 1343 and upgrades cleanly.
    const auto rulesPath = gameRulesPath(dir);
    {
      nbt::RootTag doc;
      doc.value = nbt::Tag::makeCompound();
      nbt::Tag data = nbt::Tag::makeCompound();
      data.put("minecraft:random_tick_speed", nbt::Tag::makeInt(9));
      doc.value.put("data", std::move(data));
      saved_data::writeGzipNbtAtomic(rulesPath, doc, false);
    }
    const WorldGameRules rulesNoDv = loadWorldGameRules(rulesPath);
    assert(rulesNoDv.randomTickSpeed == 9);

    // 3) Corrupt world_clocks.dat, weather.dat, game_rules.dat recover to
    // defaults during loadWorldMetadata without stopping world load or
    // overwriting the corrupt files.
    const Bytes garbage{'c', 'o', 'r', 'r', 'u', 'p', 't', '!'};
    const auto weatherPath = dir / "data" / "minecraft" / "weather.dat";
    write(clocksPath, garbage);
    write(weatherPath, garbage);
    write(rulesPath, garbage);

    std::string clockErr;
    const WorldClocks recoveredClocks =
        WorldClocks::loadOrDefault(clocksPath, &clockErr);
    assert(!clockErr.empty());
    assert(recoveredClocks.state(BuiltinWorldClock::Overworld).totalTicks == 0);

    const WorldMetadata meta = loadWorldMetadata(dir);
    assert(meta.seed == 9999LL);
    assert(meta.worldClocks.state(BuiltinWorldClock::Overworld).totalTicks == 0);
    assert(!meta.raining && !meta.thundering);
    assert(meta.gameRules.randomTickSpeed == 3);

    auto readFileBytes = [](const std::filesystem::path &p) {
      std::ifstream in(p, std::ios::binary);
      assert(static_cast<bool>(in));
      return Bytes(std::istreambuf_iterator<char>(in),
                   std::istreambuf_iterator<char>());
    };
    assert(readFileBytes(clocksPath) == garbage);
    assert(readFileBytes(weatherPath) == garbage);
    assert(readFileBytes(rulesPath) == garbage);

    // 4) Numeric DataVersion via getIntOr (Byte/Short/Long/Float/Double + non-numeric fallback to 1343)
    const auto borderPath = dir / "data" / "minecraft" / "world_border.dat";
    {
      nbt::RootTag doc;
      doc.value = nbt::Tag::makeCompound();
      doc.value.put("DataVersion", nbt::Tag::makeShort(3953));
      nbt::Tag data = nbt::Tag::makeCompound();
      data.put("BorderCenterX", nbt::Tag::makeDouble(44.0));
      data.put("BorderSize", nbt::Tag::makeDouble(256.0));
      doc.value.put("data", std::move(data));
      saved_data::writeGzipNbtAtomic(borderPath, doc, false);
      const WorldBorder wbShort = WorldBorder::load(borderPath);
      assert(std::abs(wbShort.centerX() - 44.0) < 1e-9);
      assert(std::abs(wbShort.size() - 256.0) < 1e-9);
    }
    {
      nbt::RootTag doc;
      doc.value = nbt::Tag::makeCompound();
      doc.value.put("DataVersion", nbt::Tag::makeDouble(4786.0));
      nbt::Tag data = nbt::Tag::makeCompound();
      nbt::Tag ow = nbt::Tag::makeCompound();
      ow.put("total_ticks", nbt::Tag::makeLong(4321));
      ow.put("paused", nbt::Tag::makeByte(0));
      data.put("minecraft:overworld", std::move(ow));
      doc.value.put("data", std::move(data));
      saved_data::writeGzipNbtAtomic(clocksPath, doc, false);
      const WorldClocks clocksDouble = WorldClocks::load(clocksPath);
      assert(clocksDouble.state(BuiltinWorldClock::Overworld).totalTicks == 4321);
    }
    {
      nbt::RootTag doc;
      doc.value = nbt::Tag::makeCompound();
      doc.value.put("DataVersion", nbt::Tag::makeLong(4772));
      nbt::Tag data = nbt::Tag::makeCompound();
      data.put("minecraft:random_tick_speed", nbt::Tag::makeInt(7));
      doc.value.put("data", std::move(data));
      saved_data::writeGzipNbtAtomic(rulesPath, doc, false);
      const WorldGameRules rulesLong = loadWorldGameRules(rulesPath);
      assert(rulesLong.randomTickSpeed == 7);
    }
    {
      nbt::RootTag doc;
      doc.value = nbt::Tag::makeCompound();
      doc.value.put("DataVersion", nbt::Tag::makeString("not-a-number"));
      nbt::Tag data = nbt::Tag::makeCompound();
      data.put("center_x", nbt::Tag::makeDouble(-16.0));
      data.put("size", nbt::Tag::makeDouble(128.0));
      doc.value.put("data", std::move(data));
      saved_data::writeGzipNbtAtomic(borderPath, doc, false);
      const WorldBorder wbStrDv = WorldBorder::load(borderPath);
      assert(std::abs(wbStrDv.centerX() - (-16.0)) < 1e-9);
      assert(std::abs(wbStrDv.size() - 128.0) < 1e-9);
    }

    // 5) Corrupt world_border.dat and missing 'data' compound recover to default border
    //    without throwing, while future DataVersion 99999 still throws nbt::Error.
    {
      write(borderPath, garbage);
      const WorldBorder recovered = WorldBorder::load(borderPath);
      assert(std::abs(recovered.size() - WorldBorder::kMaxSize) < 1.0);
      assert(readFileBytes(borderPath) == garbage);

      nbt::RootTag missingData;
      missingData.value = nbt::Tag::makeCompound();
      missingData.value.put("DataVersion", nbt::Tag::makeInt(4786));
      saved_data::writeGzipNbtAtomic(borderPath, missingData, false);
      const WorldBorder recoveredMissingData = WorldBorder::load(borderPath);
      assert(std::abs(recoveredMissingData.size() - WorldBorder::kMaxSize) < 1.0);

      nbt::RootTag futureBorder;
      futureBorder.value = nbt::Tag::makeCompound();
      futureBorder.value.put("DataVersion", nbt::Tag::makeInt(99999));
      futureBorder.value.put("data", nbt::Tag::makeCompound());
      saved_data::writeGzipNbtAtomic(borderPath, futureBorder, false);
      bool threwFuture = false;
      try {
        (void)WorldBorder::load(borderPath);
      } catch (const nbt::Error &) {
        threwFuture = true;
      }
      assert(threwFuture);
    }

    std::filesystem::remove_all(dir, ec);
  }

  // S4C-P1-4 (R1): saveWorldMetadata must never rotate a corrupt level.dat over
  // a valid level.dat_old (even when metadata.usedLevelDatOld is false or
  // level.dat_old cannot be restored).
  {
    const auto dir = std::filesystem::temp_directory_path() /
                     "redstone-s4c-p1-4-save-backup-guard";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    assert(ensureWorldDirectory(dir, 5555LL));
    WorldMetadata meta = loadWorldMetadata(dir);
    setWorldMetadataTime(meta, 111);
    saveWorldMetadata(dir, meta);
    saveWorldMetadata(dir, meta); // level.dat and level.dat_old both valid (111)

    const Bytes corruptPayload{'b', 'a', 'd', '_', 'd', 'a', 't'};
    write(dir / "level.dat", corruptPayload);

    // Caller holds metadata with usedLevelDatOld == false and saves new time 222.
    setWorldMetadataTime(meta, 222);
    meta.usedLevelDatOld = false;
    saveWorldMetadata(dir, meta);

    const auto mainDoc = saved_data::readGzipNbt(dir / "level.dat");
    const auto oldDoc = saved_data::readGzipNbt(dir / "level.dat_old");
    assert(mainDoc.has_value() &&
           mainDoc->value.get("Data")->get("Time")->asNumber() == 222);
    assert(oldDoc.has_value() &&
           oldDoc->value.get("Data")->get("Time")->asNumber() == 111);

    // Also when level.dat is corrupt and level.dat_old is absent (restore fails),
    // saveWorldMetadata must NOT copy corrupt level.dat into level.dat_old.
    std::filesystem::remove(dir / "level.dat_old", ec);
    write(dir / "level.dat", corruptPayload);
    setWorldMetadataTime(meta, 333);
    saveWorldMetadata(dir, meta);
    const auto mainDoc2 = saved_data::readGzipNbt(dir / "level.dat");
    assert(mainDoc2.has_value() &&
           mainDoc2->value.get("Data")->get("Time")->asNumber() == 333);
    assert(!std::filesystem::exists(dir / "level.dat_old"));

    std::filesystem::remove_all(dir, ec);
  }

  // S4C-P1-3: Wrong-typed Heightmaps tag or wrong-typed individual heightmap
  // entry falls back to per-map rebuild instead of rejecting intact chunk data.
  {
    auto makeBaseChunk = []() {
      nbt::RootTag root;
      root.value = nbt::Tag::makeCompound();
      root.value.put("DataVersion", nbt::Tag::makeInt(4786));
      root.value.put("xPos", nbt::Tag::makeInt(0));
      root.value.put("zPos", nbt::Tag::makeInt(0));
      root.value.put("yPos", nbt::Tag::makeInt(-4));
      root.value.put("Status", nbt::Tag::makeString("minecraft:full"));
      nbt::Tag sec = nbt::Tag::makeCompound();
      sec.put("Y", nbt::Tag::makeByte(0));
      nbt::Tag states = nbt::Tag::makeCompound();
      nbt::Tag palEntry = nbt::Tag::makeCompound();
      palEntry.put("Name", nbt::Tag::makeString("minecraft:stone"));
      states.put("palette", nbt::Tag::makeList(10, {std::move(palEntry)}));
      sec.put("block_states", std::move(states));
      root.value.put("sections", nbt::Tag::makeList(10, {std::move(sec)}));
      return root;
    };

    // 1) Non-compound Heightmaps tag -> skipped, chunk decodes Ok with empty heightmaps.
    {
      nbt::RootTag badHmRoot = makeBaseChunk();
      badHmRoot.value.put("Heightmaps", nbt::Tag::makeInt(12345));
      const auto decoded = terrain::decodeChunkNbt(nbt::writeRoot(badHmRoot));
      assert(decoded.status == terrain::DecodeStatus::Ok);
      assert(decoded.heightmaps.empty());
      assert(decoded.sections.size() == 1);
    }

    // 2) Wrong-typed individual heightmap entry -> only bad entry skipped,
    //    valid sibling heightmap preserved, chunk decodes Ok.
    {
      nbt::RootTag mixedHmRoot = makeBaseChunk();
      nbt::Tag hm = nbt::Tag::makeCompound();
      hm.put("WORLD_SURFACE", nbt::Tag::makeString("corrupt-entry"));
      hm.put("MOTION_BLOCKING", nbt::Tag::makeLongArray({11, 22, 33}));
      mixedHmRoot.value.put("Heightmaps", std::move(hm));
      const auto decoded = terrain::decodeChunkNbt(nbt::writeRoot(mixedHmRoot));
      assert(decoded.status == terrain::DecodeStatus::Ok);
      assert(!decoded.heightmaps.contains(HeightmapType::WorldSurface));
      assert(decoded.heightmaps.contains(HeightmapType::MotionBlocking));
      assert(decoded.heightmaps.at(HeightmapType::MotionBlocking).size() == 3);
      assert(decoded.heightmaps.at(HeightmapType::MotionBlocking)[0] == 11);
    }
  }

  // Track 4-C P1: WorldUpgrader::run upgrades poi/r.*.mca chunks (missing DV -> 1945,
  // ReorganizePoi, PoiTypeRenameFix bee_hive -> beehive, ForcePoiRebuild, PoiTypeRemoveFix
  // unemployed/nitwit) to DataVersion 4786, skips on second pass, and rolls back on fault.
  {
    const auto dir =
        std::filesystem::temp_directory_path() / "redstone-track4c-poi-upgrader";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    assert(ensureWorldDirectory(dir, 1337LL));
    auto stampLevelDatVersion = [&](std::int32_t dv) {
      const auto lp = dir / "level.dat";
      auto parsed = saved_data::readGzipNbt(lp);
      assert(parsed.has_value());
      nbt::Tag *data = parsed->value.get("Data");
      assert(data && data->isCompound());
      data->put("DataVersion", nbt::Tag::makeInt(dv));
      if (nbt::Tag *ver = data->get("Version"); ver && ver->isCompound())
        ver->put("Id", nbt::Tag::makeInt(dv));
      saved_data::writeGzipNbtAtomic(lp, *parsed, false);
    };
    stampLevelDatVersion(2230);
    const auto poiDir =
        storage::WorldLayout(dir).dimensionRoot("minecraft:overworld") / "poi";
    std::filesystem::create_directories(poiDir);

    // Pre-1946 POI chunk (no DataVersion, top-level "4" list with bee_hive + unemployed).
    nbt::RootTag legacyPoi;
    legacyPoi.value = nbt::Tag::makeCompound();
    nbt::Tag recBee = nbt::Tag::makeCompound();
    recBee.put("pos", nbt::Tag::makeIntArray({5, 68, 7}));
    recBee.put("type", nbt::Tag::makeString("minecraft:bee_hive"));
    recBee.put("free_tickets", nbt::Tag::makeInt(3));
    nbt::Tag recUnemployed = nbt::Tag::makeCompound();
    recUnemployed.put("pos", nbt::Tag::makeIntArray({6, 68, 7}));
    recUnemployed.put("type", nbt::Tag::makeString("minecraft:unemployed"));
    recUnemployed.put("free_tickets", nbt::Tag::makeInt(1));
    std::vector<nbt::Tag> recList;
    recList.push_back(std::move(recBee));
    recList.push_back(std::move(recUnemployed));
    legacyPoi.value.put("4", nbt::Tag::makeList(10, std::move(recList)));
    const auto rawLegacyBytes = nbt::writeRoot(legacyPoi);
    assert(region::writeChunkNbt(poiDir, 0, 0, rawLegacyBytes).wrote);

    // 1) Fault before writing level.dat must roll back poi/r.0.0.mca.
    {
      storage::WorldUpgradeOptions faultOpts;
      faultOpts.worldRoot = dir;
      faultOpts.createBackup = false;
      faultOpts.testFaultPoint = storage::UpgradeFaultPoint::BeforeWriteLevelDat;
      const auto faultRes = storage::WorldUpgrader::run(faultOpts);
      assert(!faultRes.ok && faultRes.rolledBack);
      const auto afterRollback = region::readChunkNbt(poiDir, 0, 0);
      assert(afterRollback.status == region::ReadStatus::Found);
      const nbt::RootTag rbDoc = nbt::parseRoot(afterRollback.nbt);
      assert(!rbDoc.value.contains("DataVersion") && rbDoc.value.contains("4"));
    }

    // 2) Full upgrade converts POI chunk to DataVersion 4786, renames bee_hive -> beehive,
    //    strips unemployed, and clears Valid (ForcePoiRebuild).
    {
      storage::WorldUpgradeOptions opts;
      opts.worldRoot = dir;
      opts.createBackup = false;
      const auto res1 = storage::WorldUpgrader::run(opts);
      assert(res1.ok && !res1.rolledBack);
      assert(res1.upgradedChunks == 1 && res1.skippedChunks == 0);

      const auto rr = region::readChunkNbt(poiDir, 0, 0);
      assert(rr.status == region::ReadStatus::Found);
      const nbt::RootTag upgraded = nbt::parseRoot(rr.nbt);
      const nbt::Tag *dv = upgraded.value.get("DataVersion");
      assert(dv && dv->isInt() && dv->asNumber() == 4786);
      assert(!upgraded.value.contains("4"));
      const DecodedPoiChunk dec = decodePoiChunk(rr.nbt, -4, 19);
      assert(dec.status == DecodedPoiChunk::Status::Ok);
      assert(!dec.upgraded && dec.sourceDataVersion == 4786);
      assert(dec.sections.size() == 1 && dec.sections[0].sectionY == 4);
      assert(!dec.sections[0].valid);
      assert(dec.sections[0].entries.size() == 1);
      assert(dec.sections[0].entries[0].type() == PoiTypeId::Beehive);
      assert(dec.sections[0].entries[0].freeTickets() == 3);

      // 3) Second run (with legacy level.dat DV so upgrader scans poi/) skips
      //    already-current DV 4786 POI chunk.
      stampLevelDatVersion(2230);
      const auto res2 = storage::WorldUpgrader::run(opts);
      assert(res2.ok && !res2.rolledBack);
      assert(res2.upgradedChunks == 0 && res2.skippedChunks == 1);
    }

    std::filesystem::remove_all(dir, ec);
  }

  // Track 4-C P1: PlayerDataStorage migrates legacy SpawnX/SpawnY/SpawnZ/
  // SpawnAngle/SpawnDimension/SpawnForced when modern `respawn` compound is absent.
  {
    World world;
    ServerPlayer player(world, Vec3{0.5, 64.0, 0.5}, "LegacyRespawn");
    nbt::RootTag legacyDoc;
    legacyDoc.value = nbt::Tag::makeCompound();
    legacyDoc.value.put("DataVersion", nbt::Tag::makeInt(3955));
    legacyDoc.value.put("SpawnX", nbt::Tag::makeInt(123));
    legacyDoc.value.put("SpawnY", nbt::Tag::makeInt(70));
    legacyDoc.value.put("SpawnZ", nbt::Tag::makeInt(-45));
    legacyDoc.value.put("SpawnAngle", nbt::Tag::makeFloat(135.0f));
    legacyDoc.value.put("SpawnDimension",
                        nbt::Tag::makeString("minecraft:the_nether"));
    legacyDoc.value.put("SpawnForced", nbt::Tag::makeByte(1));

    const LoadedPlayerData direct =
        PlayerDataStorage::decodePlayer(player, legacyDoc);
    assert(player.respawnPos.has_value() && (*player.respawnPos == Pos{123, 70, -45}));
    assert(player.respawnDimensionId == "minecraft:the_nether");
    assert(std::abs(player.respawnYaw - 135.0f) < 1.0e-4f);
    assert(std::abs(player.respawnPitch - 0.0f) < 1.0e-4f);
    assert(direct.respawnForced && player.respawnForced);

    // Also verify disk load() upgrades legacy SpawnX/Y/Z into modern `respawn` compound.
    const auto dir =
        std::filesystem::temp_directory_path() / "redstone-track4c-legacy-player";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    PlayerDataStorage pds(dir);
    const std::string uuid = "12345678-1234-4321-8765-123456789abc";
    saved_data::writeGzipNbtAtomic(pds.playerFilePath(uuid), legacyDoc, false);

    ServerPlayer loadedPlayer(world, Vec3{0.5, 64.0, 0.5}, "LegacyRespawnDisk");
    const auto loaded = pds.load(uuid, loadedPlayer);
    assert(loaded.has_value());
    assert(loadedPlayer.respawnPos.has_value() &&
           (*loadedPlayer.respawnPos == Pos{123, 70, -45}));
    assert(loadedPlayer.respawnDimensionId == "minecraft:the_nether");
    assert(std::abs(loadedPlayer.respawnYaw - 135.0f) < 1.0e-4f);
    assert(std::abs(loadedPlayer.respawnPitch - 0.0f) < 1.0e-4f);
    assert(loaded->respawnForced && loadedPlayer.respawnForced);
    assert(loaded->rawDocument.value.contains("respawn"));
    assert(!loaded->rawDocument.value.contains("SpawnX"));

    // Verify encodePlayer preserves player.respawnForced even with default arg.
    const nbt::RootTag reencoded =
        PlayerDataStorage::encodePlayer(loadedPlayer, "minecraft:overworld");
    const nbt::Tag *respawnOut = reencoded.value.get("respawn");
    assert(respawnOut && respawnOut->isCompound());
    const nbt::Tag *forcedOut = respawnOut->get("forced");
    assert(forcedOut && forcedOut->isByte() && forcedOut->asNumber() == 1);
    std::filesystem::remove_all(dir, ec);
  }

  // Track 4-C P1: WorldMetadata persists & loads spawnDimension, spawnYaw, spawnPitch.
  {
    const auto dir =
        std::filesystem::temp_directory_path() / "redstone-track4c-world-spawn-rot";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    assert(ensureWorldDirectory(dir, 2026LL));
    WorldMetadata meta = loadWorldMetadata(dir);
    setWorldMetadataSpawn(meta, Pos{12, 72, -8}, "minecraft:the_nether", 95.5f,
                          -22.25f);
    saveWorldMetadata(dir, meta);

    const WorldMetadata reloaded = loadWorldMetadata(dir);
    assert((reloaded.spawnPos == Pos{12, 72, -8}));
    assert(reloaded.spawnDimension == "minecraft:the_nether");
    assert(std::abs(reloaded.spawnYaw - 95.5f) < 1.0e-4f);
    assert(std::abs(reloaded.spawnPitch - (-22.25f)) < 1.0e-4f);
    std::filesystem::remove_all(dir, ec);
  }

  // S4R-P1-1: BlendingDataFix (DV 2832 & DV 4295) populates min_section /
  // max_section so runtime decodeBlendingDataTag decodes upgraded chunks cleanly.
  {
    // 1) Pre-2832 Overworld chunk with Y=0 bedrock -> below_zero_retrogen -> 0..16.
    nbt::RootTag pre2832;
    pre2832.value = nbt::Tag::makeCompound();
    pre2832.value.put("DataVersion", nbt::Tag::makeInt(2730));
    nbt::Tag lvl = nbt::Tag::makeCompound();
    lvl.put("xPos", nbt::Tag::makeInt(0));
    lvl.put("zPos", nbt::Tag::makeInt(0));
    lvl.put("Status", nbt::Tag::makeString("full"));
    nbt::Tag sec0 = nbt::Tag::makeCompound();
    sec0.put("Y", nbt::Tag::makeByte(0));
    std::vector<nbt::Tag> pal;
    {
      nbt::Tag entry = nbt::Tag::makeCompound();
      entry.put("Name", nbt::Tag::makeString("minecraft:bedrock"));
      pal.push_back(std::move(entry));
    }
    sec0.put("Palette", nbt::Tag::makeList(10, std::move(pal)));
    sec0.put("BlockStates", nbt::Tag::makeLongArray(std::vector<std::int64_t>(256, 0)));
    std::vector<nbt::Tag> secs;
    secs.push_back(std::move(sec0));
    lvl.put("Sections", nbt::Tag::makeList(10, std::move(secs)));
    pre2832.value.put("Level", std::move(lvl));

    assert(DataFixer::upgradeChunkNbt(pre2832, "minecraft:overworld"));
    const nbt::Tag *bd1 = pre2832.value.get("blending_data");
    assert(bd1 && bd1->isCompound());
    assert(!bd1->contains("old_noise"));
    assert(bd1->get("min_section") && bd1->get("min_section")->asNumber() == 0);
    assert(bd1->get("max_section") && bd1->get("max_section")->asNumber() == 16);
    const auto decoded1 = worldgen::decodeBlendingDataTag(*bd1);
    assert(decoded1 != nullptr && decoded1->minSectionY == 0 &&
           decoded1->sectionCount == 16);

    // 2) DV 3000 Overworld chunk (no retrogen, Status=full, old_noise only) ->
    //    DV 4295 replaces old_noise with min_section=-4, max_section=20.
    nbt::RootTag v3000;
    v3000.value = nbt::Tag::makeCompound();
    v3000.value.put("DataVersion", nbt::Tag::makeInt(3000));
    v3000.value.put("xPos", nbt::Tag::makeInt(1));
    v3000.value.put("zPos", nbt::Tag::makeInt(2));
    v3000.value.put("Status", nbt::Tag::makeString("minecraft:full"));
    nbt::Tag oldBd = nbt::Tag::makeCompound();
    oldBd.put("old_noise", nbt::Tag::makeByte(1));
    v3000.value.put("blending_data", std::move(oldBd));

    assert(DataFixer::upgradeChunkNbt(v3000, "minecraft:overworld"));
    const nbt::Tag *bd2 = v3000.value.get("blending_data");
    assert(bd2 && bd2->isCompound());
    assert(!bd2->contains("old_noise"));
    assert(bd2->get("min_section") && bd2->get("min_section")->asNumber() == -4);
    assert(bd2->get("max_section") && bd2->get("max_section")->asNumber() == 20);
    const auto decoded2 = worldgen::decodeBlendingDataTag(*bd2);
    assert(decoded2 != nullptr && decoded2->minSectionY == -4 &&
           decoded2->sectionCount == 24);

    // 3) Nether chunk removes Overworld blending_data at DV 4295.
    nbt::RootTag netherV3000;
    netherV3000.value = nbt::Tag::makeCompound();
    netherV3000.value.put("DataVersion", nbt::Tag::makeInt(3000));
    netherV3000.value.put("Status", nbt::Tag::makeString("minecraft:full"));
    nbt::Tag strayBd = nbt::Tag::makeCompound();
    strayBd.put("old_noise", nbt::Tag::makeByte(1));
    netherV3000.value.put("blending_data", std::move(strayBd));
    assert(DataFixer::upgradeChunkNbt(netherV3000, "minecraft:the_nether"));
    assert(!netherV3000.value.contains("blending_data"));
  }

  // S4R-P1-2: WorldUpgrader POI pass logs a warning and skips an allocated slot
  // whose external .mcc payload is missing, instead of aborting & rolling back.
  {
    const auto dir = std::filesystem::temp_directory_path() /
                     "redstone-s4r-p1-2-poi-missing-mcc";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    assert(ensureWorldDirectory(dir, 2026LL));
    {
      const auto lp = dir / "level.dat";
      auto parsed = saved_data::readGzipNbt(lp);
      assert(parsed.has_value());
      nbt::Tag *data = parsed->value.get("Data");
      assert(data && data->isCompound());
      data->put("DataVersion", nbt::Tag::makeInt(3953));
      if (nbt::Tag *ver = data->get("Version"); ver && ver->isCompound())
        ver->put("Id", nbt::Tag::makeInt(3953));
      saved_data::writeGzipNbtAtomic(lp, *parsed, false);
    }
    const auto poiDir =
        storage::WorldLayout(dir).dimensionRoot("minecraft:overworld") / "poi";
    std::filesystem::create_directories(poiDir);

    nbt::RootTag poiDoc;
    poiDoc.value = nbt::Tag::makeCompound();
    poiDoc.value.put("DataVersion", nbt::Tag::makeInt(3953));
    poiDoc.value.put("Sections", nbt::Tag::makeCompound());
    const auto poiBytes = nbt::writeRoot(poiDoc);
    assert(region::writeChunkNbt(poiDir, 0, 0, poiBytes).wrote);
    assert(region::writeChunkNbt(poiDir, 1, 0, poiBytes).wrote);

    // Patch chunk (1, 0) in r.0.0.mca to an external stream marker (version 128|2)
    // with no c.1.0.mcc file present on disk.
    const auto mcaPath = poiDir / "r.0.0.mca";
    {
      std::fstream f(mcaPath, std::ios::in | std::ios::out | std::ios::binary);
      assert(f.is_open());
      std::array<std::uint8_t, 4> loc{};
      f.seekg(4); // slot (1, 0) = index 1 -> offset 4
      f.read(reinterpret_cast<char *>(loc.data()), 4);
      const std::uint32_t sector = (static_cast<std::uint32_t>(loc[0]) << 16) |
                                   (static_cast<std::uint32_t>(loc[1]) << 8) |
                                   static_cast<std::uint32_t>(loc[2]);
      assert(sector >= 2);
      const std::array<std::uint8_t, 5> extHeader{0, 0, 0, 1, 0x82};
      f.seekp(static_cast<std::streamoff>(sector) * 4096);
      f.write(reinterpret_cast<const char *>(extHeader.data()), 5);
    }
    const auto checkMissing = region::readChunkNbt(poiDir, 1, 0);
    assert(checkMissing.status == region::ReadStatus::Corrupt);

    storage::WorldUpgradeOptions opts;
    opts.worldRoot = dir;
    opts.createBackup = false;
    const auto upRes = storage::WorldUpgrader::run(opts);
    assert(upRes.ok && !upRes.rolledBack);
    assert(upRes.upgradedChunks == 1);
    assert(upRes.skippedChunks == 1);
    const auto okChunk = region::readChunkNbt(poiDir, 0, 0);
    assert(okChunk.status == region::ReadStatus::Found);
    const nbt::RootTag okDoc = nbt::parseRoot(okChunk.nbt);
    assert(okDoc.value.get("DataVersion")->asNumber() == 4786);
    std::filesystem::remove_all(dir, ec);
  }

  // S5D-P0-13: Heterogeneous NbtList memory, disk (writeRoot/parseRoot), and
  // network (writeNetworkAny/readNetworkAny) round-trip matching 26.1 ListTag.
  {
    nbt::Tag regularCompound = nbt::Tag::makeCompound();
    regularCompound.put("a", nbt::Tag::makeInt(1));

    nbt::Tag emptyKeyCompound = nbt::Tag::makeCompound();
    emptyKeyCompound.put("", nbt::Tag::makeInt(42));

    nbt::Tag nestedMixed = nbt::Tag::makeList(
        0, {nbt::Tag::makeByte(1), nbt::Tag::makeDouble(2.5)});

    std::vector<nbt::Tag> elems;
    elems.push_back(nbt::Tag::makeInt(7));
    elems.push_back(nbt::Tag::makeString("hello"));
    elems.push_back(regularCompound);
    elems.push_back(emptyKeyCompound);
    elems.push_back(nestedMixed);
    nbt::Tag mixed = nbt::Tag::makeList(0, std::move(elems));
    assert(mixed.identifyRawListElementType() == 10);

    // Homogeneous list of single-empty-key compounds must also double-wrap on wire
    // so it unwraps back to [{"": "inner"}], NOT ["inner"].
    nbt::Tag singleWrapperLike = nbt::Tag::makeCompound();
    singleWrapperLike.put("", nbt::Tag::makeString("inner"));
    nbt::Tag homogWrapperLike =
        nbt::Tag::makeList(10, {singleWrapperLike});

    nbt::RootTag doc{"", nbt::Tag::makeCompound()};
    doc.value.put("mixed", mixed);
    doc.value.put("homog_empty_key", homogWrapperLike);

    // Disk round-trip
    const auto diskBytes = nbt::writeRoot(doc);
    const nbt::RootTag diskDecoded = nbt::parseRoot(diskBytes);
    assert(diskDecoded.value == doc.value);
    const auto &diskMixed = diskDecoded.value.get("mixed")->asList();
    assert(diskMixed.size() == 5);
    assert(diskMixed[0].isInt() && diskMixed[0].asNumber() == 7);
    assert(diskMixed[1].isString() && diskMixed[1].asStringView() == "hello");
    assert(diskMixed[2].isCompound() && diskMixed[2].get("a")->asNumber() == 1);
    assert(diskMixed[3].isCompound() && diskMixed[3].asCompound().size() == 1 &&
           diskMixed[3].get("")->isInt() &&
           diskMixed[3].get("")->asNumber() == 42);
    assert(diskMixed[4].isList() && diskMixed[4].asList().size() == 2 &&
           diskMixed[4].asList()[0].isByte() &&
           diskMixed[4].asList()[1].isDouble());
    const auto &diskHomog = diskDecoded.value.get("homog_empty_key")->asList();
    assert(diskHomog.size() == 1 && diskHomog[0].isCompound() &&
           diskHomog[0].get("")->asStringView() == "inner");

    // Network round-trip
    const auto netBytes = nbt::writeNetworkAny(doc.value);
    const nbt::Tag netDecoded = nbt::readNetworkAny(netBytes);
    assert(netDecoded == doc.value);
    const auto &netMixed = netDecoded.get("mixed")->asList();
    assert(netMixed[0].isInt() && netMixed[0].asNumber() == 7);
    assert(netMixed[1].isString() && netMixed[1].asStringView() == "hello");
    assert(netMixed[3].isCompound() && netMixed[3].get("")->asNumber() == 42);
  }
  // S5D-P2-2: Duplicate keys in disk NBT compounds keep the last value
  // (CompoundTag.java:57-70) without throwing or leaking NbtArena refs.
  {
    Bytes raw = root();
    integer(raw, "k", 1);
    tag(raw, 10, "nested");
    integer(raw, "inner", 10);
    raw.push_back(0);
    integer(raw, "k", 2);
    tag(raw, 10, "nested");
    integer(raw, "inner", 20);
    raw.push_back(0);
    raw.push_back(0);
    const nbt::RootTag parsed = nbt::parseRoot(raw);
    assert(parsed.value.asCompound().size() == 2);
    assert(parsed.value.get("k") && parsed.value.get("k")->asNumber() == 2);
    assert(parsed.value.get("nested") &&
           parsed.value.get("nested")->get("inner")->asNumber() == 20);

    // Also test indexed compound (> Compound::kIndexThreshold keys) with duplicate key.
    Bytes large = root();
    for (int i = 0; i < 40; ++i)
      integer(large, "k" + std::to_string(i), i);
    integer(large, "k5", 555);
    large.push_back(0);
    const nbt::RootTag parsedLarge = nbt::parseRoot(large);
    assert(parsedLarge.value.asCompound().size() == 40);
    assert(parsedLarge.value.get("k5")->asNumber() == 555);
  }
  // S5D-P2-3: Disk NBT writeRoot falls back to empty string for >65535B UTF-8
  // strings (NbtIo.StringFallbackDataOutput), while writeNetworkAny still throws.
  {
    const std::string hugeAscii(70000, 'a');
    const std::string hugeModUtf8(40000, '\0'); // 80000 bytes in Modified UTF-8
    nbt::RootTag doc{"", nbt::Tag::makeCompound()};
    doc.value.put("ok", nbt::Tag::makeInt(42));
    doc.value.put("huge_ascii", nbt::Tag::makeString(hugeAscii));
    doc.value.put("huge_mod", nbt::Tag::makeString(hugeModUtf8));

    const auto diskBytes = nbt::writeRoot(doc);
    const nbt::RootTag decoded = nbt::parseRoot(diskBytes);
    assert(decoded.value.get("ok")->asNumber() == 42);
    assert(decoded.value.get("huge_ascii")->isString() &&
           decoded.value.get("huge_ascii")->asStringView().empty());
    assert(decoded.value.get("huge_mod")->isString() &&
           decoded.value.get("huge_mod")->asStringView().empty());

    bool netThrew = false;
    try {
      (void)nbt::writeNetworkAny(nbt::Tag::makeString(hugeAscii));
    } catch (const nbt::Error &) {
      netThrew = true;
    }
    assert(netThrew);
  }
  return 0;
} catch (const std::exception &failure) {
  std::fprintf(stderr, "storage test failure: %s\n", failure.what());
  return 1;
}
