#include "tuff/world/item/potion_brewing.hpp"
#include "tuff/world/item/potion.hpp"

#include <array>
#include <string>

namespace tuff {
namespace {

struct ContainerMix {
  std::string_view fromItem;
  std::string_view ingredient;
  std::string_view toItem;
};

struct PotionMix {
  std::string_view fromPotion;
  std::string_view ingredient;
  std::string_view toPotion;
};

constexpr std::array<std::string_view, 3> kPotionContainers = {
    "minecraft:potion",
    "minecraft:splash_potion",
    "minecraft:lingering_potion",
};

constexpr std::array<ContainerMix, 2> kContainerMixes = {{
    {"minecraft:potion", "minecraft:gunpowder", "minecraft:splash_potion"},
    {"minecraft:splash_potion", "minecraft:dragon_breath",
     "minecraft:lingering_potion"},
}};

constexpr auto kPotionMixes = std::to_array<PotionMix>({
    // Base mixes on water
    {"minecraft:water", "minecraft:glowstone_dust", "minecraft:thick"},
    {"minecraft:water", "minecraft:redstone", "minecraft:mundane"},
    {"minecraft:water", "minecraft:nether_wart", "minecraft:awkward"},

    // Trial Chambers potions (addStartMix -> water->mundane, awkward->potion)
    {"minecraft:water", "minecraft:breeze_rod", "minecraft:mundane"},
    {"minecraft:awkward", "minecraft:breeze_rod", "minecraft:wind_charged"},
    {"minecraft:water", "minecraft:slime_block", "minecraft:mundane"},
    {"minecraft:awkward", "minecraft:slime_block", "minecraft:oozing"},
    {"minecraft:water", "minecraft:stone", "minecraft:mundane"},
    {"minecraft:awkward", "minecraft:stone", "minecraft:infested"},
    {"minecraft:water", "minecraft:cobweb", "minecraft:mundane"},
    {"minecraft:awkward", "minecraft:cobweb", "minecraft:weaving"},

    // Night Vision & Invisibility
    {"minecraft:awkward", "minecraft:golden_carrot", "minecraft:night_vision"},
    {"minecraft:night_vision", "minecraft:redstone",
     "minecraft:long_night_vision"},
    {"minecraft:night_vision", "minecraft:fermented_spider_eye",
     "minecraft:invisibility"},
    {"minecraft:long_night_vision", "minecraft:fermented_spider_eye",
     "minecraft:long_invisibility"},
    {"minecraft:invisibility", "minecraft:redstone",
     "minecraft:long_invisibility"},

    // Fire Resistance
    {"minecraft:water", "minecraft:magma_cream", "minecraft:mundane"},
    {"minecraft:awkward", "minecraft:magma_cream",
     "minecraft:fire_resistance"},
    {"minecraft:fire_resistance", "minecraft:redstone",
     "minecraft:long_fire_resistance"},

    // Leaping & Slowness
    {"minecraft:water", "minecraft:rabbit_foot", "minecraft:mundane"},
    {"minecraft:awkward", "minecraft:rabbit_foot", "minecraft:leaping"},
    {"minecraft:leaping", "minecraft:redstone", "minecraft:long_leaping"},
    {"minecraft:leaping", "minecraft:glowstone_dust",
     "minecraft:strong_leaping"},
    {"minecraft:leaping", "minecraft:fermented_spider_eye",
     "minecraft:slowness"},
    {"minecraft:long_leaping", "minecraft:fermented_spider_eye",
     "minecraft:long_slowness"},
    {"minecraft:slowness", "minecraft:redstone", "minecraft:long_slowness"},
    {"minecraft:slowness", "minecraft:glowstone_dust",
     "minecraft:strong_slowness"},

    // Turtle Master
    {"minecraft:awkward", "minecraft:turtle_helmet",
     "minecraft:turtle_master"},
    {"minecraft:turtle_master", "minecraft:redstone",
     "minecraft:long_turtle_master"},
    {"minecraft:turtle_master", "minecraft:glowstone_dust",
     "minecraft:strong_turtle_master"},

    // Swiftness & Swiftness->Slowness
    {"minecraft:swiftness", "minecraft:fermented_spider_eye",
     "minecraft:slowness"},
    {"minecraft:long_swiftness", "minecraft:fermented_spider_eye",
     "minecraft:long_slowness"},
    {"minecraft:water", "minecraft:sugar", "minecraft:mundane"},
    {"minecraft:awkward", "minecraft:sugar", "minecraft:swiftness"},
    {"minecraft:swiftness", "minecraft:redstone", "minecraft:long_swiftness"},
    {"minecraft:swiftness", "minecraft:glowstone_dust",
     "minecraft:strong_swiftness"},

    // Water Breathing
    {"minecraft:awkward", "minecraft:pufferfish", "minecraft:water_breathing"},
    {"minecraft:water_breathing", "minecraft:redstone",
     "minecraft:long_water_breathing"},

    // Healing & Harming
    {"minecraft:water", "minecraft:glistering_melon_slice",
     "minecraft:mundane"},
    {"minecraft:awkward", "minecraft:glistering_melon_slice",
     "minecraft:healing"},
    {"minecraft:healing", "minecraft:glowstone_dust",
     "minecraft:strong_healing"},
    {"minecraft:healing", "minecraft:fermented_spider_eye",
     "minecraft:harming"},
    {"minecraft:strong_healing", "minecraft:fermented_spider_eye",
     "minecraft:strong_harming"},
    {"minecraft:harming", "minecraft:glowstone_dust",
     "minecraft:strong_harming"},

    // Poison & Poison->Harming
    {"minecraft:poison", "minecraft:fermented_spider_eye",
     "minecraft:harming"},
    {"minecraft:long_poison", "minecraft:fermented_spider_eye",
     "minecraft:harming"},
    {"minecraft:strong_poison", "minecraft:fermented_spider_eye",
     "minecraft:strong_harming"},
    {"minecraft:water", "minecraft:spider_eye", "minecraft:mundane"},
    {"minecraft:awkward", "minecraft:spider_eye", "minecraft:poison"},
    {"minecraft:poison", "minecraft:redstone", "minecraft:long_poison"},
    {"minecraft:poison", "minecraft:glowstone_dust", "minecraft:strong_poison"},

    // Regeneration
    {"minecraft:water", "minecraft:ghast_tear", "minecraft:mundane"},
    {"minecraft:awkward", "minecraft:ghast_tear", "minecraft:regeneration"},
    {"minecraft:regeneration", "minecraft:redstone",
     "minecraft:long_regeneration"},
    {"minecraft:regeneration", "minecraft:glowstone_dust",
     "minecraft:strong_regeneration"},

    // Strength
    {"minecraft:water", "minecraft:blaze_powder", "minecraft:mundane"},
    {"minecraft:awkward", "minecraft:blaze_powder", "minecraft:strength"},
    {"minecraft:strength", "minecraft:redstone", "minecraft:long_strength"},
    {"minecraft:strength", "minecraft:glowstone_dust",
     "minecraft:strong_strength"},

    // Weakness & Slow Falling
    {"minecraft:water", "minecraft:fermented_spider_eye",
     "minecraft:weakness"},
    {"minecraft:weakness", "minecraft:redstone", "minecraft:long_weakness"},
    {"minecraft:awkward", "minecraft:phantom_membrane",
     "minecraft:slow_falling"},
    {"minecraft:slow_falling", "minecraft:redstone",
     "minecraft:long_slow_falling"},
});

std::string normalizedPotionId(const ItemStack &stack) {
  if (itemIsComponentRemoved(stack, "minecraft:potion_contents"))
    return {};
  const auto *pc = stack.components
                       ? stack.components->get<ComponentId::PotionContents>()
                       : nullptr;
  if (!pc || pc->potionId.empty())
    return {};
  const PotionDef *def = potionByName(pc->potionId);
  return def ? std::string(def->name) : std::string{};
}

} // namespace

bool PotionBrewing::isContainer(const ItemStack &stack) {
  if (stack.empty())
    return false;
  for (std::string_view id : kPotionContainers) {
    if (stack.id() == id)
      return true;
  }
  return false;
}

bool PotionBrewing::isContainerIngredient(const ItemStack &ingredient) {
  if (ingredient.empty())
    return false;
  for (const ContainerMix &mix : kContainerMixes) {
    if (ingredient.id() == mix.ingredient)
      return true;
  }
  return false;
}

bool PotionBrewing::isPotionIngredient(const ItemStack &ingredient) {
  if (ingredient.empty())
    return false;
  for (const PotionMix &mix : kPotionMixes) {
    if (ingredient.id() == mix.ingredient)
      return true;
  }
  return false;
}

bool PotionBrewing::isIngredient(const ItemStack &ingredient) {
  return isContainerIngredient(ingredient) || isPotionIngredient(ingredient);
}

bool PotionBrewing::isBrewingFuel(const ItemStack &stack) {
  if (stack.empty())
    return false;
  const Item *it = stack.item();
  return it && it->hasTag("minecraft:brewing_fuel");
}

bool PotionBrewing::hasContainerMix(const ItemStack &source,
                                    const ItemStack &ingredient) {
  if (source.empty() || ingredient.empty())
    return false;
  for (const ContainerMix &mix : kContainerMixes) {
    if (source.id() == mix.fromItem && ingredient.id() == mix.ingredient)
      return true;
  }
  return false;
}

bool PotionBrewing::hasPotionMix(const ItemStack &source,
                                 const ItemStack &ingredient) {
  const std::string potionId = normalizedPotionId(source);
  if (potionId.empty() || ingredient.empty())
    return false;
  for (const PotionMix &mix : kPotionMixes) {
    if (mix.fromPotion == potionId && mix.ingredient == ingredient.id())
      return true;
  }
  return false;
}

bool PotionBrewing::hasMix(const ItemStack &source,
                           const ItemStack &ingredient) {
  if (!isContainer(source))
    return false;
  return hasContainerMix(source, ingredient) ||
         hasPotionMix(source, ingredient);
}

ItemStack PotionBrewing::mix(const ItemStack &ingredient,
                             const ItemStack &source) {
  if (source.empty())
    return source;
  const std::string potionId = normalizedPotionId(source);
  if (potionId.empty())
    return source;
  for (const ContainerMix &mix : kContainerMixes) {
    if (source.id() == mix.fromItem && ingredient.id() == mix.ingredient)
      return makePotionStack(mix.toItem, potionId, 1);
  }
  for (const PotionMix &mix : kPotionMixes) {
    if (mix.fromPotion == potionId && mix.ingredient == ingredient.id())
      return makePotionStack(std::string(source.id()), mix.toPotion, 1);
  }
  return source;
}

} // namespace tuff
