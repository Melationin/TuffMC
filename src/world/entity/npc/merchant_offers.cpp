#include "redstone/world/entity/npc/merchant_offers.hpp"

#include "redstone/world/item/item.hpp"
#include "redstone/world/level/engine_types.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <vector>

namespace redstone {
namespace {

constexpr std::array<std::string_view, kVillagerTypeCount> kVillagerTypeNames{{
    "minecraft:desert",
    "minecraft:jungle",
    "minecraft:plains",
    "minecraft:savanna",
    "minecraft:snow",
    "minecraft:swamp",
    "minecraft:taiga",
}};

constexpr std::array<std::string_view, kVillagerProfessionCount>
    kVillagerProfessionNames{{
        "minecraft:none",
        "minecraft:armorer",
        "minecraft:butcher",
        "minecraft:cartographer",
        "minecraft:cleric",
        "minecraft:farmer",
        "minecraft:fisherman",
        "minecraft:fletcher",
        "minecraft:leatherworker",
        "minecraft:librarian",
        "minecraft:mason",
        "minecraft:nitwit",
        "minecraft:shepherd",
        "minecraft:toolsmith",
        "minecraft:weaponsmith",
    }};

struct BiomeVillagerTypeEntry {
  std::string_view biome;
  VillagerTypeId type;
};

// 精确对齐 26.1 VillagerType.BY_BIOME（共 29 项映射，其余默认 Plains）。
constexpr BiomeVillagerTypeEntry kBiomeVillagerTypes[] = {
    {"badlands", VillagerTypeId::Desert},
    {"desert", VillagerTypeId::Desert},
    {"eroded_badlands", VillagerTypeId::Desert},
    {"wooded_badlands", VillagerTypeId::Desert},
    {"bamboo_jungle", VillagerTypeId::Jungle},
    {"jungle", VillagerTypeId::Jungle},
    {"sparse_jungle", VillagerTypeId::Jungle},
    {"savanna_plateau", VillagerTypeId::Savanna},
    {"savanna", VillagerTypeId::Savanna},
    {"windswept_savanna", VillagerTypeId::Savanna},
    {"deep_frozen_ocean", VillagerTypeId::Snow},
    {"frozen_ocean", VillagerTypeId::Snow},
    {"frozen_river", VillagerTypeId::Snow},
    {"ice_spikes", VillagerTypeId::Snow},
    {"snowy_beach", VillagerTypeId::Snow},
    {"snowy_taiga", VillagerTypeId::Snow},
    {"snowy_plains", VillagerTypeId::Snow},
    {"grove", VillagerTypeId::Snow},
    {"snowy_slopes", VillagerTypeId::Snow},
    {"frozen_peaks", VillagerTypeId::Snow},
    {"jagged_peaks", VillagerTypeId::Snow},
    {"swamp", VillagerTypeId::Swamp},
    {"mangrove_swamp", VillagerTypeId::Swamp},
    {"old_growth_spruce_taiga", VillagerTypeId::Taiga},
    {"old_growth_pine_taiga", VillagerTypeId::Taiga},
    {"windswept_gravelly_hills", VillagerTypeId::Taiga},
    {"windswept_hills", VillagerTypeId::Taiga},
    {"taiga", VillagerTypeId::Taiga},
    {"windswept_forest", VillagerTypeId::Taiga},
};

struct ProfessionPoiPair {
  VillagerProfessionId profession;
  PoiTypeId poi;
};

constexpr ProfessionPoiPair kProfessionPois[] = {
    {VillagerProfessionId::Armorer, PoiTypeId::Armorer},
    {VillagerProfessionId::Butcher, PoiTypeId::Butcher},
    {VillagerProfessionId::Cartographer, PoiTypeId::Cartographer},
    {VillagerProfessionId::Cleric, PoiTypeId::Cleric},
    {VillagerProfessionId::Farmer, PoiTypeId::Farmer},
    {VillagerProfessionId::Fisherman, PoiTypeId::Fisherman},
    {VillagerProfessionId::Fletcher, PoiTypeId::Fletcher},
    {VillagerProfessionId::Leatherworker, PoiTypeId::Leatherworker},
    {VillagerProfessionId::Librarian, PoiTypeId::Librarian},
    {VillagerProfessionId::Mason, PoiTypeId::Mason},
    {VillagerProfessionId::Shepherd, PoiTypeId::Shepherd},
    {VillagerProfessionId::Toolsmith, PoiTypeId::Toolsmith},
    {VillagerProfessionId::Weaponsmith, PoiTypeId::Weaponsmith},
};

std::string_view stripNamespace(std::string_view sv) noexcept {
  if (sv.starts_with("minecraft:"))
    sv.remove_prefix(10);
  return sv;
}

void addNbtTag(nbt::Tag &compound, std::string key, nbt::Tag value) {
  compound.compoundOrder.push_back(key);
  compound.compound.emplace(std::move(key), std::move(value));
}

nbt::Tag intTag(std::uint8_t type, std::int64_t value) {
  nbt::Tag t;
  t.type = type;
  t.number = value;
  return t;
}

nbt::Tag floatTag(float value) {
  nbt::Tag t;
  t.type = 5;
  t.real = value;
  return t;
}

std::optional<std::int64_t> intField(const nbt::Tag &c, std::string_view key) {
  const nbt::Tag *t = c.get(std::string(key));
  if (!t || t->type < 1 || t->type > 4)
    return std::nullopt;
  return t->number;
}

std::optional<float> floatField(const nbt::Tag &c, std::string_view key) {
  const nbt::Tag *t = c.get(std::string(key));
  if (!t)
    return std::nullopt;
  if (t->type == 5 || t->type == 6)
    return static_cast<float>(t->real);
  if (t->type >= 1 && t->type <= 4)
    return static_cast<float>(t->number);
  return std::nullopt;
}

bool itemMatchesCost(const ItemStack &cost, const ItemStack &input) {
  if (cost.empty() || input.empty())
    return false;
  if (cost.hasNonEmptyComponents())
    return cost.isSameItemSameComponents(input);
  return cost.isSameItem(input);
}

// ---------------------------------------------------------------------------
// 26.1 VillagerTrades 静态定义与随机生成器
// ---------------------------------------------------------------------------
constexpr std::uint32_t villagerTypeBit(VillagerTypeId t) noexcept {
  return std::uint32_t{1} << static_cast<std::uint32_t>(t);
}

constexpr std::uint32_t kAllVillagerTypesMask =
    (std::uint32_t{1} << kVillagerTypeCount) - 1u;

enum class TradeKind : std::uint8_t {
  Fixed = 0,
  EnchantedBook,
  EnchantedEquipment,
  DyedLeather,
  TippedArrow,
  SuspiciousStew,
  ExplorerMap,
};

struct TradeEntryDef {
  std::string_view costA;
  int countA = 1;
  std::string_view costB{};
  int countB = 0;
  std::string_view result;
  int countResult = 1;
  int maxUses = 12;
  int xp = 1;
  float priceMultiplier = 0.05f;
  TradeKind kind = TradeKind::Fixed;
  std::uint32_t typeMask = kAllVillagerTypesMask;
  std::string_view mapLabel{};
};

struct EnchantmentSpec {
  std::string_view id;
  int maxLevel = 1;
  bool isTreasure = false;
  bool onArmor = false;
  bool onHelmet = false;
  bool onBoots = false;
  bool onSword = false;
  bool onAxe = false;
  bool onTool = false;
  bool onFishingRod = false;
  bool onBow = false;
  bool onCrossbow = false;
};

// 对齐 26.1 EnchantmentTags.TRADEABLE 与 VanillaEnchantmentTagsProvider。
constexpr EnchantmentSpec kTradeableEnchantments[] = {
    // 护甲类 (NON_TREASURE)
    {"minecraft:protection", 4, false, true, true, true, false, false, false, false, false, false},
    {"minecraft:fire_protection", 4, false, true, true, true, false, false, false, false, false, false},
    {"minecraft:feather_falling", 4, false, false, false, true, false, false, false, false, false, false},
    {"minecraft:blast_protection", 4, false, true, true, true, false, false, false, false, false, false},
    {"minecraft:projectile_protection", 4, false, true, true, true, false, false, false, false, false, false},
    {"minecraft:respiration", 3, false, false, true, false, false, false, false, false, false, false},
    {"minecraft:aqua_affinity", 1, false, false, true, false, false, false, false, false, false, false},
    {"minecraft:thorns", 3, false, true, true, true, false, false, false, false, false, false},
    {"minecraft:depth_strider", 3, false, false, false, true, false, false, false, false, false, false},
    // 武器类
    {"minecraft:sharpness", 5, false, false, false, false, true, true, false, false, false, false},
    {"minecraft:smite", 5, false, false, false, false, true, true, false, false, false, false},
    {"minecraft:bane_of_arthropods", 5, false, false, false, false, true, true, false, false, false, false},
    {"minecraft:knockback", 2, false, false, false, false, true, false, false, false, false, false},
    {"minecraft:fire_aspect", 2, false, false, false, false, true, false, false, false, false, false},
    {"minecraft:looting", 3, false, false, false, false, true, false, false, false, false, false},
    {"minecraft:sweeping_edge", 3, false, false, false, false, true, false, false, false, false, false},
    // 工具/耐久类
    {"minecraft:efficiency", 5, false, false, false, false, false, true, true, false, false, false},
    {"minecraft:silk_touch", 1, false, false, false, false, false, true, true, false, false, false},
    {"minecraft:unbreaking", 3, false, true, true, true, true, true, true, true, true, true},
    {"minecraft:fortune", 3, false, false, false, false, false, true, true, false, false, false},
    // 弓/弩/钓竿/三叉戟/重锤/矛
    {"minecraft:power", 5, false, false, false, false, false, false, false, false, true, false},
    {"minecraft:punch", 2, false, false, false, false, false, false, false, false, true, false},
    {"minecraft:flame", 1, false, false, false, false, false, false, false, false, true, false},
    {"minecraft:infinity", 1, false, false, false, false, false, false, false, false, true, false},
    {"minecraft:luck_of_the_sea", 3, false, false, false, false, false, false, false, true, false, false},
    {"minecraft:lure", 3, false, false, false, false, false, false, false, true, false, false},
    {"minecraft:loyalty", 3, false, false, false, false, false, false, false, false, false, false},
    {"minecraft:impaling", 5, false, false, false, false, false, false, false, false, false, false},
    {"minecraft:riptide", 3, false, false, false, false, false, false, false, false, false, false},
    {"minecraft:channeling", 1, false, false, false, false, false, false, false, false, false, false},
    {"minecraft:multishot", 1, false, false, false, false, false, false, false, false, false, true},
    {"minecraft:quick_charge", 3, false, false, false, false, false, false, false, false, false, true},
    {"minecraft:piercing", 4, false, false, false, false, false, false, false, false, false, true},
    {"minecraft:density", 5, false, false, false, false, false, false, false, false, false, false},
    {"minecraft:breach", 4, false, false, false, false, false, false, false, false, false, false},
    {"minecraft:lunge", 3, false, false, false, false, false, false, false, false, false, false},
    // 26.1 TRADEABLE 额外包含的 TREASURE 附魔（DOUBLE_TRADE_PRICE）
    {"minecraft:binding_curse", 1, true, false, false, false, false, false, false, false, false, false},
    {"minecraft:vanishing_curse", 1, true, false, false, false, false, false, false, false, false, false},
    {"minecraft:frost_walker", 2, true, false, false, false, false, false, false, false, false, false},
    {"minecraft:mending", 1, true, false, false, false, false, false, false, false, false, false},
};

// 对齐 26.1 PotionTags.TRADEABLE（42 种）。
constexpr std::string_view kTradeablePotions[] = {
    "minecraft:wind_charged",     "minecraft:oozing",
    "minecraft:infested",         "minecraft:weaving",
    "minecraft:night_vision",     "minecraft:long_night_vision",
    "minecraft:invisibility",     "minecraft:long_invisibility",
    "minecraft:fire_resistance",  "minecraft:long_fire_resistance",
    "minecraft:leaping",          "minecraft:long_leaping",
    "minecraft:strong_leaping",   "minecraft:slowness",
    "minecraft:long_slowness",    "minecraft:strong_slowness",
    "minecraft:turtle_master",    "minecraft:long_turtle_master",
    "minecraft:strong_turtle_master",
    "minecraft:swiftness",        "minecraft:long_swiftness",
    "minecraft:strong_swiftness", "minecraft:water_breathing",
    "minecraft:long_water_breathing",
    "minecraft:healing",          "minecraft:strong_healing",
    "minecraft:harming",          "minecraft:strong_harming",
    "minecraft:poison",           "minecraft:long_poison",
    "minecraft:strong_poison",    "minecraft:regeneration",
    "minecraft:long_regeneration",
    "minecraft:strong_regeneration",
    "minecraft:strength",         "minecraft:long_strength",
    "minecraft:strong_strength",  "minecraft:weakness",
    "minecraft:long_weakness",    "minecraft:slow_falling",
    "minecraft:long_slow_falling",
};

// 16 种原版 DyeColor 纹理 RGB 色值（用于 Leatherworker 染色皮甲）。
constexpr std::uint32_t kDyeTextureColors[16] = {
    0xF9FFFEu, 0xF9801Du, 0xC74EBDu, 0x3AB3DAu, 0xFED83Du, 0x80C71Fu,
    0xF38BAAu, 0x474F52u, 0x9D9D97u, 0x169C9Cu, 0x8932B8u, 0x3C44AAu,
    0x835432u, 0x5E7C16u, 0xB02E26u, 0x1D1D21u,
};

std::uint32_t rollDyedLeatherColor(Random &random) {
  // SetRandomDyesFunction: 1 + Binomial(2, 0.75) 次随机染料混合。
  int rolls = 1;
  for (int i = 0; i < 2; ++i) {
    if (random.nextFloat() < 0.75f)
      ++rolls;
  }
  int totalR = 0;
  int totalG = 0;
  int totalB = 0;
  int totalMax = 0;
  for (int i = 0; i < rolls; ++i) {
    const std::uint32_t rgb = kDyeTextureColors[random.nextInt(16)];
    const int r = static_cast<int>((rgb >> 16) & 0xFFu);
    const int g = static_cast<int>((rgb >> 8) & 0xFFu);
    const int b = static_cast<int>(rgb & 0xFFu);
    totalMax += std::max({r, g, b});
    totalR += r;
    totalG += g;
    totalB += b;
  }
  int avgR = totalR / rolls;
  int avgG = totalG / rolls;
  int avgB = totalB / rolls;
  const float avgMax = static_cast<float>(totalMax) / static_cast<float>(rolls);
  const int curMax = std::max({avgR, avgG, avgB});
  if (curMax > 0) {
    avgR = static_cast<int>(static_cast<float>(avgR) * avgMax /
                            static_cast<float>(curMax));
    avgG = static_cast<int>(static_cast<float>(avgG) * avgMax /
                            static_cast<float>(curMax));
    avgB = static_cast<int>(static_cast<float>(avgB) * avgMax /
                            static_cast<float>(curMax));
  }
  return (static_cast<std::uint32_t>(avgR & 0xFF) << 16) |
         (static_cast<std::uint32_t>(avgG & 0xFF) << 8) |
         static_cast<std::uint32_t>(avgB & 0xFF);
}

bool enchantmentCompatible(const EnchantmentSpec &spec,
                           std::string_view itemId) noexcept {
  if (spec.isTreasure)
    return false;
  if (itemId.ends_with("_helmet"))
    return spec.onHelmet;
  if (itemId.ends_with("_boots"))
    return spec.onBoots;
  if (itemId.ends_with("_chestplate") || itemId.ends_with("_leggings"))
    return spec.onArmor;
  if (itemId.ends_with("_sword"))
    return spec.onSword;
  if (itemId.ends_with("_axe"))
    return spec.onAxe;
  if (itemId.ends_with("_pickaxe") || itemId.ends_with("_shovel"))
    return spec.onTool;
  if (itemId == "minecraft:fishing_rod")
    return spec.onFishingRod;
  if (itemId == "minecraft:bow")
    return spec.onBow;
  if (itemId == "minecraft:crossbow")
    return spec.onCrossbow;
  return false;
}

MerchantOffer materializeTrade(const TradeEntryDef &def, Random &random) {
  MerchantOffer offer;
  offer.baseCostA = itemStack(std::string(def.costA), def.countA);
  if (!def.costB.empty() && def.countB > 0)
    offer.costB = itemStack(std::string(def.costB), def.countB);
  offer.result = itemStack(std::string(def.result), def.countResult);
  offer.maxUses = def.maxUses;
  offer.xp = def.xp;
  offer.priceMultiplier = def.priceMultiplier;

  switch (def.kind) {
  case TradeKind::Fixed:
    break;

  case TradeKind::EnchantedBook: {
    constexpr int count = static_cast<int>(std::size(kTradeableEnchantments));
    const auto &ench = kTradeableEnchantments[random.nextInt(count)];
    const int level = 1 + random.nextInt(ench.maxLevel);
    int additionalCost = 2 + random.nextInt(5 + level * 10) + 3 * level;
    if (ench.isTreasure)
      additionalCost *= 2;
    offer.baseCostA.count = std::clamp(additionalCost, 1, 64);

    ItemComponentData data;
    data.storedEnchantments.emplace(std::string(ench.id), level);
    offer.result = withItemComponents(std::move(offer.result), std::move(data));
    break;
  }

  case TradeKind::EnchantedEquipment: {
    // 对齐 EnchantWithLevelsFunction(Uniform(5, 19), includeAdditionalCostComponent=true)
    const int enchantmentCost = 5 + random.nextInt(15);
    offer.baseCostA.count =
        std::clamp(def.countA + enchantmentCost, 1, 64);
    std::vector<const EnchantmentSpec *> compat;
    for (const auto &spec : kTradeableEnchantments) {
      if (enchantmentCompatible(spec, def.result))
        compat.push_back(&spec);
    }
    if (!compat.empty()) {
      const auto *picked = compat[static_cast<std::size_t>(
          random.nextInt(static_cast<int>(compat.size())))];
      const int level = 1 + random.nextInt(picked->maxLevel);
      offer.result = withItemEnchantment(std::move(offer.result),
                                         std::string(picked->id), level);
    }
    break;
  }

  case TradeKind::DyedLeather: {
    ItemComponentData data;
    data.dyedColor = rollDyedLeatherColor(random);
    offer.result = withItemComponents(std::move(offer.result), std::move(data));
    break;
  }

  case TradeKind::TippedArrow: {
    constexpr int count = static_cast<int>(std::size(kTradeablePotions));
    ItemComponentData data;
    data.potionId = std::string(kTradeablePotions[random.nextInt(count)]);
    offer.result = withItemComponents(std::move(offer.result), std::move(data));
    break;
  }

  case TradeKind::SuspiciousStew: {
    // 26.1 FARMER_4_EMERALD_SUSPICIOUS_STEW 从 6 种效果中随机选 1 种。
    struct StewOption {
      std::string_view effect;
      int durationTicks;
    };
    constexpr StewOption kStewOptions[] = {
        {"minecraft:night_vision", 100}, {"minecraft:jump_boost", 160},
        {"minecraft:weakness", 140},     {"minecraft:blindness", 120},
        {"minecraft:poison", 280},       {"minecraft:saturation", 140},
    };
    const auto &picked = kStewOptions[random.nextInt(6)];
    nbt::Tag stewList;
    stewList.type = 9;
    stewList.listElementType = 10;
    nbt::Tag entry;
    entry.type = 10;
    nbt::Tag idTag;
    idTag.type = 8;
    idTag.text = std::string(picked.effect);
    addNbtTag(entry, "id", std::move(idTag));
    addNbtTag(entry, "duration", intTag(3, picked.durationTicks));
    stewList.list.push_back(std::move(entry));

    ItemComponentData data;
    data.extraComponents.emplace("minecraft:suspicious_stew_effects",
                                 std::move(stewList));
    offer.result = withItemComponents(std::move(offer.result), std::move(data));
    break;
  }

  case TradeKind::ExplorerMap: {
    // TODO: 接入结构定位（ExplorationMapFunction）与地图 SavedData（minecraft:map_id）分配后生成真实探索地图坐标与装饰标记。
    if (!def.mapLabel.empty())
      offer.result = withItemCustomName(std::move(offer.result),
                                        std::string(def.mapLabel));
    break;
  }
  }

  return offer;
}

bool offersContainDuplicate(const MerchantOffers &offers,
                            const MerchantOffer &candidate) {
  for (const auto &existing : offers.offers) {
    if (existing.baseCostA.isSameItemSameComponents(candidate.baseCostA) &&
        existing.costB.isSameItemSameComponents(candidate.costB) &&
        existing.result.isSameItemSameComponents(candidate.result)) {
      return true;
    }
  }
  return false;
}

void collectTradesFor(VillagerProfessionId profession, VillagerTypeId type,
                      int level, std::vector<TradeEntryDef> &out) {
  const std::uint32_t tBit = villagerTypeBit(type);
  auto push = [&](TradeEntryDef def) {
    if ((def.typeMask & tBit) != 0u)
      out.push_back(def);
  };

  constexpr std::uint32_t kDesert = villagerTypeBit(VillagerTypeId::Desert);
  constexpr std::uint32_t kJungle = villagerTypeBit(VillagerTypeId::Jungle);
  constexpr std::uint32_t kPlains = villagerTypeBit(VillagerTypeId::Plains);
  constexpr std::uint32_t kSavanna = villagerTypeBit(VillagerTypeId::Savanna);
  constexpr std::uint32_t kSnow = villagerTypeBit(VillagerTypeId::Snow);
  constexpr std::uint32_t kSwamp = villagerTypeBit(VillagerTypeId::Swamp);
  constexpr std::uint32_t kTaiga = villagerTypeBit(VillagerTypeId::Taiga);

  switch (profession) {
  case VillagerProfessionId::Armorer:
    if (level == 1) {
      push({"minecraft:coal", 15, {}, 0, "minecraft:emerald", 1, 16, 2, 0.05f});
      push({"minecraft:emerald", 7, {}, 0, "minecraft:iron_leggings", 1, 12, 1, 0.2f});
      push({"minecraft:emerald", 4, {}, 0, "minecraft:iron_boots", 1, 12, 1, 0.2f});
      push({"minecraft:emerald", 5, {}, 0, "minecraft:iron_helmet", 1, 12, 1, 0.2f});
      push({"minecraft:emerald", 9, {}, 0, "minecraft:iron_chestplate", 1, 12, 1, 0.2f});
    } else if (level == 2) {
      push({"minecraft:iron_ingot", 4, {}, 0, "minecraft:emerald", 1, 12, 10, 0.05f});
      push({"minecraft:emerald", 36, {}, 0, "minecraft:bell", 1, 12, 5, 0.2f});
      push({"minecraft:emerald", 1, {}, 0, "minecraft:chainmail_boots", 1, 12, 5, 0.2f});
      push({"minecraft:emerald", 3, {}, 0, "minecraft:chainmail_leggings", 1, 12, 5, 0.2f});
    } else if (level == 3) {
      push({"minecraft:lava_bucket", 1, {}, 0, "minecraft:emerald", 1, 12, 20, 0.05f});
      push({"minecraft:emerald", 1, {}, 0, "minecraft:chainmail_helmet", 1, 12, 10, 0.2f});
      push({"minecraft:emerald", 4, {}, 0, "minecraft:chainmail_chestplate", 1, 12, 10, 0.2f});
      push({"minecraft:emerald", 5, {}, 0, "minecraft:shield", 1, 12, 10, 0.2f});
      push({"minecraft:diamond", 1, {}, 0, "minecraft:emerald", 1, 12, 20, 0.05f});
    } else if (level == 4) {
      push({"minecraft:emerald", 14, {}, 0, "minecraft:diamond_leggings", 1, 3, 15, 0.2f, TradeKind::EnchantedEquipment});
      push({"minecraft:emerald", 8, {}, 0, "minecraft:diamond_boots", 1, 3, 15, 0.2f, TradeKind::EnchantedEquipment});
    } else if (level == 5) {
      push({"minecraft:emerald", 8, {}, 0, "minecraft:diamond_helmet", 1, 3, 30, 0.2f, TradeKind::EnchantedEquipment});
      push({"minecraft:emerald", 16, {}, 0, "minecraft:diamond_chestplate", 1, 3, 30, 0.2f, TradeKind::EnchantedEquipment});
    }
    break;

  case VillagerProfessionId::Butcher:
    if (level == 1) {
      push({"minecraft:chicken", 14, {}, 0, "minecraft:emerald", 1, 16, 2, 0.05f});
      push({"minecraft:porkchop", 7, {}, 0, "minecraft:emerald", 1, 16, 2, 0.05f});
      push({"minecraft:rabbit", 4, {}, 0, "minecraft:emerald", 1, 16, 2, 0.05f});
      push({"minecraft:emerald", 1, {}, 0, "minecraft:rabbit_stew", 1, 12, 1, 0.05f});
    } else if (level == 2) {
      push({"minecraft:coal", 15, {}, 0, "minecraft:emerald", 1, 16, 2, 0.05f});
      push({"minecraft:emerald", 1, {}, 0, "minecraft:cooked_porkchop", 5, 16, 5, 0.05f});
      push({"minecraft:emerald", 1, {}, 0, "minecraft:cooked_chicken", 8, 16, 5, 0.05f});
    } else if (level == 3) {
      push({"minecraft:mutton", 7, {}, 0, "minecraft:emerald", 1, 16, 20, 0.05f});
      push({"minecraft:beef", 10, {}, 0, "minecraft:emerald", 1, 16, 20, 0.05f});
    } else if (level == 4) {
      push({"minecraft:dried_kelp_block", 10, {}, 0, "minecraft:emerald", 1, 12, 30, 0.05f});
    } else if (level == 5) {
      push({"minecraft:sweet_berries", 10, {}, 0, "minecraft:emerald", 1, 12, 30, 0.05f});
    }
    break;

  case VillagerProfessionId::Cartographer:
    if (level == 1) {
      push({"minecraft:paper", 24, {}, 0, "minecraft:emerald", 1, 12, 2, 0.05f});
      push({"minecraft:emerald", 7, {}, 0, "minecraft:map", 1, 12, 1, 0.05f});
    } else if (level == 2) {
      push({"minecraft:glass_pane", 11, {}, 0, "minecraft:emerald", 1, 12, 10, 0.05f});
      push({"minecraft:emerald", 8, "minecraft:compass", 1, "minecraft:filled_map", 1, 12, 5, 0.2f, TradeKind::ExplorerMap, kSwamp | kSnow | kPlains, "Taiga Village Map"});
      push({"minecraft:emerald", 8, "minecraft:compass", 1, "minecraft:filled_map", 1, 12, 5, 0.2f, TradeKind::ExplorerMap, kTaiga | kSnow | kJungle, "Swamp Explorer Map"});
      push({"minecraft:emerald", 8, "minecraft:compass", 1, "minecraft:filled_map", 1, 12, 5, 0.2f, TradeKind::ExplorerMap, kTaiga | kSwamp, "Snowy Village Map"});
      push({"minecraft:emerald", 8, "minecraft:compass", 1, "minecraft:filled_map", 1, 12, 5, 0.2f, TradeKind::ExplorerMap, kPlains | kJungle | kDesert, "Savanna Village Map"});
      push({"minecraft:emerald", 8, "minecraft:compass", 1, "minecraft:filled_map", 1, 12, 5, 0.2f, TradeKind::ExplorerMap, kTaiga | kSnow | kSavanna | kDesert, "Plains Village Map"});
      push({"minecraft:emerald", 8, "minecraft:compass", 1, "minecraft:filled_map", 1, 12, 5, 0.2f, TradeKind::ExplorerMap, kSwamp | kSavanna | kDesert, "Jungle Explorer Map"});
      push({"minecraft:emerald", 8, "minecraft:compass", 1, "minecraft:filled_map", 1, 12, 5, 0.2f, TradeKind::ExplorerMap, kSavanna | kJungle, "Desert Village Map"});
    } else if (level == 3) {
      push({"minecraft:compass", 1, {}, 0, "minecraft:emerald", 1, 12, 20, 0.05f});
      push({"minecraft:emerald", 13, "minecraft:compass", 1, "minecraft:filled_map", 1, 12, 10, 0.2f, TradeKind::ExplorerMap, kAllVillagerTypesMask, "Ocean Explorer Map"});
      push({"minecraft:emerald", 12, "minecraft:compass", 1, "minecraft:filled_map", 1, 12, 10, 0.2f, TradeKind::ExplorerMap, kAllVillagerTypesMask, "Trial Explorer Map"});
    } else if (level == 4) {
      push({"minecraft:emerald", 7, {}, 0, "minecraft:item_frame", 1, 12, 15, 0.05f});
      push({"minecraft:emerald", 2, {}, 0, "minecraft:white_banner", 1, 12, 15, 0.05f, TradeKind::Fixed, kSnow | kPlains});
      push({"minecraft:emerald", 2, {}, 0, "minecraft:orange_banner", 1, 12, 15, 0.05f, TradeKind::Fixed, kSavanna | kDesert});
      push({"minecraft:emerald", 2, {}, 0, "minecraft:magenta_banner", 1, 12, 15, 0.05f, TradeKind::Fixed, kSavanna});
      push({"minecraft:emerald", 2, {}, 0, "minecraft:blue_banner", 1, 12, 15, 0.05f, TradeKind::Fixed, kSnow | kTaiga});
      push({"minecraft:emerald", 2, {}, 0, "minecraft:light_blue_banner", 1, 12, 15, 0.05f, TradeKind::Fixed, kSnow | kSwamp});
      push({"minecraft:emerald", 2, {}, 0, "minecraft:yellow_banner", 1, 12, 15, 0.05f, TradeKind::Fixed, kPlains | kJungle});
      push({"minecraft:emerald", 2, {}, 0, "minecraft:lime_banner", 1, 12, 15, 0.05f, TradeKind::Fixed, kDesert | kTaiga});
      push({"minecraft:emerald", 2, {}, 0, "minecraft:pink_banner", 1, 12, 15, 0.05f, TradeKind::Fixed, kTaiga | kPlains});
      push({"minecraft:emerald", 2, {}, 0, "minecraft:gray_banner", 1, 12, 15, 0.05f, TradeKind::Fixed, kDesert});
      push({"minecraft:emerald", 2, {}, 0, "minecraft:cyan_banner", 1, 12, 15, 0.05f, TradeKind::Fixed, kDesert | kSnow});
      push({"minecraft:emerald", 2, {}, 0, "minecraft:purple_banner", 1, 12, 15, 0.05f, TradeKind::Fixed, kTaiga | kSwamp});
      push({"minecraft:emerald", 2, {}, 0, "minecraft:brown_banner", 1, 12, 15, 0.05f, TradeKind::Fixed, kPlains | kJungle});
      push({"minecraft:emerald", 2, {}, 0, "minecraft:green_banner", 1, 12, 15, 0.05f, TradeKind::Fixed, kDesert | kSavanna | kJungle});
      push({"minecraft:emerald", 2, {}, 0, "minecraft:red_banner", 1, 12, 15, 0.05f, TradeKind::Fixed, kSnow | kSavanna});
      push({"minecraft:emerald", 2, {}, 0, "minecraft:black_banner", 1, 12, 15, 0.05f, TradeKind::Fixed, kSwamp});
    } else if (level == 5) {
      push({"minecraft:emerald", 8, {}, 0, "minecraft:globe_banner_pattern", 1, 12, 30, 0.05f});
      push({"minecraft:emerald", 14, "minecraft:compass", 1, "minecraft:filled_map", 1, 12, 30, 0.2f, TradeKind::ExplorerMap, kAllVillagerTypesMask, "Woodland Explorer Map"});
    }
    break;

  case VillagerProfessionId::Cleric:
    if (level == 1) {
      push({"minecraft:rotten_flesh", 32, {}, 0, "minecraft:emerald", 1, 16, 2, 0.05f});
      push({"minecraft:emerald", 1, {}, 0, "minecraft:redstone", 2, 12, 1, 0.05f});
    } else if (level == 2) {
      push({"minecraft:gold_ingot", 3, {}, 0, "minecraft:emerald", 1, 12, 10, 0.05f});
      push({"minecraft:emerald", 1, {}, 0, "minecraft:lapis_lazuli", 1, 12, 5, 0.05f});
    } else if (level == 3) {
      push({"minecraft:rabbit_foot", 2, {}, 0, "minecraft:emerald", 1, 12, 20, 0.05f});
      push({"minecraft:emerald", 4, {}, 0, "minecraft:glowstone", 1, 12, 10, 0.05f});
    } else if (level == 4) {
      push({"minecraft:turtle_scute", 4, {}, 0, "minecraft:emerald", 1, 12, 30, 0.05f});
      push({"minecraft:glass_bottle", 9, {}, 0, "minecraft:emerald", 1, 12, 30, 0.05f});
      push({"minecraft:emerald", 5, {}, 0, "minecraft:ender_pearl", 1, 12, 15, 0.05f});
    } else if (level == 5) {
      push({"minecraft:nether_wart", 22, {}, 0, "minecraft:emerald", 1, 12, 30, 0.05f});
      push({"minecraft:emerald", 3, {}, 0, "minecraft:experience_bottle", 1, 12, 30, 0.05f});
    }
    break;

  case VillagerProfessionId::Farmer:
    if (level == 1) {
      push({"minecraft:wheat", 20, {}, 0, "minecraft:emerald", 1, 16, 2, 0.05f});
      push({"minecraft:potato", 26, {}, 0, "minecraft:emerald", 1, 16, 2, 0.05f});
      push({"minecraft:carrot", 22, {}, 0, "minecraft:emerald", 1, 16, 2, 0.05f});
      push({"minecraft:beetroot", 15, {}, 0, "minecraft:emerald", 1, 16, 2, 0.05f});
      push({"minecraft:emerald", 1, {}, 0, "minecraft:bread", 6, 16, 1, 0.05f});
    } else if (level == 2) {
      push({"minecraft:pumpkin", 6, {}, 0, "minecraft:emerald", 1, 12, 10, 0.05f});
      push({"minecraft:emerald", 1, {}, 0, "minecraft:pumpkin_pie", 4, 12, 5, 0.05f});
      push({"minecraft:emerald", 1, {}, 0, "minecraft:apple", 4, 16, 5, 0.05f});
    } else if (level == 3) {
      push({"minecraft:emerald", 3, {}, 0, "minecraft:cookie", 18, 12, 10, 0.05f});
      push({"minecraft:melon", 4, {}, 0, "minecraft:emerald", 1, 12, 20, 0.05f});
    } else if (level == 4) {
      push({"minecraft:emerald", 3, {}, 0, "minecraft:cake", 1, 12, 15, 0.05f});
      push({"minecraft:emerald", 1, {}, 0, "minecraft:suspicious_stew", 1, 12, 15, 0.05f, TradeKind::SuspiciousStew});
    } else if (level == 5) {
      push({"minecraft:emerald", 3, {}, 0, "minecraft:golden_carrot", 3, 12, 30, 0.05f});
      push({"minecraft:emerald", 4, {}, 0, "minecraft:glistering_melon_slice", 3, 12, 30, 0.05f});
    }
    break;

  case VillagerProfessionId::Fisherman:
    if (level == 1) {
      push({"minecraft:string", 20, {}, 0, "minecraft:emerald", 1, 16, 2, 0.05f});
      push({"minecraft:coal", 10, {}, 0, "minecraft:emerald", 1, 16, 2, 0.05f});
      push({"minecraft:cod", 6, "minecraft:emerald", 1, "minecraft:cooked_cod", 6, 16, 1, 0.05f});
      push({"minecraft:emerald", 3, {}, 0, "minecraft:cod_bucket", 1, 16, 1, 0.05f});
    } else if (level == 2) {
      push({"minecraft:cod", 15, {}, 0, "minecraft:emerald", 1, 16, 10, 0.05f});
      push({"minecraft:salmon", 6, "minecraft:emerald", 1, "minecraft:cooked_salmon", 6, 16, 5, 0.05f});
      push({"minecraft:emerald", 2, {}, 0, "minecraft:campfire", 1, 12, 5, 0.05f});
    } else if (level == 3) {
      push({"minecraft:salmon", 13, {}, 0, "minecraft:emerald", 1, 16, 20, 0.05f});
      push({"minecraft:emerald", 3, {}, 0, "minecraft:fishing_rod", 1, 3, 10, 0.2f, TradeKind::EnchantedEquipment});
    } else if (level == 4) {
      push({"minecraft:tropical_fish", 6, {}, 0, "minecraft:emerald", 1, 12, 30, 0.05f});
    } else if (level == 5) {
      push({"minecraft:pufferfish", 4, {}, 0, "minecraft:emerald", 1, 12, 30, 0.05f});
      push({"minecraft:oak_boat", 1, {}, 0, "minecraft:emerald", 1, 12, 30, 0.05f, TradeKind::Fixed, kPlains});
      push({"minecraft:spruce_boat", 1, {}, 0, "minecraft:emerald", 1, 12, 30, 0.05f, TradeKind::Fixed, kTaiga | kSnow});
      push({"minecraft:jungle_boat", 1, {}, 0, "minecraft:emerald", 1, 12, 30, 0.05f, TradeKind::Fixed, kDesert | kJungle});
      push({"minecraft:acacia_boat", 1, {}, 0, "minecraft:emerald", 1, 12, 30, 0.05f, TradeKind::Fixed, kSavanna});
      push({"minecraft:dark_oak_boat", 1, {}, 0, "minecraft:emerald", 1, 12, 30, 0.05f, TradeKind::Fixed, kSwamp});
    }
    break;

  case VillagerProfessionId::Fletcher:
    if (level == 1) {
      push({"minecraft:stick", 32, {}, 0, "minecraft:emerald", 1, 16, 2, 0.05f});
      push({"minecraft:emerald", 1, {}, 0, "minecraft:arrow", 16, 12, 1, 0.05f});
      push({"minecraft:gravel", 10, "minecraft:emerald", 1, "minecraft:flint", 10, 12, 1, 0.05f});
    } else if (level == 2) {
      push({"minecraft:flint", 26, {}, 0, "minecraft:emerald", 1, 12, 10, 0.05f});
      push({"minecraft:emerald", 2, {}, 0, "minecraft:bow", 1, 12, 5, 0.05f});
    } else if (level == 3) {
      push({"minecraft:string", 14, {}, 0, "minecraft:emerald", 1, 16, 20, 0.05f});
      push({"minecraft:emerald", 3, {}, 0, "minecraft:crossbow", 1, 12, 10, 0.05f});
    } else if (level == 4) {
      push({"minecraft:feather", 24, {}, 0, "minecraft:emerald", 1, 16, 30, 0.05f});
      push({"minecraft:emerald", 2, {}, 0, "minecraft:bow", 1, 3, 15, 0.05f, TradeKind::EnchantedEquipment});
    } else if (level == 5) {
      push({"minecraft:tripwire_hook", 8, {}, 0, "minecraft:emerald", 1, 12, 30, 0.05f});
      push({"minecraft:emerald", 3, {}, 0, "minecraft:crossbow", 1, 3, 15, 0.05f, TradeKind::EnchantedEquipment});
      push({"minecraft:arrow", 5, "minecraft:emerald", 2, "minecraft:tipped_arrow", 5, 12, 30, 0.05f, TradeKind::TippedArrow});
    }
    break;

  case VillagerProfessionId::Leatherworker:
    if (level == 1) {
      push({"minecraft:leather", 6, {}, 0, "minecraft:emerald", 1, 16, 2, 0.05f});
      push({"minecraft:emerald", 3, {}, 0, "minecraft:leather_leggings", 1, 12, 1, 0.2f, TradeKind::DyedLeather});
      push({"minecraft:emerald", 7, {}, 0, "minecraft:leather_chestplate", 1, 12, 1, 0.2f, TradeKind::DyedLeather});
    } else if (level == 2) {
      push({"minecraft:flint", 26, {}, 0, "minecraft:emerald", 1, 12, 10, 0.05f});
      push({"minecraft:emerald", 5, {}, 0, "minecraft:leather_helmet", 1, 12, 5, 0.2f, TradeKind::DyedLeather});
      push({"minecraft:emerald", 4, {}, 0, "minecraft:leather_boots", 1, 12, 5, 0.2f, TradeKind::DyedLeather});
    } else if (level == 3) {
      push({"minecraft:rabbit_hide", 9, {}, 0, "minecraft:emerald", 1, 12, 20, 0.05f});
      push({"minecraft:emerald", 7, {}, 0, "minecraft:leather_chestplate", 1, 12, 1, 0.2f, TradeKind::DyedLeather});
    } else if (level == 4) {
      push({"minecraft:turtle_scute", 4, {}, 0, "minecraft:emerald", 1, 12, 30, 0.05f});
      push({"minecraft:emerald", 6, {}, 0, "minecraft:leather_horse_armor", 1, 12, 15, 0.2f, TradeKind::DyedLeather});
    } else if (level == 5) {
      push({"minecraft:emerald", 6, {}, 0, "minecraft:saddle", 1, 12, 30, 0.2f});
      push({"minecraft:emerald", 5, {}, 0, "minecraft:leather_helmet", 1, 12, 5, 0.2f, TradeKind::DyedLeather});
    }
    break;

  case VillagerProfessionId::Librarian:
    if (level == 1) {
      push({"minecraft:paper", 24, {}, 0, "minecraft:emerald", 1, 16, 2, 0.05f});
      push({"minecraft:emerald", 1, "minecraft:book", 1, "minecraft:enchanted_book", 1, 12, 1, 0.2f, TradeKind::EnchantedBook});
      push({"minecraft:emerald", 9, {}, 0, "minecraft:bookshelf", 1, 12, 1, 0.05f});
    } else if (level == 2) {
      push({"minecraft:book", 4, {}, 0, "minecraft:emerald", 1, 12, 10, 0.05f});
      push({"minecraft:emerald", 1, "minecraft:book", 1, "minecraft:enchanted_book", 1, 12, 5, 0.2f, TradeKind::EnchantedBook});
      push({"minecraft:emerald", 1, {}, 0, "minecraft:lantern", 1, 12, 5, 0.05f});
    } else if (level == 3) {
      push({"minecraft:ink_sac", 5, {}, 0, "minecraft:emerald", 1, 12, 20, 0.05f});
      push({"minecraft:emerald", 1, "minecraft:book", 1, "minecraft:enchanted_book", 1, 12, 10, 0.2f, TradeKind::EnchantedBook});
      push({"minecraft:emerald", 1, {}, 0, "minecraft:glass", 4, 12, 10, 0.05f});
    } else if (level == 4) {
      push({"minecraft:writable_book", 2, {}, 0, "minecraft:emerald", 1, 12, 30, 0.05f});
      push({"minecraft:emerald", 1, "minecraft:book", 1, "minecraft:enchanted_book", 1, 12, 15, 0.2f, TradeKind::EnchantedBook});
      push({"minecraft:emerald", 5, {}, 0, "minecraft:clock", 1, 12, 15, 0.05f});
      push({"minecraft:emerald", 4, {}, 0, "minecraft:compass", 1, 12, 15, 0.05f});
    } else if (level == 5) {
      push({"minecraft:emerald", 3, {}, 0, "minecraft:yellow_candle", 1, 12, 30, 0.05f});
      push({"minecraft:emerald", 3, {}, 0, "minecraft:red_candle", 1, 12, 30, 0.05f});
    }
    break;

  case VillagerProfessionId::Mason:
    if (level == 1) {
      push({"minecraft:clay_ball", 10, {}, 0, "minecraft:emerald", 1, 16, 2, 0.05f});
      push({"minecraft:emerald", 1, {}, 0, "minecraft:brick", 10, 16, 1, 0.05f});
    } else if (level == 2) {
      push({"minecraft:stone", 20, {}, 0, "minecraft:emerald", 1, 16, 10, 0.05f});
      push({"minecraft:emerald", 1, {}, 0, "minecraft:chiseled_stone_bricks", 4, 16, 5, 0.05f});
    } else if (level == 3) {
      push({"minecraft:granite", 16, {}, 0, "minecraft:emerald", 1, 16, 20, 0.05f});
      push({"minecraft:andesite", 16, {}, 0, "minecraft:emerald", 1, 16, 20, 0.05f});
      push({"minecraft:diorite", 16, {}, 0, "minecraft:emerald", 1, 16, 20, 0.05f});
      push({"minecraft:emerald", 1, {}, 0, "minecraft:dripstone_block", 4, 16, 10, 0.05f});
      push({"minecraft:emerald", 1, {}, 0, "minecraft:polished_andesite", 4, 16, 10, 0.05f});
      push({"minecraft:emerald", 1, {}, 0, "minecraft:polished_diorite", 4, 16, 10, 0.05f});
      push({"minecraft:emerald", 1, {}, 0, "minecraft:polished_granite", 4, 16, 10, 0.05f});
    } else if (level == 4) {
      push({"minecraft:quartz", 12, {}, 0, "minecraft:emerald", 1, 12, 30, 0.05f});
      static constexpr std::string_view kTerracottas[] = {
          "minecraft:orange_terracotta",
          "minecraft:white_terracotta",
          "minecraft:blue_terracotta",
          "minecraft:light_blue_terracotta",
          "minecraft:gray_terracotta",
          "minecraft:light_gray_terracotta",
          "minecraft:black_terracotta",
          "minecraft:red_terracotta",
          "minecraft:pink_terracotta",
          "minecraft:magenta_terracotta",
          "minecraft:lime_terracotta",
          "minecraft:green_terracotta",
          "minecraft:cyan_terracotta",
          "minecraft:purple_terracotta",
          "minecraft:yellow_terracotta",
          "minecraft:brown_terracotta",
          "minecraft:orange_glazed_terracotta",
          "minecraft:white_glazed_terracotta",
          "minecraft:blue_glazed_terracotta",
          "minecraft:light_blue_glazed_terracotta",
          "minecraft:gray_glazed_terracotta",
          "minecraft:light_gray_glazed_terracotta",
          "minecraft:black_glazed_terracotta",
          "minecraft:red_glazed_terracotta",
          "minecraft:pink_glazed_terracotta",
          "minecraft:magenta_glazed_terracotta",
          "minecraft:lime_glazed_terracotta",
          "minecraft:green_glazed_terracotta",
          "minecraft:cyan_glazed_terracotta",
          "minecraft:purple_glazed_terracotta",
          "minecraft:yellow_glazed_terracotta",
          "minecraft:brown_glazed_terracotta",
      };
      for (std::string_view item : kTerracottas)
        push({"minecraft:emerald", 1, {}, 0, item, 1, 12, 15, 0.05f});
    } else if (level == 5) {
      push({"minecraft:emerald", 1, {}, 0, "minecraft:quartz_pillar", 1, 12, 30, 0.05f});
      push({"minecraft:emerald", 1, {}, 0, "minecraft:quartz_block", 1, 12, 30, 0.05f});
    }
    break;

  case VillagerProfessionId::Shepherd:
    if (level == 1) {
      push({"minecraft:white_wool", 18, {}, 0, "minecraft:emerald", 1, 16, 2, 0.05f});
      push({"minecraft:brown_wool", 18, {}, 0, "minecraft:emerald", 1, 16, 2, 0.05f});
      push({"minecraft:gray_wool", 18, {}, 0, "minecraft:emerald", 1, 16, 2, 0.05f});
      push({"minecraft:black_wool", 18, {}, 0, "minecraft:emerald", 1, 16, 2, 0.05f});
      push({"minecraft:emerald", 2, {}, 0, "minecraft:shears", 1, 12, 1, 0.05f});
    } else if (level == 2) {
      for (std::string_view dye :
           {"minecraft:white_dye", "minecraft:gray_dye", "minecraft:black_dye",
            "minecraft:light_blue_dye", "minecraft:lime_dye"}) {
        push({dye, 12, {}, 0, "minecraft:emerald", 1, 16, 10, 0.05f});
      }
      static constexpr std::string_view kWools[] = {
          "minecraft:white_wool",      "minecraft:orange_wool",
          "minecraft:magenta_wool",    "minecraft:blue_wool",
          "minecraft:light_blue_wool", "minecraft:yellow_wool",
          "minecraft:lime_wool",       "minecraft:pink_wool",
          "minecraft:gray_wool",       "minecraft:light_gray_wool",
          "minecraft:cyan_wool",       "minecraft:purple_wool",
          "minecraft:brown_wool",      "minecraft:green_wool",
          "minecraft:red_wool",        "minecraft:black_wool",
      };
      static constexpr std::string_view kCarpets[] = {
          "minecraft:white_carpet",      "minecraft:orange_carpet",
          "minecraft:magenta_carpet",    "minecraft:blue_carpet",
          "minecraft:light_blue_carpet", "minecraft:yellow_carpet",
          "minecraft:lime_carpet",       "minecraft:pink_carpet",
          "minecraft:gray_carpet",       "minecraft:light_gray_carpet",
          "minecraft:cyan_carpet",       "minecraft:purple_carpet",
          "minecraft:brown_carpet",      "minecraft:green_carpet",
          "minecraft:red_carpet",        "minecraft:black_carpet",
      };
      for (std::string_view item : kWools)
        push({"minecraft:emerald", 1, {}, 0, item, 1, 16, 5, 0.05f});
      for (std::string_view item : kCarpets)
        push({"minecraft:emerald", 1, {}, 0, item, 4, 16, 5, 0.05f});
    } else if (level == 3) {
      for (std::string_view dye :
           {"minecraft:yellow_dye", "minecraft:light_gray_dye",
            "minecraft:orange_dye", "minecraft:red_dye",
            "minecraft:pink_dye"}) {
        push({dye, 12, {}, 0, "minecraft:emerald", 1, 16, 20, 0.05f});
      }
      static constexpr std::string_view kBeds[] = {
          "minecraft:white_bed",      "minecraft:orange_bed",
          "minecraft:magenta_bed",    "minecraft:blue_bed",
          "minecraft:light_blue_bed", "minecraft:yellow_bed",
          "minecraft:lime_bed",       "minecraft:pink_bed",
          "minecraft:gray_bed",       "minecraft:light_gray_bed",
          "minecraft:cyan_bed",       "minecraft:purple_bed",
          "minecraft:brown_bed",      "minecraft:green_bed",
          "minecraft:red_bed",        "minecraft:black_bed",
      };
      for (std::string_view item : kBeds)
        push({"minecraft:emerald", 3, {}, 0, item, 1, 12, 10, 0.05f});
    } else if (level == 4) {
      for (std::string_view dye :
           {"minecraft:brown_dye", "minecraft:purple_dye",
            "minecraft:blue_dye", "minecraft:green_dye",
            "minecraft:magenta_dye", "minecraft:cyan_dye"}) {
        push({dye, 12, {}, 0, "minecraft:emerald", 1, 16, 30, 0.05f});
      }
      static constexpr std::string_view kBanners[] = {
          "minecraft:white_banner",      "minecraft:orange_banner",
          "minecraft:magenta_banner",    "minecraft:blue_banner",
          "minecraft:light_blue_banner", "minecraft:yellow_banner",
          "minecraft:lime_banner",       "minecraft:pink_banner",
          "minecraft:gray_banner",       "minecraft:light_gray_banner",
          "minecraft:cyan_banner",       "minecraft:purple_banner",
          "minecraft:brown_banner",      "minecraft:green_banner",
          "minecraft:red_banner",        "minecraft:black_banner",
      };
      for (std::string_view item : kBanners)
        push({"minecraft:emerald", 3, {}, 0, item, 1, 12, 15, 0.05f});
    } else if (level == 5) {
      push({"minecraft:emerald", 2, {}, 0, "minecraft:painting", 3, 12, 30, 0.05f});
    }
    break;

  case VillagerProfessionId::Toolsmith:
    if (level == 1) {
      push({"minecraft:coal", 15, {}, 0, "minecraft:emerald", 1, 16, 2, 0.05f});
      push({"minecraft:emerald", 1, {}, 0, "minecraft:stone_axe", 1, 12, 1, 0.2f});
      push({"minecraft:emerald", 1, {}, 0, "minecraft:stone_shovel", 1, 12, 1, 0.2f});
      push({"minecraft:emerald", 1, {}, 0, "minecraft:stone_pickaxe", 1, 12, 1, 0.2f});
      push({"minecraft:emerald", 1, {}, 0, "minecraft:stone_hoe", 1, 12, 1, 0.2f});
    } else if (level == 2) {
      push({"minecraft:iron_ingot", 4, {}, 0, "minecraft:emerald", 1, 12, 10, 0.05f});
      push({"minecraft:emerald", 36, {}, 0, "minecraft:bell", 1, 12, 5, 0.2f});
    } else if (level == 3) {
      push({"minecraft:flint", 30, {}, 0, "minecraft:emerald", 1, 12, 20, 0.05f});
      push({"minecraft:emerald", 1, {}, 0, "minecraft:iron_axe", 1, 3, 10, 0.2f, TradeKind::EnchantedEquipment});
      push({"minecraft:emerald", 2, {}, 0, "minecraft:iron_shovel", 1, 3, 10, 0.2f, TradeKind::EnchantedEquipment});
      push({"minecraft:emerald", 3, {}, 0, "minecraft:iron_pickaxe", 1, 3, 10, 0.2f, TradeKind::EnchantedEquipment});
      push({"minecraft:emerald", 4, {}, 0, "minecraft:diamond_hoe", 1, 3, 10, 0.2f});
    } else if (level == 4) {
      push({"minecraft:emerald", 12, {}, 0, "minecraft:diamond_axe", 1, 3, 15, 0.2f, TradeKind::EnchantedEquipment});
      push({"minecraft:emerald", 5, {}, 0, "minecraft:diamond_shovel", 1, 3, 15, 0.2f, TradeKind::EnchantedEquipment});
      push({"minecraft:diamond", 1, {}, 0, "minecraft:emerald", 1, 12, 30, 0.05f});
    } else if (level == 5) {
      push({"minecraft:emerald", 13, {}, 0, "minecraft:diamond_pickaxe", 1, 3, 30, 0.2f, TradeKind::EnchantedEquipment});
    }
    break;

  case VillagerProfessionId::Weaponsmith:
    if (level == 1) {
      push({"minecraft:coal", 15, {}, 0, "minecraft:emerald", 1, 16, 2, 0.05f});
      push({"minecraft:emerald", 3, {}, 0, "minecraft:iron_axe", 1, 12, 1, 0.2f});
      push({"minecraft:emerald", 2, {}, 0, "minecraft:iron_sword", 1, 12, 1, 0.2f, TradeKind::EnchantedEquipment});
    } else if (level == 2) {
      push({"minecraft:iron_ingot", 4, {}, 0, "minecraft:emerald", 1, 12, 10, 0.05f});
      push({"minecraft:emerald", 36, {}, 0, "minecraft:bell", 1, 12, 5, 0.2f});
    } else if (level == 3) {
      push({"minecraft:flint", 24, {}, 0, "minecraft:emerald", 1, 12, 20, 0.05f});
    } else if (level == 4) {
      push({"minecraft:emerald", 12, {}, 0, "minecraft:diamond_axe", 1, 3, 15, 0.2f, TradeKind::EnchantedEquipment});
      push({"minecraft:diamond", 1, {}, 0, "minecraft:emerald", 1, 12, 30, 0.05f});
    } else if (level == 5) {
      push({"minecraft:emerald", 8, {}, 0, "minecraft:diamond_sword", 1, 3, 30, 0.2f, TradeKind::EnchantedEquipment});
    }
    break;

  case VillagerProfessionId::None:
  case VillagerProfessionId::Nitwit:
    break;
  }
}

} // namespace

// ---------------------------------------------------------------------------
// VillagerTypeId / VillagerProfessionId 查询表
// ---------------------------------------------------------------------------
std::string_view villagerTypeName(VillagerTypeId id) noexcept {
  const auto idx = static_cast<std::size_t>(id);
  return idx < kVillagerTypeCount ? kVillagerTypeNames[idx]
                                  : kVillagerTypeNames[2];
}

std::optional<VillagerTypeId>
villagerTypeFromName(std::string_view name) noexcept {
  const std::string_view bare = stripNamespace(name);
  for (std::size_t i = 0; i < kVillagerTypeCount; ++i) {
    if (stripNamespace(kVillagerTypeNames[i]) == bare)
      return static_cast<VillagerTypeId>(i);
  }
  return std::nullopt;
}

VillagerTypeId villagerTypeForBiome(std::string_view biomeId) noexcept {
  const std::string_view bare = stripNamespace(biomeId);
  for (const auto &entry : kBiomeVillagerTypes) {
    if (entry.biome == bare)
      return entry.type;
  }
  return VillagerTypeId::Plains;
}

std::string_view villagerProfessionName(VillagerProfessionId id) noexcept {
  const auto idx = static_cast<std::size_t>(id);
  return idx < kVillagerProfessionCount ? kVillagerProfessionNames[idx]
                                        : kVillagerProfessionNames[0];
}

std::optional<VillagerProfessionId>
villagerProfessionFromName(std::string_view name) noexcept {
  const std::string_view bare = stripNamespace(name);
  for (std::size_t i = 0; i < kVillagerProfessionCount; ++i) {
    if (stripNamespace(kVillagerProfessionNames[i]) == bare)
      return static_cast<VillagerProfessionId>(i);
  }
  return std::nullopt;
}

VillagerProfessionId professionForPoi(PoiTypeId poi) noexcept {
  for (const auto &entry : kProfessionPois) {
    if (entry.poi == poi)
      return entry.profession;
  }
  return VillagerProfessionId::None;
}

PoiTypeId poiForProfession(VillagerProfessionId profession) noexcept {
  for (const auto &entry : kProfessionPois) {
    if (entry.profession == profession)
      return entry.poi;
  }
  return PoiTypeId::None;
}

// ---------------------------------------------------------------------------
// MerchantOffer & MerchantOffers
// ---------------------------------------------------------------------------
ItemStack MerchantOffer::getCostA() const {
  if (baseCostA.empty())
    return {};
  const int basePrice = baseCostA.count;
  const int demandDiff = std::max(
      0, static_cast<int>(std::floor(static_cast<float>(basePrice * demand) *
                                     priceMultiplier)));
  ItemStack copy = baseCostA;
  copy.count =
      std::clamp(basePrice + demandDiff + specialPriceDiff, 1,
                 std::max(1, baseCostA.maxStackSize()));
  return copy;
}

bool MerchantOffer::satisfiedBy(const ItemStack &a, const ItemStack &b) const {
  const ItemStack modifiedA = getCostA();
  if (modifiedA.empty() || !itemMatchesCost(baseCostA, a) ||
      a.count < modifiedA.count) {
    return false;
  }
  if (costB.empty())
    return b.empty();
  return itemMatchesCost(costB, b) && b.count >= costB.count;
}

bool MerchantOffer::take(ItemStack &a, ItemStack &b) const {
  if (!satisfiedBy(a, b))
    return false;
  a.count -= getCostA().count;
  if (a.count <= 0)
    a = {};
  if (!costB.empty()) {
    b.count -= costB.count;
    if (b.count <= 0)
      b = {};
  }
  return true;
}

nbt::Tag MerchantOffer::save() const {
  nbt::Tag tag;
  tag.type = 10;
  addNbtTag(tag, "buy", encodeItemStackNbt(baseCostA, true));
  if (!costB.empty())
    addNbtTag(tag, "buyB", encodeItemStackNbt(costB, true));
  addNbtTag(tag, "sell", encodeItemStackNbt(result, true));
  addNbtTag(tag, "uses", intTag(3, uses));
  addNbtTag(tag, "maxUses", intTag(3, maxUses));
  addNbtTag(tag, "rewardExp", intTag(1, rewardExp ? 1 : 0));
  addNbtTag(tag, "specialPrice", intTag(3, specialPriceDiff));
  addNbtTag(tag, "demand", intTag(3, demand));
  addNbtTag(tag, "priceMultiplier", floatTag(priceMultiplier));
  addNbtTag(tag, "xp", intTag(3, xp));
  return tag;
}

std::optional<MerchantOffer> MerchantOffer::load(const nbt::Tag &compound) {
  if (compound.type != 10)
    return std::nullopt;
  const nbt::Tag *buyTag = compound.get("buy");
  const nbt::Tag *sellTag = compound.get("sell");
  if (!buyTag || !sellTag)
    return std::nullopt;
  auto buyA = decodeItemStackNbt(*buyTag);
  auto sell = decodeItemStackNbt(*sellTag);
  if (!buyA || !sell)
    return std::nullopt;

  MerchantOffer offer;
  offer.baseCostA = std::move(*buyA);
  offer.result = std::move(*sell);
  if (const nbt::Tag *buyBTag = compound.get("buyB")) {
    if (auto buyB = decodeItemStackNbt(*buyBTag))
      offer.costB = std::move(*buyB);
  }
  if (const auto v = intField(compound, "uses"))
    offer.uses = static_cast<int>(*v);
  offer.maxUses =
      static_cast<int>(intField(compound, "maxUses").value_or(4));
  if (const auto v = intField(compound, "rewardExp"))
    offer.rewardExp = (*v != 0);
  if (const auto v = intField(compound, "specialPrice"))
    offer.specialPriceDiff = static_cast<int>(*v);
  if (const auto v = intField(compound, "demand"))
    offer.demand = static_cast<int>(*v);
  if (const auto v = floatField(compound, "priceMultiplier"))
    offer.priceMultiplier = *v;
  offer.xp = static_cast<int>(intField(compound, "xp").value_or(1));
  return offer;
}

MerchantOffer *MerchantOffers::getRecipeFor(const ItemStack &buyA,
                                            const ItemStack &buyB,
                                            int selectionHint) {
  if (selectionHint > 0 &&
      static_cast<std::size_t>(selectionHint) < offers.size()) {
    MerchantOffer &offer = offers[static_cast<std::size_t>(selectionHint)];
    return offer.satisfiedBy(buyA, buyB) ? &offer : nullptr;
  }
  for (MerchantOffer &offer : offers) {
    if (offer.satisfiedBy(buyA, buyB))
      return &offer;
  }
  return nullptr;
}

const MerchantOffer *MerchantOffers::getRecipeFor(const ItemStack &buyA,
                                                  const ItemStack &buyB,
                                                  int selectionHint) const {
  if (selectionHint > 0 &&
      static_cast<std::size_t>(selectionHint) < offers.size()) {
    const MerchantOffer &offer =
        offers[static_cast<std::size_t>(selectionHint)];
    return offer.satisfiedBy(buyA, buyB) ? &offer : nullptr;
  }
  for (const MerchantOffer &offer : offers) {
    if (offer.satisfiedBy(buyA, buyB))
      return &offer;
  }
  return nullptr;
}

nbt::Tag MerchantOffers::save() const {
  nbt::Tag compound;
  compound.type = 10;
  nbt::Tag recipes;
  recipes.type = 9;
  recipes.listElementType = 10;
  recipes.list.reserve(offers.size());
  for (const MerchantOffer &offer : offers)
    recipes.list.push_back(offer.save());
  addNbtTag(compound, "Recipes", std::move(recipes));
  return compound;
}

MerchantOffers MerchantOffers::load(const nbt::Tag &compound) {
  MerchantOffers result;
  if (compound.type != 10)
    return result;
  const nbt::Tag *recipes = compound.get("Recipes");
  if (!recipes || recipes->type != 9)
    return result;
  result.offers.reserve(recipes->list.size());
  for (const nbt::Tag &entry : recipes->list) {
    if (auto offer = MerchantOffer::load(entry))
      result.offers.push_back(std::move(*offer));
  }
  return result;
}

void populateVillagerOffersForLevel(VillagerProfessionId profession,
                                    VillagerTypeId type, int level,
                                    MerchantOffers &offers, Random &random) {
  if (level < kMinVillagerLevel || level > kMaxVillagerLevel)
    return;
  std::vector<TradeEntryDef> pool;
  collectTradesFor(profession, type, level, pool);
  if (pool.empty())
    return;

  // 对齐 26.1 TradeSets：除 Librarian 等级 5 为 3 条（池中仅 2 条故至多 2 条）外均为 2 条。
  const int targetCount =
      (profession == VillagerProfessionId::Librarian && level == 5) ? 3 : 2;
  int added = 0;
  while (added < targetCount && !pool.empty()) {
    const std::size_t idx = static_cast<std::size_t>(
        random.nextInt(static_cast<int>(pool.size())));
    const TradeEntryDef def = pool[idx];
    pool[idx] = pool.back();
    pool.pop_back();

    MerchantOffer candidate = materializeTrade(def, random);
    if (offersContainDuplicate(offers, candidate))
      continue;
    offers.offers.push_back(std::move(candidate));
    ++added;
  }
}

} // namespace redstone
