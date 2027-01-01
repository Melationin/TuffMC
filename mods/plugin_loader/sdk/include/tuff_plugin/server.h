#ifndef TUFF_PLUGIN_SERVER_H
#define TUFF_PLUGIN_SERVER_H
#include <tuff_plugin/abi.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Preview. All handles except world and bar are online player handles. No borrowed
 * outputs. Strings are UTF-8 (4096 bytes max). Re-query after respawn.
 * Packet success means accepted by Session, not acknowledged by the client. */
typedef struct {
  uint32_t online, worlds, protocol, data_version;
} TpServerInfo;

typedef struct {
  TpHandle world;
  int32_t entity_id, latency_ms, view_distance, permission_level, game_mode;
  int32_t food, xp_level, xp_total;
  float saturation, exhaustion, xp_progress, health, max_health, absorption;
  uint32_t alive, flying, filtering, transferred;
} TpPlayerInfo;

enum {
  TP_TITLE_CLEAR,
  TP_TITLE_RESET,
  TP_TITLE_TEXT,
  TP_TITLE_SUBTITLE,
  TP_TITLE_ACTION_BAR,
  TP_TITLE_TIMES
};
enum {
  TP_TEXT_BOLD = 1,
  TP_TEXT_ITALIC = 2,
  TP_TEXT_UNDERLINED = 4,
  TP_TEXT_STRIKETHROUGH = 8,
  TP_TEXT_OBFUSCATED = 16
};
typedef struct {
  TpString text;
  int32_t rgb; /* -1 for default, otherwise 0xRRGGBB */
  uint32_t styles;
} TpStyledText;

enum {
  TP_SOUND_MASTER,
  TP_SOUND_MUSIC,
  TP_SOUND_RECORDS,
  TP_SOUND_WEATHER,
  TP_SOUND_BLOCKS,
  TP_SOUND_HOSTILE,
  TP_SOUND_NEUTRAL,
  TP_SOUND_PLAYERS,
  TP_SOUND_AMBIENT,
  TP_SOUND_VOICE,
  TP_SOUND_UI
};
typedef struct {
  TpString id; /* namespace:path, including resource pack sounds */
  double x, y, z;
  int64_t seed;
  float volume, pitch;
  uint32_t source;
} TpSound;
typedef struct {
  TpString options; /* /particle argument, including optional SNBT */
  double x, y, z;
  float dx, dy, dz, speed;
  int32_t count; /* 0..16384 */
  uint32_t force, always_show;
} TpParticle;

enum {
  TP_BOSS_PINK, TP_BOSS_BLUE, TP_BOSS_RED, TP_BOSS_GREEN,
  TP_BOSS_YELLOW, TP_BOSS_PURPLE, TP_BOSS_WHITE
};
enum {
  TP_BOSS_PROGRESS, TP_BOSS_NOTCHED_6, TP_BOSS_NOTCHED_10,
  TP_BOSS_NOTCHED_12, TP_BOSS_NOTCHED_20
};
enum {
  TP_BOSS_DARKEN_SCREEN = 1, TP_BOSS_PLAY_MUSIC = 2, TP_BOSS_WORLD_FOG = 4
};
typedef struct {
  TpString title; /* copied literal */
  float progress; /* finite, 0..1 inclusive */
  uint32_t color, overlay, flags;
} TpBossBar;

typedef struct TpServerApi {
  TpHeader header;
  TpStatus(TP_CALL *info)(void *, TpServerInfo *);
  /* Array length in handles. TP_SHORT sets required length, no partial writes.
   */
  TpStatus(TP_CALL *online)(void *, TpHandle *, uint32_t *capacity);
  /* Exact name or formatted UUID. TP_NOT_LOADED if absent. */
  TpStatus(TP_CALL *find_player)(void *, TpString, TpHandle *);
  TpStatus(TP_CALL *player)(void *, TpHandle, TpPlayerInfo *);
  TpStatus(TP_CALL *broadcast)(void *, TpString, uint32_t *sent);
  TpStatus(TP_CALL *kick)(void *, TpHandle, TpString reason);
  TpStatus(TP_CALL *set_mode)(void *, TpHandle, int32_t mode);
  /* Signed deltas, +/-100000 per call. */
  TpStatus(TP_CALL *give_xp)(void *, TpHandle, int32_t points);
  TpStatus(TP_CALL *give_levels)(void *, TpHandle, int32_t levels);
  TpStatus(TP_CALL *set_food)(void *, TpHandle, int32_t food, float saturation,
                              float exhaustion);
  /* System component only, never signed player chat. */
  TpStatus(TP_CALL *component)(void *, TpHandle, const TpStyledText *,
                               uint32_t overlay);
  /* Non-text actions require empty text. Timings in ticks for TIMES only. */
  TpStatus(TP_CALL *title)(void *, TpHandle, uint32_t action, TpString text,
                           int32_t fade_in, int32_t stay, int32_t fade_out);
  TpStatus(TP_CALL *sound)(void *, TpHandle, const TpSound *);
  /* Empty id / source -1 are wildcards. */
  TpStatus(TP_CALL *stop_sound)(void *, TpHandle, TpString id, int32_t source);
  TpStatus(TP_CALL *particle)(void *, TpHandle, const TpParticle *);
  /* Clientbound only. Channel must be "<plugin id>:<path>", max 128 bytes.
   * Up to 32767 binary bytes. No registration or negotiation is implied. */
  TpStatus(TP_CALL *payload)(void *, TpHandle, TpString channel,
                             const uint8_t *, uint32_t);
  TpStatus(TP_CALL *tab_list)(void *, TpHandle, TpString header,
                              TpString footer);
  /* Viewer-local display override. Empty name restores the default.
   * Reapply after the target is re-added to the viewer's player list. */
  TpStatus(TP_CALL *tab_name)(void *, TpHandle viewer, TpHandle target,
                              TpString name);
  /* Session only. Does not change ops.json or the server connection's op
   * record. */
  TpStatus(TP_CALL *set_command_level)(void *, TpHandle, int32_t level);
  /* Client-side cooldown display, not a server-side use restriction. */
  TpStatus(TP_CALL *show_cooldown)(void *, TpHandle, TpString group,
                                   int32_t ticks);
  /* Server scoreboard. Operations use the main world's shared board. */
  TpStatus (TP_CALL *objective)(void *, TpString name, TpString display, uint32_t remove);
  TpStatus (TP_CALL *display_objective)(void *, uint32_t slot, TpString name); /* empty clears */
  TpStatus (TP_CALL *score)(void *, TpString name, TpString holder, int32_t *);
  TpStatus (TP_CALL *set_score)(void *, TpString name, TpString holder, const int32_t *); /* null resets */
  TpStatus (TP_CALL *team)(void *, TpString name, uint32_t remove);
  TpStatus (TP_CALL *membership)(void *, TpString name, TpString entry, uint32_t leave);
  /* Native dispatcher. Actor = online player (current permission) or all
   * zero (server authority). Never concatenate untrusted input. Silent source,
   * no direct plugin/management commands. result receives the command value. */
  TpStatus (TP_CALL *dispatch)(void *, TpHandle actor, TpString line, int32_t *result);
  /* 1.4. Initially hidden, transient, owned by this plugin generation.
   * Update replaces all fields. Visibility is idempotent per connection.
   * Delete or disable removes the bar from all viewers. Foreign/expired
   * handles return TP_STALE. TP_BUSY may follow a committed change. */
  TpStatus (TP_CALL *boss_create)(void *, const TpBossBar *, TpHandle *bar);
  TpStatus (TP_CALL *boss_update)(void *, TpHandle bar, const TpBossBar *);
  TpStatus (TP_CALL *boss_visible)(void *, TpHandle bar, TpHandle viewer, uint32_t show);
  TpStatus (TP_CALL *boss_delete)(void *, TpHandle bar);
  /* Absolute XP fields as returned by player(). Independent values, no
   * award/level-up effects. Level 0..200000000, progress [0,1), total >= 0. */
  TpStatus (TP_CALL *set_xp)(void *, TpHandle, int32_t level, float progress, int32_t total);
} TpServerApi;
#ifdef __cplusplus
}
#endif
#endif
