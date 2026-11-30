#pragma once
/// @file level_effects.hpp
/// @brief 26.1 世界级视觉与听觉广播载荷（LevelEvent / Sound / EntitySound / Particle）。
///
/// 全部采用零虚表值类型，供 `tuff_core` 通过 `WorldObservers` 向可选的 `tuff_protocol`
/// 广播，严格保持 `tuff_core` 零网络头文件依赖。
#include "tuff/world/item/item_stack.hpp"
#include "tuff/world/level/engine_types.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <type_traits>
#include <variant>

namespace tuff {

/// 官方 Minecraft 26.1 `net.minecraft.world.level.block.LevelEvent` 全部常量。
namespace LevelEvents {
inline constexpr int SOUND_DISPENSER_DISPENSE = 1000;
inline constexpr int SOUND_DISPENSER_FAIL = 1001;
inline constexpr int SOUND_DISPENSER_PROJECTILE_LAUNCH = 1002;
inline constexpr int SOUND_FIREWORK_SHOOT = 1004;
inline constexpr int SOUND_EXTINGUISH_FIRE = 1009;
inline constexpr int SOUND_PLAY_JUKEBOX_SONG = 1010;
inline constexpr int SOUND_STOP_JUKEBOX_SONG = 1011;
inline constexpr int SOUND_GHAST_WARNING = 1015;
inline constexpr int SOUND_GHAST_FIREBALL = 1016;
inline constexpr int SOUND_DRAGON_FIREBALL = 1017;
inline constexpr int SOUND_BLAZE_FIREBALL = 1018;
inline constexpr int SOUND_ZOMBIE_WOODEN_DOOR = 1019;
inline constexpr int SOUND_ZOMBIE_IRON_DOOR = 1020;
inline constexpr int SOUND_ZOMBIE_DOOR_CRASH = 1021;
inline constexpr int SOUND_WITHER_BLOCK_BREAK = 1022;
inline constexpr int SOUND_WITHER_BOSS_SPAWN = 1023;
inline constexpr int SOUND_WITHER_BOSS_SHOOT = 1024;
inline constexpr int SOUND_BAT_LIFTOFF = 1025;
inline constexpr int SOUND_ZOMBIE_INFECTED = 1026;
inline constexpr int SOUND_ZOMBIE_CONVERTED = 1027;
inline constexpr int SOUND_DRAGON_DEATH = 1028;
inline constexpr int SOUND_ANVIL_BROKEN = 1029;
inline constexpr int SOUND_ANVIL_USED = 1030;
inline constexpr int SOUND_ANVIL_LAND = 1031;
inline constexpr int SOUND_PORTAL_TRAVEL = 1032;
inline constexpr int SOUND_CHORUS_GROW = 1033;
inline constexpr int SOUND_CHORUS_DEATH = 1034;
inline constexpr int SOUND_BREWING_STAND_BREW = 1035;
inline constexpr int SOUND_END_PORTAL_SPAWN = 1038;
inline constexpr int SOUND_PHANTOM_BITE = 1039;
inline constexpr int SOUND_ZOMBIE_TO_DROWNED = 1040;
inline constexpr int SOUND_HUSK_TO_ZOMBIE = 1041;
inline constexpr int SOUND_GRINDSTONE_USED = 1042;
inline constexpr int SOUND_PAGE_TURN = 1043;
inline constexpr int SOUND_SMITHING_TABLE_USED = 1044;
inline constexpr int SOUND_POINTED_DRIPSTONE_LAND = 1045;
inline constexpr int SOUND_DRIP_LAVA_INTO_CAULDRON = 1046;
inline constexpr int SOUND_DRIP_WATER_INTO_CAULDRON = 1047;
inline constexpr int SOUND_SKELETON_TO_STRAY = 1048;
inline constexpr int SOUND_CRAFTER_CRAFT = 1049;
inline constexpr int SOUND_CRAFTER_FAIL = 1050;
inline constexpr int SOUND_WIND_CHARGE_SHOOT = 1051;
inline constexpr int COMPOSTER_FILL = 1500;
inline constexpr int LAVA_FIZZ = 1501;
inline constexpr int REDSTONE_TORCH_BURNOUT = 1502;
inline constexpr int END_PORTAL_FRAME_FILL = 1503;
inline constexpr int DRIPSTONE_DRIP = 1504;
inline constexpr int PARTICLES_AND_SOUND_PLANT_GROWTH = 1505;
inline constexpr int PARTICLES_SHOOT_SMOKE = 2000;
inline constexpr int PARTICLES_DESTROY_BLOCK = 2001;
inline constexpr int PARTICLES_SPELL_POTION_SPLASH = 2002;
inline constexpr int PARTICLES_EYE_OF_ENDER_DEATH = 2003;
inline constexpr int PARTICLES_MOBBLOCK_SPAWN = 2004;
inline constexpr int PARTICLES_DRAGON_FIREBALL_SPLASH = 2006;
inline constexpr int PARTICLES_INSTANT_POTION_SPLASH = 2007;
inline constexpr int PARTICLES_DRAGON_BLOCK_BREAK = 2008;
inline constexpr int PARTICLES_WATER_EVAPORATING = 2009;
inline constexpr int PARTICLES_SHOOT_WHITE_SMOKE = 2010;
inline constexpr int PARTICLES_BEE_GROWTH = 2011;
inline constexpr int PARTICLES_TURTLE_EGG_PLACEMENT = 2012;
inline constexpr int PARTICLES_SMASH_ATTACK = 2013;
inline constexpr int ANIMATION_END_GATEWAY_SPAWN = 3000;
inline constexpr int ANIMATION_DRAGON_SUMMON_ROAR = 3001;
inline constexpr int PARTICLES_ELECTRIC_SPARK = 3002;
inline constexpr int PARTICLES_AND_SOUND_WAX_ON = 3003;
inline constexpr int PARTICLES_WAX_OFF = 3004;
inline constexpr int PARTICLES_SCRAPE = 3005;
inline constexpr int PARTICLES_SCULK_CHARGE = 3006;
inline constexpr int PARTICLES_SCULK_SHRIEK = 3007;
inline constexpr int PARTICLES_AND_SOUND_BRUSH_BLOCK_COMPLETE = 3008;
inline constexpr int PARTICLES_EGG_CRACK = 3009;
inline constexpr int PARTICLES_TRIAL_SPAWNER_SPAWN = 3011;
inline constexpr int PARTICLES_TRIAL_SPAWNER_SPAWN_MOB_AT = 3012;
inline constexpr int PARTICLES_TRIAL_SPAWNER_DETECT_PLAYER = 3013;
inline constexpr int ANIMATION_TRIAL_SPAWNER_EJECT_ITEM = 3014;
inline constexpr int ANIMATION_VAULT_ACTIVATE = 3015;
inline constexpr int ANIMATION_VAULT_DEACTIVATE = 3016;
inline constexpr int ANIMATION_VAULT_EJECT_ITEM = 3017;
inline constexpr int ANIMATION_SPAWN_COBWEB = 3018;
inline constexpr int PARTICLES_TRIAL_SPAWNER_DETECT_PLAYER_OMINOUS = 3019;
inline constexpr int PARTICLES_TRIAL_SPAWNER_BECOME_OMINOUS = 3020;
inline constexpr int PARTICLES_TRIAL_SPAWNER_SPAWN_ITEM = 3021;
} // namespace LevelEvents

/// 严格对齐 26.1 `net.minecraft.sounds.SoundSource` 枚举序（线格式按 VarInt 序数编码）。
enum class SoundSource : std::uint8_t {
  Master = 0,
  Music = 1,
  Records = 2,
  Weather = 3,
  Blocks = 4,
  Hostile = 5,
  Neutral = 6,
  Players = 7,
  Ambient = 8,
  Voice = 9,
  Ui = 10,
};

struct LevelEventBroadcast {
  int type = 0;
  Pos pos{};
  int data = 0;
  bool globalEvent = false;
  std::optional<int> excludeEntityId;
  // 若设置，协议层将 `Block.getId(*blockStateData)` 解析为线格式 `data`（例如 2001/3008）。
  std::optional<BlockState> blockStateData;
};

struct SoundBroadcast {
  std::string soundId;
  std::optional<float> fixedRange;
  SoundSource source = SoundSource::Blocks;
  Vec3 pos{};
  float volume = 1.0f;
  float pitch = 1.0f;
  std::int64_t seed = 0;
  std::optional<int> excludeEntityId;
};

struct EntitySoundBroadcast {
  std::string soundId;
  std::optional<float> fixedRange;
  SoundSource source = SoundSource::Neutral;
  int entityId = 0;
  Vec3 entityPos{};
  float volume = 1.0f;
  float pitch = 1.0f;
  std::int64_t seed = 0;
  std::optional<int> excludeEntityId;
};

/// 覆盖 26.1 `net.minecraft.core.particles` 全部 12 种 `ParticleOptions` 形态。
struct SimpleParticlePayload {};

struct BlockParticlePayload {
  BlockState state;
};

struct ItemParticlePayload {
  ItemStack item;
};

struct ColorParticlePayload {
  std::int32_t argb = -1;
};

struct DustParticlePayload {
  std::int32_t rgb = 0xFF0000;
  float scale = 1.0f;
};

struct DustColorTransitionPayload {
  std::int32_t fromRgb = 0;
  std::int32_t toRgb = 0;
  float scale = 1.0f;
};

struct PowerParticlePayload {
  float power = 1.0f;
};

struct SpellParticlePayload {
  std::int32_t rgb = -1;
  float power = 1.0f;
};

struct SculkChargeParticlePayload {
  float roll = 0.0f;
};

struct ShriekParticlePayload {
  std::int32_t delay = 0;
};

struct VibrationParticlePayload {
  bool isEntity = false;
  Pos blockPos{};
  int entityId = 0;
  float yOffset = 0.0f;
  std::int32_t arrivalInTicks = 0;
};

struct TrailParticlePayload {
  Vec3 target{};
  std::int32_t rgb = 0;
  std::int32_t duration = 1;
};

using ParticlePayload = std::variant<
    SimpleParticlePayload, BlockParticlePayload, ItemParticlePayload,
    ColorParticlePayload, DustParticlePayload, DustColorTransitionPayload,
    PowerParticlePayload, SpellParticlePayload, SculkChargeParticlePayload,
    ShriekParticlePayload, VibrationParticlePayload, TrailParticlePayload>;

struct ParticleBroadcast {
  std::string particleId;
  ParticlePayload payload{};
  Vec3 pos{};
  Vec3 dist{};
  float maxSpeed = 0.0f;
  int count = 1;
  bool overrideLimiter = false;
  bool alwaysShow = false;
  std::optional<int> targetEntityId;
};

static_assert(!std::is_polymorphic_v<LevelEventBroadcast>);
static_assert(!std::is_polymorphic_v<SoundBroadcast>);
static_assert(!std::is_polymorphic_v<EntitySoundBroadcast>);
static_assert(!std::is_polymorphic_v<SimpleParticlePayload>);
static_assert(!std::is_polymorphic_v<BlockParticlePayload>);
static_assert(!std::is_polymorphic_v<ItemParticlePayload>);
static_assert(!std::is_polymorphic_v<ColorParticlePayload>);
static_assert(!std::is_polymorphic_v<DustParticlePayload>);
static_assert(!std::is_polymorphic_v<DustColorTransitionPayload>);
static_assert(!std::is_polymorphic_v<PowerParticlePayload>);
static_assert(!std::is_polymorphic_v<SpellParticlePayload>);
static_assert(!std::is_polymorphic_v<SculkChargeParticlePayload>);
static_assert(!std::is_polymorphic_v<ShriekParticlePayload>);
static_assert(!std::is_polymorphic_v<VibrationParticlePayload>);
static_assert(!std::is_polymorphic_v<TrailParticlePayload>);
static_assert(!std::is_polymorphic_v<ParticlePayload>);
static_assert(!std::is_polymorphic_v<ParticleBroadcast>);

} // namespace tuff
