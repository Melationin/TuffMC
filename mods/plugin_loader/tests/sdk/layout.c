/* Compile this same layout report as C11 and C++20. */
#include <tuff_plugin/abi.h>
#include <tuff_plugin/entity.h>
#include <tuff_plugin/gui.h>
#include <tuff_plugin/inventory.h>
#include <tuff_plugin/server.h>
#include <tuff_plugin/world.h>
#include <stdio.h>
#include <stdalign.h>

#ifdef __cplusplus
#include <tuff_plugin/plugin.hpp>
#else
#define static_assert _Static_assert
#endif

#define TYPE(T, bytes, alignment) \
  static_assert(sizeof(T) == bytes && alignof(T) == alignment, #T); \
  printf(#T " %zu %zu\n", sizeof(T), (size_t)alignof(T))
#define FIELD(T, f) printf(#T "." #f " %zu %zu\n", offsetof(T, f), sizeof(((T *)0)->f))

int main(void) {
#ifdef __cplusplus
  // 1.0 has no lower unsigned minor. Exercise the same gate with a 1.1 minimum.
  if (tp::detail::check({1, 0, sizeof(TpHeader)}, sizeof(TpHeader), 1) != TP_UNSUPPORTED)
    return 1;
#endif
  TYPE(TpStatus, 4, 4);
  TYPE(TpHeader, 12, 4);
  FIELD(TpHeader, major); FIELD(TpHeader, minor); FIELD(TpHeader, size);
  TYPE(TpString, 16, 8);
  FIELD(TpString, data); FIELD(TpString, size);
  TYPE(TpHandle, 24, 8);
  FIELD(TpHandle, host); FIELD(TpHandle, generation); FIELD(TpHandle, kind); FIELD(TpHandle, slot);
  TYPE(TpPlayer, 144, 8);
  FIELD(TpPlayer, player); FIELD(TpPlayer, entity); FIELD(TpPlayer, world);
  FIELD(TpPlayer, name); FIELD(TpPlayer, uuid); FIELD(TpPlayer, dimension);
  FIELD(TpPlayer, x); FIELD(TpPlayer, y); FIELD(TpPlayer, z);
  TYPE(TpInvocation, 56, 8);
  FIELD(TpInvocation, actor); FIELD(TpInvocation, args);
  FIELD(TpInvocation, context); FIELD(TpInvocation, reply);
  TYPE(TpCommand, 72, 8);
  FIELD(TpCommand, name); FIELD(TpCommand, alias); FIELD(TpCommand, permission);
  FIELD(TpCommand, arg_kind); FIELD(TpCommand, permission_default);
  FIELD(TpCommand, run); FIELD(TpCommand, user);
  TYPE(TpEvent, 232, 8);
  FIELD(TpEvent, kind); FIELD(TpEvent, action); FIELD(TpEvent, actor); FIELD(TpEvent, dimension);
  FIELD(TpEvent, priority); FIELD(TpEvent, block); FIELD(TpEvent, x); FIELD(TpEvent, result);
  TYPE(TpHost, 232, 8);
  static_assert(offsetof(TpHost, inventory) == 184, "1.1 host prefix");
  static_assert(offsetof(TpEvent, world) == 112, "1.1 event prefix");
  FIELD(TpHost, listen); FIELD(TpHost, config); FIELD(TpHost, submit); FIELD(TpHost, call);
  FIELD(TpHost, header); FIELD(TpHost, context); FIELD(TpHost, log); FIELD(TpHost, command);
  FIELD(TpHost, schedule); FIELD(TpHost, cancel); FIELD(TpHost, players);
  FIELD(TpHost, message); FIELD(TpHost, block); FIELD(TpHost, has_capability);
  static_assert(offsetof(TpInventoryApi, container_view) == 72, "1.3 inventory prefix");
  static_assert(offsetof(TpServerApi, boss_create) == 232, "1.3 server prefix");
  FIELD(TpInventoryApi, container_replace); FIELD(TpServerApi, set_xp);
  FIELD(TpGuiApi, open); FIELD(TpGuiApi, close);
  TYPE(TpEdit, 72, 8);
  static_assert(offsetof(TpEvent, editable) == 224, "1.2 event prefix");
  static_assert(offsetof(TpHost, modify) == 216, "1.2 host prefix");
  FIELD(TpEvent, phase); FIELD(TpEvent, destination);
  FIELD(TpHost, inventory); FIELD(TpHost, entity); FIELD(TpHost, world); FIELD(TpHost, server);
  FIELD(TpWorldApi, put_data); FIELD(TpEntityApi, apply_effect);
  FIELD(TpInventoryApi, replace); FIELD(TpServerApi, dispatch);
  TYPE(TpPlugin, 88, 8);
  FIELD(TpPlugin, header); FIELD(TpPlugin, id); FIELD(TpPlugin, version);
  FIELD(TpPlugin, create); FIELD(TpPlugin, load); FIELD(TpPlugin, enable);
  FIELD(TpPlugin, disable); FIELD(TpPlugin, destroy);
  return 0;
}
