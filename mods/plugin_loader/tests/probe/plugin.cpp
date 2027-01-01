#include "probe.h"

#include <cstring>

namespace {
// The C host knows only the required prefix. Offer a longer table if it fits.
struct ExtendedPlugin {
    ProbePlugin prefix;
    uint64_t extension;
};

ProbeStatus validate(const ProbeHost *host) {
    if (!host) return PROBE_INVALID;
    if (host->header.struct_size < PROBE_END(ProbeHost, record)) return PROBE_SHORT;
    if (host->header.abi_major != 1 || host->header.abi_minor < 1) return PROBE_VERSION;
    if (!host->record) return PROBE_MISSING;
    return PROBE_OK;
}

extern "C" ProbeStatus run_probe(const ProbeHost *host, uint32_t value) {
    try {
        const auto status = validate(host);
        if (status != PROBE_OK) return status;
        if (value == 0) throw "intentional PL-006 fault";
        return host->record(host->context, value + 1);
    } catch (...) {
        return PROBE_FAULT;
    }
}
} // namespace

extern "C" ProbeStatus tuff_plugin_query_v1(const ProbeHost *host, void *output,
                                            uint32_t capacity) {
    const auto status = validate(host);
    if (status != PROBE_OK) return status;
    if (!output) return PROBE_INVALID;
    if (capacity < sizeof(ProbePlugin)) return PROBE_SHORT;

    const ProbePlugin prefix{{1, 1, sizeof(ProbePlugin)}, run_probe};
    if (capacity < sizeof(ExtendedPlugin)) {
        std::memcpy(output, &prefix, sizeof(prefix));
    } else {
        ExtendedPlugin table{prefix, 42};
        table.prefix.header = {1, 2, sizeof(table)};
        std::memcpy(output, &table, sizeof(table));
    }
    return PROBE_OK;
}
