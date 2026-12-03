#include "tuff/world/item/item_combat_use.hpp"

#include "tuff/world/fluid/fluid.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/level_effects.hpp"

#include <algorithm>
#include <cmath>
#include <memory>
#include <numbers>

namespace tuff {
namespace {

EquipmentSlot resolveUsedHand(const ServerPlayer &player,
                              const ItemStack &stack) {
  if (player.getItemBySlot(EquipmentSlot::MainHand)
          .isSameItemSameComponents(stack)) {
    return EquipmentSlot::MainHand;
  }
  if (player.getItemBySlot(EquipmentSlot::OffHand)
          .isSameItemSameComponents(stack)) {
    return EquipmentSlot::OffHand;
  }
  return EquipmentSlot::MainHand;
}

bool isPlayerInWaterOrRain(World &world, const ServerPlayer &player) {
  if (player.isInWater(world) || player.isInWater())
    return true;
  if (world.isRainingAt(player.blockPosition()))
    return true;
  const Pos topPos{
      static_cast<int>(std::floor(player.position.x)),
      static_cast<int>(std::floor(player.boundingBox().maxY)),
      static_cast<int>(std::floor(player.position.z)),
  };
  return world.isRainingAt(topPos);
}

void shrinkOne(ItemStack &stack, bool creative) {
  if (creative || stack.empty())
    return;
  --stack.count;
  if (stack.count <= 0)
    stack = {};
}

} // namespace

ItemUseResult shieldUse(World &, const Item &, ItemStack &stack,
                        const ItemUseParams &params) {
  ItemUseResult result;
  if (params.player) {
    const EquipmentSlot hand = resolveUsedHand(*params.player, stack);
    params.player->startUsingItem(hand, stack, 72000);
  }
  result.outcome = InteractionOutcome::Consume;
  return result;
}

ItemUseResult tridentUseWithRiptide(World &world, const Item &,
                                    ItemStack &stack,
                                    const ItemUseParams &params) {
  ItemUseResult result;
  if (stack.isDamageableItem() && stack.damageValue() >= stack.maxDamage() - 1) {
    result.outcome = InteractionOutcome::Fail;
    return result;
  }
  const int riptide = stack.enchantmentLevel("minecraft:riptide");
  if (riptide > 0) {
    bool wet = false;
    if (params.player) {
      wet = isPlayerInWaterOrRain(world, *params.player);
    } else {
      const Pos p{
          static_cast<int>(std::floor(params.eyePos.x)),
          static_cast<int>(std::floor(params.eyePos.y)),
          static_cast<int>(std::floor(params.eyePos.z)),
      };
      wet = world.isRainingAt(p) ||
            fluidHasTag(fluidStateOf(world.getBlock(p)).getType(),
                        FluidTag::Water);
    }
    if (!wet) {
      result.outcome = InteractionOutcome::Fail;
      return result;
    }
  }
  if (params.player) {
    const EquipmentSlot hand = resolveUsedHand(*params.player, stack);
    params.player->startUsingItem(hand, stack, 72000);
  }
  result.outcome = InteractionOutcome::Consume;
  return result;
}

ItemUseResult tridentReleaseUsingFull(World &world, const Item &,
                                      ItemStack &stack,
                                      const ItemUseParams &params,
                                      int useTicks) {
  ItemUseResult result;
  if (useTicks < 10)
    return result;
  if (stack.isDamageableItem() && stack.damageValue() >= stack.maxDamage() - 1)
    return result;

  const int riptide = stack.enchantmentLevel("minecraft:riptide");
  if (riptide > 0) {
    if (!params.player || params.player->isPassenger() ||
        !isPlayerInWaterOrRain(world, *params.player)) {
      return result;
    }

    if (stack.hurtAndBreak(1, params.creative, &world.random) && params.player) {
      params.player->broadcastBreakEvent(
          world,
          params.mainHand ? EquipmentSlot::MainHand : EquipmentSlot::OffHand);
    }

    const float riptideStrength =
        3.0f * static_cast<float>(1 + riptide) / 4.0f;
    const float yRot = params.player->yaw;
    const float xRot = params.player->pitch;
    constexpr double degToRad = std::numbers::pi / 180.0;
    double xd = -std::sin(static_cast<double>(yRot) * degToRad) *
                std::cos(static_cast<double>(xRot) * degToRad);
    double yd = -std::sin(static_cast<double>(xRot) * degToRad);
    double zd = std::cos(static_cast<double>(yRot) * degToRad) *
                std::cos(static_cast<double>(xRot) * degToRad);
    const double dist = std::sqrt(xd * xd + yd * yd + zd * zd);
    if (dist > 1.0e-7) {
      xd *= static_cast<double>(riptideStrength) / dist;
      yd *= static_cast<double>(riptideStrength) / dist;
      zd *= static_cast<double>(riptideStrength) / dist;
    }
    params.player->push(xd, yd, zd);
    params.player->startAutoSpinAttack(20, 8.0f, stack);
    if (params.player->onGround) {
      params.player->move(world, MoverType::Self, {0.0, 1.1999999, 0.0});
    }

    std::string_view soundId = "minecraft:item.trident.riptide_1";
    if (riptide >= 3)
      soundId = "minecraft:item.trident.riptide_3";
    else if (riptide == 2)
      soundId = "minecraft:item.trident.riptide_2";
    world.playSound(soundId, SoundSource::Players, params.player->position,
                    1.0f, 1.0f);
    result.outcome = InteractionOutcome::Success;
    return result;
  }

  if (stack.hurtAndBreak(1, params.creative, &world.random) && params.player) {
    params.player->broadcastBreakEvent(
        world,
        params.mainHand ? EquipmentSlot::MainHand : EquipmentSlot::OffHand);
  }
  ItemStack thrownWeapon = stack;
  thrownWeapon.count = 1;

  auto trident = std::make_shared<ThrownTrident>();
  if (params.player)
    trident->setOwner(params.player);
  trident->setFiredFromWeapon(std::move(thrownWeapon));
  trident->setPos(params.eyePos);
  trident->shootFromRotation(world, params.pitch, params.yaw, 0.0f, 2.5f, 1.0f);
  trident->pickup = params.creative ? AbstractArrow::Pickup::CreativeOnly
                                    : AbstractArrow::Pickup::Allowed;
  trident->loyalty = static_cast<std::uint8_t>(
      std::clamp(stack.enchantmentLevel("minecraft:loyalty"), 0, 127));
  trident->foil = stack.components && !stack.components->enchantments.empty();
  trident->syncDataFields();
  world.addEntity(std::move(trident));
  world.playSound("minecraft:item.trident.throw", SoundSource::Players,
                  params.eyePos, 1.0f, 1.0f);
  shrinkOne(stack, params.creative);
  result.outcome = InteractionOutcome::Success;
  return result;
}

ItemUseResult fishingRodUse(World &world, const Item &, ItemStack &stack,
                            const ItemUseParams &params) {
  ItemUseResult result;
  if (!params.player)
    return result;

  if (params.player->fishingHookId.has_value()) {
    FishingHook *existing = nullptr;
    for (const auto &e : world.entities) {
      if (e && !e->isRemoved() && e->id == *params.player->fishingHookId) {
        existing = dynamic_cast<FishingHook *>(e.get());
        break;
      }
    }
    if (existing) {
      const int dmg = existing->retrieve(world, stack);
      if (dmg > 0) {
        if (stack.hurtAndBreak(dmg, params.creative, &world.random)) {
          params.player->broadcastBreakEvent(
              world,
              params.mainHand ? EquipmentSlot::MainHand : EquipmentSlot::OffHand);
        }
      }
      world.playSound(
          "minecraft:entity.fishing_bobber.retrieve", SoundSource::Neutral,
          params.player->position, 1.0f,
          0.4f / (world.random.nextFloat() * 0.4f + 0.8f));
      world.gameEvent(GameEventId::ItemInteractFinish, params.player->position,
                      GameEventContext::of(params.player));
      result.outcome = InteractionOutcome::Success;
      return result;
    }
    params.player->fishingHookId.reset();
  }

  world.playSound("minecraft:entity.fishing_bobber.throw", SoundSource::Neutral,
                  params.player->position, 0.5f,
                  0.4f / (world.random.nextFloat() * 0.4f + 0.8f));
  const int lureSpeed =
      std::max(0, stack.enchantmentLevel("minecraft:lure") * 5 * 20);
  const int luck =
      std::max(0, stack.enchantmentLevel("minecraft:luck_of_the_sea"));
  auto hook =
      std::make_shared<FishingHook>(world, *params.player, luck, lureSpeed);
  if (auto added = world.addEntity(std::move(hook))) {
    params.player->fishingHookId = added->id;
  }
  world.gameEvent(GameEventId::ItemInteractStart, params.player->position,
                  GameEventContext::of(params.player));
  result.outcome = InteractionOutcome::Success;
  return result;
}

ItemUseResult fireworkRocketUse(World &world, const Item &, ItemStack &stack,
                                const ItemUseParams &params) {
  ItemUseResult result;
  if (!params.player || !params.player->isFallFlying())
    return result;

  auto rocket =
      std::make_shared<FireworkRocketEntity>(world, stack, *params.player);
  rocket->markLaunchSoundPlayed();
  world.addEntity(std::move(rocket));
  world.playSound("minecraft:entity.firework_rocket.launch",
                  SoundSource::Ambient, params.player->position, 3.0f, 1.0f);
  shrinkOne(stack, params.creative);
  result.outcome = InteractionOutcome::Success;
  return result;
}

ItemUseResult fireworkRocketUseOn(World &world, const Item &, ItemStack &stack,
                                  const ItemUseOnParams &params) {
  ItemUseResult result;
  if (params.player && params.player->isFallFlying())
    return result;

  Vec3 base = params.clickLocation;
  if (base.x == 0.0 && base.y == 0.0 && base.z == 0.0 &&
      (params.clickedPos.x != 0 || params.clickedPos.y != 0 ||
       params.clickedPos.z != 0)) {
    base = {static_cast<double>(params.clickedPos.x) + 0.5,
            static_cast<double>(params.clickedPos.y) + 0.5,
            static_cast<double>(params.clickedPos.z) + 0.5};
  }
  const Pos step = Pos{}.relative(params.clickedFace);
  const Vec3 spawnPos{
      base.x + static_cast<double>(step.x) * 0.15,
      base.y + static_cast<double>(step.y) * 0.15,
      base.z + static_cast<double>(step.z) * 0.15,
  };
  auto rocket = std::make_shared<FireworkRocketEntity>(world, spawnPos, stack,
                                                       params.player, false);
  rocket->markLaunchSoundPlayed();
  world.addEntity(std::move(rocket));
  world.playSound("minecraft:entity.firework_rocket.launch",
                  SoundSource::Ambient, spawnPos, 3.0f, 1.0f);
  shrinkOne(stack, params.creative);
  result.outcome = InteractionOutcome::Success;
  return result;
}

} // namespace tuff
