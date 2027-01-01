#ifndef TUFF_PLUGIN_ABI_H
#define TUFF_PLUGIN_ABI_H

#include <stddef.h>
#include <stdint.h>

#ifdef _WIN32
#define TP_EXPORT __declspec(dllexport)
#define TP_CALL __cdecl
#else
#define TP_EXPORT __attribute__((visibility("default")))
#define TP_CALL
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Preview 1.4. Borrowed strings are UTF-8 and are not NUL-terminated.
 * No buffer crosses ownership. Only the engine thread may use this API. */
#define TP_ABI_MAJOR 1u
#define TP_ABI_MINOR 4u
#define TP_END(T, F) (offsetof(T, F) + sizeof(((T *)0)->F))
typedef int32_t TpStatus;
enum {
  TP_OK, TP_INVALID, TP_UNSUPPORTED, TP_WRONG_THREAD, TP_WRONG_PHASE,
  TP_STALE, TP_NOT_LOADED, TP_DENIED, TP_BUSY, TP_CONFLICT, TP_FAULT, TP_SHORT
};
enum { TP_ARG_NONE, TP_ARG_WORD, TP_ARG_INTEGER, TP_ARG_GREEDY };
enum { TP_DEFAULT_DENY, TP_DEFAULT_OP, TP_DEFAULT_ALL };
typedef struct { uint32_t major, minor, size; } TpHeader;
typedef struct { const char *data; uint32_t size; } TpString;
typedef struct { uint64_t host, generation; uint32_t kind, slot; } TpHandle;
typedef struct { TpHandle player, entity, world; TpString name, uuid, dimension; double x, y, z; } TpPlayer;
/* 'actor' is a zero handle for the console. reply() is scoped to this call. */
typedef struct {
  TpHandle actor;
  TpString args;
  void *context;
  TpStatus (TP_CALL *reply)(void *, TpString);
} TpInvocation;
typedef TpStatus (TP_CALL *TpCommandFn)(void *, const TpInvocation *);
typedef TpStatus (TP_CALL *TpTaskFn)(void *);
typedef TpStatus (TP_CALL *TpPlayerFn)(void *, const TpPlayer *);
typedef struct {
  TpString name, alias, permission;
  uint32_t arg_kind, permission_default;
  TpCommandFn run;
  void *user;
} TpCommand;
/* 1.1 extension. All event strings are borrowed through the callback.
 * TP_DENIED is a one-way veto only on writable decisions. */
enum {
  TP_JOIN=1, TP_LEAVE, TP_BREAK_BEFORE, TP_BREAK_AFTER, TP_REWARD_RESULT,
  TP_SERVICE_LOST, TP_INTERACT, TP_PLACE, TP_BUCKET, TP_PICKUP,
  TP_DROP, TP_SPAWN, TP_REMOVE, TP_DAMAGE, TP_DEATH,
  TP_TELEPORT, TP_CHAT, TP_COMMAND, TP_PAYLOAD, TP_MENU_CLICK,
  TP_MENU_CLOSE, TP_MOVE, TP_SWING, TP_HELD_SLOT, TP_RESPAWN,
  TP_CHUNK_LOAD, TP_CHUNK_UNLOAD, TP_HAND_DROP, TP_SWAP_HANDS, TP_INTERACT_ENTITY,
  TP_ATTACK, TP_CREATIVE_SLOT, TP_SNEAK, TP_SPRINT, TP_FLIGHT,
  TP_BLOCK_CHANGE, TP_EXPLOSION, TP_WEATHER, TP_TRADE_SELECT, TP_GUI_CLICK,
  TP_GUI_CLOSE, TP_REDSTONE, TP_PISTON, TP_FLOW, TP_BLOCK_SET,
  TP_EXPLODE, TP_SPAWN_BEFORE, TP_DEATH_DROP, TP_CRAFT, TP_SMELT,
  TP_TRADE, TP_ENCHANT, TP_FUEL, TP_MOUNT, TP_DISMOUNT,
  TP_VEHICLE_MOVE,
  TP_HEAL, TP_RESURRECT, TP_COMBUST,
  TP_PROJECTILE_LAUNCH, TP_PROJECTILE_HIT, TP_SHOOT_BOW,
  TP_LIGHTNING, TP_THUNDER, TP_RAIN_TOGGLE,
  TP_EVENT_LAST = TP_RAIN_TOGGLE
};
enum { TP_BEFORE, TP_AFTER };
enum { TP_LOWEST, TP_LOW, TP_NORMAL, TP_HIGH, TP_HIGHEST, TP_MONITOR };
enum { TP_SKIP_CANCELLED=1 };
enum { TP_UNKNOWN, TP_PLAYER, TP_FAKE };
typedef struct {
  uint32_t kind, version, source, cancelled, readonly, priority;
  uint64_t action;
  TpHandle actor;
  TpString dimension, block;
  int32_t x,y,z;
  uint32_t inserted, overflow;
  TpStatus result;
  /* Since 1.2. 'data' may contain NUL. Entity UUID is four Java ints. */
  TpHandle world;
  TpString text, data;
  double value;
  uint32_t flags, phase;
  int32_t uuid[4];
  double destination[3];
  /* 1.3. Zero for read-only, cancelled, and observation-only callbacks. */
  uint32_t editable;
} TpEvent;
enum {
  TP_EDIT_VALUE = 1, TP_EDIT_DESTINATION = 2, TP_EDIT_TEXT = 4,
  TP_EDIT_DATA = 8, TP_EDIT_FLAGS = 16
};
/* Only selected fields are read. Strings are copied during modify(). */
typedef struct {
  uint32_t fields, flags;
  double value, destination[3];
  TpString text, data;
} TpEdit;
typedef TpStatus (TP_CALL *TpEventFn)(void *, const TpEvent *);
typedef TpStatus (TP_CALL *TpWorkFn)(void *, TpString, char *, uint32_t *, int (*)(void *), void *);
typedef TpStatus (TP_CALL *TpDoneFn)(void *, uint64_t, TpStatus, TpString);
typedef TpStatus (TP_CALL *TpServiceFn)(void *, TpString, char *, uint32_t *);
typedef struct {
  TpHeader header;
  void *context;
  TpStatus (TP_CALL *log)(void *, TpString);
  TpStatus (TP_CALL *command)(void *, const TpCommand *);
  TpStatus (TP_CALL *schedule)(void *, uint64_t delay, uint64_t period,
                               TpTaskFn, void *, uint64_t *token);
  TpStatus (TP_CALL *cancel)(void *, uint64_t token);
  TpStatus (TP_CALL *players)(void *, TpPlayerFn, void *);
  TpStatus (TP_CALL *message)(void *, TpHandle player, TpString);
  TpStatus (TP_CALL *block)(void *, TpHandle world, int32_t x, int32_t y,
                            int32_t z, char *buffer, uint32_t *capacity);
  TpStatus (TP_CALL *has_capability)(void *, TpString);
  TpStatus (TP_CALL *listen)(void *, uint32_t, uint32_t, uint32_t, uint32_t, TpEventFn, void *, uint64_t *);
  TpStatus (TP_CALL *unlisten)(void *, uint64_t);
  TpStatus (TP_CALL *allowed)(void *, TpHandle, TpString);
  TpStatus (TP_CALL *reward)(void *, uint64_t action, TpString item, uint32_t count);
  TpStatus (TP_CALL *get)(void *, TpString, char *, uint32_t *);
  TpStatus (TP_CALL *put)(void *, TpString, TpString);
  TpStatus (TP_CALL *config)(void *, TpString, TpString, char *, uint32_t *);
  TpStatus (TP_CALL *submit)(void *, TpString, TpWorkFn, TpDoneFn, void *, uint64_t *);
  TpStatus (TP_CALL *cancel_work)(void *, uint64_t);
  TpStatus (TP_CALL *provide)(void *, TpString, uint32_t, TpServiceFn, void *);
  TpStatus (TP_CALL *find)(void *, TpString, uint32_t, uint64_t *);
  TpStatus (TP_CALL *call)(void *, uint64_t, TpString, char *, uint32_t *);
  const struct TpInventoryApi *inventory;
  const struct TpEntityApi *entity;
  const struct TpWorldApi *world;
  const struct TpServerApi *server;
  /* 1.3. Edits are staged per listener, visible to the next listener
   * only on TP_OK. Only valid for the current event action. */
  TpStatus (TP_CALL *modify)(void *, uint64_t action, const TpEdit *);
  const struct TpGuiApi *gui;
} TpHost;
typedef struct {
  TpHeader header;
  TpString id, version;
  TpStatus (TP_CALL *create)(const TpHost *, void **);
  TpStatus (TP_CALL *load)(void *);
  TpStatus (TP_CALL *enable)(void *);
  TpStatus (TP_CALL *disable)(void *);
  void (TP_CALL *destroy)(void *);
} TpPlugin;
/* Host zeroes *out. On success the provider filled at most capacity bytes.
 * Descriptor strings must live for the lifetime of the library. */
typedef TpStatus (TP_CALL *TpQuery)(const TpHeader *, TpPlugin *out, uint32_t capacity);
TP_EXPORT TpStatus TP_CALL tuff_plugin_query_v1(const TpHeader *, TpPlugin *, uint32_t);

#ifdef __cplusplus
}
#endif
#endif
