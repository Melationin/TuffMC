#include "library.hpp"

#include <algorithm>
#include <cerrno>
#include <dlfcn.h>
#include <fcntl.h>
#include <link.h>
#include <mutex>
#include <stdexcept>
#include <system_error>
#include <sys/mman.h>
#include <unistd.h>

namespace tuff::plugin {

bool supports(std::string_view capability) noexcept {
  constexpr std::string_view capabilities[] = {
      "player.read@1", "world.read_loaded@1", "message.send@1",
      "command@1", "scheduler@1", "log@1", "player.lifecycle@1",
      "break.before@1", "break.after@1", "reward.apple@1", "storage@1", "permission@1",
      "inventory@1", "entity@1", "world@1", "server@1", "actions@1", "actions.modify@1", "gui@1",
      "actions.physics@1", "actions.combat@1", "actions.craft@1",
      "entity.vehicle@1", "entity.transfer@1",
      "actions.weather@1", "actions.text@1", "actions.vital@1",
      "inventory.container@1", "server.boss@1", "server.xp@1", "actions.projectile@1",
      "command.dispatch@1", "scoreboard@1", "entity.data@1", "entity.effect@1",
      "async@1", "service@1"};
  return std::ranges::find(capabilities, capability) != std::end(capabilities);
}

namespace {
// Same ceilings as a full catalog batch, but cumulative across hosts and reloads.
constexpr std::size_t maxLibraries = 256;
constexpr std::size_t maxBytes = 512 * 1024 * 1024;
std::mutex budgetMutex;
std::size_t libraries{}, bytes{};

// Reserve before entering foreign constructors. Never hold the lock across dlopen.
struct PendingImage {
  std::size_t size;
  int fd = -1;

  explicit PendingImage(std::size_t length) : size(length) {
    if (!size)
      throw std::runtime_error("empty library image");
    std::lock_guard lock(budgetMutex);
    if (libraries >= maxLibraries || size > maxBytes - bytes)
      throw std::runtime_error("resident plugin limit (256 libraries / 512 MiB images), restart required");
    ++libraries;
    bytes += size;
  }

  PendingImage(const PendingImage &) = delete;
  PendingImage &operator=(const PendingImage &) = delete;

  ~PendingImage() {
    if (!size)
      return;
    if (fd >= 0)
      close(fd);
    std::lock_guard lock(budgetMutex);
    --libraries;
    bytes -= size;
  }
};

[[noreturn]] void ioError(const char *operation) {
  throw std::system_error(errno, std::generic_category(), operation);
}

void *mapImage(const std::vector<unsigned char> &image) {
  PendingImage pending(image.size());
  pending.fd = memfd_create("tuff-plugin", MFD_CLOEXEC | MFD_ALLOW_SEALING);
  if (pending.fd < 0)
    ioError("memfd_create");
  for (std::size_t offset = 0; offset < image.size();) {
    const auto n = write(pending.fd, image.data() + offset, image.size() - offset);
    if (n < 0 && errno == EINTR)
      continue;
    if (n < 0)
      ioError("write plugin image");
    if (!n)
      throw std::runtime_error("no progress writing plugin image");
    offset += static_cast<std::size_t>(n);
  }
  constexpr int seals = F_SEAL_WRITE | F_SEAL_GROW | F_SEAL_SHRINK | F_SEAL_SEAL;
  if (fcntl(pending.fd, F_ADD_SEALS, seals) < 0)
    ioError("seal plugin image");

  const auto path = "/proc/self/fd/" + std::to_string(pending.fd);
  void *handle = dlopen(path.c_str(), RTLD_LOCAL | RTLD_NOW);
  if (!handle) {
    const char *error = dlerror();
    throw std::runtime_error(std::string("dlopen: ") + (error ? error : "unknown error"));
  }
  // Even rejected descriptors may have run constructors. Pin the mapping AND
  // its fd path until process exit so a later dlopen cannot alias this image.
  pending.size = 0;
  return handle;
}

TpQuery entry(void *handle) {
  constexpr auto name = "tuff_plugin_query_v1";
  dlerror();
  void *symbol = dlsym(handle, name);
  if (const char *error = dlerror())
    throw std::runtime_error(std::string(name) + ": " + error);
  if (!symbol)
    throw std::runtime_error("null tuff_plugin_query_v1");
#ifdef __GLIBC__
  // dlsym also searches DT_NEEDED libraries. Reject a dependency's entry
  // and exported data masquerading as the query function.
  link_map *module = nullptr;
  Dl_info info{};
  void *record = nullptr;
  if (dlinfo(handle, RTLD_DI_LINKMAP, &module) != 0 || !module ||
      !dladdr1(symbol, &info, &record, RTLD_DL_SYMENT) || !record ||
      info.dli_fbase != reinterpret_cast<void *>(module->l_addr) ||
      ELF64_ST_TYPE(static_cast<const ElfW(Sym) *>(record)->st_info) != STT_FUNC)
    throw std::runtime_error("expected local function tuff_plugin_query_v1");
#endif
  return reinterpret_cast<TpQuery>(symbol);
}

bool matches(TpString value, std::string_view expected) {
  return value.data && value.size == expected.size() &&
         std::string_view(value.data, value.size) == expected;
}
} // namespace

std::pair<size_t, size_t> residentImages() {
  std::lock_guard lock(budgetMutex);
  return {libraries, bytes};
}

Library::Library(const Package &p) : id_(p.id), version_(p.version) {
  if (p.abiMajor != TP_ABI_MAJOR || p.minMinor > TP_ABI_MINOR)
    throw std::runtime_error("incompatible manifest ABI for " + id_);
  for (const auto &capability : p.required)
    if (!supports(capability))
      throw std::runtime_error("unsupported required capability: " + capability);

  auto query = entry(mapImage(p.image));
  const TpHeader host{TP_ABI_MAJOR, TP_ABI_MINOR, sizeof(TpHeader)};
  TpStatus status;
  try {
    status = query(&host, &descriptor_, sizeof(TpPlugin));
  } catch (...) {
    throw std::runtime_error("plugin query threw an exception");
  }
  if (status != TP_OK)
    throw std::runtime_error("plugin query failed with status " + std::to_string(status));

  const auto &header = descriptor_.header;
  if (header.size < TP_END(TpPlugin, destroy) || header.size > sizeof(TpPlugin))
    throw std::runtime_error("invalid TpPlugin size " + std::to_string(header.size));
  if (header.major != TP_ABI_MAJOR || header.minor < p.minMinor || header.minor > TP_ABI_MINOR)
    throw std::runtime_error("incompatible TpPlugin ABI");
  if (!matches(descriptor_.id, id_))
    throw std::runtime_error("plugin id mismatch");
  if (!matches(descriptor_.version, version_))
    throw std::runtime_error("plugin version mismatch");
  if (!descriptor_.create || !descriptor_.load || !descriptor_.enable ||
      !descriptor_.disable || !descriptor_.destroy)
    throw std::runtime_error("missing plugin lifecycle callback");
  descriptor_.id.data = id_.data();
  descriptor_.version.data = version_.data();
}

} // namespace tuff::plugin
