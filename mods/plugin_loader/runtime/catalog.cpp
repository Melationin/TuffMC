#include "catalog.hpp"

#include <algorithm>
#include <array>
#include <bitset>
#include <charconv>
#include <fstream>
#include <set>
#include <stdexcept>
#include <utility>

namespace tuff::plugin {
namespace {
namespace fs = std::filesystem;
using View = std::string_view;
using Version = std::array<std::uint32_t, 3>;
using Versions = std::map<std::string, std::string>;
constexpr std::size_t maxPackages = 256;
constexpr std::size_t maxManifest = 64 * 1024;
constexpr std::size_t maxLibrary = 128 * 1024 * 1024;
constexpr std::size_t maxBatch = 512 * 1024 * 1024;

void check(bool ok, View message) {
  if (!ok)
    throw std::runtime_error(std::string(message));
}

bool letter(char c) { return c >= 'a' && c <= 'z'; }
bool digit(char c) { return c >= '0' && c <= '9'; }

bool identifier(View id) {
  if (id.empty() || id.size() > 128)
    return false;
  bool first = true;
  for (char c : id) {
    if (first && !letter(c))
      return false;
    if (!letter(c) && !digit(c) && c != '_' && c != '-' && c != '.')
      return false;
    first = c == '.';
  }
  return !first;
}

View trim(View s) {
  const auto start = s.find_first_not_of(" \t");
  return start == View::npos ? View{} : s.substr(start, s.find_last_not_of(" \t") - start + 1);
}

std::uint32_t number(View s) {
  check(!s.empty() && (s.size() == 1 || s.front() != '0'), "expected canonical unsigned integer");
  std::uint32_t value{};
  auto [end, error] = std::from_chars(s.data(), s.data() + s.size(), value);
  check(error == std::errc{} && end == s.data() + s.size(), "invalid unsigned integer");
  return value;
}

Version version(View s) {
  Version out{};
  for (int i = 0; i < 2; ++i) {
    auto dot = s.find('.');
    check(dot != View::npos, "expected x.y.z");
    out[i] = number(s.substr(0, dot));
    s.remove_prefix(dot + 1);
  }
  out[2] = number(s);
  return out;
}

bool matches(View spec, Version actual) {
  if (!spec.starts_with(">="))
    return version(spec) == actual;
  spec.remove_prefix(2);
  auto split = spec.find(" <");
  check(split != View::npos, "expected >=x.y.z <x.y.z");
  auto low = version(spec.substr(0, split));
  auto high = version(spec.substr(split + 2));
  check(low < high, "empty dependency interval");
  return low <= actual && actual < high;
}

std::string quotedValue(View s) {
  check(s.size() >= 2 && s.front() == '"' && s.back() == '"', "expected double quoted string");
  s = s.substr(1, s.size() - 2);
  check(s.find_first_of("\"\\") == View::npos, "unsupported escape or quote");
  return std::string(s);
}

std::vector<std::string> capabilities(View s) {
  check(s.starts_with('[') && s.ends_with(']'), "expected capability array");
  s = trim(s.substr(1, s.size() - 2));
  std::vector<std::string> out;
  while (!s.empty()) {
    auto comma = s.find(',');
    auto cap = quotedValue(trim(s.substr(0, comma)));
    auto at = cap.find('@');
    check(at != View::npos && identifier(View(cap).substr(0, at)) &&
              number(View(cap).substr(at + 1)) > 0, "invalid capability");
    check(out.size() < 256, "too many capabilities");
    out.push_back(std::move(cap));
    if (comma == View::npos)
      break;
    s = trim(s.substr(comma + 1));
  }
  return out;
}

void validatePath(View path, View suffix) {
  check(path.size() <= 512 && path.ends_with(suffix), "invalid platform library");
  for (;;) {
    auto slash = path.find('/');
    auto part = path.substr(0, slash);
    check(!part.empty() && part.front() != '.' && part.back() != '.' &&
              std::ranges::all_of(part, [](char c) {
                return letter(c) || (c >= 'A' && c <= 'Z') || digit(c) ||
                       c == '_' || c == '-' || c == '.';
              }), "unsafe library path");
    if (slash == View::npos)
      break;
    path.remove_prefix(slash + 1);
  }
}

// Schema 1 uses single-line values, unescaped strings and quoted dependency IDs.
void parse(Package &p, View text) {
  View section;
  std::set<View> sections;
  std::set<std::pair<View, View>> keys;
  while (!text.empty()) {
    auto nl = text.find('\n');
    auto line = text.substr(0, nl);
    text = nl == View::npos ? View{} : text.substr(nl + 1);
    if (line.ends_with('\r'))
      line.remove_suffix(1);
    check(std::ranges::none_of(line, [](unsigned char c) {
      return (c < 32 && c != '\t') || c == 127;
    }), "control byte in manifest");
    line = trim(line.substr(0, line.find('#')));
    if (line.empty())
      continue;
    if (line.front() == '[') {
      check(line == "[plugin]" || line == "[library]" || line == "[dependencies]" ||
                line == "[optional_dependencies]", "unknown table");
      check(sections.insert(line).second, "duplicate table");
      section = line;
      continue;
    }
    auto eq = line.find('=');
    check(!section.empty() && eq != View::npos, "expected table and assignment");
    auto key = trim(line.substr(0, eq));
    auto value = trim(line.substr(eq + 1));
    check(keys.emplace(section, key).second, "duplicate key");
    if (section == "[plugin]") {
      if (key == "schema")
        check(number(value) == 1, "unknown schema");
      else if (key == "id")
        check(quotedValue(value) == p.id, "directory and plugin id disagree");
      else if (key == "version") {
        p.version = quotedValue(value);
        version(p.version);
      } else if (key == "abi_major")
        p.abiMajor = number(value);
      else if (key == "min_abi_minor")
        p.minMinor = number(value);
      else if (key == "requires")
        p.required = capabilities(value);
      else if (key == "optional")
        p.optional = capabilities(value);
      else
        throw std::runtime_error("unknown plugin key");
    } else if (section == "[library]") {
      auto path = quotedValue(value);
      if (key == "linux_x86_64") {
        validatePath(path, ".so");
        p.library.path = p.manifest.path.parent_path() / path;
      } else {
        check(key == "windows_x86_64", "unknown platform");
        validatePath(path, ".dll");
      }
    } else {
      auto id = quotedValue(key);
      auto spec = quotedValue(value);
      check(validId(id) && !p.constraints.contains(id) && !p.optionalConstraints.contains(id),
            "invalid or repeated dependency");
      matches(spec, {}); // Validate even absent optional dependencies.
      check(p.constraints.size() + p.optionalConstraints.size() < maxPackages, "too many dependencies");
      (section == "[dependencies]" ? p.constraints : p.optionalConstraints).emplace(id, spec);
    }
  }
  for (View key : {"schema", "id", "version", "abi_major", "min_abi_minor"})
    check(keys.contains({"[plugin]", key}), "missing plugin field");
  check(!p.library.path.empty(), "missing linux_x86_64");
  std::set<View> seen;
  for (const auto *list : {&p.required, &p.optional})
    for (const auto &cap : *list)
      check(seen.insert(cap).second, "duplicate capability");
  for (const auto &[id, spec] : p.constraints)
    p.dependencies.push_back(id);
}

CandidateFile inspect(const fs::path &path) {
  fs::path current;
  for (const auto &component : path.parent_path()) {
    current /= component;
    check(fs::is_directory(fs::symlink_status(current)), "missing or linked directory");
  }
  check(fs::is_regular_file(fs::symlink_status(path)) && fs::hard_link_count(path) == 1,
        "expected a regular file with one link: " + path.string());
  return {path, fs::file_size(path), fs::last_write_time(path),
          fs::last_write_time(path.parent_path())};
}

template<class Buffer>
void stage(CandidateFile &file, Buffer &buffer, std::size_t limit) {
  file = inspect(file.path);
  check(file.size && file.size <= limit, "empty or oversized file: " + file.path.string());
  std::ifstream stream(file.path, std::ios::binary);
  check(stream.is_open(), "cannot open " + file.path.string());
  buffer.resize(file.size);
  stream.read(reinterpret_cast<char *>(buffer.data()), static_cast<std::streamsize>(file.size));
  check(stream.good() && stream.peek() == std::char_traits<char>::eof() && !stream.bad() &&
            inspect(file.path) == file, "file changed during preparation: " + file.path.string());
}

using Packages = std::map<std::string, Package>;
using Edges = std::map<std::string, std::set<std::string>>;

class Resolver {
  const Versions &active;
  fs::path root;
  std::set<std::string> names, aliases, visiting;
  Packages packages;

  void visit(const std::string &id, View constraint) {
    try {
      if (auto it = active.find(id); it != active.end()) {
        if (!constraint.empty())
          check(matches(constraint, version(it->second)), "incompatible active version " + it->second);
        return;
      }
      check(!visiting.contains(id), "hard dependency cycle");
      auto [entry, inserted] = packages.try_emplace(id);
      auto &p = entry->second;
      if (inserted) {
        check(packages.size() <= maxPackages, "too many packages");
        check(names.contains(id) && !aliases.contains(id), "missing or aliased package");
        p.id = id;
        p.manifest.path = root / id / "plugin.toml";
        std::string text;
        stage(p.manifest, text, maxManifest);
        parse(p, text);
      }
      if (!constraint.empty())
        check(matches(constraint, version(p.version)), "incompatible package version " + p.version);
      if (inserted) {
        visiting.insert(id);
        for (const auto &[dep, spec] : p.constraints)
          visit(dep, spec);
        visiting.erase(id);
      }
    } catch (const std::runtime_error &e) {
      throw std::runtime_error(id + " -> " + e.what());
    }
  }

  Edges orderEdges() {
    // Keep the transitive closure in bounded rows, avoiding a DFS per hint
    // when many plugins declare one another as optional providers.
    std::map<std::string, std::size_t> index;
    for (const auto &[id, p] : packages)
      index.emplace(id, index.size());
    std::vector<std::bitset<maxPackages>> reachable(packages.size());
    Edges edges;
    auto add = [&](const std::string &id, const std::string &dep) {
      const auto from = index.at(id), to = index.at(dep);
      if (from == to || reachable[to][from])
        return false;
      edges.at(id).insert(dep);
      if (!reachable[from][to]) {
        auto added = reachable[to];
        added.set(to);
        reachable[from] |= added;
        for (auto &row : reachable)
          if (row[from])
            row |= added;
      }
      return true;
    };
    for (const auto &[id, p] : packages) {
      edges.try_emplace(id);
      for (const auto &dep : p.dependencies)
        if (packages.contains(dep))
          check(add(id, dep), "hard dependency cycle");
    }
    // Consider hints in (consumer, provider) order. Never drop a hard edge.
    for (auto &[id, p] : packages) {
      for (const auto &[dep, spec] : p.optionalConstraints) {
        auto provider = packages.find(dep);
        if (provider == packages.end() || !matches(spec, version(provider->second.version)))
          continue;
        if (!add(id, dep))
          p.warnings.push_back("ignored cyclic optional dependency " + dep);
      }
    }
    return edges;
  }

public:
  Resolver(const Versions &enabled, const fs::path &dir) : active(enabled), root(fs::absolute(dir)) {
    fs::path current;
    for (const auto &part : root) {
      current /= part;
      check(fs::is_directory(fs::symlink_status(current)), "missing or linked plugins root");
    }
    // Index names only. Never open unrelated manifests or follow directory entries.
    for (const auto &entry : fs::directory_iterator(root)) {
      auto name = entry.path().filename().string();
      auto folded = name;
      for (auto &c : folded)
        if (c >= 'A' && c <= 'Z')
          c += 'a' - 'A';
      if (!validId(folded))
        continue;
      (name == folded ? names : aliases).insert(folded);
    }
  }

  std::vector<Package> resolve(const std::set<std::string> &ids) {
    for (const auto &id : ids)
      visit(id, {});
    auto edges = orderEdges();
    std::vector<Package> result;
    result.reserve(packages.size());
    std::size_t remaining = maxBatch;
    while (!edges.empty()) {
      auto ready = std::ranges::find_if(edges, [](const auto &entry) { return entry.second.empty(); });
      check(ready != edges.end(), "dependency cycle");
      auto &p = packages.at(ready->first);
      stage(p.library, p.image, std::min(remaining, maxLibrary));
      remaining -= p.image.size();
      result.push_back(std::move(p));
      for (auto &[id, needs] : edges)
        needs.erase(ready->first);
      edges.erase(ready);
    }
    return result;
  }
};
} // namespace

bool validId(std::string_view id) {
  auto prefix = id.substr(0, id.find('.'));
  return identifier(id) && prefix != "tuff" && prefix != "minecraft" &&
         prefix != "plugin_loader" && prefix != "data" && prefix != "staging" &&
         prefix != "plugins" && prefix != "updates";
}

std::vector<Package> prepare(const std::filesystem::path &pluginsRoot,
                             const std::vector<std::string> &ids,
                             const std::map<std::string, std::string> &active) {
  std::set<std::string> requested;
  for (const auto &id : ids)
    check(validId(id) && requested.insert(id).second, "invalid or duplicate plugin id");
  for (const auto &[id, value] : active)
    requested.erase(id);
  if (requested.empty())
    return {};
  check(requested.size() <= maxPackages, "too many requested plugins");
  return Resolver(active, pluginsRoot).resolve(requested);
}

void revalidate(const Package &p) {
  check(inspect(p.manifest.path) == p.manifest && inspect(p.library.path) == p.library &&
            p.image.size() == p.library.size, "candidate changed: " + p.id);
}
} // namespace tuff::plugin
