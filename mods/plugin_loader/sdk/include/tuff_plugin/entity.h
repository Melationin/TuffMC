#ifndef TUFF_PLUGIN_ENTITY_H
#define TUFF_PLUGIN_ENTITY_H
#include <tuff_plugin/abi.h>
#ifdef __cplusplus
extern "C" {
#endif

/* Engine thread only. Handles are opaque. Player identities follow respawns;
 * snapshot.entity is bound to this body, world and runtime id. Snapshot values
 * are copies. No entity pointer, string or iterator is borrowed by the plugin. */
typedef struct { double x, y, z; } TpEntityVec;
typedef struct { TpEntityVec min, max; } TpEntityBox;
enum {
  TP_ENTITY_SILENT = 1, TP_ENTITY_NO_GRAVITY = 2, TP_ENTITY_INVULNERABLE = 4,
  TP_ENTITY_GLOW_TAG = 8, TP_ENTITY_INVISIBLE = 16,
  /* Read only */
  TP_ENTITY_PLAYER = 32, TP_ENTITY_LIVING = 64, TP_ENTITY_MOB = 128,
  TP_ENTITY_GROUNDED = 256, TP_ENTITY_PASSENGER = 512, TP_ENTITY_VEHICLE = 1024,
  TP_ENTITY_GLOWING = 2048, TP_ENTITY_BURNING = 4096
};
typedef struct {
  TpHandle entity, world, player; /* player is zero for non-session entities */
  int32_t id, uuid[4]; /* NBT int-array order */
  char type[128]; /* NUL-terminated canonical id */
  uint32_t flags;
  TpEntityVec position, velocity;
  TpEntityBox bounds;
  float yaw, pitch, health, max_health, absorption;
  double fall_distance;
  int32_t age_ticks, air, frozen_ticks, fire_ticks, portal_cooldown;
} TpEntitySnapshot;
typedef TpStatus (TP_CALL *TpEntityFn)(void *, const TpEntitySnapshot *);
typedef struct { double base, value, minimum, maximum, default_base; } TpEntityAttribute;
enum {
  TP_DAMAGE_GENERIC, TP_DAMAGE_ATTACK, TP_DAMAGE_FIRE, TP_DAMAGE_LAVA,
  TP_DAMAGE_EXPLOSION, TP_DAMAGE_MAGIC, TP_DAMAGE_FALL, TP_DAMAGE_DROWN,
  TP_DAMAGE_FREEZE, TP_DAMAGE_LIGHTNING, TP_DAMAGE_CACTUS, TP_DAMAGE_PROJECTILE
};
typedef struct {
  uint32_t accepted, dead, removed;
  float health_before, health_after, absorption_before, absorption_after;
} TpEntityDamage;

typedef struct {
  int32_t ticks, amplifier; /* -1 ticks = infinite */
  uint32_t ambient, visible, icon;
} TpEffect;
typedef struct TpEntityApi {
  TpHeader header;
  TpStatus (TP_CALL *get)(void *, TpHandle, TpEntitySnapshot *);
  TpStatus (TP_CALL *by_id)(void *, TpHandle world, int32_t, TpEntitySnapshot *);
  TpStatus (TP_CALL *by_uuid)(void *, TpHandle world, const int32_t uuid[4], TpEntitySnapshot *);
  /* Null box = all loaded. Otherwise AABB overlap, max 512 blocks/axis.
   * Empty type = any. Writes are denied within visitor. Non-OK stops iteration. */
  TpStatus (TP_CALL *query)(void *, TpHandle world, const TpEntityBox *, TpString type,
                            TpEntityFn, void *);
  TpStatus (TP_CALL *summon)(void *, TpHandle world, TpString type, TpEntityVec, TpHandle *);
  /* Discard, without invoking the death/loot path. */
  TpStatus (TP_CALL *remove)(void *, TpHandle);
  TpStatus (TP_CALL *flags)(void *, TpHandle, uint32_t mask, uint32_t values);
  TpStatus (TP_CALL *velocity)(void *, TpHandle, TpEntityVec);
  /* Loaded destination only, no passenger trees. Online cross-world
   * players use the server handoff. Success means dispatched, not client ACK.
   * TP_TELEPORT "plugin" flag 1 = cross-world, destination editable.
   * Returns the new body handle (zero if item merged away on arrival). */
  TpStatus (TP_CALL *teleport)(void *, TpHandle, TpHandle world, TpEntityVec,
                              float yaw, float pitch, TpHandle *);
  /* Zero source = environmental. TP_OK means dispatched, inspect accepted
   * and actual deltas separately (armor, absorption, invulnerability, totems). */
  TpStatus (TP_CALL *damage)(void *, TpHandle, uint32_t kind, float amount,
                            TpHandle source, TpEntityDamage *);
  /* SDK 1.4 events, no change to the call ABI. heal and ignite return TP_OK
   * for dispatch even on veto. Read get() for the resulting state.
   * All three identify the subject by uuid, data = entity type. BEFORE can
   * veto. AFTER result = TP_OK for a state change, TP_DENIED for a no-op
   * or invalid final edit. A veto skips AFTER.
   * TP_HEAL: positive healing on a living target, value = requested points
   * before max-health clamping (editable 0..1000000). Direct health writes
   * including resurrection are not heals.
   * TP_RESURRECT: first eligible held totem, before consumption. text =
   * damage type path, flags bit 0 = offhand. Veto leaves lethal damage in
   * place and proceeds to death without trying the other hand.
   * TP_COMBUST: proposed extension after burning_time scaling, value = ticks
   * (editable 0..32767, fractional final values fail at apply). Zero skips
   * ignition. Does not shorten a burn or cancel independent fire damage.
   * Clearing fire, timer updates and raw state restoration are not ignitions. */
  TpStatus (TP_CALL *heal)(void *, TpHandle, float amount);
  TpStatus (TP_CALL *attribute)(void *, TpHandle, TpString, TpEntityAttribute *);
  TpStatus (TP_CALL *set_base)(void *, TpHandle, TpString, double);
  TpStatus (TP_CALL *ignite)(void *, TpHandle, int32_t ticks); /* zero clears */
  TpStatus (TP_CALL *nearby)(void *, TpHandle world, TpEntityVec center, double radius,
                             TpString type, TpEntityFn, void *); /* position, 0 < r <= 256 */
  /* Persistent byte value per plugin. Zero bytes deletes. Max 4096 bytes.
   * TP_NOT_LOADED for missing keys. Durability requires the host to save the entity. */
  TpStatus (TP_CALL *get_data)(void *, TpHandle, char *, uint32_t *);
  TpStatus (TP_CALL *put_data)(void *, TpHandle, TpString);
  TpStatus (TP_CALL *effect)(void *, TpHandle, TpString id, TpEffect *);
  /* Null removes. Native amplifier/duration rules apply. Timed effects only. */
  TpStatus (TP_CALL *apply_effect)(void *, TpHandle, TpString id, const TpEffect *);
  /* Added in SDK 1.3. Direct links only. vehicle returns TP_NOT_LOADED
   * when unmounted. passengers uses seat order and forbids visitor writes.
   * mount never forces or replaces an existing ride. Dismount uses native
   * placement and boarding cooldown. TP_MOUNT / TP_DISMOUNT identify the
   * rider, text = vehicle type, value = vehicle id, destination = vehicle pos.
   * Bit 0 = forced mount / explicit SDK dismount. Other dismounts are after-only.
   * TP_VEHICLE_MOVE is after-only for server boat/cart ticks or net movement
   * of a stable controlled root across an input batch (bit 0), value = id,
   * text = type, xyz = previous block, destination = actual end position. */
  TpStatus (TP_CALL *vehicle)(void *, TpHandle rider, TpEntitySnapshot *);
  TpStatus (TP_CALL *passengers)(void *, TpHandle vehicle, TpEntityFn, void *);
  TpStatus (TP_CALL *mount)(void *, TpHandle rider, TpHandle vehicle);
  TpStatus (TP_CALL *dismount)(void *, TpHandle rider);
} TpEntityApi;
#ifdef __cplusplus
}
#endif
#endif
