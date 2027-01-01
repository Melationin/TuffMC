#include <tuff_plugin/abi.h>

#include <cstdlib>
#include <string_view>

namespace {
std::string_view scenario() { return std::getenv("LIBRARY_CASE"); }

__attribute__((constructor)) void init() {
  if (scenario().starts_with("preflight"))
    std::abort(); // The loader must reject the manifest before dlopen.
}

TpStatus create(const TpHost *, void **) { return TP_OK; }
TpStatus call(void *) { return TP_OK; }
void destroy(void *) {}
} // namespace

extern "C" TpStatus tuff_plugin_query_v1(const TpHeader *host, TpPlugin *out, uint32_t capacity) {
  if (!host || host->major != TP_ABI_MAJOR || host->minor != TP_ABI_MINOR ||
      host->size != sizeof(TpHeader) || capacity != sizeof(TpPlugin) || !out ||
      out->header.size || out->id.data || out->create || out->destroy)
    std::abort();

  const auto test = scenario();
  if (test == "throw")
    throw 1;
  if (test == "status")
    return TP_UNSUPPORTED;
  if (test == "empty-table")
    return TP_OK;

  *out = {{TP_ABI_MAJOR, TP_ABI_MINOR, sizeof(TpPlugin)}, {"demo", 4}, {"1.0.0", 5},
          create, call, call, call, destroy};
  if (test == "short-header") out->header.size = sizeof(TpHeader) - 1;
  if (test == "short-table") out->header.size = TP_END(TpPlugin, destroy) - 1;
  if (test == "oversize") out->header.size++;
  if (test == "major") out->header.major++;
  if (test == "minor") out->header.minor++;
  if (test == "null-id") out->id.data = nullptr;
  if (test == "long-id") out->id.size = UINT32_MAX;
  if (test == "id" || test == "limit") out->id.data = "Demo";
  if (test == "version") out->version.data = "1.0.1";
  if (test == "null-version") out->version.data = nullptr;
  if (test == "create") out->create = nullptr;
  if (test == "load") out->load = nullptr;
  if (test == "enable") out->enable = nullptr;
  if (test == "disable") out->disable = nullptr;
  if (test == "destroy") out->destroy = nullptr;
  return TP_OK;
}
