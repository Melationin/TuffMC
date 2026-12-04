#pragma once
/// @file merchant_offers.hpp
/// @brief 对齐 Minecraft Java Edition 26.1 的村民类型、职业、等级经验阈值与交易报价系统
///        （`VillagerType` / `VillagerProfession` / `VillagerData` / `MerchantOffer` / `MerchantOffers`）。

#include "tuff/core/codec.hpp"
#include "tuff/core/nbt.hpp"
#include "tuff/world/entity/entity_data.hpp"
#include "tuff/world/level/poi.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

namespace tuff {

class Random;

/// 对齐 26.1 `net.minecraft.world.entity.npc.villager.VillagerType` 注册顺序（0..6）。
enum class VillagerTypeId : std::int32_t {
  Desert = 0,
  Jungle = 1,
  Plains = 2,
  Savanna = 3,
  Snow = 4,
  Swamp = 5,
  Taiga = 6,
};

inline constexpr std::size_t kVillagerTypeCount = 7;

std::string_view villagerTypeName(VillagerTypeId id) noexcept;
std::optional<VillagerTypeId> villagerTypeFromName(std::string_view name) noexcept;
VillagerTypeId villagerTypeForBiome(std::string_view biomeId) noexcept;

/// 对齐 26.1 `net.minecraft.world.entity.npc.villager.VillagerProfession` 注册顺序（0..14）。
enum class VillagerProfessionId : std::int32_t {
  None = 0,
  Armorer = 1,
  Butcher = 2,
  Cartographer = 3,
  Cleric = 4,
  Farmer = 5,
  Fisherman = 6,
  Fletcher = 7,
  Leatherworker = 8,
  Librarian = 9,
  Mason = 10,
  Nitwit = 11,
  Shepherd = 12,
  Toolsmith = 13,
  Weaponsmith = 14,
};

inline constexpr std::size_t kVillagerProfessionCount = 15;

std::string_view villagerProfessionName(VillagerProfessionId id) noexcept;
std::optional<VillagerProfessionId>
villagerProfessionFromName(std::string_view name) noexcept;
VillagerProfessionId professionForPoi(PoiTypeId poi) noexcept;
PoiTypeId poiForProfession(VillagerProfessionId profession) noexcept;

/// 对齐 26.1 `net.minecraft.world.entity.npc.villager.VillagerData` 等级与升级经验阈值。
inline constexpr int kMinVillagerLevel = 1;
inline constexpr int kMaxVillagerLevel = 5;
inline constexpr std::array<int, 5> kVillagerLevelMinXp = {0, 10, 70, 150, 250};

constexpr bool villagerLevelCanLevelUp(int level) noexcept {
  return level >= kMinVillagerLevel && level < kMaxVillagerLevel;
}

constexpr int minXpPerLevel(int level) noexcept {
  return villagerLevelCanLevelUp(level)
             ? kVillagerLevelMinXp[static_cast<std::size_t>(level - 1)]
             : 0;
}

constexpr int maxXpPerLevel(int level) noexcept {
  return villagerLevelCanLevelUp(level)
             ? kVillagerLevelMinXp[static_cast<std::size_t>(level)]
             : 0;
}

bool itemMatchesCost(const ItemStack &cost, const ItemStack &input);

/// 单条交易报价，对齐 26.1 `net.minecraft.world.item.trading.MerchantOffer`。
struct MerchantOffer {
  ItemStack baseCostA;
  ItemStack costB;
  ItemStack result;
  int uses = 0;
  int maxUses = 12;
  bool rewardExp = true;
  int specialPriceDiff = 0;
  int demand = 0;
  float priceMultiplier = 0.05f;
  int xp = 1;

  ItemStack getCostA() const;
  const ItemStack &getCostB() const noexcept { return costB; }
  const ItemStack &getResult() const noexcept { return result; }
  ItemStack assemble() const { return result; }

  bool isOutOfStock() const noexcept { return uses >= maxUses; }
  void setToOutOfStock() noexcept { uses = maxUses; }
  bool needsRestock() const noexcept { return uses > 0; }
  void increaseUses() noexcept { ++uses; }
  void resetUses() noexcept { uses = 0; }
  void updateDemand() noexcept { demand = demand + uses - (maxUses - uses); }
  void resetSpecialPriceDiff() noexcept { specialPriceDiff = 0; }
  void addToSpecialPriceDiff(int delta) noexcept { specialPriceDiff += delta; }

  bool satisfiedBy(const ItemStack &a, const ItemStack &b) const;
  bool take(ItemStack &a, ItemStack &b) const;

  nbt::Tag save() const;
  static std::optional<MerchantOffer> load(const nbt::Tag &compound);
};

namespace codec {

/// 单条交易报价的 NBT 编解码：`encode` 转发 `MerchantOffer::save()`，
/// `decode` 转发 `MerchantOffer::load()`；后者返回 `std::nullopt`
/// （非 Compound、缺 `buy`/`sell` 或物品栈无法解码）时统一映射为
/// `CodecErrorCode::InvalidValue`。`MerchantOffer::save` / `MerchantOffer::load`
/// 的签名与语义保持不变（旧入口全部保留）。
template <>
struct NbtCodec<MerchantOffer> {
  static nbt::Tag encode(const MerchantOffer &offer) { return offer.save(); }

  static CodecResult<MerchantOffer> decode(const nbt::Tag &tag) {
    if (auto offer = MerchantOffer::load(tag))
      return CodecResult<MerchantOffer>::ok(std::move(*offer));
    return CodecResult<MerchantOffer>::fail(CodecErrorCode::InvalidValue,
                                            "invalid merchant offer");
  }
};

} // namespace codec

/// 交易报价列表，对齐 26.1 `net.minecraft.world.item.trading.MerchantOffers`。
struct MerchantOffers {
  std::vector<MerchantOffer> offers;

  MerchantOffer *getRecipeFor(const ItemStack &buyA, const ItemStack &buyB,
                              int selectionHint = -1);
  const MerchantOffer *getRecipeFor(const ItemStack &buyA,
                                    const ItemStack &buyB,
                                    int selectionHint = -1) const;

  nbt::Tag save() const;
  static MerchantOffers load(const nbt::Tag &compound);
};

/// 为指定职业、生物群系类型与等级（1..5）随机抽取并追加新交易报价（去重，避免重复已有条目）。
/// TODO: 接入数据包 `data/minecraft/villager_trade/*.json` 与 `trade_set/*.json` 动态注册表加载，
///       当前使用内置 26.1 原版全职业全等级（1..5）静态交易表；当提供 `world` 时探索图会定位最近结构并分配真实 `MapItemSavedData`。
void populateVillagerOffersForLevel(VillagerProfessionId profession,
                                    VillagerTypeId type, int level,
                                    MerchantOffers &offers, Random &random,
                                    World *world = nullptr,
                                    Pos villagerPos = {});

} // namespace tuff
