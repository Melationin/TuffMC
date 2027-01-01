#include "probe.h"

#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #condition); \
        exit(EXIT_FAILURE); \
    } \
} while (0)

static void expect(const char *test, ProbeStatus actual, ProbeStatus expected) {
    static const char *names[] = {
        "OK", "INVALID", "SHORT", "VERSION", "MISSING", "FAULT", "OVERSIZE"
    };
    if (actual != expected) {
        fprintf(stderr, "FAIL %s: got %d, expected %s\n", test, actual, names[expected]);
        exit(EXIT_FAILURE);
    }
    printf("PASS %s -> %s\n", test, names[expected]);
}

typedef struct {
    unsigned calls;
    uint32_t last;
} Trace;

static ProbeStatus record(void *context, uint32_t value) {
    Trace *trace = context;
    trace->calls++;
    trace->last = value;
    return value == 42 ? PROBE_OK : PROBE_INVALID;
}

static ProbeStatus decode(const void *bytes, uint32_t capacity, ProbePlugin *plugin) {
    ProbeHeader header;
    if (capacity < sizeof(header)) return PROBE_SHORT;
    memcpy(&header, bytes, sizeof(header));
    if (header.struct_size > capacity) return PROBE_OVERSIZE;
    if (header.struct_size < PROBE_END(ProbePlugin, run)) return PROBE_SHORT;
    if (header.abi_major != 1 || header.abi_minor < 1) return PROBE_VERSION;
    ProbePlugin prefix = {0};
    memcpy(&prefix, bytes, PROBE_END(ProbePlugin, run));
    if (!prefix.run) return PROBE_MISSING;
    *plugin = prefix;
    return PROBE_OK;
}

int main(int argc, char **argv) {
    CHECK(argc == 2);
    void *library = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!library) {
        fprintf(stderr, "dlopen: %s\n", dlerror());
        return EXIT_FAILURE;
    }
    // POSIX permits calling the function pointer returned by dlsym.
    ProbeQuery query = (ProbeQuery)dlsym(library, "tuff_plugin_query_v1");
    const char *error = dlerror();
    if (error) {
        fprintf(stderr, "dlsym: %s\n", error);
        return EXIT_FAILURE;
    }
    CHECK(query);

    Trace trace = {0};
    ProbeHost host = {{1, 1, sizeof(ProbeHost)}, &trace, record};
    unsigned char bytes[sizeof(ProbePlugin) + 32];
    memset(bytes, 0xa5, sizeof(bytes));
    expect("null host", query(NULL, bytes, sizeof(bytes)), PROBE_INVALID);
    expect("null output", query(&host, NULL, sizeof(bytes)), PROBE_INVALID);
    expect("short output", query(&host, bytes, sizeof(ProbePlugin) - 1), PROBE_SHORT);
    ProbeHost bad = host;
    bad.header.struct_size = PROBE_END(ProbeHost, record) - 1;
    expect("short host", query(&bad, bytes, sizeof(bytes)), PROBE_SHORT);
    bad.header = (ProbeHeader){2, 1, sizeof(bad)};
    expect("host major mismatch", query(&bad, bytes, sizeof(bytes)), PROBE_VERSION);
    bad.header = (ProbeHeader){1, 0, sizeof(bad)};
    expect("host minor too old", query(&bad, bytes, sizeof(bytes)), PROBE_VERSION);
    bad = host;
    bad.record = NULL;
    expect("missing host callback", query(&bad, bytes, sizeof(bytes)), PROBE_MISSING);
    for (size_t i = 0; i < sizeof(bytes); ++i) CHECK(bytes[i] == 0xa5);

    ProbePlugin plugin;
    expect("exact capacity", query(&host, bytes, sizeof(plugin)), PROBE_OK);
    expect("required prefix", decode(bytes, sizeof(plugin), &plugin), PROBE_OK);
    CHECK(plugin.header.struct_size == sizeof(plugin) && plugin.header.abi_minor == 1);
    for (size_t i = sizeof(plugin); i < sizeof(bytes); ++i) CHECK(bytes[i] == 0xa5);

    // Corrupt the returned copy locally, never invoke an unvalidated pointer.
    ProbePlugin malformed = plugin;
    malformed.header.struct_size--;
    expect("short plugin", decode(&malformed, sizeof(malformed), &plugin), PROBE_SHORT);
    malformed.header.struct_size = sizeof(malformed) + 1;
    expect("plugin exceeds buffer", decode(&malformed, sizeof(malformed), &plugin), PROBE_OVERSIZE);
    malformed.header = (ProbeHeader){2, 1, sizeof(malformed)};
    expect("plugin major mismatch", decode(&malformed, sizeof(malformed), &plugin), PROBE_VERSION);
    malformed.header = (ProbeHeader){1, 0, sizeof(malformed)};
    expect("plugin minor too old", decode(&malformed, sizeof(malformed), &plugin), PROBE_VERSION);
    malformed = plugin;
    malformed.run = NULL;
    expect("missing plugin callback", decode(&malformed, sizeof(malformed), &plugin), PROBE_MISSING);
    CHECK(trace.calls == 0);
    expect("host -> plugin -> host", plugin.run(&host, 41), PROBE_OK);
    CHECK(trace.calls == 1 && trace.last == 42);
    expect("callback status returned", plugin.run(&host, 9), PROBE_INVALID);
    CHECK(trace.calls == 2 && trace.last == 10);
    expect("C++ exception contained", plugin.run(&host, 0), PROBE_FAULT);
    CHECK(trace.calls == 2);
    expect("same callback after fault", plugin.run(&host, 41), PROBE_OK);
    CHECK(trace.calls == 3 && trace.last == 42);

    struct {
        ProbeHost prefix;
        uint64_t extension;
    } newer = {host, 123};
    newer.prefix.header = (ProbeHeader){1, 2, sizeof(newer)};
    expect("long host", query(&newer.prefix, bytes, sizeof(bytes)), PROBE_OK);
    expect("long plugin", decode(bytes, sizeof(bytes), &plugin), PROBE_OK);
    CHECK(plugin.header.struct_size > sizeof(plugin) && plugin.header.abi_minor == 2);
    for (size_t i = plugin.header.struct_size; i < sizeof(bytes); ++i) CHECK(bytes[i] == 0xa5);
    CHECK(trace.calls == 3);
    expect("extended round trip", plugin.run(&newer.prefix, 41), PROBE_OK);
    CHECK(trace.calls == 4 && trace.last == 42);
    printf("host %zu/%zu bytes, plugin %zu/%u bytes\n", sizeof(host), sizeof(newer),
           sizeof(plugin), plugin.header.struct_size);
    return EXIT_SUCCESS;
}
