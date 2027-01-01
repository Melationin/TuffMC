#ifndef TUFF_PLUGIN_INVENTORY_H
#define TUFF_PLUGIN_INVENTORY_H
#include <tuff_plugin/abi.h>
#include <tuff_plugin/world.h>
#ifdef __cplusplus
extern "C" {
#endif

/* Inventory 1.1. All output bytes belong to the caller. On TP_SHORT,
 * *capacity reports bytes required and no partial value is written. The
 * returned id and components point into buffer (no trailing NUL). Keep it
 * alive for inputs. components is an unnamed network NBT compound containing
 * the persistent item patch, or zero bytes. Empty stack = all zeros.
 * max_stack is informational on output; the host always recomputes it. */
typedef struct {
  TpString id, components;
  uint32_t count, max_stack;
} TpItemStack;

enum {
  TP_INV_PLAYER = 1, /* 0..8 hotbar, 9..35 main, 36..39 boots..head, 40 offhand */
  TP_INV_MENU,       /* protocol slot indices, including the lower inventory */
  TP_INV_CURSOR,     /* slot 0, read only */
  TP_INV_ENDER       /* 0..26, writable when the ender chest is open */
};
enum {
  TP_MENU_PLAYER = 1, TP_MENU_BLOCK, TP_MENU_DOUBLE, TP_MENU_ENDER,
  TP_MENU_VEHICLE, TP_MENU_MOUNT, TP_MENU_LECTERN, TP_MENU_STATION, TP_MENU_TRADE
};
/* Short-lived snapshot. Read again after a tick, menu change or successful
 * mutation. state_id is the open window revision (0 for the player screen).
 * top_slots excludes the lower inventory and crafter preview. */
typedef struct {
  TpHandle player;
  uint64_t body;
  int64_t tick;
  uint64_t first_revision, second_revision;
  int32_t window_id, state_id, menu_type, vehicle_id, x, y, z;
  uint32_t kind, slots, top_slots, selected;
} TpInventoryView;

/* Same-tick loaded storage snapshot, independent of any player or menu.
 * Treat all fields as read-only. Either half addresses the same double chest
 * (right 0..26, left 27..53). Identities are opaque, never native pointers. */
enum {
  TP_STORAGE_CHEST = 1, TP_STORAGE_TRAPPED_CHEST, TP_STORAGE_BARREL, TP_STORAGE_HOPPER
};
typedef struct {
  TpHandle world;
  TpWorldPos pos;
  uint32_t kind, slots;
  int64_t tick;
  uint64_t first_identity, second_identity, first_revision, second_revision;
} TpContainerView;

typedef struct TpInventoryApi {
  TpHeader header;
  TpStatus (TP_CALL *inspect)(void *, const TpItemStack *, TpItemStack *,
                             char *buffer, uint32_t *capacity);
  /* Same item + effective components, ignoring counts. */
  TpStatus (TP_CALL *similar)(void *, const TpItemStack *, const TpItemStack *,
                             uint32_t *equal);
  TpStatus (TP_CALL *view)(void *, TpHandle, TpInventoryView *);
  TpStatus (TP_CALL *read)(void *, const TpInventoryView *, uint32_t area,
                          uint32_t slot, TpItemStack *, char *, uint32_t *);
  /* Single-slot compare and replace, never a simulated click. TP_CONFLICT
   * for changed contents, TP_STALE for expired views. Result, cursor,
   * crafting grid, mount and transient station slots are read only. */
  TpStatus (TP_CALL *replace)(void *, const TpInventoryView *, uint32_t area,
                             uint32_t slot, const TpItemStack *expected,
                             const TpItemStack *replacement);
  /* Binary plugin-scoped entries inside minecraft:custom_data. Keys are
   * 1..64 lowercase ASCII letters, digits, '.', '_', '-' or '/'. A null
   * value pointer removes the key; a pointer to {NULL,0} stores zero bytes.
   * Missing keys return TP_NOT_LOADED. data_set returns a new value only. */
  TpStatus (TP_CALL *data_get)(void *, const TpItemStack *, TpString key,
                              char *, uint32_t *);
  TpStatus (TP_CALL *data_set)(void *, const TpItemStack *, TpString key,
                              const TpString *value, TpItemStack *, char *, uint32_t *);
  /* 1.1. Direct storage access ignores lid obstruction and player locks.
   * Never loads chunks or generates loot. Unsupported blocks and pending
   * loot return TP_UNSUPPORTED. Missing chunks return TP_NOT_LOADED.
   * Reacquire after any mutation, replacement or tick (TP_STALE).
   * Same stack format and exact expected-value check as read/replace. */
  TpStatus (TP_CALL *container_view)(void *, TpHandle world, TpWorldPos, TpContainerView *);
  TpStatus (TP_CALL *container_read)(void *, const TpContainerView *, uint32_t slot,
                                    TpItemStack *, char *, uint32_t *);
  TpStatus (TP_CALL *container_replace)(void *, const TpContainerView *, uint32_t slot,
                                       const TpItemStack *expected, const TpItemStack *replacement);
} TpInventoryApi;

#ifdef __cplusplus
}
#endif
#endif
