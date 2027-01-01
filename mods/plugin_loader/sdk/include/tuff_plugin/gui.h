#ifndef TUFF_PLUGIN_GUI_H
#define TUFF_PLUGIN_GUI_H
#include <tuff_plugin/abi.h>
#include <tuff_plugin/inventory.h>
#ifdef __cplusplus
extern "C" {
#endif

/* Virtual chest, one viewer. slots [0, rows*9) are plugin-owned copies.
 * No transfer, including shift, drag, number keys, clone and drop. Lower
 * inventory and cursor are authoritative. Opening requires an empty cursor
 * and no other window. Initial items may be NULL for count=0. set replaces
 * a contiguous range atomically. read uses the inventory buffer convention.
 * Token expires on close, disconnect, replacement, respawn or plugin retire.
 * Event value=token (exact integer), text=plugin id, data=title, x=window.
 * CLICK: y=top slot, z=button, flags=protocol input. Only valid current
 * top-slot gestures dispatch. To close on acceptance, OR TP_GUI_DISMISS
 * into flags via modify. Veto leaves the view open. Schedule writes outside
 * event callbacks. CLOSE: after only, flags=reason below. */
enum { TP_GUI_DISMISS = 256 };
enum {
  TP_GUI_CLIENT = 1, TP_GUI_PLUGIN, TP_GUI_REPLACED, TP_GUI_DISCONNECT,
  TP_GUI_RETIRED, /* cleanup only, no callback into a closing plugin */
  TP_GUI_CLICKED
};
typedef struct TpGuiApi {
  TpHeader header;
  TpStatus (TP_CALL *open)(void *, TpHandle player, TpString title, uint32_t rows,
                           const TpItemStack *items, uint32_t count, uint64_t *token);
  TpStatus (TP_CALL *set)(void *, uint64_t token, uint32_t first,
                          const TpItemStack *items, uint32_t count);
  TpStatus (TP_CALL *read)(void *, uint64_t token, uint32_t slot,
                           TpItemStack *, char *buffer, uint32_t *capacity);
  TpStatus (TP_CALL *close)(void *, uint64_t token);
} TpGuiApi;
#ifdef __cplusplus
}
#endif
#endif
