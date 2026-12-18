#pragma once
// 26.1 原版 DataComponentType 注册表 ID（0..109）与名称双向映射：
// 属于 tuff_core，不依赖任何 tuff/network/* 头文件，供 ItemComponentData 与编解码器共用。
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

namespace tuff {

enum class ComponentId : std::uint8_t {
  CustomData = 0,
  MaxStackSize = 1,
  MaxDamage = 2,
  Damage = 3,
  Unbreakable = 4,
  UseEffects = 5,
  CustomName = 6,
  MinimumAttackCharge = 7,
  DamageType = 8,
  ItemName = 9,
  ItemModel = 10,
  Lore = 11,
  Rarity = 12,
  Enchantments = 13,
  CanPlaceOn = 14,
  CanBreak = 15,
  AttributeModifiers = 16,
  CustomModelData = 17,
  TooltipDisplay = 18,
  RepairCost = 19,
  CreativeSlotLock = 20,
  EnchantmentGlintOverride = 21,
  IntangibleProjectile = 22,
  Food = 23,
  Consumable = 24,
  UseRemainder = 25,
  UseCooldown = 26,
  DamageResistant = 27,
  Tool = 28,
  Weapon = 29,
  AttackRange = 30,
  Enchantable = 31,
  Equippable = 32,
  Repairable = 33,
  Glider = 34,
  TooltipStyle = 35,
  DeathProtection = 36,
  BlocksAttacks = 37,
  PiercingWeapon = 38,
  KineticWeapon = 39,
  SwingAnimation = 40,
  AdditionalTradeCost = 41,
  StoredEnchantments = 42,
  Dye = 43,
  DyedColor = 44,
  MapColor = 45,
  MapId = 46,
  MapDecorations = 47,
  MapPostProcessing = 48,
  ChargedProjectiles = 49,
  BundleContents = 50,
  PotionContents = 51,
  PotionDurationScale = 52,
  SuspiciousStewEffects = 53,
  WritableBookContent = 54,
  WrittenBookContent = 55,
  Trim = 56,
  DebugStickState = 57,
  EntityData = 58,
  BucketEntityData = 59,
  BlockEntityData = 60,
  Instrument = 61,
  ProvidesTrimMaterial = 62,
  OminousBottleAmplifier = 63,
  JukeboxPlayable = 64,
  ProvidesBannerPatterns = 65,
  Recipes = 66,
  LodestoneTracker = 67,
  FireworkExplosion = 68,
  Fireworks = 69,
  Profile = 70,
  NoteBlockSound = 71,
  BannerPatterns = 72,
  BaseColor = 73,
  PotDecorations = 74,
  Container = 75,
  BlockState = 76,
  Bees = 77,
  Lock = 78,
  ContainerLoot = 79,
  BreakSound = 80,
  VillagerVariant = 81,
  WolfVariant = 82,
  WolfSoundVariant = 83,
  WolfCollar = 84,
  FoxVariant = 85,
  SalmonSize = 86,
  ParrotVariant = 87,
  TropicalFishPattern = 88,
  TropicalFishBaseColor = 89,
  TropicalFishPatternColor = 90,
  MooshroomVariant = 91,
  RabbitVariant = 92,
  PigVariant = 93,
  PigSoundVariant = 94,
  CowVariant = 95,
  CowSoundVariant = 96,
  ChickenVariant = 97,
  ChickenSoundVariant = 98,
  ZombieNautilusVariant = 99,
  FrogVariant = 100,
  HorseVariant = 101,
  PaintingVariant = 102,
  LlamaVariant = 103,
  AxolotlVariant = 104,
  CatVariant = 105,
  CatSoundVariant = 106,
  CatCollar = 107,
  SheepColor = 108,
  ShulkerColor = 109,
  Count = 110,
};

inline constexpr std::size_t kComponentTypeCount =
    static_cast<std::size_t>(ComponentId::Count);

inline constexpr std::array<std::string_view, kComponentTypeCount>
    kComponentTypeNames{{
        "minecraft:custom_data",
        "minecraft:max_stack_size",
        "minecraft:max_damage",
        "minecraft:damage",
        "minecraft:unbreakable",
        "minecraft:use_effects",
        "minecraft:custom_name",
        "minecraft:minimum_attack_charge",
        "minecraft:damage_type",
        "minecraft:item_name",
        "minecraft:item_model",
        "minecraft:lore",
        "minecraft:rarity",
        "minecraft:enchantments",
        "minecraft:can_place_on",
        "minecraft:can_break",
        "minecraft:attribute_modifiers",
        "minecraft:custom_model_data",
        "minecraft:tooltip_display",
        "minecraft:repair_cost",
        "minecraft:creative_slot_lock",
        "minecraft:enchantment_glint_override",
        "minecraft:intangible_projectile",
        "minecraft:food",
        "minecraft:consumable",
        "minecraft:use_remainder",
        "minecraft:use_cooldown",
        "minecraft:damage_resistant",
        "minecraft:tool",
        "minecraft:weapon",
        "minecraft:attack_range",
        "minecraft:enchantable",
        "minecraft:equippable",
        "minecraft:repairable",
        "minecraft:glider",
        "minecraft:tooltip_style",
        "minecraft:death_protection",
        "minecraft:blocks_attacks",
        "minecraft:piercing_weapon",
        "minecraft:kinetic_weapon",
        "minecraft:swing_animation",
        "minecraft:additional_trade_cost",
        "minecraft:stored_enchantments",
        "minecraft:dye",
        "minecraft:dyed_color",
        "minecraft:map_color",
        "minecraft:map_id",
        "minecraft:map_decorations",
        "minecraft:map_post_processing",
        "minecraft:charged_projectiles",
        "minecraft:bundle_contents",
        "minecraft:potion_contents",
        "minecraft:potion_duration_scale",
        "minecraft:suspicious_stew_effects",
        "minecraft:writable_book_content",
        "minecraft:written_book_content",
        "minecraft:trim",
        "minecraft:debug_stick_state",
        "minecraft:entity_data",
        "minecraft:bucket_entity_data",
        "minecraft:block_entity_data",
        "minecraft:instrument",
        "minecraft:provides_trim_material",
        "minecraft:ominous_bottle_amplifier",
        "minecraft:jukebox_playable",
        "minecraft:provides_banner_patterns",
        "minecraft:recipes",
        "minecraft:lodestone_tracker",
        "minecraft:firework_explosion",
        "minecraft:fireworks",
        "minecraft:profile",
        "minecraft:note_block_sound",
        "minecraft:banner_patterns",
        "minecraft:base_color",
        "minecraft:pot_decorations",
        "minecraft:container",
        "minecraft:block_state",
        "minecraft:bees",
        "minecraft:lock",
        "minecraft:container_loot",
        "minecraft:break_sound",
        "minecraft:villager/variant",
        "minecraft:wolf/variant",
        "minecraft:wolf/sound_variant",
        "minecraft:wolf/collar",
        "minecraft:fox/variant",
        "minecraft:salmon/size",
        "minecraft:parrot/variant",
        "minecraft:tropical_fish/pattern",
        "minecraft:tropical_fish/base_color",
        "minecraft:tropical_fish/pattern_color",
        "minecraft:mooshroom/variant",
        "minecraft:rabbit/variant",
        "minecraft:pig/variant",
        "minecraft:pig/sound_variant",
        "minecraft:cow/variant",
        "minecraft:cow/sound_variant",
        "minecraft:chicken/variant",
        "minecraft:chicken/sound_variant",
        "minecraft:zombie_nautilus/variant",
        "minecraft:frog/variant",
        "minecraft:horse/variant",
        "minecraft:painting/variant",
        "minecraft:llama/variant",
        "minecraft:axolotl/variant",
        "minecraft:cat/variant",
        "minecraft:cat/sound_variant",
        "minecraft:cat/collar",
        "minecraft:sheep/color",
        "minecraft:shulker/color",
    }};

constexpr bool isValidComponentId(int id) noexcept {
  return id >= 0 && static_cast<std::size_t>(id) < kComponentTypeCount;
}

constexpr std::string_view componentNameById(ComponentId id) noexcept {
  const auto idx = static_cast<std::size_t>(id);
  return idx < kComponentTypeCount ? kComponentTypeNames[idx] : std::string_view{};
}

constexpr std::string_view componentNameById(int id) noexcept {
  return isValidComponentId(id)
             ? kComponentTypeNames[static_cast<std::size_t>(id)]
             : std::string_view{};
}

namespace detail {
constexpr std::array<std::uint8_t, kComponentTypeCount>
buildSortedComponentIndices() noexcept {
  std::array<std::uint8_t, kComponentTypeCount> order{};
  for (std::size_t i = 0; i < kComponentTypeCount; ++i)
    order[i] = static_cast<std::uint8_t>(i);
  for (std::size_t i = 1; i < kComponentTypeCount; ++i) {
    const std::uint8_t key = order[i];
    const std::string_view keyName = kComponentTypeNames[key];
    std::size_t j = i;
    while (j > 0 && kComponentTypeNames[order[j - 1]] > keyName) {
      order[j] = order[j - 1];
      --j;
    }
    order[j] = key;
  }
  return order;
}

inline constexpr auto kSortedComponentIndices = buildSortedComponentIndices();
} // namespace detail

constexpr std::optional<ComponentId>
componentIdByName(std::string_view name) noexcept {
  if (name.empty())
    return std::nullopt;
  const bool hasColon = name.find(':') != std::string_view::npos;
  std::size_t lo = 0;
  std::size_t hi = kComponentTypeCount;
  while (lo < hi) {
    const std::size_t mid = lo + (hi - lo) / 2;
    const std::uint8_t idx = detail::kSortedComponentIndices[mid];
    const std::string_view candidate =
        hasColon ? kComponentTypeNames[idx]
                 : kComponentTypeNames[idx].substr(10); // strip "minecraft:"
    if (candidate < name) {
      lo = mid + 1;
    } else if (candidate > name) {
      hi = mid;
    } else {
      return static_cast<ComponentId>(idx);
    }
  }
  return std::nullopt;
}

} // namespace tuff
