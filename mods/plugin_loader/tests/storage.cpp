#include "../runtime/storage.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string_view>
#include <unistd.h>

namespace {
namespace fs = std::filesystem;
using tuff::plugin::Storage;

struct Temp {
  fs::path root = fs::temp_directory_path() / ("tuff-storage-" + std::to_string(std::random_device{}()));
  Temp() {
    if (!fs::create_directory(root)) throw std::runtime_error("temp creation");
  }
  ~Temp() {
    std::error_code ec;
    fs::remove_all(root, ec);
  }
};

void check(bool ok, const char *why) {
  if (!ok) throw std::runtime_error(why);
}

void rejects(auto action, std::string_view detail = {}) {
  try {
    action();
  } catch (const std::exception &e) {
    check(std::string_view(e.what()).find(detail) != std::string_view::npos, e.what());
    return;
  }
  throw std::runtime_error("unexpected success");
}

TpString str(std::string_view s) { return {s.data(), static_cast<uint32_t>(s.size())}; }

std::string read(const fs::path &file) {
  std::ifstream input(file, std::ios::binary);
  check(input.good(), "missing file");
  return {std::istreambuf_iterator<char>(input), {}};
}

void run() {
  Temp tmp;
  const auto root = tmp.root / "plugin-data";
  const std::string id = "demo.test";
  const auto dir = root / id, config = dir / "config.toml", data = dir / "data.db";
  const auto key = str("region");
  uint32_t n{};
  char buffer[64]{};
  auto setting = [&](Storage &s) {
    n = sizeof buffer;
    check(s.config(str("active"), str("true"), buffer, &n) == TP_OK, "config");
    return std::string(buffer, n);
  };
  auto get = [&](Storage &s) {
    n = sizeof buffer;
    check(s.get(key, buffer, &n) == TP_OK, "read");
    return std::string(buffer, n);
  };

  rejects([&] { Storage bad(tmp.root, "../bad"); });
  Storage cold(tmp.root, "demo.cold", true);
  check(setting(cold) == "true" && cold.put(key, str("bad")) == TP_DENIED && !fs::exists(root),
        "candidate wrote to disk");
  cold.reload();
  cold.commit();
  check(cold.put(key, str("cold")) == TP_OK, "cold commit");
  cold.reload();
  check(setting(cold) == "true" && get(cold) == "cold", "cold reload");
  Storage store(tmp.root, id);
  check(setting(store) == "true" && read(config).find("active = true") != std::string::npos, "default");
  n = sizeof buffer;
  check(store.config(str("count"), str("3"), buffer, &n) == TP_OK, "integer default");
  std::ofstream(config) << "schema = 1\nactive = false\ncount = 2\n";
  check(setting(store) == "true", "implicit reload");
  store.reload();
  check(setting(store) == "false", "reload");
  for (auto row : {"count = '2'", "count = false", "count = 1.4", "active = false", "schema = 1", "typo = true"}) {
    std::ofstream(config) << "schema = 1\nactive = true\n" << row << '\n';
    rejects([&] { store.reload(); }, "config.toml:3");
    check(setting(store) == "false", "failed reload changed config");
  }
  std::ofstream(config) << "schema = 1\nactive = 'true'\n";
  rejects([&] { Storage bad(tmp.root, id); setting(bad); }, "config.toml:2 active");
  std::ofstream(config) << "schema = 1\nactive = false\n";
  check(store.get(key, buffer, &n) == TP_NOT_LOADED, "absent");
  check(store.put(str("empty"), {}) == TP_OK, "empty value");
  n = sizeof buffer;
  check(store.get(str("empty"), buffer, &n) == TP_OK && n == 0, "empty read");
  check(store.put(key, str(std::string(65537, 'x'))) == TP_INVALID, "oversized value");
  for (auto bad : {"", "..", "/etc", "../other", "a\\b", "a/b", "a..b"}) {
    check(store.get(str(bad), buffer, &n) == TP_INVALID &&
          store.put(str(bad), key) == TP_INVALID &&
          store.config(str(bad), key, buffer, &n) == TP_INVALID, "unsafe key");
  }
  check(store.put(key, {nullptr, 1}) == TP_INVALID && store.get(key, buffer, nullptr) == TP_INVALID,
        "bad ABI arguments");
  const std::string first("x\0\ny", 4);
  check(store.put(key, str(first)) == TP_OK, "first write");
  check(store.get(key, nullptr, &n) == TP_SHORT && n == first.size(), "size query");
  buffer[0] = 'z';
  n = 1;
  check(store.get(key, buffer, &n) == TP_SHORT && buffer[0] == 'z' && n == first.size(), "short read");
  Storage candidate(tmp.root, id, true);
  check(get(candidate) == first && candidate.put(key, str("two")) == TP_DENIED, "read-only");
  candidate.commit();
  check(candidate.put(key, str("two")) == TP_OK, "commit");
  check(store.put(key, str("stale")) == TP_CONFLICT, "stale overwrite");
  Storage restart(tmp.root, id);
  check(get(restart) == "two", "restart");
  Storage other(tmp.root, "demo.other");
  check(other.get(key, buffer, &n) == TP_NOT_LOADED, "private namespace");
  const auto original = read(data);
  const auto obstruction = dir / ("data.db.tmp." + std::to_string(::getpid()));
  fs::create_directory(obstruction);
  rejects([&] { restart.put(key, str("three")); });
  check(read(data) == original && get(restart) == "two", "failed write changed state");
  fs::remove(obstruction);
  check(restart.put(key, str("three")) == TP_OK && read(dir / "data.db.bak") == original, "backup");
  std::ofstream(data) << "TUFF-DATA 0\n";
  rejects([&] { Storage old(tmp.root, id); }, "version");
  rejects([&] { restart.put(key, str("four")); }, "version");
  check(read(data) == "TUFF-DATA 0\n" && read(dir / "data.db.bak") == original, "old version lost");
  std::ofstream(data) << "TUFF-DATA 1\nregion 7\ntr";
  Storage preview(tmp.root, id, true);
  check(get(preview) == "two" && read(data) != original, "candidate repaired data");
  Storage recovered(tmp.root, id);
  check(get(recovered) == "two" && read(data) == original, "recovery");
  fs::remove(data);
  Storage missing(tmp.root, id);
  check(get(missing) == "two", "missing primary");
  fs::create_directory_symlink(dir, root / "alias");
  rejects([&] { Storage alias(tmp.root, "alias"); });
  fs::rename(config, dir / "old");
  fs::create_symlink(dir / "old", config);
  rejects([&] { recovered.reload(); });
  fs::remove(config);
  fs::create_hard_link(dir / "old", config);
  rejects([&] { recovered.reload(); });
  fs::remove(data);
  fs::create_symlink(dir / "old", data);
  rejects([&] { recovered.put(key, str("bad")); });
  check(read(dir / "old") == "schema = 1\nactive = false\n", "link target changed");
}
} // namespace

int main() {
  try {
    run();
    std::cout << "plugin storage passed\n";
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
