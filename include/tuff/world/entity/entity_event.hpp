#pragma once
/// @file entity_event.hpp
/// @brief 26.1 EntityEvent 字节事件常量表、路由作用域与装备损坏事件映射。
///
/// 源码对照：`net.minecraft.world.entity.EntityEvent`（1..69）、
/// `net.minecraft.world.entity.projectile.arrow.Arrow`（`EVENT_POTION_PUFF = 0`）
/// 与 `LivingEntity.entityEventForEquipmentBreak`。
/// 属于 `tuff_core`；严禁包含任何 `tuff/network/*` 头文件。

#include <algorithm>
#include <cstdint>
#include <string_view>

namespace tuff {

/// 生物装备与手持槽位枚举，对应原版 `EquipmentSlot` 与盔甲架 `DisabledSlots` 位偏移。
enum class EquipmentSlot : std::uint8_t {
  MainHand = 0,
  OffHand = 1,
  Feet = 2,
  Legs = 3,
  Chest = 4,
  Head = 5,
  Body = 6,
  Saddle = 7,
  Count = 8
};

/// `ClientboundEntityEventPacket` 在原版 26.1 中的三种发包路由作用域。
enum class EntityEventScope : std::uint8_t {
  /// `ServerLevel.broadcastEntityEvent` -> `ChunkMap.sendToTrackingPlayersAndSelf`
  TrackingAndSelf = 0,
  /// `ServerChunkCache.sendToTrackingPlayers`（如 `SwapHands = 55`，排除本人）
  TrackingOnly = 1,
  /// `player.connection.send`（如 `UseItemComplete = 9`、`ReducedDebugInfo/FullDebugInfo = 22/23`、`PermissionLevel* = 24..28`）
  SelfOnly = 2,
};

/// 原版 26.1 `net.minecraft.world.entity.EntityEvent` 全部 61 个命名常量，
/// 另加 `Arrow.EVENT_POTION_PUFF = 0`（`Arrow.java:24,86`）。
struct EntityEvent {
  static constexpr std::uint8_t ArrowTippedParticles = 0;
  static constexpr std::uint8_t Jump = 1;
  static constexpr std::uint8_t KineticHit = 2;
  static constexpr std::uint8_t Death = 3;
  static constexpr std::uint8_t StartAttacking = 4;
  static constexpr std::uint8_t StopAttacking = 5;
  static constexpr std::uint8_t TamingFailed = 6;
  static constexpr std::uint8_t TamingSucceeded = 7;
  static constexpr std::uint8_t ShakeWetness = 8;
  static constexpr std::uint8_t UseItemComplete = 9;
  static constexpr std::uint8_t EatGrass = 10;
  static constexpr std::uint8_t OfferFlower = 11;
  static constexpr std::uint8_t LoveHearts = 12;
  static constexpr std::uint8_t VillagerAngry = 13;
  static constexpr std::uint8_t VillagerHappy = 14;
  static constexpr std::uint8_t WitchHatMagic = 15;
  static constexpr std::uint8_t ZombieConverting = 16;
  static constexpr std::uint8_t FireworksExplode = 17;
  static constexpr std::uint8_t InLoveHearts = 18;
  static constexpr std::uint8_t SquidAnimSynch = 19;
  static constexpr std::uint8_t SilverfishMergeAnim = 20;
  static constexpr std::uint8_t GuardianAttackSound = 21;
  static constexpr std::uint8_t ReducedDebugInfo = 22;
  static constexpr std::uint8_t FullDebugInfo = 23;
  static constexpr std::uint8_t PermissionLevelAll = 24;
  static constexpr std::uint8_t PermissionLevelModerators = 25;
  static constexpr std::uint8_t PermissionLevelGamemasters = 26;
  static constexpr std::uint8_t PermissionLevelAdmins = 27;
  static constexpr std::uint8_t PermissionLevelOwners = 28;
  static constexpr std::uint8_t FishingRodReelIn = 31;
  static constexpr std::uint8_t ArmorstandWobble = 32;
  static constexpr std::uint8_t StopOfferFlower = 34;
  static constexpr std::uint8_t ProtectedFromDeath = 35;
  static constexpr std::uint8_t DolphinLookingForTreasure = 38;
  static constexpr std::uint8_t RavagerStunned = 39;
  static constexpr std::uint8_t TrustingFailed = 40;
  static constexpr std::uint8_t TrustingSucceeded = 41;
  static constexpr std::uint8_t VillagerSweat = 42;
  static constexpr std::uint8_t FoxEat = 45;
  static constexpr std::uint8_t Teleport = 46;
  static constexpr std::uint8_t MainhandBreak = 47;
  static constexpr std::uint8_t OffhandBreak = 48;
  static constexpr std::uint8_t HeadBreak = 49;
  static constexpr std::uint8_t ChestBreak = 50;
  static constexpr std::uint8_t LegsBreak = 51;
  static constexpr std::uint8_t FeetBreak = 52;
  static constexpr std::uint8_t HoneySlide = 53;
  static constexpr std::uint8_t HoneyJump = 54;
  static constexpr std::uint8_t SwapHands = 55;
  static constexpr std::uint8_t CancelShakeWetness = 56;
  static constexpr std::uint8_t StartRam = 58;
  static constexpr std::uint8_t EndRam = 59;
  static constexpr std::uint8_t Poof = 60;
  static constexpr std::uint8_t TendrilsShiver = 61;
  static constexpr std::uint8_t SonicCharge = 62;
  static constexpr std::uint8_t SnifferDiggingSound = 63;
  static constexpr std::uint8_t ArmadilloPeek = 64;
  static constexpr std::uint8_t BodyBreak = 65;
  static constexpr std::uint8_t Shake = 66;
  static constexpr std::uint8_t DrownParticles = 67;
  static constexpr std::uint8_t SaddleBreak = 68;
  static constexpr std::uint8_t RavagerRoared = 69;
};

/// 对齐 26.1 `LivingEntity.entityEventForEquipmentBreak(EquipmentSlot)`。
constexpr std::uint8_t entityEventForEquipmentBreak(EquipmentSlot slot) noexcept {
  switch (slot) {
  case EquipmentSlot::MainHand:
    return EntityEvent::MainhandBreak;
  case EquipmentSlot::OffHand:
    return EntityEvent::OffhandBreak;
  case EquipmentSlot::Head:
    return EntityEvent::HeadBreak;
  case EquipmentSlot::Chest:
    return EntityEvent::ChestBreak;
  case EquipmentSlot::Legs:
    return EntityEvent::LegsBreak;
  case EquipmentSlot::Feet:
    return EntityEvent::FeetBreak;
  case EquipmentSlot::Body:
    return EntityEvent::BodyBreak;
  case EquipmentSlot::Saddle:
    return EntityEvent::SaddleBreak;
  case EquipmentSlot::Count:
    break;
  }
  return 0;
}

/// 对齐 26.1 `PlayerList.sendPlayerPermissionLevel` 的权限等级字节事件（24..28）。
constexpr std::uint8_t permissionLevelEntityEvent(int permissionLevel) noexcept {
  const int clamped = std::clamp(permissionLevel, 0, 4);
  return static_cast<std::uint8_t>(EntityEvent::PermissionLevelAll + clamped);
}

/// 返回已知 26.1 `EntityEvent` 字节值的规范名称；未知值返回 `"UNKNOWN"`。
constexpr std::string_view entityEventName(std::uint8_t eventId) noexcept {
  switch (eventId) {
  case EntityEvent::ArrowTippedParticles:
    return "ARROW_TIPPED_PARTICLES";
  case EntityEvent::Jump:
    return "JUMP";
  case EntityEvent::KineticHit:
    return "KINETIC_HIT";
  case EntityEvent::Death:
    return "DEATH";
  case EntityEvent::StartAttacking:
    return "START_ATTACKING";
  case EntityEvent::StopAttacking:
    return "STOP_ATTACKING";
  case EntityEvent::TamingFailed:
    return "TAMING_FAILED";
  case EntityEvent::TamingSucceeded:
    return "TAMING_SUCCEEDED";
  case EntityEvent::ShakeWetness:
    return "SHAKE_WETNESS";
  case EntityEvent::UseItemComplete:
    return "USE_ITEM_COMPLETE";
  case EntityEvent::EatGrass:
    return "EAT_GRASS";
  case EntityEvent::OfferFlower:
    return "OFFER_FLOWER";
  case EntityEvent::LoveHearts:
    return "LOVE_HEARTS";
  case EntityEvent::VillagerAngry:
    return "VILLAGER_ANGRY";
  case EntityEvent::VillagerHappy:
    return "VILLAGER_HAPPY";
  case EntityEvent::WitchHatMagic:
    return "WITCH_HAT_MAGIC";
  case EntityEvent::ZombieConverting:
    return "ZOMBIE_CONVERTING";
  case EntityEvent::FireworksExplode:
    return "FIREWORKS_EXPLODE";
  case EntityEvent::InLoveHearts:
    return "IN_LOVE_HEARTS";
  case EntityEvent::SquidAnimSynch:
    return "SQUID_ANIM_SYNCH";
  case EntityEvent::SilverfishMergeAnim:
    return "SILVERFISH_MERGE_ANIM";
  case EntityEvent::GuardianAttackSound:
    return "GUARDIAN_ATTACK_SOUND";
  case EntityEvent::ReducedDebugInfo:
    return "REDUCED_DEBUG_INFO";
  case EntityEvent::FullDebugInfo:
    return "FULL_DEBUG_INFO";
  case EntityEvent::PermissionLevelAll:
    return "PERMISSION_LEVEL_ALL";
  case EntityEvent::PermissionLevelModerators:
    return "PERMISSION_LEVEL_MODERATORS";
  case EntityEvent::PermissionLevelGamemasters:
    return "PERMISSION_LEVEL_GAMEMASTERS";
  case EntityEvent::PermissionLevelAdmins:
    return "PERMISSION_LEVEL_ADMINS";
  case EntityEvent::PermissionLevelOwners:
    return "PERMISSION_LEVEL_OWNERS";
  case EntityEvent::FishingRodReelIn:
    return "FISHING_ROD_REEL_IN";
  case EntityEvent::ArmorstandWobble:
    return "ARMORSTAND_WOBBLE";
  case EntityEvent::StopOfferFlower:
    return "STOP_OFFER_FLOWER";
  case EntityEvent::ProtectedFromDeath:
    return "PROTECTED_FROM_DEATH";
  case EntityEvent::DolphinLookingForTreasure:
    return "DOLPHIN_LOOKING_FOR_TREASURE";
  case EntityEvent::RavagerStunned:
    return "RAVAGER_STUNNED";
  case EntityEvent::TrustingFailed:
    return "TRUSTING_FAILED";
  case EntityEvent::TrustingSucceeded:
    return "TRUSTING_SUCCEEDED";
  case EntityEvent::VillagerSweat:
    return "VILLAGER_SWEAT";
  case EntityEvent::FoxEat:
    return "FOX_EAT";
  case EntityEvent::Teleport:
    return "TELEPORT";
  case EntityEvent::MainhandBreak:
    return "MAINHAND_BREAK";
  case EntityEvent::OffhandBreak:
    return "OFFHAND_BREAK";
  case EntityEvent::HeadBreak:
    return "HEAD_BREAK";
  case EntityEvent::ChestBreak:
    return "CHEST_BREAK";
  case EntityEvent::LegsBreak:
    return "LEGS_BREAK";
  case EntityEvent::FeetBreak:
    return "FEET_BREAK";
  case EntityEvent::HoneySlide:
    return "HONEY_SLIDE";
  case EntityEvent::HoneyJump:
    return "HONEY_JUMP";
  case EntityEvent::SwapHands:
    return "SWAP_HANDS";
  case EntityEvent::CancelShakeWetness:
    return "CANCEL_SHAKE_WETNESS";
  case EntityEvent::StartRam:
    return "START_RAM";
  case EntityEvent::EndRam:
    return "END_RAM";
  case EntityEvent::Poof:
    return "POOF";
  case EntityEvent::TendrilsShiver:
    return "TENDRILS_SHIVER";
  case EntityEvent::SonicCharge:
    return "SONIC_CHARGE";
  case EntityEvent::SnifferDiggingSound:
    return "SNIFFER_DIGGING_SOUND";
  case EntityEvent::ArmadilloPeek:
    return "ARMADILLO_PEEK";
  case EntityEvent::BodyBreak:
    return "BODY_BREAK";
  case EntityEvent::Shake:
    return "SHAKE";
  case EntityEvent::DrownParticles:
    return "DROWN_PARTICLES";
  case EntityEvent::SaddleBreak:
    return "SADDLE_BREAK";
  case EntityEvent::RavagerRoared:
    return "RAVAGER_ROARED";
  default:
    return "UNKNOWN";
  }
}

constexpr bool isKnownEntityEvent(std::uint8_t eventId) noexcept {
  return entityEventName(eventId) != "UNKNOWN";
}

} // namespace tuff
