#include "tuff/world/chunk/region.hpp"

#include "tuff/core/nbt.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fstream>
#include <limits>
#include <list>
#include <lz4.h>
#include <memory>
#include <mutex>
#include <set>
#include <unordered_map>
#include <xxhash.h>
#include <zlib.h>
#ifdef _WIN32
#include <io.h>
#include <process.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace tuff::region {
namespace {

constexpr std::uint32_t kSectorBytes = 4096;
constexpr std::uint32_t kHeaderBytes = 2 * kSectorBytes;
constexpr std::uint32_t kHeaderSectors = 2;
constexpr std::size_t kMaxRegionChunks = 1024;
constexpr std::size_t kMaxNbtBytes = 128u << 20;
constexpr std::uint32_t kExternalFlag = 128;
constexpr std::uint32_t kExternalChunkThreshold = 256;
constexpr std::size_t kLz4BlockSize = 1u << 16;
constexpr std::uint8_t kLz4CompressionLevel = 6;
constexpr std::uint8_t kLz4MethodRaw = 0x10;
constexpr std::uint8_t kLz4MethodCompressed = 0x20;
constexpr std::uint32_t kLz4Seed = 0x9747b28cU;

std::atomic<std::uint8_t> gDefaultCompression{
    static_cast<std::uint8_t>(Compression::Deflate)};

std::uint32_t be32(const std::uint8_t *p) {
  return std::uint32_t(p[0]) << 24 | std::uint32_t(p[1]) << 16 |
         std::uint32_t(p[2]) << 8 | p[3];
}
void putBe32(std::uint8_t *p, std::uint32_t value) {
  p[0] = static_cast<std::uint8_t>(value >> 24);
  p[1] = static_cast<std::uint8_t>(value >> 16);
  p[2] = static_cast<std::uint8_t>(value >> 8);
  p[3] = static_cast<std::uint8_t>(value);
}
void putLe32(std::uint8_t *p, std::uint32_t value) {
  p[0] = static_cast<std::uint8_t>(value & 0xffu);
  p[1] = static_cast<std::uint8_t>((value >> 8) & 0xffu);
  p[2] = static_cast<std::uint8_t>((value >> 16) & 0xffu);
  p[3] = static_cast<std::uint8_t>((value >> 24) & 0xffu);
}
void writeLz4Header(std::uint8_t *dst, std::uint8_t token,
                    std::uint32_t compressedLen, std::uint32_t originalLen,
                    std::uint32_t checksum) {
  std::memcpy(dst, "LZ4Block", 8);
  dst[8] = token;
  putLe32(dst + 9, compressedLen);
  putLe32(dst + 13, originalLen);
  putLe32(dst + 17, checksum);
}
int floorDiv32(int value) { return value >= 0 ? value / 32 : -((-value + 31) / 32); }
int floorMod32(int value) {
  const int region = floorDiv32(value);
  return value - region * 32;
}
std::uint32_t sectorsFor(std::size_t bytes) {
  return static_cast<std::uint32_t>((bytes + kSectorBytes - 1) / kSectorBytes);
}
std::filesystem::path regionPath(const std::filesystem::path &directory,
                                 const ChunkSlot &slot) {
  return directory / ("r." + std::to_string(slot.regionX) + "." +
                      std::to_string(slot.regionZ) + ".mca");
}
std::filesystem::path externalPath(const std::filesystem::path &directory,
                                   const ChunkSlot &slot) {
  return directory / ("c." + std::to_string(slot.chunkX) + "." +
                      std::to_string(slot.chunkZ) + ".mcc");
}
std::vector<std::uint8_t> readFile(const std::filesystem::path &path,
                                   std::size_t limit, bool &exists) {
  std::error_code ec;
  exists = std::filesystem::is_regular_file(path, ec);
  if (!exists || ec)
    return {};
  std::ifstream file(path, std::ios::binary | std::ios::ate);
  if (!file)
    throw std::runtime_error("cannot open region payload: " + path.string());
  const auto length = file.tellg();
  if (length < 0 || static_cast<std::uint64_t>(length) > limit)
    throw std::runtime_error("region payload exceeds limit: " + path.string());
  std::vector<std::uint8_t> bytes(static_cast<std::size_t>(length));
  file.seekg(0);
  if (!bytes.empty() &&
      !file.read(reinterpret_cast<char *>(bytes.data()),
                 static_cast<std::streamsize>(bytes.size())))
    throw std::runtime_error("cannot read region payload: " + path.string());
  return bytes;
}
std::vector<std::uint8_t> readAt(const std::filesystem::path &path,
                                 std::size_t offset, std::size_t length) {
  std::ifstream file(path, std::ios::binary);
  if (!file)
    throw std::runtime_error("cannot open region file: " + path.string());
  file.seekg(static_cast<std::streamoff>(offset));
  std::vector<std::uint8_t> bytes(length);
  if (!bytes.empty() &&
      !file.read(reinterpret_cast<char *>(bytes.data()),
                 static_cast<std::streamsize>(bytes.size())))
    throw std::runtime_error("short region read: " + path.string());
  return bytes;
}
std::uint64_t fileSize(const std::filesystem::path &path) {
  std::error_code ec;
  const auto size = std::filesystem::file_size(path, ec);
  if (ec)
    throw std::runtime_error("cannot stat region file: " + path.string());
  return size;
}
std::vector<std::uint8_t> inflate(std::span<const std::uint8_t> input,
                                  int windowBits) {
  return nbt::decompress(input, windowBits);
}
std::vector<std::uint8_t> lz4BlockStream(std::span<const std::uint8_t> input) {
  constexpr std::size_t limit = 128u << 20;
  std::vector<std::uint8_t> output;
  std::size_t position = 0;
  auto le32 = [](const std::uint8_t *p) {
    return std::uint32_t(p[0]) | std::uint32_t(p[1]) << 8 |
           std::uint32_t(p[2]) << 16 | std::uint32_t(p[3]) << 24;
  };
  for (;;) {
    if (input.size() - position < 21 ||
        std::memcmp(input.data() + position, "LZ4Block", 8) != 0)
      throw std::runtime_error("invalid LZ4 block header");
    const auto *header = input.data() + position;
    const std::uint8_t token = header[8];
    const std::uint8_t method = static_cast<std::uint8_t>(token & 0xf0);
    const std::uint32_t compressed = le32(header + 9);
    const std::uint32_t original = le32(header + 13);
    const std::uint32_t checksum = le32(header + 17);
    position += 21;
    if ((method != 0x10 && method != 0x20) ||
        original > (1u << (10 + (token & 15))) ||
        compressed > input.size() - position ||
        (original == 0) != (compressed == 0) ||
        (method == 0x10 && original != compressed))
      throw std::runtime_error("invalid LZ4 block length");
    if (!original) {
      if (checksum || position != input.size())
        throw std::runtime_error("invalid LZ4 terminator");
      return output;
    }
    if (original > limit - output.size() ||
        compressed > static_cast<std::uint32_t>(INT_MAX))
      throw std::runtime_error("LZ4 payload exceeds limit");
    const std::size_t start = output.size();
    output.resize(start + original);
    if (method == 0x10) {
      std::copy_n(input.data() + position, original, output.data() + start);
    } else if (LZ4_decompress_safe(
                   reinterpret_cast<const char *>(input.data() + position),
                   reinterpret_cast<char *>(output.data() + start),
                   static_cast<int>(compressed),
                   static_cast<int>(original)) != static_cast<int>(original)) {
      throw std::runtime_error("invalid LZ4 compressed block");
    }
    if ((XXH32(output.data() + start, original, 0x9747b28cU) &
         0x0fffffffU) != checksum)
      throw std::runtime_error("LZ4 block checksum mismatch");
    position += compressed;
  }
}
std::vector<std::uint8_t> deflateNbtWithWindow(
    std::span<const std::uint8_t> nbtBytes, int windowBits) {
  // windowBits=15 produces RegionFileVersion 2 (Deflate); 31 produces Gzip (1).
  z_stream stream{};
  if (deflateInit2(&stream, Z_DEFAULT_COMPRESSION, Z_DEFLATED, windowBits, 8,
                   Z_DEFAULT_STRATEGY) != Z_OK)
    throw std::runtime_error("deflate initialization failed");
  struct Guard {
    z_stream *stream;
    ~Guard() { deflateEnd(stream); }
  } guard{&stream};
  if (nbtBytes.size() > std::numeric_limits<uInt>::max())
    throw std::runtime_error("raw NBT too large to compress");
  stream.next_in = const_cast<Bytef *>(nbtBytes.data());
  stream.avail_in = static_cast<uInt>(nbtBytes.size());
  std::vector<std::uint8_t> output;
  std::array<std::uint8_t, 16384> buffer{};
  for (;;) {
    stream.next_out = buffer.data();
    stream.avail_out = static_cast<uInt>(buffer.size());
    const int result = deflate(&stream, Z_FINISH);
    if (result != Z_OK && result != Z_STREAM_END)
      throw std::runtime_error("deflate failed");
    output.insert(output.end(), buffer.begin(),
                  buffer.begin() + (buffer.size() - stream.avail_out));
    if (result == Z_STREAM_END)
      break;
  }
  return output;
}

class SectorSet {
public:
  void seed(std::uint32_t first, std::uint32_t count) {
    for (std::uint32_t i = 0; i < count; ++i)
      used_.insert(first + i);
  }
  std::uint32_t allocate(std::uint32_t count) const {
    std::uint32_t first = kHeaderSectors;
    for (;;) {
      while (used_.contains(first))
        ++first;
      std::uint32_t end = first;
      while (end - first < count && !used_.contains(end))
        ++end;
      if (end - first >= count)
        return first;
      first = end;
    }
  }
  std::uint64_t highWater() const {
    return used_.empty() ? kHeaderSectors : *used_.rbegin() + 1;
  }

private:
  std::set<std::uint32_t> used_;
};


std::uint64_t fileSectorSize(const std::filesystem::path &path) {
  std::error_code ec;
  const auto size = std::filesystem::file_size(path, ec);
  if (ec)
    throw std::runtime_error("cannot stat region file");
  return (size + kSectorBytes - 1) / kSectorBytes;
}

struct RegionState {
  std::vector<std::uint8_t> header = std::vector<std::uint8_t>(kHeaderBytes);
  SectorSet sectors;
  std::uint64_t fileSectors = kHeaderSectors;
};

RegionState loadState(const std::filesystem::path &path,
                      std::size_t targetSlot) {
  RegionState state;
  std::error_code error;
  if (!std::filesystem::is_regular_file(path, error)) {
    state.fileSectors = kHeaderSectors;
    return state;
  }
  state.fileSectors = fileSectorSize(path);
  if (state.fileSectors == 0) {
    state.fileSectors = kHeaderSectors;
    return state;
  }
  const auto header = readAt(path, 0, kHeaderBytes);
  state.header = header;
  std::set<std::uint32_t> occupied{kHeaderSectors - 2, kHeaderSectors - 1};
  std::vector<std::pair<std::uint32_t, std::uint32_t>> extents;
  for (std::size_t slot = 0; slot < kMaxRegionChunks; ++slot) {
    const std::uint32_t location = be32(state.header.data() + slot * 4);
    if (!location)
      continue;
    const std::uint32_t first = location >> 8;
    const std::uint32_t count = location & 255;
    if (first < kHeaderSectors || count == 0 ||
        std::uint64_t(first) + count > state.fileSectors)
      throw std::runtime_error("invalid region sector location");
    for (std::uint32_t i = 0; i < count; ++i)
      if (!occupied.insert(first + i).second)
        throw std::runtime_error("overlapping region slot extents");
    extents.emplace_back(first, count);
  }
  // Every referenced extent, including the target's old copy, remains reserved
  // until a new header commits. Unreferenced slack from prior rewrites is
  // available to the first-fit allocator.
  (void)targetSlot;
  for (const auto &[first, count] : extents)
    state.sectors.seed(first, count);
  return state;
}
void writeAt(const std::filesystem::path &path, std::uint64_t offset,
             std::span<const std::uint8_t> bytes) {
  std::fstream file(path, std::ios::binary | std::ios::in | std::ios::out);
  if (!file)
    throw std::runtime_error("cannot open region for write: " + path.string());
  file.seekp(static_cast<std::streamoff>(offset));
  file.write(reinterpret_cast<const char *>(bytes.data()),
             static_cast<std::streamsize>(bytes.size()));
  if (!file)
    throw std::runtime_error("short region write: " + path.string());
  file.flush();
  if (!file)
    throw std::runtime_error("region flush failed: " + path.string());
  file.close();
  if (!file)
    throw std::runtime_error("region close failed: " + path.string());
}
void createRegionFile(const std::filesystem::path &path) {
  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  if (!file)
    throw std::runtime_error("cannot create region file: " + path.string());
  std::array<std::uint8_t, kHeaderBytes> zero{};
  file.write(reinterpret_cast<const char *>(zero.data()), zero.size());
  file.flush();
  if (!file)
    throw std::runtime_error("cannot initialize region file: " + path.string());
  file.close();
  if (!file)
    throw std::runtime_error("cannot close new region file: " + path.string());
}
std::uint64_t nowSeconds() {
  return static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::seconds>(
          std::chrono::system_clock::now().time_since_epoch())
          .count());
}
struct TempFileGuard {
  std::filesystem::path path;
  bool active = true;
  TempFileGuard() = default;
  explicit TempFileGuard(std::filesystem::path value) : path(std::move(value)) {}
  TempFileGuard(const TempFileGuard &) = delete;
  TempFileGuard &operator=(const TempFileGuard &) = delete;
  ~TempFileGuard() {
    if (active && !path.empty()) {
      std::error_code ignored;
      std::filesystem::remove(path, ignored);
    }
  }
  void release() { active = false; }
};

std::filesystem::path tempPathFor(const std::filesystem::path &directory) {
  std::filesystem::create_directories(directory);
  static std::atomic<std::uint64_t> counter{0};
  for (;;) {
    const auto id = counter.fetch_add(1, std::memory_order_relaxed);
    auto path = directory / ("tmp-region-" + std::to_string(::getpid()) +
                             "-" + std::to_string(id));
    std::error_code ec;
    if (!std::filesystem::exists(path, ec))
      return path;
  }
}

} // namespace

ChunkSlot locateChunk(const std::filesystem::path &directory, int chunkX,
                      int chunkZ) {
  ChunkSlot result;
  result.chunkX = chunkX;
  result.chunkZ = chunkZ;
  result.regionX = floorDiv32(chunkX);
  result.regionZ = floorDiv32(chunkZ);
  result.slot = floorMod32(chunkX) + floorMod32(chunkZ) * 32;
  result.path = regionPath(directory, result);
  return result;
}

Compression defaultCompression() noexcept {
  return static_cast<Compression>(
      gDefaultCompression.load(std::memory_order_relaxed));
}

void setDefaultCompression(Compression compression) noexcept {
  switch (compression) {
  case Compression::Gzip:
  case Compression::Deflate:
  case Compression::None:
  case Compression::Lz4:
    gDefaultCompression.store(static_cast<std::uint8_t>(compression),
                              std::memory_order_relaxed);
    break;
  }
}

bool configureCompression(std::string_view optionName) noexcept {
  if (optionName == "deflate") {
    setDefaultCompression(Compression::Deflate);
    return true;
  }
  if (optionName == "lz4") {
    setDefaultCompression(Compression::Lz4);
    return true;
  }
  if (optionName == "none") {
    setDefaultCompression(Compression::None);
    return true;
  }
  return false;
}

std::vector<std::uint8_t> compressLz4BlockStream(
    std::span<const std::uint8_t> input) {
  std::vector<std::uint8_t> output;
  const std::size_t maxBlockComp =
      static_cast<std::size_t>(LZ4_compressBound(static_cast<int>(kLz4BlockSize)));
  const std::size_t blockCount =
      input.empty() ? 0 : (input.size() + kLz4BlockSize - 1) / kLz4BlockSize;
  output.reserve(input.size() + (blockCount + 1) * 21);

  std::vector<std::uint8_t> scratch(maxBlockComp);
  const std::uint8_t rawToken =
      static_cast<std::uint8_t>(kLz4MethodRaw | kLz4CompressionLevel);
  const std::uint8_t compToken =
      static_cast<std::uint8_t>(kLz4MethodCompressed | kLz4CompressionLevel);

  for (std::size_t offset = 0; offset < input.size(); offset += kLz4BlockSize) {
    const std::size_t origLen = std::min(kLz4BlockSize, input.size() - offset);
    const std::uint8_t *src = input.data() + offset;
    const std::uint32_t checksum =
        XXH32(src, origLen, kLz4Seed) & 0x0fffffffU;

    const int compLen = LZ4_compress_default(
        reinterpret_cast<const char *>(src),
        reinterpret_cast<char *>(scratch.data()), static_cast<int>(origLen),
        static_cast<int>(scratch.size()));

    const std::size_t headerPos = output.size();
    if (compLen <= 0 || static_cast<std::size_t>(compLen) >= origLen) {
      output.resize(headerPos + 21 + origLen);
      writeLz4Header(output.data() + headerPos, rawToken,
                     static_cast<std::uint32_t>(origLen),
                     static_cast<std::uint32_t>(origLen), checksum);
      std::memcpy(output.data() + headerPos + 21, src, origLen);
    } else {
      const std::size_t cLen = static_cast<std::size_t>(compLen);
      output.resize(headerPos + 21 + cLen);
      writeLz4Header(output.data() + headerPos, compToken,
                     static_cast<std::uint32_t>(cLen),
                     static_cast<std::uint32_t>(origLen), checksum);
      std::memcpy(output.data() + headerPos + 21, scratch.data(), cLen);
    }
  }

  const std::size_t eofPos = output.size();
  output.resize(eofPos + 21);
  writeLz4Header(output.data() + eofPos, rawToken, 0, 0, 0);
  return output;
}

std::vector<std::uint8_t> decompressLz4BlockStream(
    std::span<const std::uint8_t> input) {
  return lz4BlockStream(input);
}

std::vector<std::uint8_t> compressChunkPayload(
    std::span<const std::uint8_t> nbtBytes, Compression compression) {
  switch (compression) {
  case Compression::Gzip:
    return deflateNbtWithWindow(nbtBytes, 31);
  case Compression::Deflate:
    return deflateNbtWithWindow(nbtBytes, 15);
  case Compression::None:
    return std::vector<std::uint8_t>(nbtBytes.begin(), nbtBytes.end());
  case Compression::Lz4:
    return compressLz4BlockStream(nbtBytes);
  }
  throw std::invalid_argument("unsupported region compression mode");
}

std::vector<std::uint8_t> decompressChunkPayload(
    std::span<const std::uint8_t> payload, Compression compression) {
  switch (compression) {
  case Compression::Gzip:
    return inflate(payload, 31);
  case Compression::Deflate:
    return inflate(payload, 15);
  case Compression::None:
    return std::vector<std::uint8_t>(payload.begin(), payload.end());
  case Compression::Lz4:
    return lz4BlockStream(payload);
  }
  throw std::invalid_argument("unsupported region compression mode");
}

ReadResult readChunkNbt(const std::filesystem::path &directory, int chunkX,
                        int chunkZ) {
  const ChunkSlot slot = locateChunk(directory, chunkX, chunkZ);
  try {
    if (!std::filesystem::is_regular_file(slot.path))
      return {ReadStatus::Missing, {}, "region file missing"};
    const std::uint64_t size = fileSize(slot.path);
    if (size == 0)
      return {ReadStatus::Missing, {}, "empty region file"};
    if (size < kHeaderBytes)
      return {ReadStatus::Corrupt, {}, "truncated region header"};
    const auto header = readAt(slot.path, slot.slot * 4, 4);
    const std::uint32_t location = be32(header.data());
    if (!location)
      return {ReadStatus::Missing, {}, "chunk slot empty"};
    const std::uint32_t sector = location >> 8;
    const std::uint32_t sectors = location & 255;
    if (sector < 2 || sectors == 0 ||
        std::uint64_t(sector) * kSectorBytes >= size)
      return {ReadStatus::Corrupt, {}, "invalid sector location"};
    const std::uint64_t recordStart =
        std::uint64_t(sector) * kSectorBytes;
    const std::uint64_t allocationEnd =
        recordStart + std::uint64_t(sectors) * kSectorBytes;
    if (size < recordStart + 5)
      return {ReadStatus::Corrupt, {}, "truncated chunk header"};
    auto record = readAt(slot.path, recordStart, 5);
    const std::uint32_t length = be32(record.data());
    const std::uint8_t version = record[4];
    if (length == 0)
      return {ReadStatus::Corrupt, {}, "allocated slot has zero length"};
    const bool external = (version & kExternalFlag) != 0;
    const std::uint8_t compression = version & ~kExternalFlag;
    const auto externalPathForSlot = externalPath(directory, slot);
    std::vector<std::uint8_t> compressed;
    if (external) {
      if (length != 1)
        return {ReadStatus::Corrupt, {}, "external slot length is not one"};
      bool exists = false;
      compressed = readFile(externalPathForSlot, kMaxNbtBytes, exists);
      if (!exists)
        return {ReadStatus::Corrupt, {}, "allocated external chunk file missing"};
    } else {
      if (length < 1)
        return {ReadStatus::Corrupt, {}, "invalid chunk length"};
      const std::uint64_t payloadEnd = recordStart + 4 + length;
      if (payloadEnd > allocationEnd || payloadEnd > size)
        return {ReadStatus::Corrupt, {}, "chunk payload exceeds allocation"};
      compressed = readAt(slot.path, recordStart + 5,
                          static_cast<std::size_t>(length - 1));
    }
    if (compression < 1 || compression > 4)
      return {ReadStatus::Unsupported, {}, "unsupported compression type"};
    std::vector<std::uint8_t> nbtBytes = decompressChunkPayload(
        compressed, static_cast<Compression>(compression));
    return {ReadStatus::Found, std::move(nbtBytes), {}};
  } catch (const std::exception &error) {
    return {ReadStatus::Corrupt, {}, error.what()};
  }
}

WriteResult writeChunkNbt(const std::filesystem::path &directory, int chunkX,
                          int chunkZ, std::span<const std::uint8_t> nbtBytes,
                          int timestampSeconds,
                          std::optional<Compression> compression) {
  if (nbtBytes.empty() || nbtBytes.size() > kMaxNbtBytes ||
      timestampSeconds < 0)
    throw std::invalid_argument("raw NBT or timestamp is invalid");
  const Compression activeCompression =
      compression.value_or(defaultCompression());
  const std::uint8_t versionByte = static_cast<std::uint8_t>(activeCompression);
  const ChunkSlot slot = locateChunk(directory, chunkX, chunkZ);
  std::filesystem::create_directories(directory);
  const auto compressed = compressChunkPayload(nbtBytes, activeCompression);
  const std::size_t inlinePayload = compressed.size() + 1;
  const std::uint32_t internalSectors = sectorsFor(compressed.size() + 5);
  const bool external = internalSectors >= kExternalChunkThreshold;
  const std::uint32_t neededSectors = external ? 1 : internalSectors;
  RegionState state = loadState(slot.path, static_cast<std::size_t>(slot.slot));

  std::error_code ec;
  const auto externalFile = externalPath(directory, slot);
  const bool oldExternal =
      std::filesystem::is_regular_file(externalFile, ec) && !ec;
  const std::uint32_t oldLocation =
      be32(state.header.data() + slot.slot * 4);
  const std::uint32_t oldSector = oldLocation >> 8;
  const std::uint32_t oldSectors = oldLocation & 255;
  if (oldLocation != 0) {
    const std::uint64_t oldOffset =
        std::uint64_t(oldSector) * kSectorBytes;
    if (oldSector < kHeaderSectors || oldSectors == 0 ||
        oldOffset + 5 > fileSize(slot.path))
      throw std::runtime_error("invalid existing region slot");
    const auto oldRecord = readAt(slot.path, oldOffset + 4, 1);
    const bool oldIsExternal =
        (oldRecord[0] & kExternalFlag) != 0;
    std::error_code externalError;
    if (oldIsExternal &&
        !std::filesystem::is_regular_file(externalFile, externalError))
      throw std::runtime_error(
          "refuse to overwrite allocated external slot with missing payload");
  }
  const std::uint32_t newSector = state.sectors.allocate(neededSectors);
  const std::uint64_t requiredSectors = std::max<std::uint64_t>(
      state.fileSectors,
      static_cast<std::uint64_t>(newSector) + neededSectors);
  const std::uint64_t requiredBytes = requiredSectors * kSectorBytes;

  if (!std::filesystem::exists(slot.path, ec))
    createRegionFile(slot.path);
  std::error_code currentError;
  const auto currentBytes = std::filesystem::exists(slot.path, currentError)
                                ? std::filesystem::file_size(slot.path,
                                                             currentError)
                                : 0;
  if (currentError)
    throw std::runtime_error("cannot stat region file");
  if (currentBytes < requiredBytes) {
    std::filesystem::resize_file(slot.path, requiredBytes, currentError);
    if (currentError)
      throw std::runtime_error("cannot extend region file");
  }

  std::filesystem::path temp;
  std::vector<std::uint8_t> payload;
  const bool externalTargetExists =
      std::filesystem::exists(externalFile, ec);
  if (external && externalTargetExists &&
      !std::filesystem::is_regular_file(externalFile, ec))
    throw std::runtime_error(
        "external chunk path is not a regular file");
  if (external) {
    payload.resize(kSectorBytes, 0);
    putBe32(payload.data(), 1);
    payload[4] = static_cast<std::uint8_t>(versionByte | kExternalFlag);
    writeAt(slot.path, std::uint64_t(newSector) * kSectorBytes, payload);
    temp = tempPathFor(directory);
    TempFileGuard tempGuard(temp);
    {
      std::ofstream out(temp, std::ios::binary | std::ios::trunc);
      if (!out)
        throw std::runtime_error("cannot create external temporary");
      out.write(reinterpret_cast<const char *>(compressed.data()),
                static_cast<std::streamsize>(compressed.size()));
      out.flush();
      if (!out)
        throw std::runtime_error("cannot write external temporary");
      out.close();
      if (!out)
        throw std::runtime_error("cannot close external temporary");
    }

    const auto oldHeader = state.header;
    const int timestamp = timestampSeconds != 0
                              ? timestampSeconds
                              : static_cast<int>(nowSeconds());
    putBe32(state.header.data() + slot.slot * 4,
            (newSector << 8) | neededSectors);
    putBe32(state.header.data() + 4096 + slot.slot * 4,
            static_cast<std::uint32_t>(timestamp));
    writeAt(slot.path, 0, state.header);
    if (std::rename(temp.string().c_str(), externalFile.string().c_str()) != 0) {
      try {
        writeAt(slot.path, 0, oldHeader);
      } catch (const std::exception &restoreError) {
        throw std::runtime_error(
            std::string("external commit and header restore failed: ") +
            restoreError.what());
      }
      throw std::runtime_error(
          "cannot commit external chunk file; previous header restored");
    }
    tempGuard.release();
    return {true, true, neededSectors, newSector, timestamp, externalFile,
            oldExternal, false, {}};
  }

  payload.resize(neededSectors * kSectorBytes, 0);
  putBe32(payload.data(), static_cast<std::uint32_t>(inlinePayload));
  payload[4] = versionByte;
  std::copy(compressed.begin(), compressed.end(), payload.begin() + 5);
  writeAt(slot.path, std::uint64_t(newSector) * kSectorBytes, payload);

  const int timestamp = timestampSeconds != 0
                            ? timestampSeconds
                            : static_cast<int>(nowSeconds());
  putBe32(state.header.data() + slot.slot * 4,
          (newSector << 8) | neededSectors);
  putBe32(state.header.data() + 4096 + slot.slot * 4,
          static_cast<std::uint32_t>(timestamp));
  writeAt(slot.path, 0, state.header);
  bool cleanupPending = false;
  std::string warning;
  if (oldSector && oldExternal) {
    std::error_code cleanupError;
    std::filesystem::remove(externalFile, cleanupError);
    if (cleanupError) {
      cleanupPending = true;
      warning = "region slot committed; stale external chunk cleanup failed";
    }
  }
  // The region header already points at the new payload. Old in-region sectors
  // are unreachable slack; a later single-slot write can reuse them.
  (void)oldSectors;
  return {true, false, neededSectors, newSector, timestamp, {}, oldExternal,
          cleanupPending, warning};
}

// ---------------------------------------------------------------------------
// RegionFileCache: LRU open-FD cache with per-region locking & pread/pwrite
// ---------------------------------------------------------------------------
namespace {

class SectorBitmap {
public:
  SectorBitmap() { setRange(0, kHeaderSectors); }

  void reset() {
    words_.clear();
    setRange(0, kHeaderSectors);
  }

  bool test(std::uint32_t sector) const noexcept {
    const std::size_t word = sector >> 6;
    if (word >= words_.size())
      return false;
    return ((words_[word] >> (sector & 63u)) & 1ull) != 0ull;
  }

  void setRange(std::uint32_t first, std::uint32_t count) {
    if (count == 0)
      return;
    const std::uint32_t end = first + count;
    const std::size_t neededWords = (static_cast<std::size_t>(end) + 63u) >> 6;
    if (words_.size() < neededWords)
      words_.resize(neededWords, 0ull);
    for (std::uint32_t s = first; s < end; ++s)
      words_[s >> 6] |= (1ull << (s & 63u));
  }

  void clearRange(std::uint32_t first, std::uint32_t count) noexcept {
    if (count == 0)
      return;
    const std::uint32_t end = first + count;
    const std::uint32_t limit =
        static_cast<std::uint32_t>(words_.size() * 64u);
    const std::uint32_t cappedEnd = std::min(end, limit);
    for (std::uint32_t s = first; s < cappedEnd; ++s)
      words_[s >> 6] &= ~(1ull << (s & 63u));
  }

  std::uint32_t allocate(std::uint32_t count) {
    if (count == 0)
      return kHeaderSectors;
    std::uint32_t runStart = kHeaderSectors;
    std::uint32_t runLen = 0;
    const std::uint32_t totalBits =
        static_cast<std::uint32_t>(words_.size() * 64u);
    std::uint32_t s = kHeaderSectors;
    while (s < totalBits) {
      if ((s & 63u) == 0 && words_[s >> 6] == ~std::uint64_t{0}) {
        runLen = 0;
        s += 64u;
        runStart = s;
        continue;
      }
      if (!test(s)) {
        if (runLen == 0)
          runStart = s;
        ++runLen;
        if (runLen >= count) {
          setRange(runStart, count);
          return runStart;
        }
      } else {
        runLen = 0;
      }
      ++s;
    }
    if (runLen == 0)
      runStart = totalBits;
    setRange(runStart, count);
    return runStart;
  }

private:
  std::vector<std::uint64_t> words_;
};

std::uint64_t packRegionKey(int regionX, int regionZ) noexcept {
  return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(regionX))
          << 32) |
         static_cast<std::uint32_t>(regionZ);
}

#ifndef _WIN32
bool preadAll(int fd, std::uint64_t offset, std::uint8_t *dst,
              std::size_t count) {
  std::size_t done = 0;
  while (done < count) {
    const ssize_t n = ::pread(fd, dst + done, count - done,
                              static_cast<off_t>(offset + done));
    if (n < 0) {
      if (errno == EINTR)
        continue;
      return false;
    }
    if (n == 0)
      return false;
    done += static_cast<std::size_t>(n);
  }
  return true;
}

bool pwriteAll(int fd, std::uint64_t offset, const std::uint8_t *src,
               std::size_t count) {
  std::size_t done = 0;
  while (done < count) {
    const ssize_t n = ::pwrite(fd, src + done, count - done,
                               static_cast<off_t>(offset + done));
    if (n < 0) {
      if (errno == EINTR)
        continue;
      return false;
    }
    if (n == 0)
      return false;
    done += static_cast<std::size_t>(n);
  }
  return true;
}
#endif

struct CachedRegionFile {
  std::filesystem::path path;
  int regionX = 0;
  int regionZ = 0;
  std::mutex fileMutex;
#ifndef _WIN32
  int fd = -1;
  bool writable = false;
  bool initialized = false;
  std::uint64_t fileBytes = 0;
  std::uint64_t fileSectors = kHeaderSectors;
  std::array<std::uint8_t, kHeaderBytes> header{};
  SectorBitmap usedSectors;

  ~CachedRegionFile() { closeLocked(); }

  void closeLocked() noexcept {
    if (fd >= 0) {
      ::close(fd);
      fd = -1;
    }
    writable = false;
    initialized = false;
    fileBytes = 0;
    fileSectors = kHeaderSectors;
    header.fill(0);
    usedSectors.reset();
  }

  // Loads header & sector bitmap from an already-open fd.
  // Returns ReadStatus::Found on valid header, Missing on 0-byte, Corrupt otherwise.
  ReadStatus loadHeaderLocked(std::string &detail) {
    struct stat st {};
    if (::fstat(fd, &st) != 0) {
      detail = "cannot stat open region file";
      return ReadStatus::Corrupt;
    }
    fileBytes = static_cast<std::uint64_t>(st.st_size);
    if (fileBytes == 0) {
      fileSectors = kHeaderSectors;
      header.fill(0);
      usedSectors.reset();
      detail = "empty region file";
      return ReadStatus::Missing;
    }
    if (fileBytes < kHeaderBytes) {
      detail = "truncated region header";
      return ReadStatus::Corrupt;
    }
    fileSectors = (fileBytes + kSectorBytes - 1) / kSectorBytes;
    if (!preadAll(fd, 0, header.data(), kHeaderBytes)) {
      detail = "short read on region header";
      return ReadStatus::Corrupt;
    }
    usedSectors.reset();
    for (std::size_t slot = 0; slot < kMaxRegionChunks; ++slot) {
      const std::uint32_t loc = be32(header.data() + slot * 4);
      if (loc == 0)
        continue;
      const std::uint32_t first = loc >> 8;
      const std::uint32_t count = loc & 255u;
      if (first < kHeaderSectors || count == 0 ||
          static_cast<std::uint64_t>(first) + count > fileSectors) {
        detail = "invalid region sector location";
        return ReadStatus::Corrupt;
      }
      for (std::uint32_t i = 0; i < count; ++i) {
        if (usedSectors.test(first + i)) {
          detail = "overlapping region slot extents";
          return ReadStatus::Corrupt;
        }
      }
      usedSectors.setRange(first, count);
    }
    initialized = true;
    return ReadStatus::Found;
  }

  ReadStatus ensureOpenForReadLocked(std::string &detail) {
    if (fd >= 0 && initialized)
      return ReadStatus::Found;
    closeLocked();
    fd = ::open(path.c_str(), O_RDWR | O_CLOEXEC);
    if (fd >= 0) {
      writable = true;
    } else if (errno == EACCES || errno == EROFS) {
      fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
      writable = false;
    }
    if (fd < 0) {
      if (errno == ENOENT) {
        detail = "region file missing";
        return ReadStatus::Missing;
      }
      detail = "cannot open region file for read";
      return ReadStatus::Corrupt;
    }
    const ReadStatus st = loadHeaderLocked(detail);
    if (st != ReadStatus::Found) {
      closeLocked();
      return st;
    }
    return ReadStatus::Found;
  }

  void ensureOpenForWriteLocked() {
    if (fd >= 0 && writable && initialized)
      return;
    closeLocked();
    fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0)
      throw std::runtime_error("cannot open region for write: " + path.string());
    writable = true;
    std::string detail;
    const ReadStatus st = loadHeaderLocked(detail);
    if (st == ReadStatus::Missing) {
      header.fill(0);
      if (!pwriteAll(fd, 0, header.data(), kHeaderBytes)) {
        closeLocked();
        throw std::runtime_error("cannot initialize region file: " +
                                 path.string());
      }
      fileBytes = kHeaderBytes;
      fileSectors = kHeaderSectors;
      usedSectors.reset();
      initialized = true;
      return;
    }
    if (st != ReadStatus::Found) {
      closeLocked();
      throw std::runtime_error(detail);
    }
  }
#endif
};

} // namespace

struct RegionFileCache::Impl {
  std::filesystem::path directory;
  std::size_t maxOpenFiles = kDefaultMaxOpenFiles;
  std::atomic<bool> dirCreated{false};

  std::mutex tableMutex;
  using LruList = std::list<std::uint64_t>;
  struct Entry {
    std::shared_ptr<CachedRegionFile> file;
    LruList::iterator lruIt;
  };
  LruList lru;
  std::unordered_map<std::uint64_t, Entry> entries;
  // 防止某 region 在被其他线程持有期间被 LRU 驱逐后又被新建第二份 CachedRegionFile
  // 导致同一 .mca 出现两把 fileMutex 与两份头部缓存。
  std::unordered_map<std::uint64_t, std::weak_ptr<CachedRegionFile>> liveFiles;

  Impl(std::filesystem::path dir, std::size_t maxOpen)
      : directory(std::move(dir)), maxOpenFiles(std::max<std::size_t>(1, maxOpen)) {}

  std::shared_ptr<CachedRegionFile> getOrCreate(int regionX, int regionZ,
                                                const std::filesystem::path &path) {
    const std::uint64_t key = packRegionKey(regionX, regionZ);
    std::lock_guard lock(tableMutex);
    auto it = entries.find(key);
    if (it != entries.end()) {
      lru.splice(lru.begin(), lru, it->second.lruIt);
      return it->second.file;
    }
    std::shared_ptr<CachedRegionFile> file;
    if (auto lit = liveFiles.find(key); lit != liveFiles.end()) {
      file = lit->second.lock();
      if (!file)
        liveFiles.erase(lit);
    }
    if (!file) {
      file = std::make_shared<CachedRegionFile>();
      file->path = path;
      file->regionX = regionX;
      file->regionZ = regionZ;
      liveFiles[key] = file;
    }
    lru.push_front(key);
    entries.emplace(key, Entry{file, lru.begin()});
    while (entries.size() > maxOpenFiles && !lru.empty()) {
      const std::uint64_t victim = lru.back();
      lru.pop_back();
      entries.erase(victim);
      if (auto lit = liveFiles.find(victim);
          lit != liveFiles.end() && lit->second.expired()) {
        liveFiles.erase(lit);
      }
    }
    if (liveFiles.size() > maxOpenFiles * 2 + 64) {
      std::erase_if(liveFiles, [](const auto &kv) { return kv.second.expired(); });
    }
    return file;
  }

  std::shared_ptr<CachedRegionFile> findIfOpen(int regionX, int regionZ) {
    const std::uint64_t key = packRegionKey(regionX, regionZ);
    std::lock_guard lock(tableMutex);
    auto it = entries.find(key);
    if (it != entries.end()) {
      lru.splice(lru.begin(), lru, it->second.lruIt);
      return it->second.file;
    }
    if (auto lit = liveFiles.find(key); lit != liveFiles.end()) {
      if (auto existing = lit->second.lock())
        return existing;
      liveFiles.erase(lit);
    }
    return nullptr;
  }

  void evictKey(int regionX, int regionZ) {
    const std::uint64_t key = packRegionKey(regionX, regionZ);
    std::lock_guard lock(tableMutex);
    auto it = entries.find(key);
    if (it != entries.end()) {
      lru.erase(it->second.lruIt);
      entries.erase(it);
    }
  }

  ReadResult readChunk(int chunkX, int chunkZ) {
    const ChunkSlot slot = locateChunk(directory, chunkX, chunkZ);
#ifdef _WIN32
    auto file = getOrCreate(slot.regionX, slot.regionZ, slot.path);
    std::lock_guard guard(file->fileMutex);
    return readChunkNbt(directory, chunkX, chunkZ);
#else
    auto file = findIfOpen(slot.regionX, slot.regionZ);
    if (!file) {
      std::error_code ec;
      if (!std::filesystem::is_regular_file(slot.path, ec) || ec)
        return {ReadStatus::Missing, {}, "region file missing"};
      file = getOrCreate(slot.regionX, slot.regionZ, slot.path);
    }

    std::vector<std::uint8_t> compressed;
    std::uint8_t compression = 0;
    {
      std::lock_guard guard(file->fileMutex);
      std::string detail;
      const ReadStatus openSt = file->ensureOpenForReadLocked(detail);
      if (openSt != ReadStatus::Found) {
        if (openSt == ReadStatus::Missing)
          return {ReadStatus::Missing, {}, std::move(detail)};
        return {ReadStatus::Corrupt, {}, std::move(detail)};
      }
      const std::uint32_t location =
          be32(file->header.data() + static_cast<std::size_t>(slot.slot) * 4);
      if (location == 0)
        return {ReadStatus::Missing, {}, "chunk slot empty"};
      const std::uint32_t sector = location >> 8;
      const std::uint32_t sectors = location & 255u;
      if (sector < kHeaderSectors || sectors == 0 ||
          static_cast<std::uint64_t>(sector) * kSectorBytes >= file->fileBytes)
        return {ReadStatus::Corrupt, {}, "invalid sector location"};
      const std::uint64_t recordStart =
          static_cast<std::uint64_t>(sector) * kSectorBytes;
      const std::uint64_t allocationEnd =
          recordStart + static_cast<std::uint64_t>(sectors) * kSectorBytes;
      if (file->fileBytes < recordStart + 5)
        return {ReadStatus::Corrupt, {}, "truncated chunk header"};
      std::array<std::uint8_t, 5> recHdr{};
      if (!preadAll(file->fd, recordStart, recHdr.data(), recHdr.size()))
        return {ReadStatus::Corrupt, {}, "short read on chunk header"};
      const std::uint32_t length = be32(recHdr.data());
      const std::uint8_t version = recHdr[4];
      if (length == 0)
        return {ReadStatus::Corrupt, {}, "allocated slot has zero length"};
      const bool external = (version & kExternalFlag) != 0;
      compression = static_cast<std::uint8_t>(version & ~kExternalFlag);
      if (external) {
        if (length != 1)
          return {ReadStatus::Corrupt, {}, "external slot length is not one"};
        bool exists = false;
        compressed =
            readFile(externalPath(directory, slot), kMaxNbtBytes, exists);
        if (!exists)
          return {ReadStatus::Corrupt, {},
                  "allocated external chunk file missing"};
      } else {
        const std::uint64_t payloadEnd = recordStart + 4 + length;
        if (payloadEnd > allocationEnd || payloadEnd > file->fileBytes)
          return {ReadStatus::Corrupt, {}, "chunk payload exceeds allocation"};
        compressed.resize(static_cast<std::size_t>(length - 1));
        if (!compressed.empty() &&
            !preadAll(file->fd, recordStart + 5, compressed.data(),
                      compressed.size()))
          return {ReadStatus::Corrupt, {}, "short read on chunk payload"};
      }
    }
    // Decompress completely OUTSIDE fileMutex for full multi-core parallelism!
    if (compression < 1 || compression > 4)
      return {ReadStatus::Unsupported, {}, "unsupported compression type"};
    try {
      std::vector<std::uint8_t> nbtBytes = decompressChunkPayload(
          compressed, static_cast<Compression>(compression));
      return {ReadStatus::Found, std::move(nbtBytes), {}};
    } catch (const std::exception &error) {
      return {ReadStatus::Corrupt, {}, error.what()};
    }
#endif
  }

  WriteResult writeChunk(int chunkX, int chunkZ,
                         std::span<const std::uint8_t> nbtBytes,
                         int timestampSeconds,
                         std::optional<Compression> compression) {
    if (nbtBytes.empty() || nbtBytes.size() > kMaxNbtBytes ||
        timestampSeconds < 0)
      throw std::invalid_argument("raw NBT or timestamp is invalid");
    const Compression activeCompression =
        compression.value_or(defaultCompression());
    const std::uint8_t versionByte =
        static_cast<std::uint8_t>(activeCompression);
    const ChunkSlot slot = locateChunk(directory, chunkX, chunkZ);
    if (!dirCreated.load(std::memory_order_acquire)) {
      std::lock_guard lock(tableMutex);
      if (!dirCreated.load(std::memory_order_relaxed)) {
        std::filesystem::create_directories(directory);
        dirCreated.store(true, std::memory_order_release);
      }
    }
#ifdef _WIN32
    auto file = getOrCreate(slot.regionX, slot.regionZ, slot.path);
    std::lock_guard guard(file->fileMutex);
    return writeChunkNbt(directory, chunkX, chunkZ, nbtBytes, timestampSeconds,
                         compression);
#else
    // Compress completely OUTSIDE fileMutex so all cores run zlib/lz4 in parallel!
    const auto compressed = compressChunkPayload(nbtBytes, activeCompression);
    const std::size_t inlinePayload = compressed.size() + 1;
    const std::uint32_t internalSectors = sectorsFor(compressed.size() + 5);
    const bool external = internalSectors >= kExternalChunkThreshold;
    const std::uint32_t neededSectors = external ? 1u : internalSectors;

    auto file = getOrCreate(slot.regionX, slot.regionZ, slot.path);
    std::lock_guard guard(file->fileMutex);
    file->ensureOpenForWriteLocked();

    std::error_code ec;
    const auto externalFile = externalPath(directory, slot);
    const bool oldExternal =
        std::filesystem::is_regular_file(externalFile, ec) && !ec;
    const std::uint32_t oldLocation =
        be32(file->header.data() + static_cast<std::size_t>(slot.slot) * 4);
    const std::uint32_t oldSector = oldLocation >> 8;
    const std::uint32_t oldSectors = oldLocation & 255u;
    if (oldLocation != 0) {
      const std::uint64_t oldOffset =
          static_cast<std::uint64_t>(oldSector) * kSectorBytes;
      if (oldSector < kHeaderSectors || oldSectors == 0 ||
          oldOffset + 5 > file->fileBytes)
        throw std::runtime_error("invalid existing region slot");
      std::uint8_t oldVerByte = 0;
      if (!preadAll(file->fd, oldOffset + 4, &oldVerByte, 1))
        throw std::runtime_error("cannot read existing region slot version");
      const bool oldIsExternal = (oldVerByte & kExternalFlag) != 0;
      std::error_code externalError;
      if (oldIsExternal &&
          !std::filesystem::is_regular_file(externalFile, externalError))
        throw std::runtime_error(
            "refuse to overwrite allocated external slot with missing payload");
    }

    const std::uint32_t newSector = file->usedSectors.allocate(neededSectors);
    const std::uint64_t newOffset =
        static_cast<std::uint64_t>(newSector) * kSectorBytes;
    const std::uint64_t requiredBytes =
        (static_cast<std::uint64_t>(newSector) + neededSectors) * kSectorBytes;

    const bool externalTargetExists =
        std::filesystem::exists(externalFile, ec);
    if (external && externalTargetExists &&
        !std::filesystem::is_regular_file(externalFile, ec)) {
      file->usedSectors.clearRange(newSector, neededSectors);
      throw std::runtime_error("external chunk path is not a regular file");
    }

    const int timestamp =
        timestampSeconds != 0 ? timestampSeconds : static_cast<int>(nowSeconds());
    std::array<std::uint8_t, 4> locBytes{};
    std::array<std::uint8_t, 4> tsBytes{};
    putBe32(locBytes.data(), (newSector << 8) | neededSectors);
    putBe32(tsBytes.data(), static_cast<std::uint32_t>(timestamp));

    if (external) {
      std::vector<std::uint8_t> payload(kSectorBytes, 0);
      putBe32(payload.data(), 1);
      payload[4] = static_cast<std::uint8_t>(versionByte | kExternalFlag);
      if (!pwriteAll(file->fd, newOffset, payload.data(), payload.size())) {
        file->usedSectors.clearRange(newSector, neededSectors);
        throw std::runtime_error("short region write for external marker");
      }
      if (requiredBytes > file->fileBytes) {
        file->fileBytes = requiredBytes;
        file->fileSectors =
            std::max<std::uint64_t>(file->fileSectors, newSector + neededSectors);
      }
      std::filesystem::path temp = tempPathFor(directory);
      TempFileGuard tempGuard(temp);
      {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        if (!out)
          throw std::runtime_error("cannot create external temporary");
        out.write(reinterpret_cast<const char *>(compressed.data()),
                  static_cast<std::streamsize>(compressed.size()));
        out.flush();
        if (!out)
          throw std::runtime_error("cannot write external temporary");
        out.close();
        if (!out)
          throw std::runtime_error("cannot close external temporary");
      }
      std::array<std::uint8_t, 4> oldLocBytes{};
      std::array<std::uint8_t, 4> oldTsBytes{};
      std::memcpy(oldLocBytes.data(),
                  file->header.data() + static_cast<std::size_t>(slot.slot) * 4,
                  4);
      std::memcpy(oldTsBytes.data(),
                  file->header.data() + 4096 +
                      static_cast<std::size_t>(slot.slot) * 4,
                  4);
      if (!pwriteAll(file->fd, static_cast<std::uint64_t>(slot.slot) * 4,
                     locBytes.data(), 4) ||
          !pwriteAll(file->fd, 4096 + static_cast<std::uint64_t>(slot.slot) * 4,
                     tsBytes.data(), 4)) {
        file->usedSectors.clearRange(newSector, neededSectors);
        throw std::runtime_error("short region header write for external chunk");
      }
      if (std::rename(temp.string().c_str(), externalFile.string().c_str()) !=
          0) {
        const bool restored =
            pwriteAll(file->fd, static_cast<std::uint64_t>(slot.slot) * 4,
                      oldLocBytes.data(), 4) &&
            pwriteAll(file->fd,
                      4096 + static_cast<std::uint64_t>(slot.slot) * 4,
                      oldTsBytes.data(), 4);
        file->usedSectors.clearRange(newSector, neededSectors);
        if (!restored)
          throw std::runtime_error(
              "external commit and header restore failed");
        throw std::runtime_error(
            "cannot commit external chunk file; previous header restored");
      }
      tempGuard.release();
      std::memcpy(file->header.data() + static_cast<std::size_t>(slot.slot) * 4,
                  locBytes.data(), 4);
      std::memcpy(file->header.data() + 4096 +
                      static_cast<std::size_t>(slot.slot) * 4,
                  tsBytes.data(), 4);
      if (oldLocation != 0)
        file->usedSectors.clearRange(oldSector, oldSectors);
      return {true, true, neededSectors, newSector, timestamp, externalFile,
              oldExternal, false, {}};
    }

    std::vector<std::uint8_t> payload(neededSectors * kSectorBytes, 0);
    putBe32(payload.data(), static_cast<std::uint32_t>(inlinePayload));
    payload[4] = versionByte;
    std::memcpy(payload.data() + 5, compressed.data(), compressed.size());
    if (!pwriteAll(file->fd, newOffset, payload.data(), payload.size())) {
      file->usedSectors.clearRange(newSector, neededSectors);
      throw std::runtime_error("short region payload write: " +
                               slot.path.string());
    }
    if (requiredBytes > file->fileBytes) {
      file->fileBytes = requiredBytes;
      file->fileSectors =
          std::max<std::uint64_t>(file->fileSectors, newSector + neededSectors);
    }
    if (!pwriteAll(file->fd, static_cast<std::uint64_t>(slot.slot) * 4,
                   locBytes.data(), 4) ||
        !pwriteAll(file->fd, 4096 + static_cast<std::uint64_t>(slot.slot) * 4,
                   tsBytes.data(), 4)) {
      file->usedSectors.clearRange(newSector, neededSectors);
      throw std::runtime_error("short region header write: " +
                               slot.path.string());
    }
    std::memcpy(file->header.data() + static_cast<std::size_t>(slot.slot) * 4,
                locBytes.data(), 4);
    std::memcpy(file->header.data() + 4096 +
                    static_cast<std::size_t>(slot.slot) * 4,
                tsBytes.data(), 4);
    if (oldLocation != 0)
      file->usedSectors.clearRange(oldSector, oldSectors);

    bool cleanupPending = false;
    std::string warning;
    if (oldSector && oldExternal) {
      std::error_code cleanupError;
      std::filesystem::remove(externalFile, cleanupError);
      if (cleanupError) {
        cleanupPending = true;
        warning = "region slot committed; stale external chunk cleanup failed";
      }
    }
    return {true, false, neededSectors, newSector, timestamp, {}, oldExternal,
            cleanupPending, warning};
#endif
  }

  void syncRegion(int regionX, int regionZ) {
#ifndef _WIN32
    auto file = findIfOpen(regionX, regionZ);
    if (!file)
      return;
    std::lock_guard guard(file->fileMutex);
    if (file->fd >= 0 && file->writable) {
      while (::fsync(file->fd) != 0 && errno == EINTR) {
      }
    }
#else
    (void)regionX;
    (void)regionZ;
#endif
  }

  void syncAll() {
#ifndef _WIN32
    std::vector<std::shared_ptr<CachedRegionFile>> snapshot;
    {
      std::lock_guard lock(tableMutex);
      snapshot.reserve(entries.size());
      for (const auto &[_, e] : entries)
        snapshot.push_back(e.file);
    }
    for (const auto &file : snapshot) {
      std::lock_guard guard(file->fileMutex);
      if (file->fd >= 0 && file->writable) {
        while (::fsync(file->fd) != 0 && errno == EINTR) {
        }
      }
    }
#endif
  }

  void clear() {
    std::lock_guard lock(tableMutex);
    entries.clear();
    lru.clear();
    liveFiles.clear();
  }
};

RegionFileCache::RegionFileCache(std::filesystem::path directory,
                                 std::size_t maxOpenFiles)
    : impl_(std::make_unique<Impl>(std::move(directory), maxOpenFiles)) {}

RegionFileCache::~RegionFileCache() = default;

ReadResult RegionFileCache::readChunk(int chunkX, int chunkZ) {
  return impl_->readChunk(chunkX, chunkZ);
}

WriteResult RegionFileCache::writeChunk(int chunkX, int chunkZ,
                                        std::span<const std::uint8_t> nbt,
                                        int timestampSeconds,
                                        std::optional<Compression> compression) {
  return impl_->writeChunk(chunkX, chunkZ, nbt, timestampSeconds, compression);
}

void RegionFileCache::syncRegion(int regionX, int regionZ) {
  impl_->syncRegion(regionX, regionZ);
}

void RegionFileCache::syncAll() { impl_->syncAll(); }

void RegionFileCache::clear() { impl_->clear(); }

} // namespace tuff::region
