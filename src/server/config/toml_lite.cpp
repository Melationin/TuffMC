#include "tuff/server/config/toml_lite.hpp"

#include "tuff/network/server_properties.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <limits>
#include <sstream>
#include <unordered_set>

namespace tuff::server::config {
namespace {

bool isHorizSpace(char c) noexcept { return c == ' ' || c == '\t'; }

std::string_view trimHoriz(std::string_view sv) noexcept {
  while (!sv.empty() && isHorizSpace(sv.front()))
    sv.remove_prefix(1);
  while (!sv.empty() && isHorizSpace(sv.back()))
    sv.remove_suffix(1);
  return sv;
}

bool isValidBareKeyChar(char c) noexcept {
  const unsigned char uc = static_cast<unsigned char>(c);
  return (uc >= 'a' && uc <= 'z') || (uc >= 'A' && uc <= 'Z') ||
         (uc >= '0' && uc <= '9') || c == '_' || c == '-';
}

int hexDigit(char c) noexcept {
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'a' && c <= 'f')
    return 10 + (c - 'a');
  if (c >= 'A' && c <= 'F')
    return 10 + (c - 'A');
  return -1;
}

void appendUtf8(std::string &out, std::uint32_t cp) {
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

std::string makeOrigin(std::string_view label, int line) {
  return std::string(label) + ":" + std::to_string(line);
}

bool parseQuotedKey(std::string_view sv, char quote, std::size_t &pos,
                    std::string &outKey, std::string &err) {
  ++pos; // skip opening quote
  outKey.clear();
  while (pos < sv.size()) {
    const char c = sv[pos++];
    if (c == quote)
      return true;
    if (quote == '"' && c == '\\') {
      if (pos >= sv.size()) {
        err = "unterminated escape in quoted key";
        return false;
      }
      const char esc = sv[pos++];
      switch (esc) {
      case '"':
      case '\\':
        outKey.push_back(esc);
        break;
      case 't':
        outKey.push_back('\t');
        break;
      case 'n':
        outKey.push_back('\n');
        break;
      case 'r':
        outKey.push_back('\r');
        break;
      default:
        err = std::string("unsupported escape '\\") + esc + "' in key";
        return false;
      }
    } else {
      outKey.push_back(c);
    }
  }
  err = "unterminated quoted key";
  return false;
}

bool parseBasicStringValue(std::string_view sv, std::string &outVal,
                           std::string &err) {
  std::size_t pos = 1; // skip opening '"'
  outVal.clear();
  while (pos < sv.size()) {
    const char c = sv[pos++];
    if (c == '"') {
      const std::string_view rest = trimHoriz(sv.substr(pos));
      if (!rest.empty() && rest.front() != '#') {
        err = "unexpected trailing characters after string literal";
        return false;
      }
      return true;
    }
    if (c == '\\') {
      if (pos >= sv.size()) {
        err = "unterminated escape sequence in string literal";
        return false;
      }
      const char esc = sv[pos++];
      switch (esc) {
      case '"':
        outVal.push_back('"');
        break;
      case '\\':
        outVal.push_back('\\');
        break;
      case 'b':
        outVal.push_back('\b');
        break;
      case 'f':
        outVal.push_back('\f');
        break;
      case 'n':
        outVal.push_back('\n');
        break;
      case 'r':
        outVal.push_back('\r');
        break;
      case 't':
        outVal.push_back('\t');
        break;
      case 'u':
      case 'U': {
        const std::size_t digits = (esc == 'u') ? 4u : 8u;
        if (pos + digits > sv.size()) {
          err = "incomplete unicode escape in string literal";
          return false;
        }
        std::uint32_t cp = 0;
        for (std::size_t k = 0; k < digits; ++k) {
          const int hv = hexDigit(sv[pos + k]);
          if (hv < 0) {
            err = "invalid hex digit in unicode escape";
            return false;
          }
          cp = (cp << 4) | static_cast<std::uint32_t>(hv);
        }
        pos += digits;
        if (cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) {
          err = "invalid unicode scalar value in escape";
          return false;
        }
        appendUtf8(outVal, cp);
        break;
      }
      default:
        err = std::string("unsupported escape '\\") + esc +
              "' in string literal";
        return false;
      }
      continue;
    }
    outVal.push_back(c);
  }
  err = "unterminated string literal";
  return false;
}

bool parseLiteralStringValue(std::string_view sv, std::string &outVal,
                             std::string &err) {
  std::size_t pos = 1; // skip opening '\''
  outVal.clear();
  while (pos < sv.size()) {
    const char c = sv[pos++];
    if (c == '\'') {
      const std::string_view rest = trimHoriz(sv.substr(pos));
      if (!rest.empty() && rest.front() != '#') {
        err = "unexpected trailing characters after literal string";
        return false;
      }
      return true;
    }
    outVal.push_back(c);
  }
  err = "unterminated literal string";
  return false;
}

std::optional<std::int64_t> parseTomlInt64(std::string_view sv) noexcept {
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
  bool prevUnderscore = false;
  bool anyDigit = false;
  for (; i < sv.size(); ++i) {
    const char c = sv[i];
    if (c == '_') {
      if (!anyDigit || prevUnderscore || i + 1 >= sv.size())
        return std::nullopt;
      prevUnderscore = true;
      continue;
    }
    if (c < '0' || c > '9')
      return std::nullopt;
    prevUnderscore = false;
    anyDigit = true;
    const std::uint64_t digit = static_cast<std::uint64_t>(c - '0');
    if (acc > (limit - digit) / 10ULL)
      return std::nullopt;
    acc = acc * 10ULL + digit;
  }
  if (!anyDigit)
    return std::nullopt;
  if (negative) {
    if (acc == kMaxNeg)
      return std::numeric_limits<std::int64_t>::min();
    return -static_cast<std::int64_t>(acc);
  }
  return static_cast<std::int64_t>(acc);
}

enum class ExpectedType : std::uint8_t { String, Int64, Bool };

struct SchemaField {
  std::string_view section;
  std::string_view key;
  ExpectedType type;
};

const std::vector<SchemaField> &tuffTomlSchema() {
  static const std::vector<SchemaField> kFields = {
      {"", "config_version", ExpectedType::Int64},
      {"paths", "assets", ExpectedType::String},
      {"paths", "backups", ExpectedType::String},
      {"threads", "worldgen", ExpectedType::Int64},
      {"threads", "light", ExpectedType::Int64},
      {"threads", "chunk_io", ExpectedType::Int64},
      {"threads", "network", ExpectedType::Int64},
      {"memory", "allocator", ExpectedType::String},
      {"storage", "region_compression", ExpectedType::String},
      {"storage", "preserve_block_state_nbt", ExpectedType::Bool},
      {"storage", "autosave_interval_ticks", ExpectedType::Int64},
      {"storage", "fsync", ExpectedType::String},
      {"backup", "before_force_upgrade", ExpectedType::Bool},
      {"backup", "keep", ExpectedType::Int64},
      {"compat", "properties_write_mode", ExpectedType::String},
      {"compat", "unknown_datapack_policy", ExpectedType::String},
      {"simulation", "immediate_mob_removal", ExpectedType::Bool},
      {"compat", "safe_mode", ExpectedType::Bool},
      {"logging", "level", ExpectedType::String},
      {"logging", "dir", ExpectedType::String},
      {"logging", "rotate", ExpectedType::String},
      {"logging", "compress", ExpectedType::Bool},
      {"logging", "max_files", ExpectedType::Int64},
      {"logging", "async", ExpectedType::Bool},
      {"console", "color", ExpectedType::String},
      {"console", "line_editing", ExpectedType::String},
      {"console", "history_file", ExpectedType::String},
      {"watchdog", "max_tick_time_ms", ExpectedType::Int64},
      {"shutdown", "timeout_s", ExpectedType::Int64},
  };
  return kFields;
}

const std::vector<std::string_view> &validSections() {
  static const std::vector<std::string_view> kSections = {
      "paths",  "threads", "memory",  "storage",  "backup",
      "simulation", "compat", "logging", "console", "watchdog", "shutdown",
  };
  return kSections;
}

bool isValidSectionName(std::string_view sec) {
  if (sec.empty())
    return true;
  for (std::string_view s : validSections()) {
    if (s == sec)
      return true;
  }
  return false;
}

bool inAllowedStrings(std::string_view val,
                      std::initializer_list<std::string_view> allowed) {
  for (std::string_view item : allowed) {
    if (val == item)
      return true;
  }
  return false;
}

std::string_view typeName(ExpectedType t) noexcept {
  switch (t) {
  case ExpectedType::String:
    return "string";
  case ExpectedType::Int64:
    return "integer";
  case ExpectedType::Bool:
    return "boolean";
  }
  return "unknown";
}

} // namespace

const TomlEntry *TomlDocument::find(std::string_view section,
                                    std::string_view key) const {
  auto secIt = sections.find(std::string(section));
  if (secIt == sections.end())
    return nullptr;
  auto keyIt = secIt->second.find(std::string(key));
  if (keyIt == secIt->second.end())
    return nullptr;
  return &keyIt->second;
}

std::size_t levenshteinDistance(std::string_view a, std::string_view b) {
  const std::size_t m = a.size();
  const std::size_t n = b.size();
  std::vector<std::size_t> prev(n + 1), curr(n + 1);
  for (std::size_t j = 0; j <= n; ++j)
    prev[j] = j;
  for (std::size_t i = 1; i <= m; ++i) {
    curr[0] = i;
    for (std::size_t j = 1; j <= n; ++j) {
      const std::size_t cost = (a[i - 1] == b[j - 1]) ? 0 : 1;
      curr[j] = std::min({prev[j] + 1, curr[j - 1] + 1, prev[j - 1] + cost});
    }
    prev.swap(curr);
  }
  return prev[n];
}

TomlParseResult parseTomlLite(std::string_view text,
                              std::string_view sourceLabel) {
  TomlParseResult res;
  std::string currentSection;
  std::unordered_set<std::string> seenSections;

  if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEFu &&
      static_cast<unsigned char>(text[1]) == 0xBBu &&
      static_cast<unsigned char>(text[2]) == 0xBFu) {
    text.remove_prefix(3);
  }

  std::size_t pos = 0;
  int lineNo = 0;
  while (pos <= text.size()) {
    ++lineNo;
    const std::size_t nl = text.find('\n', pos);
    std::string_view rawLine = nl == std::string_view::npos
                                   ? text.substr(pos)
                                   : text.substr(pos, nl - pos);
    if (!rawLine.empty() && rawLine.back() == '\r')
      rawLine.remove_suffix(1);

    const std::string_view trimmed = trimHoriz(rawLine);
    if (!trimmed.empty() && trimmed.front() != '#') {
      const std::string origin = makeOrigin(sourceLabel, lineNo);
      if (trimmed.front() == '[') {
        if (trimmed.size() >= 2 && trimmed[1] == '[') {
          res.ok = false;
          res.error = "error: array-of-tables '[[...]]' is not supported at " +
                      origin;
          return res;
        }
        const std::size_t close = trimmed.find(']', 1);
        if (close == std::string_view::npos) {
          res.ok = false;
          res.error = "error: missing ']' in section header at " + origin;
          return res;
        }
        const std::string_view secName = trimHoriz(trimmed.substr(1, close - 1));
        const std::string_view after = trimHoriz(trimmed.substr(close + 1));
        if (!after.empty() && after.front() != '#') {
          res.ok = false;
          res.error =
              "error: unexpected trailing characters after section header at " +
              origin;
          return res;
        }
        if (secName.empty()) {
          res.ok = false;
          res.error = "error: empty section name at " + origin;
          return res;
        }
        for (char c : secName) {
          if (!isValidBareKeyChar(c)) {
            res.ok = false;
            res.error = "error: invalid character in section name '[" +
                        std::string(secName) + "]' at " + origin;
            return res;
          }
        }
        const std::string secStr(secName);
        if (!seenSections.insert(secStr).second) {
          res.ok = false;
          res.error =
              "error: duplicate section '[" + secStr + "]' at " + origin;
          return res;
        }
        currentSection = secStr;
        res.doc.sections[currentSection];
      } else {
        std::size_t kPos = 0;
        std::string key;
        if (trimmed.front() == '"' || trimmed.front() == '\'') {
          std::string keyErr;
          if (!parseQuotedKey(trimmed, trimmed.front(), kPos, key, keyErr)) {
            res.ok = false;
            res.error = "error: " + keyErr + " at " + origin;
            return res;
          }
        } else {
          while (kPos < trimmed.size() && isValidBareKeyChar(trimmed[kPos]))
            ++kPos;
          if (kPos == 0) {
            res.ok = false;
            res.error = "error: expected key at " + origin;
            return res;
          }
          key = std::string(trimmed.substr(0, kPos));
        }

        while (kPos < trimmed.size() && isHorizSpace(trimmed[kPos]))
          ++kPos;
        if (kPos >= trimmed.size() || trimmed[kPos] != '=') {
          res.ok = false;
          res.error =
              "error: expected '=' after key '" + key + "' at " + origin;
          return res;
        }
        ++kPos;
        const std::string_view valPart = trimHoriz(trimmed.substr(kPos));
        if (valPart.empty() || valPart.front() == '#') {
          res.ok = false;
          res.error =
              "error: missing value for key '" + key + "' at " + origin;
          return res;
        }

        TomlEntry entry;
        entry.line = lineNo;
        entry.origin = origin;

        if (valPart.front() == '"') {
          std::string strVal;
          std::string strErr;
          if (!parseBasicStringValue(valPart, strVal, strErr)) {
            res.ok = false;
            res.error = "error: " + strErr + " for key '" + key + "' at " + origin;
            return res;
          }
          entry.value = std::move(strVal);
        } else if (valPart.front() == '\'') {
          std::string strVal;
          std::string strErr;
          if (!parseLiteralStringValue(valPart, strVal, strErr)) {
            res.ok = false;
            res.error = "error: " + strErr + " for key '" + key + "' at " + origin;
            return res;
          }
          entry.value = std::move(strVal);
        } else {
          const std::size_t hashPos = valPart.find('#');
          const std::string_view unquoted = trimHoriz(
              hashPos == std::string_view::npos ? valPart
                                                : valPart.substr(0, hashPos));
          if (unquoted == "true") {
            entry.value = true;
          } else if (unquoted == "false") {
            entry.value = false;
          } else if (const auto num = parseTomlInt64(unquoted)) {
            entry.value = *num;
          } else {
            res.ok = false;
            res.error = "error: invalid value '" + std::string(unquoted) +
                        "' for key '" + key + "' at " + origin +
                        " (expected string, int64, or bool)";
            return res;
          }
        }

        auto &secMap = res.doc.sections[currentSection];
        if (!secMap.emplace(std::move(key), std::move(entry)).second) {
          res.ok = false;
          res.error = "error: duplicate key at " + origin;
          return res;
        }
      }
    }

    if (nl == std::string_view::npos)
      break;
    pos = nl + 1;
  }

  return res;
}

std::string defaultTuffTomlTemplate() {
  return "# tuff.toml —— TuffMC 引擎/性能配置（原版键请写在 server.properties）\n"
         "# 优先级：CLI > TUFF_* 环境变量 > 本文件 > server.properties > 26.1 默认值\n"
         "config_version = 1\n"
         "\n"
         "[paths]\n"
         "# 资产目录；留空按发现链查找：--assets > TUFF_ASSETS_DIR > <exe>/assets > <exe>/../share/tuffmc/assets > ./assets\n"
         "assets = \"\"\n"
         "# 备份输出目录（对齐原版 universe/../backups）\n"
         "backups = \"../backups\"\n"
         "\n"
         "[threads]\n"
         "# 0 = 自动（硬件线程数 - 2，最少 1）\n"
         "worldgen = 0          # WorldGenScheduler worker 数\n"
         "light = 1             # 每维度 LightService 后台线程数\n"
         "chunk_io = 1          # 每维度区块写回 I/O 线程\n"
         "network = 0           # 0 = auto, 1..64 = fixed, 网络收发线程\n"
         "\n"
         "[memory]\n"
         "allocator = \"jemalloc\"   # jemalloc | mimalloc | system（经 include/tuff/core/allocator.hpp 切换）\n"
         "\n"
         "[storage]\n"
         "region_compression = \"inherit\"  # inherit=跟随 server.properties 的 region-file-compression；deflate|lz4|none\n"
         "preserve_block_state_nbt = false\n"
         "autosave_interval_ticks = 6000  # 与原版自动保存间隔一致\n"
         "fsync = \"on-shutdown\"           # always | on-shutdown | never\n"
         "\n"
         "[backup]\n"
         "before_force_upgrade = true     # --forceUpgrade 前强制备份\n"
         "keep = 5                        # 保留最近 N 份\n"
         "\n"
         "[simulation]\n"
         "immediate_mob_removal = false       # Skip the regular mob death animation after drops\n"
         "\n"
         "[compat]\n"
         "properties_write_mode = \"preserve\"  # preserve=保留注释与未知键；vanilla=按原版 Properties.store 重写\n"
         "unknown_datapack_policy = \"read-only\" # read-only | refuse\n"
         "safe_mode = false                    # 等价 --safeMode：仅加载 vanilla 数据包\n"
         "\n"
         "[logging]\n"
         "level = \"info\"              # trace | debug | info | warn | error\n"
         "dir = \"logs\"\n"
         "rotate = \"daily\"            # 对齐原版 logs/YYYY-MM-DD-N.log.gz\n"
         "compress = true\n"
         "max_files = 30\n"
         "async = true\n"
         "\n"
         "[console]\n"
         "color = \"auto\"              # auto | always | never（非 TTY 自动关闭）\n"
         "line_editing = \"auto\"       # auto | on | off；Docker/管道下自动降级为逐行读取\n"
         "history_file = \".tuff_console_history\"\n"
         "\n"
         "[watchdog]\n"
         "# 0 = 跟随 server.properties 的 max-tick-time；-1 = 关闭\n"
         "max_tick_time_ms = 0\n"
         "\n"
         "[shutdown]\n"
         "# 优雅关服阶段超时秒数\n"
         "timeout_s = 60\n";
}

TuffTomlLoadResult parseTuffToml(std::string_view text,
                                 std::string_view sourceLabel) {
  TuffTomlLoadResult out;
  TomlParseResult parsed = parseTomlLite(text, sourceLabel);
  if (!parsed.ok) {
    out.ok = false;
    out.error = std::move(parsed.error);
    return out;
  }

  std::vector<std::pair<int, std::string>> lineWarnings;

  for (const auto &[section, entries] : parsed.doc.sections) {
    if (!isValidSectionName(section)) {
      std::string_view bestSec;
      std::size_t bestDist = std::numeric_limits<std::size_t>::max();
      for (std::string_view candidate : validSections()) {
        const std::size_t d = levenshteinDistance(section, candidate);
        if (d < bestDist) {
          bestDist = d;
          bestSec = candidate;
        }
      }
      out.ok = false;
      out.error = "error: unknown section '[" + section + "]' in " +
                  std::string(sourceLabel);
      if (!bestSec.empty() && bestDist <= 3) {
        out.error += "; did you mean '[" + std::string(bestSec) + "]'?";
      }
      return out;
    }

    for (const auto &[key, entry] : entries) {
      if (tuff::net::ServerProperties::isKnownVanillaKey(key)) {
        out.ok = false;
        out.error = "error: vanilla server.properties key '" + key +
                    "' is not allowed in " + entry.origin +
                    "; configure it in server.properties, TUFF_* env, or CLI "
                    "instead";
        return out;
      }

      const SchemaField *matched = nullptr;
      for (const SchemaField &f : tuffTomlSchema()) {
        if (f.section == section && f.key == key) {
          matched = &f;
          break;
        }
      }

      if (matched == nullptr) {
        std::string_view bestKey;
        std::size_t bestDist = std::numeric_limits<std::size_t>::max();
        for (const SchemaField &f : tuffTomlSchema()) {
          if (f.section != section)
            continue;
          const std::size_t d = levenshteinDistance(key, f.key);
          if (d < bestDist) {
            bestDist = d;
            bestKey = f.key;
          }
        }
        std::string warn = "WARN: unknown key '" + key + "' in ";
        warn += section.empty() ? "top-level" : ("[" + section + "]");
        warn += " at " + entry.origin;
        if (!bestKey.empty() && bestDist <= 3) {
          warn += "; did you mean '" + std::string(bestKey) + "'?";
        } else {
          warn += " (ignored)";
        }
        lineWarnings.emplace_back(entry.line, std::move(warn));
        continue;
      }

      const bool typeOk =
          (matched->type == ExpectedType::String && entry.asString() != nullptr) ||
          (matched->type == ExpectedType::Int64 && entry.asInt() != nullptr) ||
          (matched->type == ExpectedType::Bool && entry.asBool() != nullptr);
      if (!typeOk) {
        out.ok = false;
        out.error = "error: invalid type for '" +
                    (section.empty() ? key : (section + "." + key)) + "' at " +
                    entry.origin + " (expected " +
                    std::string(typeName(matched->type)) + ")";
        return out;
      }

      auto rangeFail = [&](std::string_view msg) {
        out.ok = false;
        out.error = "error: invalid value for '" +
                    (section.empty() ? key : (section + "." + key)) + "' at " +
                    entry.origin + ": " + std::string(msg);
      };

      if (section.empty() && key == "config_version") {
        if (*entry.asInt() != 1) {
          rangeFail("expected config_version = 1");
          return out;
        }
        out.config.configVersion = entry;
      } else if (section == "paths") {
        if (key == "assets")
          out.config.pathsAssets = entry;
        else if (key == "backups")
          out.config.pathsBackups = entry;
      } else if (section == "threads") {
        const std::int64_t v = *entry.asInt();
        if (key == "worldgen") {
          if (v < 0) {
            rangeFail("must be >= 0");
            return out;
          }
          out.config.threadsWorldgen = entry;
        } else if (key == "network") {
          if (v < 0 || v > 64) {
            rangeFail("must be in 0..64");
            return out;
          }
          out.config.threadsNetwork = entry;
        } else {
          if (v < 1) {
            rangeFail("must be >= 1");
            return out;
          }
          if (key == "light")
            out.config.threadsLight = entry;
          else if (key == "chunk_io")
            out.config.threadsChunkIo = entry;
        }
      } else if (section == "memory" && key == "allocator") {
        const std::string &v = *entry.asString();
        if (!inAllowedStrings(v, {"jemalloc", "mimalloc", "system"})) {
          rangeFail("must be one of jemalloc, mimalloc, system");
          return out;
        }
        out.config.memoryAllocator = entry;
      } else if (section == "storage") {
        if (key == "region_compression") {
          const std::string &v = *entry.asString();
          if (!inAllowedStrings(v, {"inherit", "deflate", "lz4", "none"})) {
            rangeFail("must be one of inherit, deflate, lz4, none");
            return out;
          }
          out.config.storageRegionCompression = entry;
        } else if (key == "preserve_block_state_nbt") {
          out.config.storagePreserveBlockStateNbt = entry;
        } else if (key == "autosave_interval_ticks") {
          if (*entry.asInt() < 0) {
            rangeFail("must be >= 0");
            return out;
          }
          out.config.storageAutosaveIntervalTicks = entry;
        } else if (key == "fsync") {
          const std::string &v = *entry.asString();
          if (!inAllowedStrings(v, {"always", "on-shutdown", "never"})) {
            rangeFail("must be one of always, on-shutdown, never");
            return out;
          }
          out.config.storageFsync = entry;
        }
      } else if (section == "backup") {
        if (key == "before_force_upgrade")
          out.config.backupBeforeForceUpgrade = entry;
        else if (key == "keep") {
          if (*entry.asInt() < 0) {
            rangeFail("must be >= 0");
            return out;
          }
          out.config.backupKeep = entry;
        }
      } else if (section == "simulation") {
        if (key == "immediate_mob_removal")
          out.config.immediateMobRemoval = entry;
      } else if (section == "compat") {
        if (key == "properties_write_mode") {
          const std::string &v = *entry.asString();
          if (!inAllowedStrings(v, {"preserve", "vanilla"})) {
            rangeFail("must be preserve or vanilla");
            return out;
          }
          out.config.compatPropertiesWriteMode = entry;
        } else if (key == "unknown_datapack_policy") {
          const std::string &v = *entry.asString();
          if (!inAllowedStrings(v, {"read-only", "refuse"})) {
            rangeFail("must be read-only or refuse");
            return out;
          }
          out.config.compatUnknownDatapackPolicy = entry;
        } else if (key == "safe_mode") {
          out.config.compatSafeMode = entry;
        }
      } else if (section == "logging") {
        if (key == "level") {
          const std::string &v = *entry.asString();
          if (!inAllowedStrings(v, {"trace", "debug", "info", "warn", "error"})) {
            rangeFail("must be one of trace, debug, info, warn, error");
            return out;
          }
          out.config.loggingLevel = entry;
        } else if (key == "dir") {
          out.config.loggingDir = entry;
        } else if (key == "rotate") {
          const std::string &v = *entry.asString();
          if (!inAllowedStrings(v, {"daily", "none"})) {
            rangeFail("must be daily or none");
            return out;
          }
          out.config.loggingRotate = entry;
        } else if (key == "compress") {
          out.config.loggingCompress = entry;
        } else if (key == "max_files") {
          if (*entry.asInt() < 0) {
            rangeFail("must be >= 0");
            return out;
          }
          out.config.loggingMaxFiles = entry;
        } else if (key == "async") {
          out.config.loggingAsync = entry;
        }
      } else if (section == "console") {
        if (key == "color") {
          const std::string &v = *entry.asString();
          if (!inAllowedStrings(v, {"auto", "always", "never"})) {
            rangeFail("must be auto, always, or never");
            return out;
          }
          out.config.consoleColor = entry;
        } else if (key == "line_editing") {
          const std::string &v = *entry.asString();
          if (!inAllowedStrings(v, {"auto", "on", "off"})) {
            rangeFail("must be auto, on, or off");
            return out;
          }
          out.config.consoleLineEditing = entry;
        } else if (key == "history_file") {
          out.config.consoleHistoryFile = entry;
        }
      } else if (section == "watchdog" && key == "max_tick_time_ms") {
        if (*entry.asInt() < -1) {
          rangeFail("must be >= -1");
          return out;
        }
        out.config.watchdogMaxTickTimeMs = entry;
      } else if (section == "shutdown" && key == "timeout_s") {
        if (*entry.asInt() < 1) {
          rangeFail("must be >= 1");
          return out;
        }
        out.config.shutdownTimeoutS = entry;
      }
    }
  }

  std::sort(lineWarnings.begin(), lineWarnings.end(),
            [](const auto &a, const auto &b) { return a.first < b.first; });
  out.warnings.reserve(lineWarnings.size());
  for (auto &[line, msg] : lineWarnings) {
    out.warnings.push_back(std::move(msg));
  }

  out.config.raw = std::move(parsed.doc);
  return out;
}

TuffTomlLoadResult loadTuffToml(const std::filesystem::path &path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    TuffTomlLoadResult out;
    out.ok = false;
    out.error = "error: cannot open tuff.toml at '" + path.string() + "'";
    return out;
  }
  std::ostringstream buf;
  buf << in.rdbuf();
  const std::string label =
      path.filename().empty() ? path.string() : path.filename().string();
  return parseTuffToml(buf.str(), label);
}

TuffTomlLoadResult loadOrCreateTuffToml(const std::filesystem::path &path) {
  std::error_code ec;
  if (std::filesystem::exists(path, ec) && !ec) {
    return loadTuffToml(path);
  }
  const auto parent = path.parent_path();
  if (!parent.empty()) {
    std::filesystem::create_directories(parent, ec);
    if (ec) {
      TuffTomlLoadResult out;
      out.ok = false;
      out.error = "error: cannot create directory for '" + path.string() +
                  "': " + ec.message();
      return out;
    }
  }
  const std::string tmpl = defaultTuffTomlTemplate();
  const auto tmp =
      path.parent_path() / (path.filename().string() + ".tmp");
  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    if (!out) {
      TuffTomlLoadResult res;
      res.ok = false;
      res.error = "error: cannot write tuff.toml at '" + path.string() + "'";
      return res;
    }
    out.write(tmpl.data(), static_cast<std::streamsize>(tmpl.size()));
    out.flush();
    if (!out) {
      TuffTomlLoadResult res;
      res.ok = false;
      res.error = "error: failed flushing tuff.toml at '" + path.string() + "'";
      return res;
    }
  }
  std::filesystem::rename(tmp, path, ec);
  if (ec) {
    std::filesystem::remove(tmp, ec);
    TuffTomlLoadResult res;
    res.ok = false;
    res.error = "error: cannot place tuff.toml at '" + path.string() + "'";
    return res;
  }
  const std::string label =
      path.filename().empty() ? path.string() : path.filename().string();
  return parseTuffToml(tmpl, label);
}

} // namespace tuff::server::config
