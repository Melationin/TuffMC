#include "tuff/world/level/saved_data.hpp"
#include "tuff/world/chunk/data_fixer.hpp"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <limits>
#include <random>
#include <span>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace tuff {
namespace {

// `SavedDataStorage` 读取的是完整 gzip 流；上限与 storage.cpp 对存档文件的既有上限一致。
constexpr std::size_t kMaxSavedDataBytes = 512ull * 1024ull * 1024ull;

std::vector<std::uint8_t> readWholeFile(const std::filesystem::path &path) {
  std::ifstream in(path, std::ios::binary | std::ios::ate);
  if (!in)
    throw nbt::Error("cannot open " + path.string());
  const auto size = in.tellg();
  if (size < 0 || static_cast<std::uint64_t>(size) > kMaxSavedDataBytes)
    throw nbt::Error("file too large: " + path.string());
  std::vector<std::uint8_t> out(static_cast<std::size_t>(size));
  in.seekg(0);
  if (!out.empty() &&
      !in.read(reinterpret_cast<char *>(out.data()),
               static_cast<std::streamsize>(out.size())))
    throw nbt::Error("cannot read " + path.string());
  return out;
}

// 每个进程一份随机前缀：random_device 只在首次调用时构造（它是慢速系统调用），
// 之后由下面的原子序号区分同进程内的每次写入。
std::uint64_t processRandomPrefix() {
  static const std::uint64_t prefix = [] {
    try {
      std::random_device device;
      return (static_cast<std::uint64_t>(device()) << 32) ^
             static_cast<std::uint64_t>(device());
    } catch (const std::exception &) {
      // 稀有平台没有 random_device 时退化为时间戳；独占创建仍然保证安全。
      return static_cast<std::uint64_t>(
          std::chrono::steady_clock::now().time_since_epoch().count());
    }
  }();
  return prefix;
}

// 临时文件名由 <目标名>.tmp.<单调序号>.<混合后缀> 组成：
// - 与目标同目录，保证 rename 不会跨文件系统（跨设备时 rename 会失败而非非原子拷贝）；
// - 每次调用都不同，配合独占创建（"wbx" => O_CREAT|O_EXCL）既不会截断既有文件，
//   也不会经由预先放置的符号链接写到别处；
// - 混合后缀让并发的第二个进程也难以命中同一候选名。
std::string temporarySuffix() {
  static std::atomic<std::uint64_t> serial{0};
  const std::uint64_t value = serial.fetch_add(1);
  // 64 位黄金分割常数混合：同进程内序号唯一，跨进程再叠加上随机前缀。
  const std::uint64_t mixed =
      (value * 0x9e3779b97f4a7c15ull) ^ processRandomPrefix();
  return std::to_string(value) + "." + std::to_string(mixed);
}

// RAII：只要尚未 release，就删除该临时文件。
class TemporaryFile {
public:
  explicit TemporaryFile(std::filesystem::path path) : path_(std::move(path)) {}
  ~TemporaryFile() {
    if (!active_)
      return;
    std::error_code ignored;
    std::filesystem::remove(path_, ignored);
  }
  TemporaryFile(const TemporaryFile &) = delete;
  TemporaryFile &operator=(const TemporaryFile &) = delete;
  TemporaryFile(TemporaryFile &&other) noexcept
      : path_(std::move(other.path_)), active_(other.active_) {
    other.active_ = false;
  }
  TemporaryFile &operator=(TemporaryFile &&) = delete;

  const std::filesystem::path &path() const noexcept { return path_; }
  void release() noexcept { active_ = false; }

private:
  std::filesystem::path path_;
  bool active_ = true;
};

// 在 target 的同目录独占创建一个临时文件并写入 bytes。
// 目标目录缺失时先创建（与迁移前 replaceWithGzip 的行为一致）。
TemporaryFile createExclusiveTemporary(const std::filesystem::path &target,
                                       std::span<const std::uint8_t> bytes) {
  const auto parent = target.parent_path();
  if (!parent.empty()) {
    std::error_code ec;
    std::filesystem::create_directories(parent, ec);
    if (ec)
      throw nbt::Error("cannot create directory " + parent.string() + ": " +
                       ec.message());
  }
  const std::string base = target.filename().string();
  for (int attempt = 0; attempt < 100; ++attempt) {
    const auto candidate =
        parent / (base + ".tmp." + temporarySuffix());
    std::FILE *out = std::fopen(candidate.string().c_str(), "wbx");
    if (!out) {
      if (errno == EEXIST)
        continue;
      throw nbt::Error("cannot create temporary for " + target.string());
    }
    const std::size_t written =
        bytes.empty() ? 0 : std::fwrite(bytes.data(), 1, bytes.size(), out);
    const bool flushed = std::fflush(out) == 0;
    const bool closed = std::fclose(out) == 0;
    if (written != bytes.size() || !flushed || !closed) {
      std::error_code ignored;
      std::filesystem::remove(candidate, ignored);
      throw nbt::Error("cannot write temporary for " + target.string());
    }
    return TemporaryFile(candidate);
  }
  throw nbt::Error("cannot allocate exclusive temporary for " +
                   target.string());
}

void renameOver(const std::filesystem::path &from,
                const std::filesystem::path &to) {
  std::error_code ec;
  std::filesystem::rename(from, to, ec);
  if (ec)
    throw nbt::Error("cannot replace " + to.string() + ": " + ec.message());
}

// Mirrors Java 26.1 CompoundTag.getIntOr("DataVersion", default) /
// NumericTag.intValue(): accepts Byte/Short/Int/Long/Float/Double (floor for
// floating-point values).
bool tryReadNumericDataVersion(const nbt::Tag &tag,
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

} // namespace

bool SavedData::loadFile(const std::filesystem::path &path) {
  std::error_code ec;
  const bool present = std::filesystem::exists(path, ec);
  if (ec)
    throw nbt::Error("cannot stat " + path.string() + ": " + ec.message());
  if (!present)
    return false; // 保持构造后的默认状态，不抛异常。
  auto parsed = saved_data::readGzipNbt(path);
  if (!parsed)
    return false;
  if (!parsed->value.isCompound())
    throw nbt::Error("SavedData root is not a compound: " + path.string());
  // Java 26.1 SavedDataStorage.readTagFromDisk:
  // `int version = NbtUtils.getDataVersion(tag, 1343);` ->
  // `CompoundTag.getIntOr("DataVersion", 1343)` accepts any NumericTag
  // (Byte/Short/Int/Long/Float/Double) and defaults missing/non-numeric to 1343.
  const std::int32_t expected = expectedDataVersion();
  std::int64_t version = kDefaultMissingDataVersion;
  if (const nbt::Tag *dvTag = parsed->value.get("DataVersion")) {
    if (tryReadNumericDataVersion(*dvTag, version)) {
      if (!dvTag->isInt() && version >= 0 && version <= expected) {
        parsed->value.put("DataVersion",
                          nbt::Tag::makeInt(static_cast<std::int32_t>(version)));
      }
    } else if (!dvTag->isNumeric()) {
      version = kDefaultMissingDataVersion;
      parsed->value.put("DataVersion",
                        nbt::Tag::makeInt(kDefaultMissingDataVersion));
    } else {
      throw nbt::Error("missing or invalid DataVersion");
    }
  } else {
    parsed->value.put("DataVersion",
                      nbt::Tag::makeInt(kDefaultMissingDataVersion));
  }
  if (version < 0 || version > expected)
    throw nbt::Error("unsupported SavedData DataVersion " +
                     std::to_string(version) + " (expected <= 26.1: " +
                     std::to_string(expected) + ")");
  if (version < expected) {
    const std::string dataId = path.stem().string();
    const bool upgraded =
        (expected == kCurrentDataVersion)
            ? DataFixer::upgradeSavedDataNbt(parsed->value, dataId)
            : DataFixer::defaultFixer().upgrade(FixDomain::SavedData,
                                                parsed->value, expected);
    if (!upgraded)
      throw nbt::Error("unsupported SavedData DataVersion " +
                       std::to_string(version) + " (expected 26.1: " +
                       std::to_string(expected) + ")");
  }
  loadFromDocument(*parsed);
  // loadFromDocument 一般不修改 document_；这里统一把磁盘原始根文档作为回写模板，
  // 以保证未知顶层字段（及其键序）在保存时原样保留。
  document_ = *parsed;
  dirty_ = false;
  return true;
}

bool SavedData::loadFileOrDefault(const std::filesystem::path &path,
                                  std::string *outError) {
  try {
    return loadFile(path);
  } catch (const std::exception &ex) {
    if (outError)
      *outError = ex.what();
    std::cerr << "Error loading saved data " << path << ": " << ex.what()
              << '\n';
    dirty_ = false;
    return false;
  }
}

bool SavedData::saveIfDirty(const std::filesystem::path &path) {
  if (!dirty_)
    return false;
  saveToDocument(document_);
  // 写盘失败（I/O 或编码错误）时抛出并保留 dirty_，调用方可在下次 tick 重试。
  saved_data::writeGzipNbtAtomic(path, document_);
  dirty_ = false;
  return true;
}

namespace saved_data {

std::optional<nbt::RootTag> readGzipNbt(const std::filesystem::path &path) {
  std::error_code ec;
  const bool present = std::filesystem::exists(path, ec);
  if (ec)
    throw nbt::Error("cannot stat " + path.string() + ": " + ec.message());
  if (!present)
    return std::nullopt;
  const auto bytes = readWholeFile(path);
  const bool gzip = bytes.size() >= 2 && bytes[0] == 0x1f && bytes[1] == 0x8b;
  // SavedDataStorage 接受 gzip 封装与未压缩 NBT 两种形式；新写入一律 gzip。
  const auto raw = gzip ? nbt::decompress(bytes, 31) : bytes;
  return nbt::parseRoot(raw);
}

void writeGzipNbtAtomic(const std::filesystem::path &path,
                        const nbt::RootTag &root,
                        bool keepOldBackup) {
  const auto encoded = nbt::compress(nbt::writeRoot(root), 31);
  TemporaryFile temp = createExclusiveTemporary(path, encoded);
  if (keepOldBackup) {
    std::error_code ec;
    if (std::filesystem::exists(path, ec) && !ec) {
      // 备份同样是“临时文件 + rename”，因此 level.dat_old 永远是一份完整可读的旧档，
      // 不会出现写了一半的备份。
      std::filesystem::path backup = path;
      backup += "_old";
      const auto previous = readWholeFile(path);
      TemporaryFile backupTemp = createExclusiveTemporary(backup, previous);
      renameOver(backupTemp.path(), backup);
      backupTemp.release();
    }
  }
  renameOver(temp.path(), path);
  temp.release();
}

} // namespace saved_data
} // namespace tuff
