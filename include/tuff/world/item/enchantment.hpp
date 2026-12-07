#pragma once
/// @file enchantment.hpp
/// @brief 统一维护 Minecraft 26.1 原版 43 种附魔元数据注册表与 `EnchantmentHelper`
///        玩法辅助接口（附魔台选词、战斗保护/增伤/击退/荆棘、耐久/经验修补、水下/冰霜/灵魂移动与诅咒）。

#include "tuff/world/entity/entity_data.hpp"

#include <cstdint>
#include <functional>
#include <initializer_list>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace tuff {

class DamageSource;
class Entity;
class LivingEntity;
class LootRng;
class Random;
class World;

/// 附魔互斥位掩码，对应 26.1 `VanillaEnchantmentTagsProvider` 的 exclusive 标签组。
enum class EnchantmentExclGroup : std::uint8_t {
  None = 0,
  Armor = 1u << 0,
  Boots = 1u << 1,
  Bow = 1u << 2,
  Crossbow = 1u << 3,
  Damage = 1u << 4,
  Mining = 1u << 5,
  Riptide = 1u << 6,
};

constexpr std::uint8_t operator|(EnchantmentExclGroup a,
                                 EnchantmentExclGroup b) noexcept {
  return static_cast<std::uint8_t>(a) | static_cast<std::uint8_t>(b);
}

/// 附魔有效装备槽位掩码，与 `EquipmentSlot` 枚举下标（0..7）一一对应。
enum class EnchantmentSlotMask : std::uint8_t {
  MainHand = 1u << 0,
  OffHand = 1u << 1,
  Feet = 1u << 2,
  Legs = 1u << 3,
  Chest = 1u << 4,
  Head = 1u << 5,
  Body = 1u << 6,
  Saddle = 1u << 7,
  Hand = MainHand | OffHand,
  Armor = Feet | Legs | Chest | Head | Body,
  Any = 0xFFu,
};

/// 单个原版 26.1 附魔的静态规格定义（对齐 `Enchantments.java` 与协议注册表顺序）。
struct EnchantmentSpec {
  std::string_view id;
  int registryId;
  int weight;
  int maxLevel;
  int minCostBase;
  int minCostPerLevel;
  int maxCostBase;
  int maxCostPerLevel;
  int anvilCost;
  std::string_view supportedItemsTag;
  std::string_view primaryItemsTag; // 为空表示与 supportedItemsTag 一致
  std::uint8_t exclSelfMask;
  std::uint8_t exclAgainstMask;
  std::uint8_t slotMask;
  bool treasure;
  bool curse;
  bool onRandomLoot;

  constexpr int minCost(int level) const noexcept {
    return minCostBase + minCostPerLevel * (level - 1);
  }
  constexpr int maxCost(int level) const noexcept {
    return maxCostBase + maxCostPerLevel * (level - 1);
  }
};

/// 返回 26.1 全量 43 种原版附魔定义（静态只读数组）。
std::span<const EnchantmentSpec> allEnchantments() noexcept;

/// 按名称（带或不带 `minecraft:` 前缀）查找附魔规格；不存在返回 nullptr。
const EnchantmentSpec *findEnchantmentSpec(std::string_view rawId) noexcept;

/// 返回附魔在 26.1 `Registries.ENCHANTMENT` 中的协议注册表数值 ID（0..42），未知返回 -1。
int enchantmentRegistryId(std::string_view rawId) noexcept;

/// 判定给定附魔是否属于指定的 26.1 附魔标签（支持 `#minecraft:...` 前缀）。
bool enchantmentInTag(const EnchantmentSpec &spec, std::string_view tag) noexcept;

/// 判定给定附魔是否可用于物品堆叠；`primaryOnly` 为 true 时校验 `primaryItemsTag`。
bool enchantmentCanApplyToItem(const EnchantmentSpec &spec,
                               const ItemStack &stack,
                               bool primaryOnly = false);

/// 判定两个附魔是否相互兼容（即非同一附魔且无互斥关系）。
bool enchantmentsAreCompatible(const EnchantmentSpec &a,
                               const EnchantmentSpec &b) noexcept;

/// 判定候选附魔 `enchId` 是否与物品堆叠上已有的全部附魔兼容。
bool enchantmentCompatibleWithExisting(const ItemStack &stack,
                                       std::string_view enchId);

/// 单条（附魔, 等级）实例，对应 `EnchantmentInstance`。
struct EnchantmentInstance {
  const EnchantmentSpec *spec = nullptr;
  int level = 1;
};

namespace EnchantmentHelper {

/// 按附魔声明的 `slotMask` 读取实体装备/手持槽位中的最高附魔等级。
int getEnchantmentLevel(const LivingEntity &entity, std::string_view enchId);

/// 返回实体受击时的附魔保护点数总和（`CombatRules.getDamageAfterMagicAbsorb` 输入）。
float getDamageProtection(const LivingEntity &victim, const DamageSource &source);

/// 计算武器近战/投掷命中时的附魔增伤（`sharpness` / `smite` / `bane_of_arthropods` / `impaling`）。
float modifyDamage(const ItemStack &weapon, const Entity &victim,
                   const DamageSource &source, float baseDamage);

/// 计算重锤 `density` 基于坠落高度 `fallDistance` 的附加粉碎伤害。
float modifyFallBasedDamage(const ItemStack &weapon, const Entity &victim,
                            const DamageSource &source, double fallDistance,
                            float baseDamage);

/// 按攻击武器上的 `breach` 计算修改后的有效护甲吸收比例。
float modifyArmorEffectiveness(const ItemStack &weapon, float armorFraction);

/// 按武器上的 `knockback` 增加击退强度。
float modifyKnockback(const ItemStack &weapon, float baseKnockback);
float modifyKnockback(const ItemStack &weapon, float baseKnockback,
                      const DamageSource &source);
const ItemStack *damageSourceWeapon(const DamageSource &source);

/// 读取物品上 `fire_aspect` 附加的引燃秒数（`4 * level`）。
float getFireAspectSeconds(const ItemStack &weapon);

/// 计算 `sweeping_edge` 的横扫伤害系数（`level / (level + 1)`）。
float getSweepingDamageRatio(const ItemStack &weapon);

/// 对受击实体执行护甲 `thorns` 反伤与攻击武器 `fire_aspect` / `bane_of_arthropods` 后置效果。
void doPostAttackEffects(World &world, LivingEntity &victim,
                         const DamageSource &source);

/// 按 26.1 `Unbreaking` 公式折算待扣除耐久点数（0 表示全部免伤）。
int processDurabilityChange(const ItemStack &stack, int amount, Random *random);

bool isEnchantable(const ItemStack &stack);
bool canStoreEnchantments(const ItemStack &stack);

/// 计算附魔台指定槽位 `slot`（0..2）与有效书架数 `bookcases`（0..15）对应的等级需求。
int getEnchantmentCost(Random &random, int slot, int bookcases,
                       const ItemStack &stack);

/// 返回在修正附魔能力 `enchantmentValue` 下物品所有可选且满足等级范围的最高可用附魔列表。
std::vector<EnchantmentInstance>
getAvailableEnchantmentResults(int enchantmentValue, const ItemStack &stack,
                               const std::function<bool(const EnchantmentSpec &)> &filter = {});

/// 复刻 26.1 `EnchantmentHelper.selectEnchantment` 的附魔能力随机扰动与加权多选流程。
std::vector<EnchantmentInstance>
selectEnchantment(Random &random, const ItemStack &stack, int enchantmentCost,
                  const std::function<bool(const EnchantmentSpec &)> &filter = {});
std::vector<EnchantmentInstance>
selectEnchantment(LootRng &random, const ItemStack &stack, int enchantmentCost,
                  const std::function<bool(const EnchantmentSpec &)> &filter = {});
std::vector<EnchantmentInstance>
selectEnchantment(LootRng &random, const ItemStack &stack, int enchantmentCost,
                  std::span<const EnchantmentSpec *const> orderedCandidates);
// Preserve calls that passed {} as the unfiltered selection.
std::vector<EnchantmentInstance>
selectEnchantment(LootRng &random, const ItemStack &stack, int enchantmentCost,
                  std::initializer_list<const EnchantmentSpec *> candidates);

/// 使用 `selectEnchantment` 结果直接为物品（含 `book` -> `enchanted_book` 转换）附加附魔。
ItemStack
enchantItem(Random &random, ItemStack stack, int enchantmentCost,
            const std::function<bool(const EnchantmentSpec &)> &filter = {});
ItemStack
enchantItem(LootRng &random, ItemStack stack, int enchantmentCost,
            const std::function<bool(const EnchantmentSpec &)> &filter = {});
ItemStack
enchantItem(LootRng &random, ItemStack stack, int enchantmentCost,
            std::span<const EnchantmentSpec *const> orderedCandidates);
ItemStack
enchantItem(LootRng &random, ItemStack stack, int enchantmentCost,
            std::initializer_list<const EnchantmentSpec *> candidates);

/// 统计附魔台周围 5×2×5 环带内的有效书架数量（无阻挡方块，上限 15）。
int countEnchantingTableBookshelves(const World &world, Pos tablePos);

/// 判定物品是否带有 `minecraft:binding_curse`（生存模式不可从护甲槽卸下）。
bool hasBindingCurse(const ItemStack &stack);

/// 判定物品是否带有 `minecraft:vanishing_curse`（死亡时消失而不掉落）。
bool shouldVanishOnDeath(const ItemStack &stack);

/// 判定物品是否带有任意附魔（`enchantments` 或 `stored_enchantments`）。
bool hasAnyEnchantments(const ItemStack &stack);

/// 同步装备变化引发的附魔属性修饰符（`respiration` / `depth_strider` / `swift_sneak` /
/// `fire_protection` 燃烧时长 / `blast_protection` 爆炸击退抗性）。
void updateEquipmentEnchantmentAttributes(LivingEntity &entity);

/// 在地面移动切换方块时触发 `soul_speed`（灵魂沙/土加速与耐久损耗）及 `frost_walker`（结冰）效果。
void runLocationChangedEffects(World &world, LivingEntity &entity,
                               bool blockPosChanged);

/// 对应 26.1 `EnchantmentHelper.processEquipmentDropChance`（如玩家武器 `minecraft:looting` 每级 +0.01）。
float processEquipmentDropChance(World &world, const LivingEntity &victim,
                                 const DamageSource &killingBlow, float chance);

/// 对应 26.1 `EnchantmentHelper.processMobExperience`。
int processMobExperience(World &world, const Entity *killer,
                         const Entity &killed, int amount);

} // namespace EnchantmentHelper

} // namespace tuff
