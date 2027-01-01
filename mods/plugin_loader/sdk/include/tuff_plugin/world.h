#ifndef TUFF_PLUGIN_WORLD_H
#define TUFF_PLUGIN_WORLD_H
#include <tuff_plugin/abi.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct { int32_t x, y, z; } TpWorldPos;
typedef struct {
  int32_t min_y, max_y; /* max exclusive */
  TpWorldPos spawn;
  int64_t game_time, day_time;
  uint32_t chunks, weather_enabled, raining, thundering;
  float rain_level, thunder_level; /* interpolated, flags above are targets */
  int32_t clear_ticks, rain_ticks, thunder_ticks;
  uint64_t revision; /* world-wide residency index, not a block version */
} TpWorldInfo;
typedef struct {
  uint64_t revision, light_epoch;
  int64_t inhabited_ticks;
  uint32_t loaded, block_ticking, entity_ticking;
} TpWorldChunk;
typedef struct {
  int32_t block, sky, local; /* -1 for unpublished layers */
} TpWorldLight;
typedef struct {
  TpWorldPos pos;
  uint32_t state, expected; /* process-local state IDs; UINT32_MAX = unconditional */
  uint64_t revision; /* 0 = do not check world residency revision */
} TpWorldEdit;
typedef struct {
  uint32_t before, after, changed; /* after includes synchronous updates */
} TpWorldChange;
typedef struct {
  uint32_t completed, changed; /* prefix length (includes no-ops), committed writes */
} TpWorldProgress;

enum { TP_WEATHER_CLEAR, TP_WEATHER_RAIN, TP_WEATHER_THUNDER };
enum { TP_HEIGHT_SURFACE, TP_HEIGHT_OCEAN_FLOOR, TP_HEIGHT_MOTION, TP_HEIGHT_NO_LEAVES };
/* All calls take TpHost.context. Reads never request loading. Output buffers
 * use byte lengths (no terminator); TP_SHORT returns required length.
 * World enumeration is zero-based. Call in an active task/command to mutate. */
typedef struct TpWorldApi {
  TpHeader header;
  TpStatus (TP_CALL *count)(void *, uint32_t *);
  TpStatus (TP_CALL *at)(void *, uint32_t, TpHandle *);
  TpStatus (TP_CALL *dimension)(void *, TpHandle, char *, uint32_t *);
  TpStatus (TP_CALL *info)(void *, TpHandle, TpWorldInfo *);
  TpStatus (TP_CALL *set_day_time)(void *, TpHandle, int64_t);
  TpStatus (TP_CALL *set_weather)(void *, TpHandle, uint32_t mode, int32_t ticks);
  TpStatus (TP_CALL *chunk)(void *, TpHandle, int32_t cx, int32_t cz, TpWorldChunk *);
  /* A successful request only acquires a non-persistent FULL loading ticket.
   * Poll chunk.loaded. Native timeout in manager ticks; 1..600, 8 per instance. */
  TpStatus (TP_CALL *request)(void *, TpHandle, int32_t cx, int32_t cz, uint32_t ticks, uint64_t *);
  TpStatus (TP_CALL *release)(void *, uint64_t);
  TpStatus (TP_CALL *light)(void *, TpHandle, TpWorldPos, TpWorldLight *);
  TpStatus (TP_CALL *biome)(void *, TpHandle, TpWorldPos, char *, uint32_t *);
  /* Highest matching block, min_y - 1 for empty. */
  TpStatus (TP_CALL *height)(void *, TpHandle, int32_t x, int32_t z, uint32_t kind, int32_t *);
  /* Parse registry name with optional [key=value,...]; unspecified properties default. */
  TpStatus (TP_CALL *parse_state)(void *, TpString, uint32_t *);
  TpStatus (TP_CALL *describe_state)(void *, uint32_t, char *, uint32_t *);
  TpStatus (TP_CALL *block)(void *, TpHandle, TpWorldPos, uint32_t *);
  /* Direct plugin edits with standard updates, not player use or loot actions. */
  TpStatus (TP_CALL *set_block)(void *, TpHandle, const TpWorldEdit *, TpWorldChange *);
  /* Processes one contiguous chunk prefix, at most budget (1..256).
   * Resume with edits + completed. No rollback, stop on first error. */
  TpStatus (TP_CALL *batch)(void *, TpHandle, const TpWorldEdit *, uint32_t count,
                            uint32_t budget, TpWorldProgress *);
  /* One private binary value per plugin per block entity. TP_STALE if absent.
   * Empty value deletes. 4096 bytes max. Follows BE extra NBT, not an item. */
  TpStatus (TP_CALL *get_data)(void *, TpHandle, TpWorldPos, char *, uint32_t *);
  TpStatus (TP_CALL *put_data)(void *, TpHandle, TpWorldPos, TpString);
} TpWorldApi;
#ifdef __cplusplus
}
#endif
#endif
