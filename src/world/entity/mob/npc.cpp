#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/item/experience_orb.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/enchantment.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/potion.hpp"
#include "tuff/world/level/world.hpp"
#include "world/entity/entity_nbt_helpers.hpp"

#include <algorithm>
#include <array>
#include <vector>

namespace tuff {
namespace {

enum class WanderingTradeKind : std::uint8_t {
  Fixed = 0,
  WaterPotionBuy,
  LongInvisibilityPotion,
  EnchantedIronPickaxe,
};

struct WanderingTradeDef {
  std::string_view costId;
  int costCount = 1;
  std::string_view resultId;
  int resultCount = 1;
  int maxUses = 1;
  float priceMultiplier = 0.05f;
  WanderingTradeKind kind = WanderingTradeKind::Fixed;
};

constexpr std::array<WanderingTradeDef, 6> kBuyingTrades{{
    {"minecraft:potion", 1, "minecraft:emerald", 1, 2, 0.05f,
     WanderingTradeKind::WaterPotionBuy},
    {"minecraft:water_bucket", 1, "minecraft:emerald", 2, 2, 0.05f},
    {"minecraft:milk_bucket", 1, "minecraft:emerald", 2, 2, 0.05f},
    {"minecraft:fermented_spider_eye", 1, "minecraft:emerald", 3, 2, 0.05f},
    {"minecraft:baked_potato", 4, "minecraft:emerald", 1, 2, 0.05f},
    {"minecraft:hay_block", 1, "minecraft:emerald", 1, 2, 0.05f},
}};

constexpr std::array<WanderingTradeDef, 15> kUncommonTrades{{
    {"minecraft:emerald", 1, "minecraft:packed_ice", 1, 6, 0.05f},
    {"minecraft:emerald", 6, "minecraft:blue_ice", 1, 6, 0.05f},
    {"minecraft:emerald", 1, "minecraft:gunpowder", 4, 2, 0.05f},
    {"minecraft:emerald", 3, "minecraft:podzol", 3, 6, 0.05f},
    {"minecraft:emerald", 1, "minecraft:acacia_log", 8, 4, 0.05f},
    {"minecraft:emerald", 1, "minecraft:birch_log", 8, 4, 0.05f},
    {"minecraft:emerald", 1, "minecraft:dark_oak_log", 8, 4, 0.05f},
    {"minecraft:emerald", 1, "minecraft:jungle_log", 8, 4, 0.05f},
    {"minecraft:emerald", 1, "minecraft:oak_log", 8, 4, 0.05f},
    {"minecraft:emerald", 1, "minecraft:spruce_log", 8, 4, 0.05f},
    {"minecraft:emerald", 1, "minecraft:cherry_log", 8, 4, 0.05f},
    {"minecraft:emerald", 1, "minecraft:mangrove_log", 8, 4, 0.05f},
    {"minecraft:emerald", 1, "minecraft:pale_oak_log", 8, 4, 0.05f},
    {"minecraft:emerald", 1, "minecraft:iron_pickaxe", 1, 1, 0.2f,
     WanderingTradeKind::EnchantedIronPickaxe},
    {"minecraft:emerald", 5, "minecraft:potion", 1, 1, 0.05f,
     WanderingTradeKind::LongInvisibilityPotion},
}};

constexpr std::array<WanderingTradeDef, 61> kCommonTrades{{
    {"minecraft:emerald", 3, "minecraft:tropical_fish_bucket", 1, 4, 0.05f},
    {"minecraft:emerald", 3, "minecraft:pufferfish_bucket", 1, 4, 0.05f},
    {"minecraft:emerald", 2, "minecraft:sea_pickle", 1, 5, 0.05f},
    {"minecraft:emerald", 4, "minecraft:slime_ball", 1, 5, 0.05f},
    {"minecraft:emerald", 2, "minecraft:glowstone", 1, 5, 0.05f},
    {"minecraft:emerald", 5, "minecraft:nautilus_shell", 1, 5, 0.05f},
    {"minecraft:emerald", 1, "minecraft:fern", 1, 12, 0.05f},
    {"minecraft:emerald", 1, "minecraft:sugar_cane", 1, 8, 0.05f},
    {"minecraft:emerald", 1, "minecraft:pumpkin", 1, 4, 0.05f},
    {"minecraft:emerald", 3, "minecraft:kelp", 1, 12, 0.05f},
    {"minecraft:emerald", 3, "minecraft:cactus", 1, 8, 0.05f},
    {"minecraft:emerald", 1, "minecraft:dandelion", 1, 12, 0.05f},
    {"minecraft:emerald", 1, "minecraft:poppy", 1, 12, 0.05f},
    {"minecraft:emerald", 1, "minecraft:blue_orchid", 1, 8, 0.05f},
    {"minecraft:emerald", 1, "minecraft:allium", 1, 12, 0.05f},
    {"minecraft:emerald", 1, "minecraft:azure_bluet", 1, 12, 0.05f},
    {"minecraft:emerald", 1, "minecraft:red_tulip", 1, 12, 0.05f},
    {"minecraft:emerald", 1, "minecraft:orange_tulip", 1, 12, 0.05f},
    {"minecraft:emerald", 1, "minecraft:white_tulip", 1, 12, 0.05f},
    {"minecraft:emerald", 1, "minecraft:pink_tulip", 1, 12, 0.05f},
    {"minecraft:emerald", 1, "minecraft:oxeye_daisy", 1, 12, 0.05f},
    {"minecraft:emerald", 1, "minecraft:cornflower", 1, 12, 0.05f},
    {"minecraft:emerald", 1, "minecraft:wildflowers", 1, 12, 0.05f},
    {"minecraft:emerald", 1, "minecraft:dry_tall_grass", 1, 12, 0.05f},
    {"minecraft:emerald", 2, "minecraft:golden_dandelion", 1, 12, 0.05f},
    {"minecraft:emerald", 1, "minecraft:lily_of_the_valley", 1, 7, 0.05f},
    {"minecraft:emerald", 1, "minecraft:open_eyeblossom", 1, 7, 0.05f},
    {"minecraft:emerald", 1, "minecraft:wheat_seeds", 1, 12, 0.05f},
    {"minecraft:emerald", 1, "minecraft:beetroot_seeds", 1, 12, 0.05f},
    {"minecraft:emerald", 1, "minecraft:pumpkin_seeds", 1, 12, 0.05f},
    {"minecraft:emerald", 1, "minecraft:melon_seeds", 1, 12, 0.05f},
    {"minecraft:emerald", 5, "minecraft:acacia_sapling", 1, 8, 0.05f},
    {"minecraft:emerald", 5, "minecraft:birch_sapling", 1, 8, 0.05f},
    {"minecraft:emerald", 5, "minecraft:dark_oak_sapling", 1, 8, 0.05f},
    {"minecraft:emerald", 5, "minecraft:jungle_sapling", 1, 8, 0.05f},
    {"minecraft:emerald", 5, "minecraft:oak_sapling", 1, 8, 0.05f},
    {"minecraft:emerald", 5, "minecraft:spruce_sapling", 1, 8, 0.05f},
    {"minecraft:emerald", 5, "minecraft:cherry_sapling", 1, 8, 0.05f},
    {"minecraft:emerald", 5, "minecraft:pale_oak_sapling", 1, 8, 0.05f},
    {"minecraft:emerald", 5, "minecraft:mangrove_propagule", 1, 8, 0.05f},
    {"minecraft:emerald", 1, "minecraft:red_dye", 3, 12, 0.05f},
    {"minecraft:emerald", 1, "minecraft:white_dye", 3, 12, 0.05f},
    {"minecraft:emerald", 1, "minecraft:blue_dye", 3, 12, 0.05f},
    {"minecraft:emerald", 1, "minecraft:pink_dye", 3, 12, 0.05f},
    {"minecraft:emerald", 1, "minecraft:black_dye", 3, 12, 0.05f},
    {"minecraft:emerald", 1, "minecraft:green_dye", 3, 12, 0.05f},
    {"minecraft:emerald", 1, "minecraft:light_gray_dye", 3, 12, 0.05f},
    {"minecraft:emerald", 1, "minecraft:magenta_dye", 3, 12, 0.05f},
    {"minecraft:emerald", 1, "minecraft:yellow_dye", 3, 12, 0.05f},
    {"minecraft:emerald", 1, "minecraft:gray_dye", 3, 12, 0.05f},
    {"minecraft:emerald", 1, "minecraft:purple_dye", 3, 12, 0.05f},
    {"minecraft:emerald", 1, "minecraft:light_blue_dye", 3, 12, 0.05f},
    {"minecraft:emerald", 1, "minecraft:lime_dye", 3, 12, 0.05f},
    {"minecraft:emerald", 1, "minecraft:orange_dye", 3, 12, 0.05f},
    {"minecraft:emerald", 1, "minecraft:brown_dye", 3, 12, 0.05f},
    {"minecraft:emerald", 1, "minecraft:cyan_dye", 3, 12, 0.05f},
    {"minecraft:emerald", 3, "minecraft:brain_coral_block", 1, 8, 0.05f},
    {"minecraft:emerald", 3, "minecraft:bubble_coral_block", 1, 8, 0.05f},
    {"minecraft:emerald", 3, "minecraft:fire_coral_block", 1, 8, 0.05f},
    {"minecraft:emerald", 3, "minecraft:horn_coral_block", 1, 8, 0.05f},
    {"minecraft:emerald", 3, "minecraft:tube_coral_block", 1, 8, 0.05f},
}};

// 额外常见交易（藤蔓、苔藓、红/棕蘑菇、睡莲、小垂滴叶、沙子、红沙、滴水石锥、缠根泥土、萤火虫灌木、命名牌）
constexpr std::array<WanderingTradeDef, 14> kExtraCommonTrades{{
    {"minecraft:emerald", 1, "minecraft:vine", 3, 4, 0.05f},
    {"minecraft:emerald", 1, "minecraft:pale_hanging_moss", 3, 4, 0.05f},
    {"minecraft:emerald", 1, "minecraft:brown_mushroom", 3, 4, 0.05f},
    {"minecraft:emerald", 1, "minecraft:red_mushroom", 3, 4, 0.05f},
    {"minecraft:emerald", 1, "minecraft:lily_pad", 5, 2, 0.05f},
    {"minecraft:emerald", 1, "minecraft:small_dripleaf", 2, 5, 0.05f},
    {"minecraft:emerald", 1, "minecraft:sand", 8, 8, 0.05f},
    {"minecraft:emerald", 1, "minecraft:red_sand", 4, 6, 0.05f},
    {"minecraft:emerald", 1, "minecraft:pointed_dripstone", 2, 5, 0.05f},
    {"minecraft:emerald", 1, "minecraft:rooted_dirt", 2, 5, 0.05f},
    {"minecraft:emerald", 1, "minecraft:moss_block", 2, 5, 0.05f},
    {"minecraft:emerald", 1, "minecraft:pale_moss_block", 2, 5, 0.05f},
    {"minecraft:emerald", 3, "minecraft:firefly_bush", 1, 12, 0.05f},
    {"minecraft:emerald", 1, "minecraft:name_tag", 1, 5, 0.05f},
}};

MerchantOffer buildWanderingOffer(const WanderingTradeDef &def,
                                  Random &random) {
  MerchantOffer offer;
  offer.maxUses = def.maxUses;
  offer.xp = 1;
  offer.priceMultiplier = def.priceMultiplier;
  offer.rewardExp = true;
  if (def.kind == WanderingTradeKind::WaterPotionBuy) {
    offer.baseCostA =
        makePotionStack("minecraft:potion", "minecraft:water", def.costCount);
    offer.result = itemStack(std::string(def.resultId), def.resultCount);
  } else if (def.kind == WanderingTradeKind::LongInvisibilityPotion) {
    offer.baseCostA = itemStack(std::string(def.costId), def.costCount);
    offer.result = makePotionStack(
        "minecraft:potion", "minecraft:long_invisibility", def.resultCount);
  } else if (def.kind == WanderingTradeKind::EnchantedIronPickaxe) {
    const int enchantmentCost = 5 + random.nextInt(15);
    offer.baseCostA = itemStack(std::string(def.costId),
                                std::clamp(def.costCount + enchantmentCost, 1, 64));
    offer.result = itemStack(std::string(def.resultId), def.resultCount);
    std::vector<const EnchantmentSpec *> compat;
    for (const auto &spec : allEnchantments()) {
      if (!spec.treasure && enchantmentInTag(spec, "#minecraft:tradeable") &&
          enchantmentCanApplyToItem(spec, offer.result, false)) {
        compat.push_back(&spec);
      }
    }
    if (!compat.empty()) {
      const auto *picked = compat[static_cast<std::size_t>(
          random.nextInt(static_cast<int>(compat.size())))];
      const int level = 1 + random.nextInt(picked->maxLevel);
      offer.result = withItemEnchantment(std::move(offer.result),
                                         std::string(picked->id), level);
    }
  } else {
    offer.baseCostA = itemStack(std::string(def.costId), def.costCount);
    offer.result = itemStack(std::string(def.resultId), def.resultCount);
  }
  return offer;
}

void pickDistinctOffers(std::span<const WanderingTradeDef> pool, int count,
                        MerchantOffers &offers, Random &random) {
  std::vector<std::size_t> indices(pool.size());
  for (std::size_t i = 0; i < pool.size(); ++i)
    indices[i] = i;
  const int toPick = std::min(count, static_cast<int>(indices.size()));
  for (int i = 0; i < toPick; ++i) {
    const std::size_t swapIdx =
        static_cast<std::size_t>(i) +
        static_cast<std::size_t>(
            random.nextInt(static_cast<int>(indices.size()) - i));
    std::swap(indices[static_cast<std::size_t>(i)], indices[swapIdx]);
    offers.offers.push_back(
        buildWanderingOffer(pool[indices[static_cast<std::size_t>(i)]], random));
  }
}

} // namespace

WanderingTrader::WanderingTrader(std::string_view typeId)
    : AbstractVillager(typeId) {}

void WanderingTrader::tick(World &world) {
  if (despawnDelay > 0 && !isTrading()) {
    --despawnDelay;
    if (despawnDelay <= 0) {
      discard();
      return;
    }
  }
  AbstractVillager::tick(world);
}

bool WanderingTrader::removeWhenFarAway(double distSqr) const {
  (void)distSqr;
  return false;
}

bool WanderingTrader::interact(World &world, ServerPlayer &player) {
  lastWorld_ = &world;
  const ItemStack &held = player.getItemBySlot(EquipmentSlot::MainHand);
  if (held.is(Items::VILLAGER_SPAWN_EGG) || !isAlive() || isTrading() ||
      isBaby()) {
    return false;
  }
  if (getOffers(world).offers.empty()) {
    return true;
  }
  if (auto sp = std::dynamic_pointer_cast<ServerPlayer>(
          player.weak_from_this().lock())) {
    setTradingPlayer(std::move(sp));
  }
  return true;
}

void WanderingTrader::updateTrades(World &world) {
  pickDistinctOffers(kBuyingTrades, 2, offers_, world.random);
  pickDistinctOffers(kUncommonTrades, 2, offers_, world.random);
  std::vector<WanderingTradeDef> allCommon;
  allCommon.reserve(kCommonTrades.size() + kExtraCommonTrades.size());
  allCommon.insert(allCommon.end(), kCommonTrades.begin(), kCommonTrades.end());
  allCommon.insert(allCommon.end(), kExtraCommonTrades.begin(),
                   kExtraCommonTrades.end());
  pickDistinctOffers(allCommon, 5, offers_, world.random);
}

void WanderingTrader::rewardTradeXp(World &world, const MerchantOffer &offer,
                                    ServerPlayer *) {
  if (!offer.rewardExp)
    return;
  const int popXp = 3 + world.random.nextInt(4);
  world.addEntity(std::make_shared<ExperienceOrb>(
      world, position + Vec3{0.0, 0.5, 0.0}, popXp));
}

bool WanderingTrader::isAllowedAdditionalSaveField(
    std::string_view name) const {
  return name == "DespawnDelay" || name == "wander_target" ||
         AbstractVillager::isAllowedAdditionalSaveField(name);
}

void WanderingTrader::addAdditionalSaveData(nbt::Tag &compound) const {
  AbstractVillager::addAdditionalSaveData(compound);
  if (despawnDelay != 0)
    entity_nbt::addTag(compound, "DespawnDelay",
                       entity_nbt::intTag(3, despawnDelay));
  if (wanderTarget_.has_value()) {
    entity_nbt::addTag(compound, "wander_target",
                       entity_nbt::makeIntArray({wanderTarget_->x,
                                                 wanderTarget_->y,
                                                 wanderTarget_->z}));
  }
}

void WanderingTrader::readAdditionalSaveData(const nbt::Tag &compound) {
  if (auto delay = entity_nbt::integerField(compound, "DespawnDelay"))
    setDespawnDelay(static_cast<int>(*delay));
  if (const nbt::Tag *wt = entity_nbt::field(compound, "wander_target");
      wt && wt->isIntArray() && wt->asInts().size() == 3) {
    const auto &ints = wt->asInts();
    wanderTarget_ = Pos{ints[0], ints[1], ints[2]};
  } else {
    wanderTarget_.reset();
  }
  AbstractVillager::readAdditionalSaveData(compound);
  if (getAge() < 0)
    setAge(0);
}

} // namespace tuff
