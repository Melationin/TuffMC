#include "tuff/server/eula.hpp"

#include "tuff/server/config/toml_lite.hpp"

#include <cctype>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <sstream>

namespace tuff::server {
namespace {

std::string toLowerAscii(std::string_view sv) {
  std::string out(sv);
  for (char &c : out) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  return out;
}

std::string trimAscii(std::string_view sv) {
  std::size_t start = 0;
  while (start < sv.size() &&
         std::isspace(static_cast<unsigned char>(sv[start]))) {
    ++start;
  }
  std::size_t end = sv.size();
  while (end > start &&
         std::isspace(static_cast<unsigned char>(sv[end - 1]))) {
    --end;
  }
  return std::string(sv.substr(start, end - start));
}

std::pair<std::string, std::string> currentUtcTimestamps() {
  const auto now =
      std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
  std::tm tmUtc{};
#ifdef _WIN32
  gmtime_s(&tmUtc, &now);
#else
  gmtime_r(&now, &tmUtc);
#endif
  std::ostringstream javaTs;
  javaTs << std::put_time(&tmUtc, "%a %b %d %H:%M:%S UTC %Y");
  std::ostringstream isoTs;
  isoTs << std::put_time(&tmUtc, "%Y-%m-%dT%H:%M:%SZ");
  return {javaTs.str(), isoTs.str()};
}

bool writeTextAtomic(const std::filesystem::path &path, std::string_view content,
                     std::string *outError) {
  std::error_code ec;
  const auto parent = path.parent_path();
  if (!parent.empty()) {
    std::filesystem::create_directories(parent, ec);
    if (ec) {
      if (outError) {
        *outError = "cannot create directory for '" + path.string() +
                    "': " + ec.message();
      }
      return false;
    }
  }
  const auto tmp =
      path.parent_path() / (path.filename().string() + ".tmp");
  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    if (!out) {
      if (outError)
        *outError = "cannot write '" + path.string() + "'";
      return false;
    }
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    out.flush();
    if (!out) {
      if (outError)
        *outError = "failed flushing '" + path.string() + "'";
      return false;
    }
  }
  std::filesystem::rename(tmp, path, ec);
  if (ec) {
    std::filesystem::remove(tmp, ec);
    if (outError) {
      *outError = "cannot replace '" + path.string() + "': " + ec.message();
    }
    return false;
  }
  return true;
}

std::optional<bool> readEnvTuffEula(const EulaCheckOptions &options) {
  if (options.envTuffEula.has_value())
    return *options.envTuffEula;
  const char *raw = std::getenv("TUFF_EULA");
  if (raw == nullptr)
    return std::nullopt;
  const std::string lower = toLowerAscii(trimAscii(raw));
  if (lower == "true")
    return true;
  if (lower == "false")
    return false;
  return std::nullopt;
}

} // namespace

bool readEulaAgreed(const std::filesystem::path &eulaPath) {
  std::ifstream in(eulaPath, std::ios::binary);
  if (!in)
    return false;
  std::ostringstream buf;
  buf << in.rdbuf();
  const auto props = tuff::net::parseJavaProperties(buf.str());
  const auto it = props.find("eula");
  if (it == props.end())
    return false;
  return toLowerAscii(trimAscii(it->second)) == "true";
}

bool writeEulaFile(const std::filesystem::path &eulaPath, bool agreed,
                   std::string_view acceptanceMethod, std::string *outError) {
  const auto [javaTs, isoTs] = currentUtcTimestamps();
  std::ostringstream out;
  out << "#By changing the setting below to TRUE you are indicating your "
         "agreement to our EULA (https://aka.ms/MinecraftEULA).\n";
  out << "#" << javaTs << "\n";
  if (agreed && !acceptanceMethod.empty()) {
    out << "#Accepted via " << acceptanceMethod << " at " << isoTs << "\n";
  }
  out << "eula=" << (agreed ? "true" : "false") << "\n";
  return writeTextAtomic(eulaPath, out.str(), outError);
}

std::vector<std::string> eulaPromptLines() {
  return {
      "[Server thread/INFO]: 你需要同意 EULA 才能运行服务端。请编辑 eula.txt 将 eula=false 改为 eula=true（https://aka.ms/MinecraftEULA）。",
      "[Server thread/INFO]: You need to agree to the EULA in order to run the server. Go to eula.txt for more info.",
  };
}

std::string eulaPromptText() {
  const auto lines = eulaPromptLines();
  return lines[0] + "\n" + lines[1] + "\n";
}

EulaOutcome runEulaAndInitFlow(const EulaCheckOptions &options) {
  EulaOutcome out;
  const std::filesystem::path dir =
      options.serverDir.empty() ? std::filesystem::path(".") : options.serverDir;
  out.eulaPath = dir / "eula.txt";
  out.propertiesPath = dir / "server.properties";
  out.tomlPath =
      options.configPath.has_value() ? *options.configPath : (dir / "tuff.toml");

  auto fail = [&](std::string msg) -> EulaOutcome {
    out.status = EulaOutcome::Status::Error;
    out.exitCode = 1;
    out.error = std::move(msg);
    return out;
  };

  auto ensureSupportingFiles = [&](bool completeExistingProperties) -> bool {
    std::error_code ec;
    const bool propsExists =
        std::filesystem::exists(out.propertiesPath, ec) && !ec;
    if (!propsExists) {
      try {
        tuff::net::ServerProperties defaults;
        defaults.save(out.propertiesPath, options.propertiesWriteMode);
        out.generatedPropertiesFile = true;
      } catch (const std::exception &ex) {
        out.error = ex.what();
        return false;
      }
    } else if (completeExistingProperties) {
      try {
        tuff::net::ServerProperties existing =
            tuff::net::ServerProperties::load(out.propertiesPath);
        existing.save(out.propertiesPath, options.propertiesWriteMode);
      } catch (const std::exception &ex) {
        out.error = ex.what();
        return false;
      }
    }

    const bool tomlExists = std::filesystem::exists(out.tomlPath, ec) && !ec;
    if (!tomlExists) {
      const auto tomlRes = tuff::server::config::loadOrCreateTuffToml(out.tomlPath);
      if (!tomlRes.ok) {
        out.error = tomlRes.error;
        return false;
      }
      out.generatedTomlFile = true;
    }
    return true;
  };

  const std::optional<bool> envEula = readEnvTuffEula(options);
  std::string acceptMethod;
  if (options.acceptEulaCli) {
    acceptMethod = "--accept-eula";
  } else if (envEula.has_value() && *envEula) {
    acceptMethod = "TUFF_EULA=TRUE";
  }

  std::error_code ec;
  const bool eulaExists = std::filesystem::exists(out.eulaPath, ec) && !ec;

  if (options.initSettings) {
    if (!ensureSupportingFiles(/*completeExistingProperties=*/true))
      return fail(out.error);

    if (!acceptMethod.empty()) {
      std::string err;
      if (!writeEulaFile(out.eulaPath, true, acceptMethod, &err))
        return fail(err);
      out.generatedEulaFile = !eulaExists;
      out.eulaAgreed = true;
    } else if (!eulaExists) {
      std::string err;
      if (!writeEulaFile(out.eulaPath, false, {}, &err))
        return fail(err);
      out.generatedEulaFile = true;
      out.eulaAgreed = false;
    } else {
      out.eulaAgreed = readEulaAgreed(out.eulaPath);
    }

    out.status = EulaOutcome::Status::InitializedExitZero;
    out.exitCode = 0;
    return out;
  }

  if (!acceptMethod.empty()) {
    std::string err;
    if (!writeEulaFile(out.eulaPath, true, acceptMethod, &err))
      return fail(err);
    out.generatedEulaFile = !eulaExists;
    out.eulaAgreed = true;
    out.status = EulaOutcome::Status::Accepted;
    out.exitCode = 0;
    return out;
  }

  if (!eulaExists) {
    std::string err;
    if (!writeEulaFile(out.eulaPath, false, {}, &err))
      return fail(err);
    out.generatedEulaFile = true;
    if (!ensureSupportingFiles(/*completeExistingProperties=*/false))
      return fail(out.error);
    out.eulaAgreed = false;
    out.status = EulaOutcome::Status::NotAgreedExitOne;
    out.exitCode = 1;
    out.promptLines = eulaPromptLines();
    return out;
  }

  if (readEulaAgreed(out.eulaPath)) {
    out.eulaAgreed = true;
    out.status = EulaOutcome::Status::Accepted;
    out.exitCode = 0;
    return out;
  }

  out.eulaAgreed = false;
  out.status = EulaOutcome::Status::NotAgreedExitOne;
  out.exitCode = 1;
  out.promptLines = eulaPromptLines();
  return out;
}

} // namespace tuff::server
