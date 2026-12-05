#include "tuff/world/storage/world_layout.hpp"

#include "tuff/core/nbt.hpp"
#include "tuff/world/chunk/data_fixer.hpp"
#include "tuff/world/level/dimension.hpp"

#include <algorithm>
#include <array>
#include <fstream>
#include <stdexcept>
#include <string>

namespace tuff::storage {
namespace {

constexpr std::int32_t kFileFixerMinModernDataVersion = 4772;
constexpr std::size_t kMaxLevelProbeBytes = 64u << 20;

std::string sanitizeComponent(std::string_view raw) {
  std::string out;
  out.reserve(raw.size());
  for (char c : raw) {
    if (c == '/' || c == '\\' || c == '\0')
      continue;
    out.push_back(c);
  }
  if (out.empty() || out == "." || out == "..")
    throw std::invalid_argument("invalid path component in WorldLayout");
  return out;
}

std::string ensureDatSuffix(std::string_view id) {
  std::string out(id);
  if (out.empty())
    throw std::invalid_argument("SavedData id cannot be empty");
  if (!out.ends_with(".dat"))
    out.append(".dat");
  return out;
}

std::pair<std::string, std::string> splitNamespacedId(std::string_view raw) {
  const std::size_t colon = raw.find(':');
  if (colon == std::string_view::npos) {
    return {"minecraft", std::string(raw)};
  }
  std::string ns =
      colon == 0 ? std::string("minecraft") : std::string(raw.substr(0, colon));
  std::string path(raw.substr(colon + 1));
  return {std::move(ns), std::move(path)};
}

std::optional<std::int32_t> tryReadLevelDataVersion(
    const std::filesystem::path &path) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec) || ec)
    return std::nullopt;
  const auto fsize = std::filesystem::file_size(path, ec);
  if (ec || fsize == 0 || fsize > kMaxLevelProbeBytes)
    return std::nullopt;
  std::ifstream in(path, std::ios::binary);
  if (!in)
    return std::nullopt;
  std::vector<std::uint8_t> bytes(static_cast<std::size_t>(fsize));
  if (!in.read(reinterpret_cast<char *>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()))) {
    return std::nullopt;
  }
  try {
    const bool gzip =
        bytes.size() >= 2 && bytes[0] == 0x1f && bytes[1] == 0x8b;
    const auto payload = gzip ? nbt::decompress(bytes, 31) : bytes;
    const auto root = nbt::parseRoot(payload);
    return DataFixer::extractDataVersion(root.value, FixDomain::LevelDat);
  } catch (const std::exception &) {
    return std::nullopt;
  }
}

bool hasMatchingFilesInDir(const std::filesystem::path &dir,
                           bool allowMca,
                           bool allowDat) {
  std::error_code ec;
  if (!std::filesystem::is_directory(dir, ec) || ec)
    return false;
  for (const auto &entry : std::filesystem::directory_iterator(dir, ec)) {
    if (ec)
      break;
    if (!entry.is_regular_file(ec) || ec)
      continue;
    const std::string ext = entry.path().extension().string();
    if ((allowMca && ext == ".mca") ||
        (allowDat && (ext == ".dat" || ext == ".dat_old"))) {
      return true;
    }
  }
  return false;
}

std::vector<std::filesystem::path>
findLegacyArtifacts(const std::filesystem::path &worldRoot) {
  struct LegacyCheck {
    std::filesystem::path rel;
    bool allowMca;
    bool allowDat;
  };
  const std::array<LegacyCheck, 10> checks = {{
      {std::filesystem::path("playerdata"), false, true},
      {std::filesystem::path("region"), true, true},
      {std::filesystem::path("entities"), true, true},
      {std::filesystem::path("poi"), true, true},
      {std::filesystem::path("DIM-1") / "region", true, true},
      {std::filesystem::path("DIM-1") / "entities", true, true},
      {std::filesystem::path("DIM-1") / "poi", true, true},
      {std::filesystem::path("DIM1") / "region", true, true},
      {std::filesystem::path("DIM1") / "entities", true, true},
      {std::filesystem::path("DIM1") / "poi", true, true},
  }};
  std::vector<std::filesystem::path> found;
  for (const auto &check : checks) {
    const auto full = worldRoot / check.rel;
    if (hasMatchingFilesInDir(full, check.allowMca, check.allowDat)) {
      found.push_back(full);
    }
  }
  return found;
}

} // namespace

std::string_view layoutKindName(LayoutKind kind) noexcept {
  switch (kind) {
  case LayoutKind::Modern26_1:
    return "26.1";
  case LayoutKind::LegacyPre4772:
    return "legacy-pre-4772";
  case LayoutKind::Mixed:
    return "mixed";
  case LayoutKind::Empty:
    return "empty";
  }
  return "unknown";
}

WorldLayout::WorldLayout(std::filesystem::path worldRoot, LayoutKind kind)
    : worldRoot_(std::move(worldRoot)), kind_(kind) {}

WorldLayout WorldLayout::detect(const std::filesystem::path &worldRoot) {
  WorldLayout layout;
  layout.worldRoot_ = worldRoot;

  std::error_code ec;
  const bool hasMain =
      std::filesystem::is_regular_file(layout.levelDat(), ec) && !ec;
  ec.clear();
  const bool hasOld =
      std::filesystem::is_regular_file(layout.levelDatOld(), ec) && !ec;
  if (!hasMain && !hasOld) {
    layout.kind_ = LayoutKind::Empty;
    return layout;
  }

  std::optional<std::int32_t> dv;
  if (hasMain)
    dv = tryReadLevelDataVersion(layout.levelDat());
  if (!dv.has_value() && hasOld) {
    dv = tryReadLevelDataVersion(layout.levelDatOld());
    if (dv.has_value())
      layout.usedLevelDatOld_ = true;
  }
  layout.detectedDataVersion_ = dv;
  layout.legacyArtifacts_ = findLegacyArtifacts(worldRoot);

  if (dv.has_value()) {
    if (*dv < kFileFixerMinModernDataVersion) {
      layout.kind_ = LayoutKind::LegacyPre4772;
    } else if (!layout.legacyArtifacts_.empty()) {
      layout.kind_ = LayoutKind::Mixed;
    } else {
      layout.kind_ = LayoutKind::Modern26_1;
    }
  } else {
    // Corrupt or unversioned level.dat: classify based on legacy artifacts.
    layout.kind_ = layout.legacyArtifacts_.empty() ? LayoutKind::Modern26_1
                                                  : LayoutKind::LegacyPre4772;
  }
  return layout;
}

std::filesystem::path WorldLayout::levelDat() const {
  return worldRoot_ / "level.dat";
}

std::filesystem::path WorldLayout::levelDatOld() const {
  return worldRoot_ / "level.dat_old";
}

std::filesystem::path WorldLayout::sessionLock() const {
  return worldRoot_ / "session.lock";
}

std::filesystem::path WorldLayout::playerDataDir() const {
  return worldRoot_ / "players" / "data";
}

std::filesystem::path
WorldLayout::playerData(std::string_view dashedUuid) const {
  return playerDataDir() / (sanitizeComponent(dashedUuid) + ".dat");
}

std::filesystem::path
WorldLayout::playerDataOld(std::string_view dashedUuid) const {
  return playerDataDir() / (sanitizeComponent(dashedUuid) + ".dat_old");
}

std::filesystem::path WorldLayout::playerStatsDir() const {
  return worldRoot_ / "players" / "stats";
}

std::filesystem::path
WorldLayout::playerStats(std::string_view dashedUuid) const {
  return playerStatsDir() / (sanitizeComponent(dashedUuid) + ".json");
}

std::filesystem::path WorldLayout::playerAdvancementsDir() const {
  return worldRoot_ / "players" / "advancements";
}

std::filesystem::path
WorldLayout::playerAdvancements(std::string_view dashedUuid) const {
  return playerAdvancementsDir() / (sanitizeComponent(dashedUuid) + ".json");
}

std::filesystem::path WorldLayout::globalSavedData(std::string_view ns,
                                                   std::string_view id) const {
  const std::string cleanNs =
      ns.empty() ? std::string("minecraft") : sanitizeComponent(ns);
  std::filesystem::path out = worldRoot_ / "data" / cleanNs;
  std::string rel = ensureDatSuffix(id);
  std::size_t start = 0;
  while (start < rel.size()) {
    const std::size_t slash = rel.find('/', start);
    const std::size_t end = slash == std::string::npos ? rel.size() : slash;
    out /= sanitizeComponent(std::string_view(rel).substr(start, end - start));
    if (slash == std::string::npos)
      break;
    start = slash + 1;
  }
  return out;
}

std::filesystem::path WorldLayout::dimensionRoot(std::string_view dimId) const {
  return dimensionStorageDirectory(worldRoot_, dimId);
}

std::filesystem::path WorldLayout::regionDir(std::string_view dimId) const {
  return dimensionRoot(dimId) / "region";
}

std::filesystem::path WorldLayout::entitiesDir(std::string_view dimId) const {
  return dimensionRoot(dimId) / "entities";
}

std::filesystem::path WorldLayout::poiDir(std::string_view dimId) const {
  return dimensionRoot(dimId) / "poi";
}

std::filesystem::path
WorldLayout::dimensionSavedData(std::string_view dimId,
                                  std::string_view id) const {
  auto [ns, path] = splitNamespacedId(id);
  return dimensionSavedData(dimId, ns, path);
}

std::filesystem::path
WorldLayout::dimensionSavedData(std::string_view dimId, std::string_view ns,
                                  std::string_view id) const {
  const std::string cleanNs =
      ns.empty() ? std::string("minecraft") : sanitizeComponent(ns);
  std::filesystem::path out = dimensionRoot(dimId) / "data" / cleanNs;
  std::string rel = ensureDatSuffix(id);
  std::size_t start = 0;
  while (start < rel.size()) {
    const std::size_t slash = rel.find('/', start);
    const std::size_t end = slash == std::string::npos ? rel.size() : slash;
    out /= sanitizeComponent(std::string_view(rel).substr(start, end - start));
    if (slash == std::string::npos)
      break;
    start = slash + 1;
  }
  return out;
}

std::filesystem::path WorldLayout::datapacksDir() const {
  return worldRoot_ / "datapacks";
}

std::filesystem::path WorldLayout::generatedDir() const {
  return worldRoot_ / "generated";
}

} // namespace tuff::storage
