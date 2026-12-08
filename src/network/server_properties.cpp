#include "tuff/network/server_properties.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <limits>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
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

std::string trimJavaWhitespace(std::string_view sv) {
  std::size_t start = 0;
  while (start < sv.size() && static_cast<unsigned char>(sv[start]) <= 0x20u) {
    ++start;
  }
  std::size_t end = sv.size();
  while (end > start && static_cast<unsigned char>(sv[end - 1]) <= 0x20u) {
    --end;
  }
  return std::string(sv.substr(start, end - start));
}

bool isValidUtf8(std::string_view sv) noexcept {
  const std::size_t n = sv.size();
  std::size_t i = 0;
  while (i < n) {
    const unsigned char b0 = static_cast<unsigned char>(sv[i]);
    if (b0 <= 0x7Fu) {
      ++i;
      continue;
    }
    if (b0 >= 0xC2u && b0 <= 0xDFu) {
      if (i + 1 >= n || (static_cast<unsigned char>(sv[i + 1]) & 0xC0u) != 0x80u)
        return false;
      i += 2;
      continue;
    }
    if (b0 >= 0xE0u && b0 <= 0xEFu) {
      if (i + 2 >= n)
        return false;
      const unsigned char b1 = static_cast<unsigned char>(sv[i + 1]);
      const unsigned char b2 = static_cast<unsigned char>(sv[i + 2]);
      if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u)
        return false;
      if (b0 == 0xE0u && b1 < 0xA0u)
        return false; // overlong
      if (b0 == 0xEDu && b1 >= 0xA0u)
        return false; // UTF-16 surrogate
      i += 3;
      continue;
    }
    if (b0 >= 0xF0u && b0 <= 0xF4u) {
      if (i + 3 >= n)
        return false;
      const unsigned char b1 = static_cast<unsigned char>(sv[i + 1]);
      const unsigned char b2 = static_cast<unsigned char>(sv[i + 2]);
      const unsigned char b3 = static_cast<unsigned char>(sv[i + 3]);
      if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u ||
          (b3 & 0xC0u) != 0x80u)
        return false;
      if (b0 == 0xF0u && b1 < 0x90u)
        return false; // overlong
      if (b0 == 0xF4u && b1 > 0x8Fu)
        return false; // > U+10FFFF
      i += 4;
      continue;
    }
    return false;
  }
  return true;
}

std::optional<std::int64_t> parseJavaLongStrict(std::string_view sv) noexcept {
  if (sv.empty())
    return std::nullopt;
  std::size_t i = 0;
  bool negative = false;
  if (sv[i] == '-') {
    negative = true;
    ++i;
  } else if (sv[i] == '+') {
    ++i;
  }
  if (i >= sv.size())
    return std::nullopt;
  constexpr std::uint64_t kMaxPos =
      static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
  constexpr std::uint64_t kMaxNeg = kMaxPos + 1ULL;
  const std::uint64_t limit = negative ? kMaxNeg : kMaxPos;
  std::uint64_t acc = 0;
  for (; i < sv.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(sv[i]);
    if (c < '0' || c > '9')
      return std::nullopt;
    const std::uint64_t digit = static_cast<std::uint64_t>(c - '0');
    if (acc > (limit - digit) / 10ULL)
      return std::nullopt;
    acc = acc * 10ULL + digit;
  }
  if (negative) {
    if (acc == kMaxNeg)
      return std::numeric_limits<std::int64_t>::min();
    return -static_cast<std::int64_t>(acc);
  }
  return static_cast<std::int64_t>(acc);
}

struct ParsedPropertyBlock {
  bool isEntry = false;
  std::vector<std::string> rawLines;
  std::string key;
  std::string value;
};

std::vector<std::string> splitPhysicalLines(std::string_view text) {
  std::vector<std::string> rawLines;
  std::size_t pos = 0;
  while (pos <= text.size()) {
    const std::size_t nl = text.find('\n', pos);
    std::string_view line = nl == std::string_view::npos
                                ? text.substr(pos)
                                : text.substr(pos, nl - pos);
    if (!line.empty() && line.back() == '\r')
      line.remove_suffix(1);
    rawLines.emplace_back(line);
    if (nl == std::string_view::npos)
      break;
    pos = nl + 1;
  }
  return rawLines;
}

std::pair<std::string, std::string> parseLogicalPropertyLine(std::string_view logical) {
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

  std::string_view rawKey = logical.substr(0, keyEnd);
  std::string_view rawVal;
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
  return {unescapeJavaProperty(rawKey), unescapeJavaProperty(rawVal)};
}

std::vector<ParsedPropertyBlock> parsePropertyBlocks(std::string_view text) {
  std::vector<ParsedPropertyBlock> blocks;
  const std::vector<std::string> rawLines = splitPhysicalLines(text);
  for (std::size_t li = 0; li < rawLines.size(); ++li) {
    const std::string &line = rawLines[li];
    std::size_t start = 0;
    while (start < line.size() && isPropWhitespace(line[start]))
      ++start;
    if (start == line.size() || line[start] == '#' || line[start] == '!') {
      // Avoid emitting an artificial trailing empty block caused by final '\n'.
      if (li + 1 == rawLines.size() && line.empty())
        continue;
      ParsedPropertyBlock blk;
      blk.isEntry = false;
      blk.rawLines.push_back(line);
      blocks.push_back(std::move(blk));
      continue;
    }

    ParsedPropertyBlock blk;
    blk.isEntry = true;
    blk.rawLines.push_back(line);
    std::string logical = line.substr(start);
    while (!logical.empty()) {
      std::size_t backslashes = 0;
      for (std::size_t idx = logical.size(); idx > 0 && logical[idx - 1] == '\\';
           --idx) {
        ++backslashes;
      }
      if ((backslashes % 2) == 0 || li + 1 >= rawLines.size())
        break;
      logical.pop_back();
      const std::string &nextLine = rawLines[++li];
      blk.rawLines.push_back(nextLine);
      std::size_t nextStart = 0;
      while (nextStart < nextLine.size() && isPropWhitespace(nextLine[nextStart]))
        ++nextStart;
      logical.append(nextLine, nextStart, std::string::npos);
    }

    auto [k, v] = parseLogicalPropertyLine(logical);
    blk.key = std::move(k);
    blk.value = std::move(v);
    blocks.push_back(std::move(blk));
  }
  return blocks;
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
    } else if (k == "hardcore") {
      if (auto b = parseBool(v))
        props.hardcore = *b;
    } else if (k == "broadcast-console-to-ops") {
      if (auto b = parseBool(v))
        props.broadcastConsoleToOps = *b;
    } else if (k == "max-world-size") {
      if (auto n = parseInt(v))
        props.maxWorldSize = std::clamp(*n, 1, 29999984);
    } else if (k == "pause-when-empty-seconds") {
      if (auto n = parseInt(v))
        props.pauseWhenEmptySeconds = *n;
    } else if (k == "accepts-transfers") {
      if (auto b = parseBool(v))
        props.acceptsTransfers = *b;
    } else if (k == "initial-enabled-packs") {
      props.initialEnabledPacks = v;
    } else if (k == "initial-disabled-packs") {
      props.initialDisabledPacks = v;
    } else {
      props.extraProperties[k] = v;
    }
  }
  return props;
}

std::map<std::string, std::string> ServerProperties::toRawMap() const {
  std::map<std::string, std::string> out = extraProperties;
  out["accepts-transfers"] = acceptsTransfers ? "true" : "false";
  out["allow-flight"] = allowFlight ? "true" : "false";
  out["broadcast-console-to-ops"] = broadcastConsoleToOps ? "true" : "false";
  out["difficulty"] = std::string(propDifficultyName(difficulty));
  out["enable-command-block"] = enableCommandBlock ? "true" : "false";
  out["enforce-secure-profile"] = enforceSecureProfile ? "true" : "false";
  out["enforce-whitelist"] = enforceWhitelist ? "true" : "false";
  out["function-permission-level"] =
      std::to_string(std::clamp(functionPermissionLevel, 1, 4));
  out["gamemode"] = std::string(gameModeName(gamemode));
  out["hardcore"] = hardcore ? "true" : "false";
  out["initial-disabled-packs"] = initialDisabledPacks;
  out["initial-enabled-packs"] = initialEnabledPacks;
  out["level-name"] = levelName.empty() ? std::string("world") : levelName;
  out["level-seed"] = levelSeed;
  out["max-players"] = std::to_string(std::max(0, maxPlayers));
  out["max-world-size"] = std::to_string(std::clamp(maxWorldSize, 1, 29999984));
  out["motd"] = motd;
  out["network-compression-threshold"] =
      std::to_string(networkCompressionThreshold);
  out["online-mode"] = onlineMode ? "true" : "false";
  out["op-permission-level"] =
      std::to_string(std::clamp(opPermissionLevel, 0, 4));
  out["pause-when-empty-seconds"] = std::to_string(pauseWhenEmptySeconds);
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
  ServerProperties props = fromRawMap(parseJavaProperties(text));
  props.sourceText = std::string(text);
  return props;
}

std::string ServerProperties::serialize() const {
  return serialize(PropertiesWriteMode::Preserve);
}

std::string ServerProperties::serialize(PropertiesWriteMode mode) const {
  const std::map<std::string, std::string> currentMap = toRawMap();
  if (mode == PropertiesWriteMode::Vanilla || !sourceText.has_value()) {
    return writeJavaProperties(currentMap);
  }

  const std::vector<ParsedPropertyBlock> blocks =
      parsePropertyBlocks(*sourceText);
  std::unordered_map<std::string, std::size_t> lastIdx;
  for (std::size_t i = 0; i < blocks.size(); ++i) {
    if (blocks[i].isEntry)
      lastIdx[blocks[i].key] = i;
  }

  std::ostringstream out;
  std::set<std::string> emitted;
  for (std::size_t i = 0; i < blocks.size(); ++i) {
    const ParsedPropertyBlock &blk = blocks[i];
    if (!blk.isEntry) {
      for (const std::string &l : blk.rawLines)
        out << l << "\n";
      continue;
    }

    auto curIt = currentMap.find(blk.key);
    if (curIt == currentMap.end())
      continue;

    const bool isLast = (lastIdx[blk.key] == i);
    if (!isLast) {
      // Preserve earlier duplicate only if its value already matches final value.
      if (curIt->second == blk.value) {
        for (const std::string &l : blk.rawLines)
          out << l << "\n";
      }
      continue;
    }

    if (curIt->second == blk.value) {
      for (const std::string &l : blk.rawLines)
        out << l << "\n";
    } else {
      out << escapeJavaProperty(blk.key, true) << "="
          << escapeJavaProperty(curIt->second, false) << "\n";
    }
    emitted.insert(blk.key);
  }

  for (const auto &[k, v] : currentMap) {
    if (emitted.find(k) == emitted.end()) {
      out << escapeJavaProperty(k, true) << "=" << escapeJavaProperty(v, false)
          << "\n";
    }
  }
  return out.str();
}

ServerProperties ServerProperties::load(const std::filesystem::path &path) {
  std::ifstream in(path, std::ios::binary);
  if (!in)
    throw std::runtime_error("cannot open server.properties: " + path.string());
  std::ostringstream buf;
  buf << in.rdbuf();
  std::string raw = buf.str();
  if (!isValidUtf8(raw)) {
    // Align with Settings.java:34-96: UTF-8 first, fallback to ISO-8859-1.
    std::string decoded;
    decoded.reserve(raw.size() * 2);
    for (unsigned char b : raw)
      appendUtf8Codepoint(decoded, static_cast<std::uint32_t>(b));
    raw = std::move(decoded);
  }
  return parse(raw);
}

ServerProperties ServerProperties::loadOrCreate(
    const std::filesystem::path &path, PropertiesWriteMode mode) {
  std::error_code ec;
  if (std::filesystem::exists(path, ec) && !ec) {
    return load(path);
  }
  ServerProperties defaults;
  defaults.save(path, mode);
  return defaults;
}

void ServerProperties::save(const std::filesystem::path &path,
                            PropertiesWriteMode mode) const {
  const auto parent = path.parent_path();
  if (!parent.empty()) {
    std::error_code ec;
    std::filesystem::create_directories(parent, ec);
    if (ec) {
      throw std::runtime_error("cannot create directory for " + path.string() +
                               ": " + ec.message());
    }
  }
  const std::string data = serialize(mode);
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

std::int32_t ServerProperties::javaStringHashCodeUtf16(std::string_view utf8) {
  std::uint32_t h = 0;
  const std::size_t n = utf8.size();
  std::size_t i = 0;
  auto feedUnit = [&h](std::uint32_t codeUnit) {
    h = 31u * h + (codeUnit & 0xFFFFu);
  };
  while (i < n) {
    const unsigned char b0 = static_cast<unsigned char>(utf8[i]);
    std::uint32_t cp = 0xFFFDu;
    if (b0 <= 0x7Fu) {
      cp = b0;
      ++i;
    } else if (b0 >= 0xC2u && b0 <= 0xDFu && i + 1 < n &&
               (static_cast<unsigned char>(utf8[i + 1]) & 0xC0u) == 0x80u) {
      cp = (static_cast<std::uint32_t>(b0 & 0x1Fu) << 6) |
           static_cast<std::uint32_t>(static_cast<unsigned char>(utf8[i + 1]) &
                                      0x3Fu);
      i += 2;
    } else if (b0 >= 0xE0u && b0 <= 0xEFu && i + 2 < n &&
               (static_cast<unsigned char>(utf8[i + 1]) & 0xC0u) == 0x80u &&
               (static_cast<unsigned char>(utf8[i + 2]) & 0xC0u) == 0x80u) {
      const std::uint32_t candidate =
          (static_cast<std::uint32_t>(b0 & 0x0Fu) << 12) |
          (static_cast<std::uint32_t>(
               static_cast<unsigned char>(utf8[i + 1]) & 0x3Fu)
           << 6) |
          static_cast<std::uint32_t>(static_cast<unsigned char>(utf8[i + 2]) &
                                     0x3Fu);
      if (candidate >= 0x800u && !(candidate >= 0xD800u && candidate <= 0xDFFFu)) {
        cp = candidate;
        i += 3;
      } else {
        ++i;
      }
    } else if (b0 >= 0xF0u && b0 <= 0xF4u && i + 3 < n &&
               (static_cast<unsigned char>(utf8[i + 1]) & 0xC0u) == 0x80u &&
               (static_cast<unsigned char>(utf8[i + 2]) & 0xC0u) == 0x80u &&
               (static_cast<unsigned char>(utf8[i + 3]) & 0xC0u) == 0x80u) {
      const std::uint32_t candidate =
          (static_cast<std::uint32_t>(b0 & 0x07u) << 18) |
          (static_cast<std::uint32_t>(
               static_cast<unsigned char>(utf8[i + 1]) & 0x3Fu)
           << 12) |
          (static_cast<std::uint32_t>(
               static_cast<unsigned char>(utf8[i + 2]) & 0x3Fu)
           << 6) |
          static_cast<std::uint32_t>(static_cast<unsigned char>(utf8[i + 3]) &
                                     0x3Fu);
      if (candidate >= 0x10000u && candidate <= 0x10FFFFu) {
        cp = candidate;
        i += 4;
      } else {
        ++i;
      }
    } else {
      ++i;
    }

    if (cp <= 0xFFFFu) {
      feedUnit(cp);
    } else {
      const std::uint32_t v = cp - 0x10000u;
      feedUnit(0xD800u + (v >> 10));
      feedUnit(0xDC00u + (v & 0x3FFu));
    }
  }
  return static_cast<std::int32_t>(h);
}

std::int64_t ServerProperties::generateRandomSeed() {
  std::random_device rd;
  const std::uint64_t hi = static_cast<std::uint64_t>(rd());
  const std::uint64_t lo = static_cast<std::uint64_t>(rd());
  return static_cast<std::int64_t>((hi << 32) | (lo & 0xFFFFFFFFULL));
}

std::optional<std::int64_t> ServerProperties::parseLevelSeed(
    std::string_view rawSeed) {
  const std::string trimmed = trimJavaWhitespace(rawSeed);
  if (trimmed.empty())
    return std::nullopt;
  if (const auto parsed = parseJavaLongStrict(trimmed))
    return *parsed;
  return static_cast<std::int64_t>(javaStringHashCodeUtf16(trimmed));
}

std::optional<std::int64_t> ServerProperties::parsedLevelSeed() const {
  return parseLevelSeed(levelSeed);
}

std::vector<std::string> ServerProperties::splitPackList(std::string_view csv) {
  std::vector<std::string> result;
  std::size_t pos = 0;
  while (pos <= csv.size()) {
    const std::size_t comma = csv.find(',', pos);
    const std::string_view token =
        comma == std::string_view::npos ? csv.substr(pos)
                                        : csv.substr(pos, comma - pos);
    const std::string trimmed = trimAscii(token);
    if (!trimmed.empty())
      result.push_back(trimmed);
    if (comma == std::string_view::npos)
      break;
    pos = comma + 1;
  }
  return result;
}

std::vector<std::string> ServerProperties::parsedInitialEnabledPacks() const {
  return splitPackList(initialEnabledPacks);
}

std::vector<std::string> ServerProperties::parsedInitialDisabledPacks() const {
  return splitPackList(initialDisabledPacks);
}

const std::vector<std::string_view> &ServerProperties::knownVanillaKeys() {
  static const std::vector<std::string_view> kKeys = {
      "accepts-transfers",
      "allow-flight",
      "allow-nether",
      "announce-player-achievements",
      "broadcast-console-to-ops",
      "broadcast-rcon-to-ops",
      "bug-report-link",
      "debug",
      "difficulty",
      "enable-code-of-conduct",
      "enable-command-block",
      "enable-jmx-monitoring",
      "enable-query",
      "enable-rcon",
      "enable-status",
      "enforce-secure-profile",
      "enforce-whitelist",
      "entity-broadcast-range-percentage",
      "force-gamemode",
      "function-permission-level",
      "gamemode",
      "generate-structures",
      "generator-settings",
      "hardcore",
      "hide-online-players",
      "initial-disabled-packs",
      "initial-enabled-packs",
      "level-name",
      "level-seed",
      "level-type",
      "log-ips",
      "management-server-allowed-origins",
      "management-server-enabled",
      "management-server-host",
      "management-server-port",
      "management-server-secret",
      "management-server-tls-enabled",
      "management-server-tls-keystore",
      "management-server-tls-keystore-password",
      "max-chained-neighbor-updates",
      "max-players",
      "max-tick-time",
      "max-world-size",
      "motd",
      "network-compression-threshold",
      "online-mode",
      "op-permission-level",
      "pause-when-empty-seconds",
      "player-idle-timeout",
      "prevent-proxy-connections",
      "pvp",
      "query.port",
      "rate-limit",
      "rcon.password",
      "rcon.port",
      "region-file-compression",
      "require-resource-pack",
      "resource-pack",
      "resource-pack-hash",
      "resource-pack-id",
      "resource-pack-prompt",
      "resource-pack-sha1",
      "server-ip",
      "server-port",
      "simulation-distance",
      "spawn-animals",
      "spawn-monsters",
      "spawn-npcs",
      "spawn-protection",
      "status-heartbeat-interval",
      "sync-chunk-writes",
      "text-filtering-config",
      "text-filtering-version",
      "use-native-transport",
      "view-distance",
      "white-list",
  };
  return kKeys;
}

bool ServerProperties::isKnownVanillaKey(std::string_view key) {
  static const std::unordered_set<std::string_view> kSet(
      knownVanillaKeys().begin(), knownVanillaKeys().end());
  return kSet.find(key) != kSet.end();
}

} // namespace tuff::net
