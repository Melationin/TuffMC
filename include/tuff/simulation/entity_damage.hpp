#pragma once

#include "tuff/world/item/item.hpp"

#include <string_view>
#include <utility>
#include <vector>

namespace tuff::sim {

// VehicleEntity.hurtServer accumulates damage even for a fully shielded
// explosion. Only the host knows how to eject passengers or spawn drops.
template <class Vehicle>
bool applyVehicleDamage(Vehicle &vehicle, float amount) noexcept {
  vehicle.hurtDir = -vehicle.hurtDir;
  vehicle.hurtTime = 10;
  vehicle.damage += amount * 10.0f;
  return vehicle.damage > 40.0f;
}

inline int itemHealthAfterDamage(int health, float damage) noexcept {
  return static_cast<int>(health - damage);
}

// Matches ItemStack.canBeHurtBy (ItemStack.java:1105-1108) and built-in
// DataComponents.DAMAGE_RESISTANT defaults (fireResistant items & Items.NETHER_STAR).
template <class Matches>
bool canDamageItem(const ItemStack &stack, Matches matches) {
  if (stack.empty())
    return false;
  if (stack.components) {
    if (stack.components->isComponentRemoved("minecraft:damage_resistant"))
      return true;
    if (const nbt::Tag *dr =
            stack.components->getExtra(ComponentId::DamageResistant);
        dr && dr->isCompound()) {
      if (const nbt::Tag *types = dr->get("types")) {
        if (types->isString())
          return !matches(types->asStringView());
        if (types->isList()) {
          for (const nbt::Tag &entry : types->asList()) {
            if (entry.isString() && matches(entry.asStringView()))
              return false;
          }
          return true;
        }
      }
      return true;
    }
  }
  const Item *it = stack.item();
  if (!it)
    return true;
  if (it->fireResistant() && matches("#minecraft:is_fire"))
    return false;
  if (it == &Items::NETHER_STAR && matches("#minecraft:is_explosion"))
    return false;
  return true;
}

// Default explosion flags in DamageSource::fromKind(Explosion). The grid
// supports TNT explosions without an indirect mob or player damage source.
inline bool matchesExplosionDamage(std::string_view rawEntry) noexcept {
  const bool isTag = !rawEntry.empty() && rawEntry.front() == '#';
  if (isTag)
    rawEntry.remove_prefix(1);
  constexpr std::string_view kPrefix = "minecraft:";
  if (rawEntry.starts_with(kPrefix))
    rawEntry.remove_prefix(kPrefix.size());

  return rawEntry == "is_explosion" || rawEntry == "no_knockback" ||
         rawEntry == "always_kills_armor_stands" ||
         rawEntry == "always_hurts_ender_dragons" ||
         (!isTag && (rawEntry == "explosion" || rawEntry == "player_explosion" ||
                     rawEntry == "bad_respawn_point" || rawEntry == "fireworks"));
}

// Clear the component before invoking the host to prevent duplicate spills
// if spawning a drop re-enters the damage path.
template <class Spawn>
void spillDestroyedItem(ItemStack &item, Spawn spawn) {
  if (!item.components || item.empty())
    return;
  auto spill = [&]<ComponentId Id>() {
    const auto *contents = item.components->get<Id>();
    if (!contents || contents->empty())
      return false;
    const auto snapshot = *contents;
    ItemComponentData cleared = *item.components;
    cleared.clear(Id);
    item = withItemComponents(std::move(item), std::move(cleared));
    for (const ItemStack &inner : snapshot)
      if (!inner.empty())
        spawn(inner);
    return true;
  };
  if (item.item()->behavior() == ItemBehaviorKind::Bundle &&
      itemHasComponent(item, "minecraft:bundle_contents") &&
      spill.template operator()<ComponentId::BundleContents>())
    return;
  if (item.item()->primaryBlock())
    spill.template operator()<ComponentId::Container>();
}

} // namespace tuff::sim
