#include "tuff/core/asset_locator.hpp"

#include "picojson.h"

#include <array>
#include <cstdlib>
#include <fstream>
#include <sstream>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#include <vector>
#else
#include <unistd.h>
#endif

namespace tuff {
namespace {

constexpr std::int32_t kExpectedDataVersion = 4786;
constexpr std::string_view kExpectedVersion = "26.1";
constexpr std::string_view kManifestFileName = ".tuff-assets-manifest.json";

constexpr std::array<std::string_view, 8> kKnownCategories = {
    "protocol775", "worldgen26_1", "loot26_1", "block26_1",
    "light26_1",   "recipe26_1",   "textures", "lang",
};

std::string readFileText(const std::filesystem::path &path) {
  std::ifstream in(path, std::ios::binary);
  if (!in)
    return {};
  std::ostringstream oss;
  oss << in.rdbuf();
  return oss.str();
}

std::optional<std::filesystem::path> readProcessEnvAssetsDir() {
#ifdef _WIN32
  char *buf = nullptr;
  std::size_t len = 0;
  if (_dupenv_s(&buf, &len, "TUFF_ASSETS_DIR") == 0 && buf != nullptr) {
    std::string val(buf);
    std::free(buf);
    if (!val.empty())
      return std::filesystem::path(val);
  }
  return std::nullopt;
#else
  if (const char *val = std::getenv("TUFF_ASSETS_DIR");
      val != nullptr && val[0] != '\0') {
    return std::filesystem::path(val);
  }
  return std::nullopt;
#endif
}

std::string formatAttemptLine(const AssetSearchAttempt &attempt,
                              std::size_t index) {
  std::ostringstream oss;
  oss << "  [" << index << "] " << assetSourceName(attempt.source);
  if (!attempt.configured) {
    oss << " (not set)";
  } else {
    oss << " -> '" << attempt.candidatePath.generic_string() << "' ("
        << attempt.reason << ")";
  }
  return oss.str();
}

} // namespace

std::string_view assetSourceName(AssetSource source) noexcept {
  switch (source) {
  case AssetSource::Cli:
    return "cli --assets";
  case AssetSource::Env:
    return "env TUFF_ASSETS_DIR";
  case AssetSource::Toml:
    return "tuff.toml [paths].assets";
  case AssetSource::ExeDir:
    return "exe-dir";
  case AssetSource::InstallShare:
    return "install-share";
  case AssetSource::Cwd:
    return "cwd";
  case AssetSource::CompiledIn:
    return "compiled-in";
  }
  return "unknown";
}

std::filesystem::path AssetLocator::currentExecutableDir() {
  std::error_code ec;
#ifdef _WIN32
  std::wstring buf(32768, L'\0');
  const DWORD n = GetModuleFileNameW(nullptr, buf.data(),
                                     static_cast<DWORD>(buf.size()));
  if (n > 0 && n < buf.size()) {
    buf.resize(n);
    return std::filesystem::path(buf).parent_path();
  }
#elif defined(__APPLE__)
  uint32_t size = 0;
  _NSGetExecutablePath(nullptr, &size);
  if (size > 0) {
    std::vector<char> buf(size);
    if (_NSGetExecutablePath(buf.data(), &size) == 0) {
      auto p = std::filesystem::weakly_canonical(buf.data(), ec);
      if (!ec && !p.empty())
        return p.parent_path();
      return std::filesystem::path(buf.data()).parent_path();
    }
  }
#else
  std::array<char, 4096> buf{};
  const ssize_t n = ::readlink("/proc/self/exe", buf.data(), buf.size() - 1);
  if (n > 0) {
    buf[static_cast<std::size_t>(n)] = '\0';
    auto p = std::filesystem::weakly_canonical(buf.data(), ec);
    if (!ec && !p.empty())
      return p.parent_path();
    return std::filesystem::path(buf.data()).parent_path();
  }
#endif
  return {};
}

std::filesystem::path AssetLocator::compiledInDefaultPath() {
#if defined(TUFF_ASSETS_DIR_DEFAULT)
  return std::filesystem::path(TUFF_ASSETS_DIR_DEFAULT);
#elif defined(TUFF_ASSET_DIR)
  return std::filesystem::path(TUFF_ASSET_DIR);
#else
  return {};
#endif
}

std::string AssetLocatorResult::formatSummary() const {
  if (!ok)
    return formatError();
  std::ostringstream oss;
  oss << "Assets: " << rootPath.generic_string()
      << " (source=" << assetSourceName(source) << ", " << version << "/"
      << dataVersion << ", " << presentCategories.size() << " categories OK)";
  return oss.str();
}

std::string AssetLocatorResult::formatError() const {
  if (!errorMessage.empty())
    return errorMessage;
  std::ostringstream oss;
  oss << "Failed to locate valid TuffMC 26.1 assets directory. Searched paths:";
  for (std::size_t i = 0; i < attempts.size(); ++i) {
    oss << "\n" << formatAttemptLine(attempts[i], i + 1);
  }
  return oss.str();
}

AssetLocatorResult
AssetLocator::validateRoot(const std::filesystem::path &root,
                           AssetSource source,
                           const std::vector<std::string> &requiredCategories) {
  AssetLocatorResult res;
  res.source = source;
  res.rootPath = root;

  if (root.empty()) {
    res.errorMessage = "empty assets path";
    return res;
  }

  std::error_code ec;
  if (!std::filesystem::exists(root, ec) || ec) {
    res.errorMessage = "directory does not exist";
    return res;
  }
  if (!std::filesystem::is_directory(root, ec) || ec) {
    res.errorMessage = "path is not a directory";
    return res;
  }

  std::vector<std::string> effectiveRequired = requiredCategories;
  const std::filesystem::path manifestPath = root / kManifestFileName;
  if (std::filesystem::is_regular_file(manifestPath, ec) && !ec) {
    res.hasManifest = true;
    const std::string text = readFileText(manifestPath);
    picojson::value json;
    std::string parseErr;
    picojson::parse(json, text.begin(), text.end(), &parseErr);
    if (!parseErr.empty() || !json.is<picojson::object>()) {
      res.errorMessage = "invalid " + std::string(kManifestFileName) + ": " +
                         (parseErr.empty() ? "expected JSON object" : parseErr);
      return res;
    }
    const auto &obj = json.get<picojson::object>();
    if (auto it = obj.find("version"); it != obj.end()) {
      if (!it->second.is<std::string>()) {
        res.errorMessage = "manifest 'version' must be a string";
        return res;
      }
      res.version = it->second.get<std::string>();
      if (res.version != kExpectedVersion) {
        res.errorMessage = "manifest version mismatch (expected " +
                           std::string(kExpectedVersion) + ", got '" +
                           res.version + "')";
        return res;
      }
    }
    if (auto it = obj.find("data_version"); it != obj.end()) {
      if (!it->second.is<double>()) {
        res.errorMessage = "manifest 'data_version' must be a number";
        return res;
      }
      res.dataVersion = static_cast<std::int32_t>(it->second.get<double>());
      if (res.dataVersion != kExpectedDataVersion) {
        res.errorMessage = "manifest data_version mismatch (expected " +
                           std::to_string(kExpectedDataVersion) + ", got " +
                           std::to_string(res.dataVersion) + ")";
        return res;
      }
    }
    if (auto it = obj.find("required"); it != obj.end()) {
      if (!it->second.is<picojson::array>()) {
        res.errorMessage = "manifest 'required' must be an array";
        return res;
      }
      effectiveRequired.clear();
      for (const auto &entry : it->second.get<picojson::array>()) {
        if (entry.is<std::string>() && !entry.get<std::string>().empty())
          effectiveRequired.push_back(entry.get<std::string>());
      }
    }
  }

  for (const std::string &req : effectiveRequired) {
    const auto target = root / req;
    ec.clear();
    if (!std::filesystem::exists(target, ec) || ec) {
      res.missingCategories.push_back(req);
    }
  }

  for (std::string_view cat : kKnownCategories) {
    const auto dir = root / cat;
    ec.clear();
    if (std::filesystem::exists(dir, ec) && !ec) {
      res.presentCategories.emplace_back(cat);
    }
  }

  if (!res.missingCategories.empty()) {
    std::ostringstream oss;
    oss << "missing required asset";
    if (res.missingCategories.size() > 1)
      oss << "s";
    oss << ": ";
    for (std::size_t i = 0; i < res.missingCategories.size(); ++i) {
      if (i > 0)
        oss << ", ";
      oss << "'" << res.missingCategories[i] << "'";
    }
    res.errorMessage = oss.str();
    return res;
  }

  res.ok = true;
  return res;
}

AssetLocatorResult AssetLocator::locate(const AssetLocateOptions &options) {
  struct Candidate {
    AssetSource source;
    std::optional<std::filesystem::path> path;
  };

  const std::filesystem::path exeDir = options.executableDir.has_value()
                                           ? *options.executableDir
                                           : currentExecutableDir();
  std::error_code ec;
  const std::filesystem::path cwdDir =
      options.cwd.has_value() ? *options.cwd
                              : std::filesystem::current_path(ec);

  std::optional<std::filesystem::path> envPath = options.envAssetsDir;
  if (!envPath.has_value() && !options.disableProcessEnv)
    envPath = readProcessEnvAssetsDir();

  std::optional<std::filesystem::path> compiledPath = options.compiledInDefault;
  if (!compiledPath.has_value() && !options.disableCompiledInDefault) {
    const auto def = compiledInDefaultPath();
    if (!def.empty())
      compiledPath = def;
  }

  const std::array<Candidate, 7> chain = {{
      {AssetSource::Cli,
       (options.cliAssetsDir && !options.cliAssetsDir->empty())
           ? options.cliAssetsDir
           : std::nullopt},
      {AssetSource::Env,
       (envPath && !envPath->empty()) ? envPath : std::nullopt},
      {AssetSource::Toml,
       (options.tomlAssetsDir && !options.tomlAssetsDir->empty())
           ? options.tomlAssetsDir
           : std::nullopt},
      {AssetSource::ExeDir,
       !exeDir.empty() ? std::optional<std::filesystem::path>(exeDir / "assets")
                       : std::nullopt},
      {AssetSource::InstallShare,
       !exeDir.empty() ? std::optional<std::filesystem::path>(
                             exeDir / ".." / "share" / "tuffmc" / "assets")
                       : std::nullopt},
      {AssetSource::Cwd,
       !cwdDir.empty() ? std::optional<std::filesystem::path>(cwdDir / "assets")
                       : std::nullopt},
      {AssetSource::CompiledIn,
       (compiledPath && !compiledPath->empty()) ? compiledPath : std::nullopt},
  }};

  std::vector<AssetSearchAttempt> attempts;
  attempts.reserve(chain.size());

  for (const auto &cand : chain) {
    AssetSearchAttempt attempt;
    attempt.source = cand.source;
    if (!cand.path.has_value()) {
      attempt.configured = false;
      attempt.valid = false;
      attempt.reason = "not set";
      attempts.push_back(std::move(attempt));
      continue;
    }

    attempt.configured = true;
    attempt.candidatePath = cand.path->lexically_normal();

    AssetLocatorResult validated = validateRoot(
        attempt.candidatePath, cand.source, options.requiredCategories);
    if (validated.ok) {
      attempt.valid = true;
      attempt.reason = "OK";
      attempts.push_back(std::move(attempt));
      validated.attempts = std::move(attempts);
      return validated;
    }

    attempt.valid = false;
    attempt.reason = validated.errorMessage;
    attempts.push_back(std::move(attempt));
  }

  AssetLocatorResult failed;
  failed.ok = false;
  failed.attempts = std::move(attempts);
  failed.errorMessage = failed.formatError();
  return failed;
}

} // namespace tuff
