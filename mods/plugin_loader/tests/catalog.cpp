#include "../runtime/catalog.hpp"

#include <chrono>
#include <fstream>
#include <iostream>
#include <random>
#include <stdexcept>


namespace {
namespace fs = std::filesystem;
using namespace tuff::plugin;
using Strings = std::vector<std::string>;

void require(bool ok, const std::string &message) {
  if (!ok)
    throw std::runtime_error(message);
}

void rejects(auto action, std::string_view reason = {}) {
  try {
    action();
  } catch (const std::runtime_error &e) {
    require(std::string_view(e.what()).find(reason) != std::string_view::npos, e.what());
    return;
  }
  throw std::runtime_error("expected rejection: " + std::string(reason));
}

struct Temp {
  fs::path root = fs::temp_directory_path() / ("tuff-catalog-" + std::to_string(std::random_device{}()));
  Temp() { require(fs::create_directory(root), "temp creation"); }
  ~Temp() {
    std::error_code ec;
    fs::remove_all(root, ec);
  }
};

void write(const fs::path &file, const std::string &bytes) {
  fs::create_directories(file.parent_path());
  std::ofstream stream(file, std::ios::binary);
  stream << bytes;
  stream.close();
  require(stream.good(), "write failed");
}

std::string manifest(const std::string &id, const std::string &path = "bin/linux-x86_64/test.so") {
  return "# schema example\r\n[plugin]\nid = \"" + id + "\"\n" + R"(schema = 1
version = "1.2.0"
abi_major = 1
min_abi_minor = 0
requires = ["player.read@1", "world.read_loaded@1", "block.break.before@1"]
optional = ["message.send@1"] # optional capability
[library]
windows_x86_64 = "bin/windows-x86_64/test.dll"
linux_x86_64 = ")" + path + "\"\n";
}

void install(const fs::path &root, const std::string &id, const std::string &deps = {}) {
  write(root / id / "plugin.toml", manifest(id) + deps);
  write(root / id / "bin/linux-x86_64/test.so", std::string("a\0b", 3));
}

Strings order(const std::vector<Package> &packages) {
  Strings out;
  for (const auto &p : packages)
    out.push_back(p.id);
  return out;
}

void syntax() {
  Temp t;
  auto dir = t.root / "demo.dig_guard";
  auto file = dir / "plugin.toml";
  install(t.root, "demo.dig_guard");
  auto load = [&] { return prepare(t.root, {"demo.dig_guard"}, {}); };
  auto p = load().at(0);
  require(p.version == "1.2.0" && p.abiMajor == 1 && !p.minMinor &&
          p.required.size() == 3 && p.optional == Strings{"message.send@1"} &&
          p.image == std::vector<unsigned char>{'a', 0, 'b'}, "manifest/image");
  revalidate(p);
  for (auto id : {"", ".", "../a", "a..b", "a.", "a/b", "a\\b", "Demo", "tuff.core",
                  "minecraft", "data", "staging", "a:b", "a b", "a.#"}) {
    require(!validId(id), id);
    rejects([&] { prepare(t.root, {id}, {{id, "1.2.0"}}); }, "invalid");
  }
  rejects([&] { prepare(t.root, {"a", "a"}, {}); }, "duplicate");
  for (auto [before, after] : std::vector<std::pair<std::string, std::string>>{
           {"schema = 1", "schema = 2"}, {"schema = 1", "schema=1\nschema=1"},
           {"schema = 1", "schema=1\nunknown=0"}, {"abi_major = 1", "abi_major = 4294967296"},
           {"min_abi_minor = 0", ""}, {"demo.dig_guard", "other"},
           {"linux_x86_64", "linux_arm64"}, {"1.2.0", "1.2.0-beta"}, {"1.2.0", "1.2"},
           {"message.send@1", "player.read@1"}, {"player.read@1", "player.read"},
           {"[library]", "[library]\n[library]"}, {"schema = 1", "schema = -1"}}) {
    auto text = manifest("demo.dig_guard");
    text.replace(text.find(before), before.size(), after);
    write(file, text);
    rejects(load);
  }
  for (auto path : {"/tmp/a.so", "../a.so", "C:/a.so", "bin\\a.so", "bin//a.so",
                    "./a.so", "bin/../a.so", "bin/test.dll", "a.so.part"}) {
    write(file, manifest("demo.dig_guard", path));
    rejects(load, std::string_view(path).find('\\') != std::string_view::npos ? "escape" : "library");
  }
  write(file, manifest("demo.dig_guard") + "#" + std::string(65536, 'x'));
  rejects(load, "oversized");
  write(file, manifest("demo.dig_guard"));
  fs::resize_file(p.library.path, 129ULL << 20);
  rejects(load, "oversized");
}

void graph() {
  Temp t;
  auto root = t.root;
  write(root / "broken/plugin.toml", "not a manifest");
  write(root / "a.partial/plugin.toml", manifest("a"));
  install(root, "a", "[dependencies]\n\"c\"=\"1.2.0\"\n\"b\"=\">=1.2.0 <2.0.0\"");
  install(root, "b", "[dependencies]\n\"d\"=\"1.2.0\"");
  install(root, "c", "[dependencies]\n\"d\"=\"1.2.0\"");
  install(root, "d");
  install(root, "e");
  auto batch = prepare(root, {"e", "a"}, {});
  require(order(batch) == Strings{"d", "b", "c", "a", "e"} &&
          batch[3].dependencies == Strings{"b", "c"}, "diamond/tie");
  require(prepare(root / "absent", {"a"}, {{"a", "1.0.0"}}).empty(), "already active");
  fs::remove_all(root / "d");
  auto load = [&] { return prepare(root, {"a"}, {}); };
  rejects(load, "a -> b -> d");
  require(order(prepare(root, {"a"}, {{"d", "1.2.0"}})) == Strings{"b", "c", "a"}, "active");
  rejects([&] { prepare(root, {"a"}, {{"b", "2.0.0"}}); }, "incompatible active");
  install(root, "d", "[dependencies]\n\"a\"=\"1.2.0\"");
  rejects(load, "a -> b -> d -> a");
  install(root, "d");
  install(root, "c", "[dependencies]\n\"d\"=\"1.1.0\"");
  rejects(load, "a -> c -> d");
  for (auto spec : {"*", "1", ">=1.2.0", ">=2.0.0 <1.0.0", "1.2.0 || 2.0.0"}) {
    install(root, "a", std::string("[optional_dependencies]\n\"missing\"=\"") + spec + "\"");
    rejects(load);
  }
  install(root, "a", "[optional_dependencies]\n\"b\"=\"1.2.0\"\n\"broken\"=\"1.2.0\"");
  install(root, "b", "[optional_dependencies]\n\"a\"=\"1.2.0\"");
  require(order(load()) == Strings{"a"}, "optional must not pull packages");
  auto soft = prepare(root, {"b", "a"}, {});
  require(order(soft) == Strings{"b", "a"} && soft[0].warnings.size() == 1 &&
          soft[1].dependencies.empty(), "soft cycle");
  install(root, "b", "[dependencies]\n\"a\"=\"1.2.0\"");
  require(order(prepare(root, {"b"}, {})) == Strings{"a", "b"}, "hard edge wins");
  install(root, "b", "[dependencies]\n\"c\"=\"1.2.0\"");
  install(root, "c", "[dependencies]\n\"a\"=\"1.2.0\"");
  auto mixed = prepare(root, {"b"}, {});
  require(order(mixed) == Strings{"a", "c", "b"} && mixed.front().warnings.size() == 1,
          "transitive hard path must override hint");
  install(root, "a", "[dependencies]\n\"b\"=\"1.2.0\"\n\"b\"=\"1.2.0\"");
  rejects(load, "duplicate");
}

void files() {
  Temp t;
  auto root = t.root / "plugins";
  install(root, "a");
  auto load = [&] { return prepare(root, {"a"}, {}).at(0); };
  auto p = load();
  auto lib = p.library.path;
  auto file = p.manifest.path;
  auto outside = t.root / "outside";
  write(outside, "xyz");
  fs::last_write_time(outside, p.library.modified);
  // Give the parent a distinct timestamp even on coarse filesystems.
  fs::last_write_time(lib.parent_path(), p.library.directoryModified - std::chrono::hours(1));
  p = load();
  fs::rename(outside, lib);
  rejects([&] { revalidate(p); }, "changed");
  require(p.image.front() == 'a', "staged bytes must remain immutable");
  p = load();
  write(file, manifest("a") + "# edited");
  rejects([&] { revalidate(p); });
  fs::create_hard_link(lib, outside);
  rejects(load);
  fs::remove(lib);
  fs::create_symlink(outside, lib);
  rejects(load);
  fs::remove(lib);
  fs::rename(root / "a/bin", t.root / "bin");
  write(t.root / "bin/linux-x86_64/test.so", "abc");
  fs::create_directory_symlink(t.root / "bin", root / "a/bin");
  rejects(load);
  fs::remove(root / "a/bin");
  fs::rename(t.root / "bin", root / "a/bin");
  fs::rename(file, t.root / "manifest");
  fs::create_symlink(t.root / "manifest", file);
  rejects(load);
  fs::remove(file);
  fs::rename(t.root / "manifest", file);
  fs::create_directory(root / "A");
  rejects(load, "aliased");
  fs::remove(root / "A");
  fs::rename(root / "a", t.root / "a");
  fs::create_directory_symlink(t.root / "a", root / "a");
  rejects(load);
  fs::create_directory_symlink(root, t.root / "link");
  rejects([&] { prepare(t.root / "link", {"a"}, {}); }, "linked plugins root");
}
} // namespace

int main() try {
  syntax();
  graph();
  files();
  std::cout << "catalog: syntax, graph, files passed\n";
} catch (const std::exception &e) {
  std::cerr << e.what() << '\n';
  return 1;
}
