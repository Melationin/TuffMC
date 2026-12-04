#include "tuff/network/server_properties.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <vector>

namespace tuff::net {
namespace {

bool isPropWhitespace(char c) noexcept {
  return c == ' ' || c == '\t' || c == '\f';
}

std::string toLowerAscii(std::string_view sv) {
  std::string out(sv);
  for (char &c : out)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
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

int hexVal(char c) noexcept {
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'a' && c <= 'f')
    return 10 + (c - 'a');
  if (c >= 'A' && c <= 'F')
    return 10 + (c - 'A');
  return -1;
}

void appendUtf8Codepoint(std::string &out, std::uint32_t cp) {
  if (cp <= 0x7Fu) {
    out.push_back(static_cast<char>(cp));
  } else if (cp <= 0x7FFu) {
    out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
    out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
  } else if (cp <= 0xFFFFu) {
    out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
    out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
    out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
  } else if (cp <= 0x10FFFFu) {
    out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
    out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
    out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
    out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
  }
}

std::string unescapeJavaProperty(std::string_view sv) {
  std::string out;
  out.reserve(sv.size());
  for (std::size_t i = 0; i < sv.size(); ++i) {
    const char c = sv[i];
    if (c != '\\' || i + 1 >= sv.size()) {
      out.push_back(c);
      continue;
    }
    const char next = sv[++i];
    switch (next) {
    case 't':
      out.push_back('\t');
      break;
    case 'n':
      out.push_back('\n');
      break;
    case 'r':
      out.push_back('\r');
      break;
    case 'f':
      out.push_back('\f');
      break;
    case 'u': {
      if (i + 4 < sv.size()) {
        std::uint32_t code = 0;
        bool valid = true;
        for (int k = 1; k <= 4; ++k) {
          const int hv = hexVal(sv[i + static_cast<std::size_t>(k)]);
          if (hv < 0) {
            valid = false;
            break;
          }
          code = (code << 4) | static_cast<std::uint32_t>(hv);
        }
        if (valid) {
          i += 4;
          if (code >= 0xD800u && code <= 0xDBFFu && i + 6 < sv.size() &&
              sv[i + 1] == '\\' && sv[i + 2] == 'u') {
            std::uint32_t low = 0;
            bool validLow = true;
            for (int k = 3; k <= 6; ++k) {
              const int hv = hexVal(sv[i + static_cast<std::size_t>(k)]);
              if (hv < 0) {
                validLow = false;
                break;
              }
              low = (low << 4) | static_cast<std::uint32_t>(hv);
            }
            if (validLow && low >= 0xDC00u && low <= 0xDFFFu) {
              i += 6;
              code = 0x10000u + (((code - 0xD800u) << 10) | (low - 0xDC00u));
            }
          }
          appendUtf8Codepoint(out, code);
          break;
        }
      }
      out.push_back('u');
      break;
    }
    default:
      out.push_back(next);
      break;
    }
  }
  return out;
}

std::string escapeJavaProperty(std::string_view sv, bool escapeSpace) {
  std::string out;
  out.reserve(sv.size());
  for (std::size_t i = 0; i < sv.size(); ++i) {
    const unsigned char uc = static_cast<unsigned char>(sv[i]);
    const char c = static_cast<char>(uc);
    switch (c) {
    case ' ':
      if (i == 0 || escapeSpace)
        out += '\\';
      out.push_back(' ');
      break;
    case '\\':
      out += "\\\\";
      break;
    case '\t':
      out += "\\t";
      break;
    case '\n':
      out += "\\n";
      break;
    case '\r':
      out += "\\r";
      break;
    case '\f':
      out += "\\f";
      break;
    case '=':
    case ':':
    case '#':
    case '!':
      out.push_back('\\');
      out.push_back(c);
      break;
    default:
      if (uc < 0x20u || uc == 0x7Fu) {
        char buf[7]{};
        std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(uc));
        out += buf;
      } else {
        out.push_back(c);
      }
      break;
    }
  }
  return out;
}

std::optional<bool> parseBool(std::string_view sv) {
  const std::string lower = toLowerAscii(trimAscii(sv));
  if (lower == "true")
    return true;
  if (lower == "false")
    return false;
  return std::nullopt;
}

std::optional<int> parseInt(std::string_view sv) {
  const std::string trimmed = trimAscii(sv);
  if (trimmed.empty())
    return std::nullopt;
  try {
    std::size_t idx = 0;
    const long val = std::stol(trimmed, &idx, 10);
    if (idx != trimmed.size())
      return std::nullopt;
    return static_cast<int>(val);
  } catch (...) {
    return std::nullopt;
  }
}

Difficulty parseDifficultyProp(std::string_view sv, Difficulty fallback) {
  const std::string trimmed = toLowerAscii(trimAscii(sv));
  if (auto n = parseInt(trimmed)) {
    const int id = ((*n % 4) + 4) % 4;
    return static_cast<Difficulty>(id);
  }
  if (trimmed == "peaceful")
    return Difficulty::Peaceful;
  if (trimmed == "easy")
    return Difficulty::Easy;
  if (trimmed == "normal")
    return Difficulty::Normal;
  if (trimmed == "hard")
    return Difficulty::Hard;
  return fallback;
}

std::string_view propDifficultyName(Difficulty d) noexcept {
  switch (d) {
  case Difficulty::Peaceful:
    return "peaceful";
  case Difficulty::Easy:
    return "easy";
  case Difficulty::Normal:
    return "normal";
  case Difficulty::Hard:
    return "hard";
  }
  return "easy";
}

int parseGameModeProp(std::string_view sv, int fallback) {
  const std::string trimmed = toLowerAscii(trimAscii(sv));
  if (auto n = parseInt(trimmed)) {
    if (*n >= 0 && *n <= 3)
      return *n;
    return fallback;
  }
  if (trimmed == "survival")
    return 0;
  if (trimmed == "creative")
    return 1;
  if (trimmed == "adventure")
    return 2;
  if (trimmed == "spectator")
    return 3;
  return fallback;
}

std::string_view gameModeName(int mode) noexcept {
  switch (mode) {
  case 0:
    return "survival";
  case 1:
    return "creative";
  case 2:
    return "adventure";
  case 3:
    return "spectator";
  default:
    return "survival";
  }
}

std::int32_t javaStringHashCode(std::string_view sv) noexcept {
  std::uint32_t h = 0;
  for (unsigned char c : sv)
    h = 31u * h + static_cast<std::uint32_t>(c);
  return static_cast<std::int32_t>(h);
}

} // namespace

std::map<std::string, std::string> parseJavaProperties(std::string_view text) {
  std::map<std::string, std::string> result;
  std::vector<std::string> rawLines;
  {
    std::size_t pos = 0;
    while (pos <= text.size()) {
      const std::size_t nl = text.find('\n', pos);
      std::string_view line =
          nl == std::string_view::npos ? text.substr(pos)
                                       : text.substr(pos, nl - pos);
      if (!line.empty() && line.back() == '\r')
        line.remove_suffix(1);
      rawLines.emplace_back(line);
      if (nl == std::string_view::npos)
        break;
      pos = nl + 1;
    }
  }

  for (std::size_t li = 0; li < rawLines.size(); ++li) {
    std::string line = rawLines[li];
    std::size_t start = 0;
    while (start < line.size() && isPropWhitespace(line[start]))
      ++start;
    if (start == line.size())
      continue;
    if (line[start] == '#' || line[start] == '!')
      continue;

    std::string logical = line.substr(start);
    while (!logical.empty()) {
      std::size_t backslashes = 0;
      for (std::size_t idx = logical.size(); idx > 0 && logical[idx - 1] == '\\';
           --idx) {
        ++backslashes;
      }
      if ((backslashes % 2) == 0 || li + 1 >= rawLines.size())
        break;
      logical.pop_back(); // remove trailing continuation backslash
      const std::string &nextLine = rawLines[++li];
      std::size_t nextStart = 0;
      while (nextStart < nextLine.size() && isPropWhitespace(nextLine[nextStart]))
        ++nextStart;
      logical.append(nextLine, nextStart, std::string::npos);
    }

    // Split key and value at first unescaped '=', ':', or whitespace.
    std::size_t keyEnd = 0;
    bool escaped = false;
    bool hasSep = false;
    char sepChar = '\0';
    for (; keyEnd < logical.size(); ++keyEnd) {
      const char c = logical[keyEnd];
      if (escaped) {
        escaped = false;
        continue;
      }
      if (c == '\\') {
        escaped = true;
        continue;
      }
      if (c == '=' || c == ':' || isPropWhitespace(c)) {
        hasSep = true;
        sepChar = c;
        break;
      }
    }

    std::string rawKey = logical.substr(0, keyEnd);
    std::string rawVal;
    if (hasSep) {
      std::size_t valStart = keyEnd;
      if (isPropWhitespace(sepChar)) {
        while (valStart < logical.size() && isPropWhitespace(logical[valStart]))
          ++valStart;
        if (valStart < logical.size() &&
            (logical[valStart] == '=' || logical[valStart] == ':')) {
          ++valStart;
        }
      } else {
        ++valStart;
      }
      while (valStart < logical.size() && isPropWhitespace(logical[valStart]))
        ++valStart;
      rawVal = logical.substr(valStart);
    }

    result[unescapeJavaProperty(rawKey)] = unescapeJavaProperty(rawVal);
  }
  return result;
}

std::string writeJavaProperties(const std::map<std::string, std::string> &entries,
                                std::string_view headerComment) {
  std::ostringstream out;
  if (!headerComment.empty())
    out << "#" << headerComment << "\n";
  {
    const auto now = std::chrono::system_clock::to_time_t(
        std::chrono::system_clock::now());
    std::tm tmUtc{};
#ifdef _WIN32
    gmtime_s(&tmUtc, &now);
#else
    gmtime_r(&now, &tmUtc);
#endif
    out << "#" << std::put_time(&tmUtc, "%a %b %d %H:%M:%S UTC %Y") << "\n";
  }
  for (const auto &[k, v] : entries) {
    out << escapeJavaProperty(k, true) << "=" << escapeJavaProperty(v, false)
        << "\n";
  }
  return out.str();
}

ServerProperties ServerProperties::fromRawMap(
    const std::map<std::string, std::string> &raw) {
  ServerProperties props;
  for (const auto &[k, v] : raw) {
    if (k == "server-port") {
      if (auto n = parseInt(v))
        props.serverPort = std::clamp(*n, 0, 65535);
    } else if (k == "server-ip") {
      props.serverIp = v;
    } else if (k == "max-players") {
      if (auto n = parseInt(v))
        props.maxPlayers = std::max(0, *n);
    } else if (k == "motd") {
      props.motd = v;
    } else if (k == "online-mode") {
      if (auto b = parseBool(v))
        props.onlineMode = *b;
    } else if (k == "view-distance") {
      if (auto n = parseInt(v))
        props.viewDistance = std::clamp(*n, 2, 32);
    } else if (k == "simulation-distance") {
      if (auto n = parseInt(v))
        props.simulationDistance = std::clamp(*n, 2, 32);
    } else if (k == "white-list") {
      if (auto b = parseBool(v))
        props.whiteList = *b;
    } else if (k == "enforce-whitelist") {
      if (auto b = parseBool(v))
        props.enforceWhitelist = *b;
    } else if (k == "difficulty") {
      props.difficulty = parseDifficultyProp(v, props.difficulty);
    } else if (k == "gamemode") {
      props.gamemode = parseGameModeProp(v, props.gamemode);
    } else if (k == "pvp") {
      if (auto b = parseBool(v))
        props.pvp = *b;
    } else if (k == "allow-flight") {
      if (auto b = parseBool(v))
        props.allowFlight = *b;
    } else if (k == "spawn-protection") {
      if (auto n = parseInt(v))
        props.spawnProtection = std::max(0, *n);
    } else if (k == "level-seed") {
      props.levelSeed = v;
    } else if (k == "level-name") {
      props.levelName = v.empty() ? std::string("world") : v;
    } else if (k == "enable-command-block") {
      if (auto b = parseBool(v))
        props.enableCommandBlock = *b;
    } else if (k == "network-compression-threshold") {
      if (auto n = parseInt(v))
        props.networkCompressionThreshold = std::max(-1, *n);
    } else if (k == "function-permission-level") {
      if (auto n = parseInt(v))
        props.functionPermissionLevel = std::clamp(*n, 1, 4);
    } else if (k == "op-permission-level") {
      if (auto n = parseInt(v))
        props.opPermissionLevel = std::clamp(*n, 0, 4);
    } else if (k == "enforce-secure-profile") {
      if (auto b = parseBool(v))
        props.enforceSecureProfile = *b;
    } else {
      props.extraProperties[k] = v;
    }
  }
  return props;
}

std::map<std::string, std::string> ServerProperties::toRawMap() const {
  std::map<std::string, std::string> out = extraProperties;
  out["allow-flight"] = allowFlight ? "true" : "false";
  out["difficulty"] = std::string(propDifficultyName(difficulty));
  out["enable-command-block"] = enableCommandBlock ? "true" : "false";
  out["enforce-secure-profile"] = enforceSecureProfile ? "true" : "false";
  out["enforce-whitelist"] = enforceWhitelist ? "true" : "false";
  out["function-permission-level"] =
      std::to_string(std::clamp(functionPermissionLevel, 1, 4));
  out["gamemode"] = std::string(gameModeName(gamemode));
  out["level-name"] = levelName.empty() ? std::string("world") : levelName;
  out["level-seed"] = levelSeed;
  out["max-players"] = std::to_string(std::max(0, maxPlayers));
  out["motd"] = motd;
  out["network-compression-threshold"] =
      std::to_string(networkCompressionThreshold);
  out["online-mode"] = onlineMode ? "true" : "false";
  out["op-permission-level"] =
      std::to_string(std::clamp(opPermissionLevel, 0, 4));
  out["pvp"] = pvp ? "true" : "false";
  out["server-ip"] = serverIp;
  out["server-port"] = std::to_string(std::clamp(serverPort, 0, 65535));
  out["simulation-distance"] =
      std::to_string(std::clamp(simulationDistance, 2, 32));
  out["spawn-protection"] = std::to_string(std::max(0, spawnProtection));
  out["view-distance"] = std::to_string(std::clamp(viewDistance, 2, 32));
  out["white-list"] = whiteList ? "true" : "false";
  return out;
}

ServerProperties ServerProperties::parse(std::string_view text) {
  return fromRawMap(parseJavaProperties(text));
}

std::string ServerProperties::serialize() const {
  return writeJavaProperties(toRawMap());
}

ServerProperties ServerProperties::load(const std::filesystem::path &path) {
  std::ifstream in(path, std::ios::binary);
  if (!in)
    throw std::runtime_error("cannot open server.properties: " + path.string());
  std::ostringstream buf;
  buf << in.rdbuf();
  return parse(buf.str());
}

ServerProperties ServerProperties::loadOrCreate(
    const std::filesystem::path &path) {
  std::error_code ec;
  if (std::filesystem::exists(path, ec) && !ec) {
    return load(path);
  }
  ServerProperties defaults;
  defaults.save(path);
  return defaults;
}

void ServerProperties::save(const std::filesystem::path &path) const {
  const auto parent = path.parent_path();
  if (!parent.empty()) {
    std::error_code ec;
    std::filesystem::create_directories(parent, ec);
    if (ec) {
      throw std::runtime_error("cannot create directory for " + path.string() +
                               ": " + ec.message());
    }
  }
  const std::string data = serialize();
  const auto tmp = path.parent_path() /
                   (path.filename().string() + ".tmp");
  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    if (!out)
      throw std::runtime_error("cannot write server.properties: " +
                               path.string());
    out.write(data.data(), static_cast<std::streamsize>(data.size()));
    out.flush();
    if (!out)
      throw std::runtime_error("failed flushing server.properties: " +
                               path.string());
  }
  std::error_code ec;
  std::filesystem::rename(tmp, path, ec);
  if (ec) {
    std::filesystem::remove(tmp, ec);
    throw std::runtime_error("cannot replace server.properties: " +
                             path.string());
  }
}

std::optional<std::int64_t> ServerProperties::parsedLevelSeed() const {
  const std::string trimmed = trimAscii(levelSeed);
  if (trimmed.empty())
    return std::nullopt;
  try {
    std::size_t idx = 0;
    const long long val = std::stoll(trimmed, &idx, 10);
    if (idx == trimmed.size() && val != 0)
      return static_cast<std::int64_t>(val);
    if (idx == trimmed.size() && val == 0)
      return static_cast<std::int64_t>(0);
  } catch (...) {
  }
  return static_cast<std::int64_t>(javaStringHashCode(trimmed));
}

} // namespace tuff::net
