#include "tuff/world/chunk/region.hpp"
#include "tuff/core/nbt.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <zlib.h>
#include <lz4.h>
#include <xxhash.h>
#include <stdexcept>
#include <string>
#include <vector>

using namespace tuff::region;

namespace {
void require(bool condition, const char *message) {
  if (!condition)
    throw std::runtime_error(message);
}
std::vector<std::uint8_t> nbtFixture(std::size_t size, std::uint8_t seed) {
  std::vector<std::uint8_t> result(size);
  std::uint32_t state = 0x9e3779b9u ^ seed;
  for (std::size_t i = 0; i < size; ++i) {
    state = state * 1664525u + 1013904223u;
    result[i] = static_cast<std::uint8_t>(state >> 24);
  }
  // NBT compound marker and end marker are enough for raw byte round-trip;
  // this layer deliberately does not parse chunk structures.
  if (!result.empty()) {
    result.front() = 10;
    result.back() = 0;
  }
  return result;
}
std::uint32_t be32(const std::uint8_t *p) {
  return std::uint32_t(p[0]) << 24 | std::uint32_t(p[1]) << 16 |
         std::uint32_t(p[2]) << 8 | p[3];
}
void putBe32(std::vector<std::uint8_t> &bytes, std::size_t offset,
             std::uint32_t value) {
  bytes[offset] = static_cast<std::uint8_t>(value >> 24);
  bytes[offset + 1] = static_cast<std::uint8_t>(value >> 16);
  bytes[offset + 2] = static_cast<std::uint8_t>(value >> 8);
  bytes[offset + 3] = static_cast<std::uint8_t>(value);
}
std::vector<std::uint8_t> disk(const std::filesystem::path &path) {
  std::ifstream f(path, std::ios::binary | std::ios::ate);
  require(bool(f), "fixture open");
  const auto n = f.tellg();
  require(n >= 0, "fixture size");
  std::vector<std::uint8_t> bytes(static_cast<std::size_t>(n));
  f.seekg(0);
  if (!bytes.empty())
    require(bool(f.read(reinterpret_cast<char *>(bytes.data()), n)),
            "fixture read");
  return bytes;
}
void writeDisk(const std::filesystem::path &path,
               const std::vector<std::uint8_t> &bytes) {
  std::ofstream f(path, std::ios::binary | std::ios::trunc);
  require(bool(f), "fixture create");
  f.write(reinterpret_cast<const char *>(bytes.data()), bytes.size());
  require(bool(f), "fixture write");
}
std::vector<std::uint8_t> namedIntStringNbt(int number, std::string_view text) {
  std::vector<std::uint8_t> out{10, 0, 0, 3, 0, 5};
  out.insert(out.end(), {'p', 'r', 'o', 'b', 'e'});
  out.push_back(static_cast<std::uint8_t>(number >> 24));
  out.push_back(static_cast<std::uint8_t>(number >> 16));
  out.push_back(static_cast<std::uint8_t>(number >> 8));
  out.push_back(static_cast<std::uint8_t>(number));
  out.insert(out.end(), {8, 0, 4, 'n', 'a', 'm', 'e', 0,
                         static_cast<std::uint8_t>(text.size())});
  out.insert(out.end(), text.begin(), text.end());
  out.push_back(0);
  return out;
}

std::vector<std::uint8_t> deflate(const std::vector<std::uint8_t> &input) {
  z_stream z{};
  require(deflateInit2(&z, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 15, 8,
                       Z_DEFAULT_STRATEGY) == Z_OK,
          "deflate init");
  std::vector<std::uint8_t> out;
  std::array<std::uint8_t, 4096> buffer{};
  z.next_in = const_cast<Bytef *>(input.data());
  z.avail_in = static_cast<uInt>(input.size());
  for (;;) {
    z.next_out = buffer.data();
    z.avail_out = buffer.size();
    const int rc = deflate(&z, Z_FINISH);
    require(rc == Z_OK || rc == Z_STREAM_END, "deflate");
    out.insert(out.end(), buffer.begin(), buffer.begin() + buffer.size() -
                                                 z.avail_out);
    if (rc == Z_STREAM_END)
      break;
  }
  deflateEnd(&z);
  return out;
}
void installSlot(std::vector<std::uint8_t> &region, int slot,
                 std::uint32_t sector, std::uint32_t sectors,
                 std::uint32_t length, std::uint8_t type,
                 const std::vector<std::uint8_t> &payload) {
  putBe32(region, slot * 4, (sector << 8) | sectors);
  putBe32(region, 4096 + slot * 4, 123);
  const std::size_t offset = std::size_t(sector) * 4096;
  putBe32(region, offset, length);
  region[offset + 4] = type;
  std::copy(payload.begin(), payload.end(), region.begin() + offset + 5);
}
} // namespace

int main(int argc, char **argv) {
  try {
    require(argc == 2 || argc == 3, "region_tests needs scratch directory");
    const std::filesystem::path scratch(argv[1]);
    std::filesystem::remove_all(scratch);
    const auto root = scratch / "region";
    std::filesystem::create_directories(root);

    const auto negative = locateChunk(root, -1, -1);
    require(negative.regionX == -1 && negative.regionZ == -1 &&
                negative.slot == 31 * 32 + 31,
            "negative chunk maps to floorDiv32 region and positive local slot");
    require(locateChunk(root, -33, 33).regionX == -2 &&
                locateChunk(root, -33, 33).regionZ == 1,
            "chunk region boundaries use floor division");

    const auto a = nbtFixture(200, 3);
    const auto emptyRoot = scratch / "empty-region";
    std::filesystem::create_directories(emptyRoot);
    writeDisk(emptyRoot / "r.0.0.mca", {});
    require(readChunkNbt(emptyRoot, 0, 0).status == ReadStatus::Missing,
            "zero-byte region is an empty Java region");
    for (const std::size_t shortSize :
         {std::size_t{1}, std::size_t{4095}, std::size_t{4096},
          std::size_t{8191}}) {
      writeDisk(emptyRoot / "r.0.0.mca",
                std::vector<std::uint8_t>(shortSize, 0));
      require(readChunkNbt(emptyRoot, 0, 0).status == ReadStatus::Corrupt,
              "nonempty region shorter than the double header stays corrupt");
    }
    writeDisk(emptyRoot / "r.0.0.mca", {});
    const auto emptyWrite = writeChunkNbt(emptyRoot, 0, 0, a, 100);
    require(emptyWrite.wrote &&
                readChunkNbt(emptyRoot, 0, 0).status == ReadStatus::Found,
            "first write initializes a zero-byte region header");

    const auto b = nbtFixture(5000, 7);
    const auto first = writeChunkNbt(root, -1, -1, a, 101);
    require(first.wrote && !first.external && first.sectors == 1,
            "small payload uses internal sectors");
    const auto second = writeChunkNbt(root, -1, 0, b, 102);
    require(second.wrote && !second.external && second.sectors > first.sectors,
            "larger payload allocates a larger sector run");
    const auto readA = readChunkNbt(root, -1, -1);
    const auto readB = readChunkNbt(root, -1, 0);
    require(readA.status == ReadStatus::Found && readA.nbt == a &&
                readB.status == ReadStatus::Found && readB.nbt == b,
            "two target slots round-trip independent raw NBT");

    const auto regionFile = root / "r.-1.-1.mca";
    const auto before = disk(regionFile);
    const auto neighborRecord = before.begin() + 2 * 4096;
    const auto neighborBytes = std::vector<std::uint8_t>(
        neighborRecord, neighborRecord + 4096);
    const auto overwritten = writeChunkNbt(root, -1, -1, a, 103);
    require(overwritten.wrote && !overwritten.external,
            "replacement uses a new valid target slot");
    const auto after = disk(regionFile);
    const auto target = 31 * 32 + 31;
    require(be32(after.data() + target * 4) != 0,
            "replacement keeps the target allocated");
    require(std::equal(neighborBytes.begin(), neighborBytes.end(),
                       after.begin() + 2 * 4096),
            "neighbor payload sector is byte-identical");
    const int neighborSlot = 32 * 32 + 31;
    require(be32(before.data() + neighborSlot * 4) ==
                be32(after.data() + neighborSlot * 4) &&
                be32(before.data() + 4096 + neighborSlot * 4) ==
                    be32(after.data() + 4096 + neighborSlot * 4),
            "neighbor location/timestamp fields are untouched");
    require(be32(before.data() + 4096 + target * 4) !=
                    be32(after.data() + 4096 + target * 4),
            "target timestamp follows replacement");
    const auto readNeighbor = readChunkNbt(root, -1, 0);
    require(readNeighbor.status == ReadStatus::Found && readNeighbor.nbt == b,
            "neighbor compressed payload remains readable");

    const auto missing = readChunkNbt(root, 4, 4);
    require(missing.status == ReadStatus::Missing,
            "unallocated slot is explicitly missing");

    const auto large = nbtFixture(2 * 1024 * 1024 + 300, 13);
    const auto ext = writeChunkNbt(root, -1, 1, large, 104);
    require(ext.wrote && ext.external && ext.sectors == 1,
            "oversized NBT uses one-sector external stub");
    const auto extRead = readChunkNbt(root, -1, 1);
    require(extRead.status == ReadStatus::Found && extRead.nbt == large,
            "external .mcc payload round-trips");
    std::filesystem::remove(root / "c.-1.1.mcc");
    const auto beforeMissingExternal =
        disk(root / "r.-1.0.mca");
    require(readChunkNbt(root, -1, 1).status == ReadStatus::Corrupt,
            "allocated external stream missing is corruption");
    bool refusedOverwrite = false;
    try {
      (void)writeChunkNbt(root, -1, 1, a, 105);
    } catch (const std::runtime_error &) {
      refusedOverwrite = true;
    }
    require(refusedOverwrite &&
                disk(root / "r.-1.0.mca") == beforeMissingExternal,
            "missing external payload is not overwritten");
    std::cout << "region external_missing=corrupt overwrite=refused\n";
    writeDisk(root / "c.-1.1.mcc", deflate(large));
    const auto extAgain = writeChunkNbt(root, -1, 1, a, 105);
    const auto extReadAgain = readChunkNbt(root, -1, 1);
    require(extAgain.wrote && !extAgain.external &&
                extReadAgain.status == ReadStatus::Found &&
                extReadAgain.nbt == a,
            "a new payload remains readable after the internal switch");
    require(!std::filesystem::exists(root / "c.-1.1.mcc"),
            "large-to-small replacement removes stale external payload");

    const auto compressedA = deflate(a);
    // A legacy non-sector-aligned tail is valid when the declared record fits:
    // RegionFile reads the exact record, not an assumed full allocation.
    const auto tailRoot = scratch / "tail";
    std::filesystem::create_directories(tailRoot);
    auto tailRegion = std::vector<std::uint8_t>(8192 + 5 + compressedA.size());
    installSlot(tailRegion, 0, 2, 1, compressedA.size() + 1, 2,
                compressedA);
    tailRegion.resize(8192 + 5 + compressedA.size());
    writeDisk(tailRoot / "r.0.0.mca", tailRegion);
    require(readChunkNbt(tailRoot, 0, 0).status == ReadStatus::Found,
            "complete record in a short final sector remains readable");

    auto shortHeader = tailRegion;
    shortHeader.resize(4096);
    writeDisk(tailRoot / "r.1.0.mca", shortHeader);
    require(readChunkNbt(tailRoot, 32, 0).status == ReadStatus::Corrupt,
            "less than both 4096-byte header tables is corruption");
    auto zeroShortHeader = std::vector<std::uint8_t>(4096, 0);
    writeDisk(tailRoot / "r.2.0.mca", zeroShortHeader);
    require(readChunkNbt(tailRoot, 64, 0).status == ReadStatus::Corrupt,
            "short all-zero header is corruption rather than Missing");

    const auto failure = scratch / "failed-external";
    std::filesystem::create_directories(failure);
    const auto oldInput = nbtFixture(1800, 23);
    (void)writeChunkNbt(failure, -1, -1, oldInput, 301);
    (void)writeChunkNbt(failure, -1, 0, a, 302);
    const auto oldMjca = disk(failure / "r.-1.-1.mca");
    const int failureNeighborSlot = 32 * 32 + 31;
    std::filesystem::create_directory(failure / "c.-1.-1.mcc");
    bool failed = false;
    try {
      (void)writeChunkNbt(failure, -1, -1, large, 303);
    } catch (const std::runtime_error &) {
      failed = true;
    }
    require(failed, "non-file external target fails before slot commit");
    require(std::filesystem::is_directory(failure / "c.-1.-1.mcc"),
            "predictable rename failure is isolated");
    const auto preserved = readChunkNbt(failure, -1, -1);
    const auto preservedNeighbor = readChunkNbt(failure, -1, 0);
    const auto afterFailure = disk(failure / "r.-1.-1.mca");
    const auto targetSlot = 31 * 32 + 31;
    require(preserved.status == ReadStatus::Found &&
                preserved.nbt == oldInput &&
                preservedNeighbor.status == ReadStatus::Found &&
                preservedNeighbor.nbt == a &&
                be32(afterFailure.data() + targetSlot * 4) ==
                    be32(oldMjca.data() + targetSlot * 4) &&
                be32(afterFailure.data() + failureNeighborSlot * 4) ==
                    be32(oldMjca.data() + failureNeighborSlot * 4),
            "failed external conversion preserves target and neighbor slots");

    // A covered target's old sectors are reserved until commit, so the next
    // write must reuse an existing hole somewhere in this region rather than
    // clobber the old target extent.
    const auto reuseRoot = scratch / "reuse";
    std::filesystem::create_directories(reuseRoot);
    (void)writeChunkNbt(reuseRoot, 0, 0, b, 401);
    (void)writeChunkNbt(reuseRoot, 1, 0, b, 402);
    (void)writeChunkNbt(reuseRoot, 2, 0, b, 403);
    const auto reuseA = readChunkNbt(reuseRoot, 0, 0);
    const auto reuseB = readChunkNbt(reuseRoot, 1, 0);
    const auto reuseC = readChunkNbt(reuseRoot, 2, 0);
    require(reuseA.status == ReadStatus::Found && reuseA.nbt == b &&
                reuseB.status == ReadStatus::Found && reuseB.nbt == b &&
                reuseC.status == ReadStatus::Found && reuseC.nbt == b,
            "first-fit allocation reuses free slack without corrupting slots");
    // The target's old extent is protected through commit, but after a
    // replacement it is free slack for a subsequent write.
    (void)writeChunkNbt(reuseRoot, 0, 0, a, 404);
    const auto beforeSecond = std::filesystem::file_size(
        reuseRoot / "r.0.0.mca");
    (void)writeChunkNbt(reuseRoot, 1, 0, a, 405);
    const auto reused = readChunkNbt(reuseRoot, 1, 0);
    require(reused.status == ReadStatus::Found && reused.nbt == a &&
                std::filesystem::file_size(reuseRoot / "r.0.0.mca") ==
                    beforeSecond,
            "first-fit reuses a freed target extent");

    const auto overlapRoot = scratch / "overlap";
    std::filesystem::create_directories(overlapRoot);
    auto overlap = std::vector<std::uint8_t>(8192 + 4096 * 6);
    installSlot(overlap, 0, 2, 2, compressedA.size() + 1, 2, compressedA);
    installSlot(overlap, 1, 3, 2, compressedA.size() + 1, 2, compressedA);
    writeDisk(overlapRoot / "r.0.0.mca", overlap);
    bool overlapRejected = false;
    try {
      (void)writeChunkNbt(overlapRoot, 0, 0, b, 405);
    } catch (const std::runtime_error &) {
      overlapRejected = true;
    }
    require(overlapRejected,
            "write rejects overlapping existing slot sector extents");

    const auto failRoot = scratch / "unsupported";
    std::filesystem::create_directories(failRoot);
    auto fake = std::vector<std::uint8_t>(12288);
    const auto tiny = std::vector<std::uint8_t>{1, 2, 3};
    installSlot(fake, 0, 2, 1, 4, 99, tiny);
    writeDisk(failRoot / "r.0.0.mca", fake);
    require(readChunkNbt(failRoot, 0, 0).status == ReadStatus::Unsupported,
            "unknown compression is explicitly unsupported");

    auto type2 = std::vector<std::uint8_t>(12288 + 4096);
    installSlot(type2, 1, 2, 2, compressedA.size() + 1, 2, compressedA);
    writeDisk(failRoot / "r.0.0.mca", type2);
    const auto compressedRead = readChunkNbt(failRoot, 1, 0);
    require(compressedRead.status == ReadStatus::Found &&
                compressedRead.nbt == a,
            "deflate slot round-trips raw bytes");

    auto corrupt = type2;
    putBe32(corrupt, 2 * 4096, 65535);
    writeDisk(failRoot / "r.0.0.mca", corrupt);
    require(readChunkNbt(failRoot, 1, 0).status == ReadStatus::Corrupt,
            "invalid target length is explicit corruption");
    {
      // Verify default compression matches vanilla 26.1 (Deflate = 2) and
      // restore it even if an assertion throws.
      struct CompressionRestoreGuard {
        ~CompressionRestoreGuard() {
          setDefaultCompression(Compression::Deflate);
        }
      } restoreGuard;
      require(defaultCompression() == Compression::Deflate,
              "default region compression starts at Deflate");

      auto le32 = [](const std::uint8_t *p) -> std::uint32_t {
        return std::uint32_t(p[0]) | (std::uint32_t(p[1]) << 8) |
               (std::uint32_t(p[2]) << 16) | (std::uint32_t(p[3]) << 24);
      };

      // 1. Empty payload -> 21-byte EOF terminator and empty decode
      const auto lz4Empty = compressLz4BlockStream({});
      require(lz4Empty.size() == 21 &&
                  std::memcmp(lz4Empty.data(), "LZ4Block", 8) == 0 &&
                  lz4Empty[8] == 0x16 && le32(lz4Empty.data() + 9) == 0 &&
                  le32(lz4Empty.data() + 13) == 0 &&
                  le32(lz4Empty.data() + 17) == 0,
              "empty LZ4 block stream emits 21B EOF terminator");
      require(decompressLz4BlockStream(lz4Empty).empty(),
              "empty LZ4 block stream round-trips");

      // 2. Small compressible payload -> compressed method 0x20 | 6 (0x26)
      const std::vector<std::uint8_t> smallComp(4096, 0x42);
      const auto lz4Small = compressLz4BlockStream(smallComp);
      require(lz4Small.size() > 42 &&
                  std::memcmp(lz4Small.data(), "LZ4Block", 8) == 0 &&
                  lz4Small[8] == 0x26 &&
                  decompressLz4BlockStream(lz4Small) == smallComp,
              "compressible LZ4 block uses method 0x20|6 and round-trips");

      // 3. Incompressible payload -> raw fallback 0x10 | 6 (0x16)
      const auto rawIncomp = nbtFixture(2048, 0x5A);
      const auto lz4Incomp = compressLz4BlockStream(rawIncomp);
      require(lz4Incomp.size() == 21 + rawIncomp.size() + 21 &&
                  lz4Incomp[8] == 0x16 &&
                  le32(lz4Incomp.data() + 9) == rawIncomp.size() &&
                  le32(lz4Incomp.data() + 13) == rawIncomp.size() &&
                  decompressLz4BlockStream(lz4Incomp) == rawIncomp,
              "incompressible LZ4 block falls back to raw 0x10|6");

      // 4. Multi-block (> 150 KiB -> 3 data blocks + EOF) + wire/XXH32 check
      std::vector<std::uint8_t> multiBlock(160u * 1024u + 123u);
      for (std::size_t i = 0; i < multiBlock.size(); ++i) {
        multiBlock[i] = static_cast<std::uint8_t>((i / 64) ^ (i % 7));
      }
      const auto lz4Multi = compressLz4BlockStream(multiBlock);
      require(decompressLz4BlockStream(lz4Multi) == multiBlock,
              "multi-block (>150 KiB) LZ4 round-trips");
      std::size_t cursor = 0;
      std::size_t blockCount = 0;
      std::size_t decodedTotal = 0;
      while (cursor + 21 <= lz4Multi.size()) {
        require(std::memcmp(lz4Multi.data() + cursor, "LZ4Block", 8) == 0,
                "LZ4 block magic valid");
        const std::uint32_t cLen = le32(lz4Multi.data() + cursor + 9);
        const std::uint32_t oLen = le32(lz4Multi.data() + cursor + 13);
        const std::uint32_t xxh = le32(lz4Multi.data() + cursor + 17);
        cursor += 21;
        if (oLen == 0) {
          require(cLen == 0 && xxh == 0 && cursor == lz4Multi.size(),
                  "LZ4 EOF terminator terminates stream");
          break;
        }
        const std::uint32_t expectedXxh =
            XXH32(multiBlock.data() + decodedTotal, oLen, 0x9747b28cU) &
            0x0fffffffU;
        require(xxh == expectedXxh, "LZ4 block XXH32 checksum matches");
        decodedTotal += oLen;
        cursor += cLen;
        ++blockCount;
      }
      require(blockCount == 3 && decodedTotal == multiBlock.size(),
              "multi-block LZ4 emitted exactly 3 data blocks");

      // 5. Reject corrupt magic / checksum / truncation / EOF checksum
      auto expectLz4Throw = [](const std::vector<std::uint8_t> &bad,
                               const char *msg) {
        bool threw = false;
        try {
          (void)decompressLz4BlockStream(bad);
        } catch (const std::runtime_error &) {
          threw = true;
        }
        require(threw, msg);
      };
      {
        auto bad = lz4Small;
        bad[0] = 'X';
        expectLz4Throw(bad, "corrupt LZ4 magic rejected");
      }
      {
        auto bad = lz4Small;
        bad[17] ^= 0x01;
        expectLz4Throw(bad, "corrupt LZ4 XXH32 checksum rejected");
      }
      {
        auto bad = lz4Small;
        bad.pop_back();
        expectLz4Throw(bad, "truncated LZ4 stream rejected");
      }
      {
        auto bad = lz4Empty;
        bad[17] = 1;
        expectLz4Throw(bad, "corrupt LZ4 EOF checksum rejected");
      }

      // 6. Mixed Compression::Lz4 / None / Deflate / Gzip in the same .mca
      const auto mixedRoot = scratch / "mixed-compression";
      std::filesystem::create_directories(mixedRoot);
      const auto pLz4 = namedIntStringNbt(401, "slot-lz4");
      const auto pNone = namedIntStringNbt(402, "slot-none");
      const auto pDeflate = namedIntStringNbt(403, "slot-deflate");
      const auto pGzip = namedIntStringNbt(404, "slot-gzip");
      (void)writeChunkNbt(mixedRoot, 0, 0, pLz4, 500, Compression::Lz4);
      (void)writeChunkNbt(mixedRoot, 1, 0, pNone, 501, Compression::None);
      (void)writeChunkNbt(mixedRoot, 2, 0, pDeflate, 502, Compression::Deflate);
      (void)writeChunkNbt(mixedRoot, 3, 0, pGzip, 503, Compression::Gzip);

      const auto mcaBytes = disk(mixedRoot / "r.0.0.mca");
      auto slotVersion = [&](int slotIdx) -> std::uint8_t {
        const std::uint32_t loc = be32(mcaBytes.data() + slotIdx * 4);
        require(loc != 0, "mixed slot allocated");
        const std::uint32_t sec = loc >> 8;
        return mcaBytes[static_cast<std::size_t>(sec) * 4096 + 4];
      };
      require(slotVersion(0) == 4 && slotVersion(1) == 3 &&
                  slotVersion(2) == 2 && slotVersion(3) == 1,
              "mixed .mca slots record versions 4/3/2/1");

      require(readChunkNbt(mixedRoot, 0, 0).nbt == pLz4 &&
                  readChunkNbt(mixedRoot, 1, 0).nbt == pNone &&
                  readChunkNbt(mixedRoot, 2, 0).nbt == pDeflate &&
                  readChunkNbt(mixedRoot, 3, 0).nbt == pGzip,
              "mixed compression slots decode cleanly");

      // 7. configureCompression + defaultCompression fallback
      require(configureCompression("lz4") &&
                  defaultCompression() == Compression::Lz4,
              "configureCompression(lz4)");
      require(!configureCompression("invalid_algo") &&
                  defaultCompression() == Compression::Lz4,
              "unknown configureCompression leaves state untouched");
      (void)writeChunkNbt(mixedRoot, 4, 0, pLz4, 504);
      const auto mcaDefaultLz4 = disk(mixedRoot / "r.0.0.mca");
      const std::uint32_t loc4 = be32(mcaDefaultLz4.data() + 4 * 4);
      require(mcaDefaultLz4[static_cast<std::size_t>(loc4 >> 8) * 4096 + 4] == 4,
              "defaultCompression=Lz4 used by writeChunkNbt");
      require(configureCompression("none") &&
                  defaultCompression() == Compression::None,
              "configureCompression(none)");
      require(configureCompression("deflate") &&
                  defaultCompression() == Compression::Deflate,
              "configureCompression(deflate) restores default");
    }

    // 8. RegionFileCache P0-1 & P0-2: dirty LRU eviction sync, fsync error propagation,
    //    header-write failure rollback, quarantine on failed restore, and .mcc sector guard.
    {
      const auto lruDir = scratch / "cache-lru-sync";
      std::filesystem::create_directories(lruDir);
      RegionFileCache cache(lruDir, /*maxOpenFiles=*/2);

      require(cache.writeChunk(0, 0, a, 601).wrote, "write region (0,0)");
      require(cache.writeChunk(32, 0, b, 602).wrote, "write region (1,0)");
      require(cache.fsyncCountForTest() == 0,
              "no fsync yet while both dirty regions stay within LRU capacity");

      // Opening a 3rd region evicts dirty region (0,0) and must fsync it before closing.
      require(cache.writeChunk(64, 0, a, 603).wrote, "write region (2,0)");
      require(cache.fsyncCountForTest() >= 1,
              "evicting a dirty region from LRU triggers fsync before close");

      std::string syncErr;
      require(cache.syncAll(&syncErr) && syncErr.empty(),
              "syncAll succeeds after dirty eviction");
      require(cache.fsyncCountForTest() >= 3,
              "syncAll fsyncs remaining dirty regions");

      // Inject FsyncFile failure and verify error propagation + dirty preservation for retry.
      cache.setFaultHookForTest(
          [](RegionFileCache::FaultOp op, int rx, int rz) {
            return op == RegionFileCache::FaultOp::FsyncFile && rx == 2 &&
                   rz == 0;
          });
      require(cache.writeChunk(64, 0, b, 604).wrote,
              "rewrite region (2,0) before sync fault");
      syncErr.clear();
      require(!cache.syncAll(&syncErr) && !syncErr.empty(),
              "syncAll returns false and populates error on fsync failure");

      // Clear fault and verify retry syncs the still-dirty region cleanly.
      cache.setFaultHookForTest({});
      syncErr.clear();
      const std::size_t beforeRetryFsync = cache.fsyncCountForTest();
      require(cache.syncAll(&syncErr) && syncErr.empty() &&
                  cache.fsyncCountForTest() > beforeRetryFsync,
              "retry syncAll succeeds and flushes previously failed dirty region");

      // Inject FsyncFile during LRU eviction and verify pending-sync registry retains
      // evicted (1,0) across repeated syncAll/syncRegion calls until fsync succeeds.
      cache.setFaultHookForTest(
          [](RegionFileCache::FaultOp op, int rx, int rz) {
            return op == RegionFileCache::FaultOp::FsyncFile && rx == 1 &&
                   rz == 0;
          });
      require(cache.writeChunk(32, 0, a, 605).wrote, "dirty region (1,0)");
      require(cache.writeChunk(64, 0, a, 606).wrote, "keep (2,0) hot");
      // Region (3,0) evicts dirty (1,0), whose eviction fsync fails.
      require(cache.writeChunk(96, 0, a, 607).wrote,
              "write region (3,0) evicting dirty (1,0)");
      syncErr.clear();
      require(!cache.syncAll(&syncErr) && !syncErr.empty(),
              "first syncAll retries and fails on pending evicted region (1,0)");
      std::string syncErr2;
      require(!cache.syncAll(&syncErr2) && !syncErr2.empty(),
              "second syncAll still retains failed evicted region (1,0)");
      std::string regionErr;
      require(!cache.syncRegion(1, 0, &regionErr) && !regionErr.empty(),
              "syncRegion(1,0) also retries and reports failure while fault persists");

      // Clearing the fault lets syncAll retry fsync on evicted (1,0) and clear the pending entry.
      cache.setFaultHookForTest({});
      const std::size_t beforeEvictedRetry = cache.fsyncCountForTest();
      syncErr.clear();
      require(cache.syncAll(&syncErr) && syncErr.empty() &&
                  cache.fsyncCountForTest() > beforeEvictedRetry,
              "syncAll retries evicted dirty region (1,0) and succeeds once fault clears");
      syncErr.clear();
      require(cache.syncAll(&syncErr) && syncErr.empty(),
              "subsequent syncAll stays clean after evicted region synced");

      // Inject FsyncDir failure when creating a new region file.
      cache.setFaultHookForTest(
          [](RegionFileCache::FaultOp op, int, int) {
            return op == RegionFileCache::FaultOp::FsyncDir;
          });
      require(cache.writeChunk(128, 0, a, 608).wrote, "write new region (4,0)");
      syncErr.clear();
      require(!cache.syncAll(&syncErr) && !syncErr.empty(),
              "syncAll returns false on directory fsync failure");
      cache.setFaultHookForTest({});
      syncErr.clear();
      require(cache.syncAll(&syncErr) && syncErr.empty(),
              "syncAll succeeds once directory fsync fault clears");
    }

#ifndef _WIN32
    {
      const auto faultDir = scratch / "cache-header-fault";
      std::filesystem::create_directories(faultDir);
      RegionFileCache cache(faultDir, /*maxOpenFiles=*/4);

      require(cache.writeChunk(0, 0, a, 701).wrote, "seed chunk (0,0)");
      require(cache.writeChunk(1, 0, b, 702).wrote, "seed neighbor (1,0)");

      // Case 1: Timestamp pwrite fails AFTER location pwrite succeeded; restore succeeds.
      cache.setFaultHookForTest(
          [](RegionFileCache::FaultOp op, int rx, int rz) {
            return op == RegionFileCache::FaultOp::HeaderTimestampWrite &&
                   rx == 0 && rz == 0;
          });
      bool tsThrew = false;
      try {
        (void)cache.writeChunk(0, 0, b, 703);
      } catch (const std::runtime_error &) {
        tsThrew = true;
      }
      require(tsThrew, "timestamp header write failure throws");
      require(!cache.isRegionPoisonedForTest(0, 0),
              "successful header restore keeps region handle unpoisoned");
      const auto afterTsRollback = cache.readChunk(0, 0);
      const auto neighborAfterRollback = cache.readChunk(1, 0);
      require(afterTsRollback.status == ReadStatus::Found &&
                  afterTsRollback.nbt == a &&
                  neighborAfterRollback.status == ReadStatus::Found &&
                  neighborAfterRollback.nbt == b,
              "rolled-back timestamp fault preserves old chunk and neighbor");

      // Subsequent write succeeds cleanly once fault clears.
      cache.setFaultHookForTest({});
      const auto recoveredWrite = cache.writeChunk(0, 0, b, 704);
      require(recoveredWrite.wrote && cache.readChunk(0, 0).nbt == b &&
                  cache.readChunk(1, 0).nbt == b,
              "region remains healthy after verified header rollback");

      // Case 2: Repeated external .mcc temp fsync failures -> SectorReservationGuard releases
      // the exact sector every time (zero file growth across repeats, reused by next write).
      const auto extBase = cache.writeChunk(2, 0, a, 705);
      require(extBase.wrote, "seed slot (2,0)");
      const auto regionMca = faultDir / "r.0.0.mca";
      cache.setFaultHookForTest(
          [](RegionFileCache::FaultOp op, int rx, int rz) {
            return op == RegionFileCache::FaultOp::FsyncFile && rx == 0 &&
                   rz == 0;
          });
      std::uintmax_t sizeAfterFirstFail = 0;
      for (int attempt = 0; attempt < 5; ++attempt) {
        bool extTempThrew = false;
        try {
          (void)cache.writeChunk(2, 0, large, 706 + attempt);
        } catch (const std::runtime_error &) {
          extTempThrew = true;
        }
        require(extTempThrew && !cache.isRegionPoisonedForTest(0, 0),
                "external temp fsync failure throws without poisoning region");
        const std::uintmax_t curSize = std::filesystem::file_size(regionMca);
        if (attempt == 0) {
          sizeAfterFirstFail = curSize;
        } else {
          require(curSize == sizeAfterFirstFail,
                  "repeated external temp failures do not leak sectors or grow .mca file");
        }
      }
      const std::uint32_t expectedReusedSector =
          static_cast<std::uint32_t>(sizeAfterFirstFail / 4096u) - 1u;
      cache.setFaultHookForTest({});
      const auto afterExtFail = cache.writeChunk(3, 0, a, 712);
      require(afterExtFail.wrote &&
                  std::filesystem::file_size(regionMca) == sizeAfterFirstFail &&
                  afterExtFail.sectorNumber <= expectedReusedSector &&
                  cache.readChunk(2, 0).nbt == a &&
                  cache.readChunk(3, 0).nbt == a,
              "next write reuses rolled-back external sector with zero .mca growth");

      // Case 2b: External -> inline conversion persists .mca before unlinking .mcc;
      // if .mca fsync fails, stale .mcc is preserved with cleanupPending=true.
      const auto extCommit = cache.writeChunk(4, 0, large, 713);
      require(extCommit.wrote && extCommit.external &&
                  std::filesystem::is_regular_file(faultDir / "c.4.0.mcc"),
              "external chunk (4,0) committed before inline downgrade test");
      cache.setFaultHookForTest(
          [](RegionFileCache::FaultOp op, int rx, int rz) {
            return op == RegionFileCache::FaultOp::FsyncFile && rx == 0 &&
                   rz == 0;
          });
      const auto downgradeWithSyncFail = cache.writeChunk(4, 0, a, 714);
      require(downgradeWithSyncFail.wrote && !downgradeWithSyncFail.external &&
                  downgradeWithSyncFail.cleanupPending &&
                  std::filesystem::is_regular_file(faultDir / "c.4.0.mcc"),
              "external->inline keeps old .mcc when .mca fsync fails");
      cache.setFaultHookForTest({});
      std::string errAfterDowngrade;
      require(cache.syncAll(&errAfterDowngrade) && errAfterDowngrade.empty(),
              "syncAll succeeds after clearing fsync fault");
      std::error_code rmEc;
      std::filesystem::remove(faultDir / "c.4.0.mcc", rmEc);

      // Case 2c: allowRepairMissingExternal lets validated WAL replay repair missing .mcc
      // while normal writes continue refusing it.
      const auto repairDir = scratch / "repair-missing-ext";
      std::filesystem::create_directories(repairDir);
      require(writeChunkNbt(repairDir, 0, 0, large, 720).external,
              "seed external chunk for repair test");
      std::filesystem::remove(repairDir / "c.0.0.mcc");
      bool normalRefused = false;
      try {
        (void)writeChunkNbt(repairDir, 0, 0, a, 721);
      } catch (const std::runtime_error &) {
        normalRefused = true;
      }
      require(normalRefused,
              "default writeChunkNbt still refuses missing external payload");
      const auto repaired =
          writeChunkNbt(repairDir, 0, 0, a, 722, std::nullopt,
                        /*allowRepairMissingExternal=*/true);
      require(repaired.wrote && !repaired.external &&
                  readChunkNbt(repairDir, 0, 0).nbt == a,
              "allowRepairMissingExternal=true repairs slot with missing .mcc");

      // Case 2d (S4C-P0-6): Overwriting an existing external .mcc across a
      // compression change (Deflate -> Lz4) when .mca header write fails must
      // NOT overwrite live .mcc, leaving the original Deflate .mcc + .mca pair
      // readable.
      {
        std::vector<std::uint8_t> large2 = large;
        large2.back() ^= 0x5Au;
        const auto extDeflate =
            cache.writeChunk(5, 0, large, 725, Compression::Deflate);
        require(extDeflate.wrote && extDeflate.external &&
                    cache.readChunk(5, 0).nbt == large,
                "seed external Deflate chunk (5,0)");

        for (RegionFileCache::FaultOp faultOp :
             {RegionFileCache::FaultOp::HeaderTimestampWrite,
              RegionFileCache::FaultOp::HeaderLocationWrite}) {
          cache.setFaultHookForTest(
              [faultOp](RegionFileCache::FaultOp op, int rx, int rz) {
                return op == faultOp && rx == 0 && rz == 0;
              });
          bool threw = false;
          try {
            (void)cache.writeChunk(5, 0, large2, 726, Compression::Lz4);
          } catch (const std::runtime_error &) {
            threw = true;
          }
          require(threw && !cache.isRegionPoisonedForTest(0, 0),
                  "S4C-P0-6: failed compression change throws without poisoning");
          const auto afterFail = cache.readChunk(5, 0);
          require(afterFail.status == ReadStatus::Found &&
                      afterFail.nbt == large,
                  "S4C-P0-6: failed external compression change preserves readable Deflate chunk");
        }

        cache.setFaultHookForTest({});
        const auto extLz4 =
            cache.writeChunk(5, 0, large2, 727, Compression::Lz4);
        require(extLz4.wrote && extLz4.external &&
                    cache.readChunk(5, 0).nbt == large2,
                "S4C-P0-6: external compression change succeeds cleanly once fault clears");
      }

      // Case 3: Timestamp write fails AND header restore fails -> quarantine handle!
      cache.setFaultHookForTest(
          [](RegionFileCache::FaultOp op, int rx, int rz) {
            return (op == RegionFileCache::FaultOp::HeaderTimestampWrite ||
                    op == RegionFileCache::FaultOp::HeaderRestoreWrite) &&
                   rx == 0 && rz == 0;
          });
      bool poisonThrew = false;
      try {
        (void)cache.writeChunk(0, 0, a, 708);
      } catch (const std::runtime_error &) {
        poisonThrew = true;
      }
      require(poisonThrew && cache.isRegionPoisonedForTest(0, 0),
              "failed location restore after timestamp failure quarantines region handle");

      // Clear faults and verify quarantined handle refuses further writes (preventing sector reuse).
      cache.setFaultHookForTest({});
      bool blockedWrite = false;
      try {
        (void)cache.writeChunk(1, 0, a, 709);
      } catch (const std::runtime_error &) {
        blockedWrite = true;
      }
      require(blockedWrite,
              "quarantined region handle rejects subsequent writes to prevent sector aliasing");
      require(cache.readChunk(0, 0).status == ReadStatus::Corrupt,
              "quarantined region handle reports Corrupt on read");
    }
#endif

    // 9. S4C-P2-2: External .mcc markers with extra inline bytes (length != 1)
    //    warn and still read the external .mcc stream (Java 26.1 RegionFile.java:136-142),
    //    while length == 0 and missing .mcc remain Corrupt.
    {
      const auto extExtraDir = scratch / "external-extra-inline";
      std::filesystem::create_directories(extExtraDir);
      const auto expectedExt = namedIntStringNbt(901, "ext-extra-inline-ok");
      const auto expectedCompressed = deflate(expectedExt);
      writeDisk(extExtraDir / "c.0.0.mcc", expectedCompressed);

      std::vector<std::uint8_t> mca(8192 + 4096 * 2, 0);
      const std::vector<std::uint8_t> dummyInline(16, 0xAB);
      // Slot 0 (chunk 0,0): external flag (0x80) | Deflate (2), length = 17 (16 extra inline bytes).
      installSlot(mca, 0, 2, 1, 17, static_cast<std::uint8_t>(0x80u | 2u),
                  dummyInline);
      // Slot 1 (chunk 1,0): external flag (0x80) | Deflate (2), length = 0 -> still Corrupt.
      installSlot(mca, 1, 3, 1, 0, static_cast<std::uint8_t>(0x80u | 2u), {});
      writeDisk(extExtraDir / "r.0.0.mca", mca);
      writeDisk(extExtraDir / "c.1.0.mcc", expectedCompressed);

      const auto directRead = readChunkNbt(extExtraDir, 0, 0);
      require(directRead.status == ReadStatus::Found &&
                  directRead.nbt == expectedExt && !directRead.detail.empty(),
              "S4C-P2-2: readChunkNbt warns and still reads external .mcc when length > 1");
      const auto directZero = readChunkNbt(extExtraDir, 1, 0);
      require(directZero.status == ReadStatus::Corrupt,
              "S4C-P2-2: readChunkNbt rejects external slot with length == 0");

      RegionFileCache extCache(extExtraDir, /*maxOpenFiles=*/4);
      const auto cachedRead = extCache.readChunk(0, 0);
      require(cachedRead.status == ReadStatus::Found &&
                  cachedRead.nbt == expectedExt && !cachedRead.detail.empty(),
              "S4C-P2-2: RegionFileCache::readChunk warns and still reads external .mcc when length > 1");
      const auto cachedZero = extCache.readChunk(1, 0);
      require(cachedZero.status == ReadStatus::Corrupt,
              "S4C-P2-2: RegionFileCache::readChunk rejects external slot with length == 0");

      // Removing c.0.0.mcc must still report Corrupt even when length > 1.
      std::filesystem::remove(extExtraDir / "c.0.0.mcc");
      require(readChunkNbt(extExtraDir, 0, 0).status == ReadStatus::Corrupt &&
                  extCache.readChunk(0, 0).status == ReadStatus::Corrupt,
              "S4C-P2-2: missing external .mcc with length > 1 stays Corrupt");
    }

    if (argc == 3) {
      const auto cppForJava = scratch / "cpp-for-java";
      std::filesystem::create_directories(cppForJava);
      (void)writeChunkNbt(cppForJava, -1, -1,
                          namedIntStringNbt(-11, "cpp-w2a"), 200);
      (void)writeChunkNbt(cppForJava, -1, 0,
                          namedIntStringNbt(-10, "cpp-neighbor"), 201);
      const auto javaDir = std::filesystem::path(argv[2]);
      const auto javaA = readChunkNbt(javaDir, -1, -1);
      require(javaA.status == ReadStatus::Found,
              "Java 26.1 RegionFile slot is readable by C++");
      const auto parsed = tuff::nbt::parse(javaA.nbt);
      require(parsed.get("probe") && parsed.get("probe")->type() == 3 &&
                  static_cast<int>(parsed.get("probe")->asNumber()) == -11 &&
                  parsed.get("name") && parsed.get("name")->type() == 8 &&
                  parsed.get("name")->asStringView() == "java-w2a",
              "Java 26.1 NBT fields round-trip through C++");
    }
    std::cout << "region tests passed\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << "region test failure: " << error.what() << '\n';
    return 1;
  }
}
