#include "runtime/library.hpp"

#include <cstdlib>
#include <dlfcn.h>
#include <fcntl.h>
#include <fstream>
#include <iostream>
#include <iterator>
#include <link.h>
#include <sys/resource.h>
#include <stdexcept>

using namespace tuff::plugin;

namespace {
void require(bool ok, const char *message) {
  if (!ok)
    throw std::logic_error(message);
}

int countImages(dl_phdr_info *info, std::size_t, void *data) {
  std::string_view path(info->dlpi_name);
  constexpr std::string_view prefix = "/proc/self/fd/";
  if (!path.starts_with(prefix))
    return 0;
  const int fd = std::atoi(info->dlpi_name + prefix.size());
  constexpr int seals = F_SEAL_WRITE | F_SEAL_GROW | F_SEAL_SHRINK | F_SEAL_SEAL;
  if (fcntl(fd, F_GET_SEALS) != seals || fcntl(fd, F_GETFD) != FD_CLOEXEC)
    return 1;
  ++*static_cast<int *>(data);
  return 0;
}

void resident(int expected) {
  int count = 0;
  require(dl_iterate_phdr(countImages, &count) == 0, "unsealed or closed fd");
  require(count == expected, "unexpected resident image count");
  require(!dlsym(RTLD_DEFAULT, "tuff_plugin_query_v1"), "entry leaked to global scope");
}

Package package(const char *path) {
  Package p;
  p.id = "demo";
  p.version = "1.0.0";
  p.abiMajor = TP_ABI_MAJOR;
  p.minMinor = TP_ABI_MINOR;
  p.required = {"player.read@1", "world.read_loaded@1", "message.send@1",
                "command@1", "scheduler@1", "log@1"};
  p.optional = {"log@2"};
  p.library.path = "/must/not/reopen.so";
  std::ifstream file(path, std::ios::binary);
  require(file.good(), "missing fixture");
  p.image.assign(std::istreambuf_iterator<char>(file), {});
  return p;
}

void reject(const Package &p, std::string_view reason) {
  try {
    Library bad(p);
  } catch (const std::runtime_error &error) {
    if (std::string_view(error.what()).find(reason) != std::string_view::npos)
      return;
    throw;
  }
  throw std::logic_error("unexpected success");
}

void exercise(const Package &p) {
  Library library(p);
  const auto &d = library.descriptor();
  require(std::string_view(d.id.data, d.id.size) == "demo" && d.id.data != p.id.data() &&
          std::string_view(d.version.data, d.version.size) == "1.0.0", "wrong metadata");
  TpHost host{};
  host.header = {TP_ABI_MAJOR, TP_ABI_MINOR, sizeof(TpHost)};
  void *instance = nullptr;
  require(d.create(&host, &instance) == TP_OK && instance, "SDK create");
  require(d.load(instance) == TP_OK && d.enable(instance) == TP_OK &&
          d.disable(instance) == TP_OK, "SDK lifecycle");
  d.destroy(instance);
}
} // namespace

int main(int argc, char **argv) try {
  require(argc == 5, "usage: host CASE IMAGE ERROR MAPPED");
  const std::string_view test(argv[1]);
  require(setenv("LIBRARY_CASE", argv[1], 1) == 0, "setenv");
  auto p = package(argv[2]);
  for (const auto &capability : p.required)
    require(supports(capability), "missing capability");
  require(!supports("") && !supports("Log@1") && !supports("log@2") &&
          !supports("log") && !supports("world.read@1") &&
          !supports(std::string_view("log@1\0", 6)), "inexact capability");

  if (test == "catalog") {
    auto packages = prepare(std::filesystem::absolute("plugins"), {"demo"}, {});
    auto &candidate = packages.at(0);
    revalidate(candidate);
    // Even a path to a different, invalid library must not override the snapshot.
    candidate.library.path = std::filesystem::absolute("missing.so");
    exercise(candidate);
    resident(1);
    return 0;
  }
  if (test == "fd-limit") {
    rlimit saved{};
    require(getrlimit(RLIMIT_NOFILE, &saved) == 0, "read fd limit");
    const rlimit blocked{0, saved.rlim_max};
    require(setrlimit(RLIMIT_NOFILE, &blocked) == 0, "lower fd limit");
    for (int i = 0; i < 257; ++i)
      reject(p, "memfd_create");
    require(setrlimit(RLIMIT_NOFILE, &saved) == 0, "restore fd limit");
    resident(0);
    exercise(package("sdk.so"));
    resident(1);
    return 0;
  }
  if (test == "sdk") {
    exercise(p);
    resident(1);
    exercise(p);
    resident(2);
    return 0;
  }
  if (test == "limit") {
    auto corrupt = p;
    corrupt.image = {1, 2, 3};
    for (int i = 0; i < 257; ++i)
      reject(corrupt, "dlopen");
    resident(0);
    for (int i = 0; i < 256; ++i)
      reject(p, "id mismatch");
    reject(p, "restart required");
    resident(256);
    return 0;
  }
  if (test == "preflight-major") ++p.abiMajor;
  if (test == "preflight-minor") ++p.minMinor;
  if (test == "preflight-required") p.required.push_back("log@2");
  if (test == "empty") p.image.clear();
  if (test == "corrupt") p.image = {1, 2, 3};
  reject(p, argv[3]);
  const int expected = std::atoi(argv[4]);
  resident(expected);
  require(setenv("LIBRARY_CASE", "sdk", 1) == 0, "setenv");
  exercise(package("sdk.so"));
  resident(expected + 1);
  return 0;
} catch (const std::exception &error) {
  std::cerr << error.what() << '\n';
  return 1;
}
