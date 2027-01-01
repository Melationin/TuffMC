/* PL-006 only. Linux x86-64 System V ABI, no published SDK. */
#ifndef TUFF_PL006_PROBE_H
#define TUFF_PL006_PROBE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef int32_t ProbeStatus;
enum {
    PROBE_OK, PROBE_INVALID, PROBE_SHORT, PROBE_VERSION, PROBE_MISSING,
    PROBE_FAULT, PROBE_OVERSIZE
};

typedef struct {
    uint32_t abi_major;
    uint32_t abi_minor;
    uint32_t struct_size;
} ProbeHeader;

typedef struct {
    ProbeHeader header;
    void *context;
    ProbeStatus (*record)(void *context, uint32_t value);
} ProbeHost;

typedef struct {
    ProbeHeader header;
    ProbeStatus (*run)(const ProbeHost *host, uint32_t value);
} ProbePlugin;

#define PROBE_END(type, field) (offsetof(type, field) + sizeof(((type *)0)->field))

/* Host supplies at least a readable header. All pointers are call-scoped.
   Query writes at most capacity bytes, only on success. */
typedef ProbeStatus (*ProbeQuery)(const ProbeHost *, void *, uint32_t);
__attribute__((visibility("default")))
ProbeStatus tuff_plugin_query_v1(const ProbeHost *host, void *output, uint32_t capacity);

#ifdef __cplusplus
}
#endif
#endif
