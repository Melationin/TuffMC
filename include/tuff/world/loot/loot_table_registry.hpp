#pragma once
/// @file loot_table_registry.hpp
/// @brief 26.1 战利品表加载注册表（`assets/loot26_1/` + `--data-pack` 覆盖加载）。
///
/// 源码对照：`net.minecraft.world.level.storage.loot.LootDataType` 与
/// `net.minecraft.server.ReloadableServerRegistries`。

#include "tuff/core/flat_hash_map.hpp"
#include "tuff/core/tag_registry.hpp"
#include "tuff/world/loot/loot_table.hpp"

#include <cstddef>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tuff {

struct CookingRecipe;

/// 26.1 战利品表注册表：加载期一次性解析 JSON 为紧凑 IR，运行期零 JSON 解析。
class LootTableRegistry {
public:
  struct Diagnostics {
    std::size_t tablesLoaded = 0;
    std::size_t parseErrors = 0;
    std::vector<std::string> errors;
    std::map<std::string, std::size_t> conditionCounts;
    std::map<std::string, std::size_t> functionCounts;
    std::size_t supportedConditionNodes = 0;
    std::size_t todoConditionNodes = 0;
    std::size_t supportedFunctionNodes = 0;
    std::size_t todoFunctionNodes = 0;
  };

  LootTableRegistry() = default;

  /// 加载默认 `assets/loot26_1/` 与可选按优先级从低到高排列的 `--data-pack`（目录或 .zip）。
  bool load(const std::filesystem::path &defaultLootDir,
            std::span<const std::filesystem::path> dataPacks = {});

  /// 仅从 JSON 文本加载或覆盖指定表（供单测与合成夹具使用）。
  bool loadSingleJson(std::string_view tableId, std::string_view jsonText,
                      std::string &outError);
  bool loadSinglePredicateJson(std::string_view predicateId,
                               std::string_view jsonText,
                               std::string &outError);
  bool loadSingleItemModifierJson(std::string_view modifierId,
                                  std::string_view jsonText,
                                  std::string &outError);

  const LootTable *find(std::string_view id) const;
  std::span<const std::string> instrumentTag(std::string_view id) const;
  const CookingRecipe *matchLootSmelting(const ItemStack &stack,
                                          const World *world) const;
  const LootConditionNode *findPredicate(std::string_view id) const;
  const std::vector<LootFunctionNode> *
  findItemModifier(std::string_view id) const;
  std::size_t size() const noexcept { return tables_.size(); }
  std::size_t predicateCount() const noexcept { return predicates_.size(); }
  std::size_t itemModifierCount() const noexcept {
    return itemModifiers_.size();
  }
  bool empty() const noexcept { return tables_.empty(); }

  const Diagnostics &diagnostics() const noexcept { return diagnostics_; }

private:
  void resolveEntryReferences(LootEntry &entry);
  void resolveFunctionReferences(LootFunctionNode &fn);
  void resolveTableReferences(LootTable &table);
  void resolveAllReferences();

  phmap::flat_hash_map<std::string, LootTable, AnkerlStringHash, std::equal_to<>>
      tables_;
  phmap::flat_hash_map<std::string, LootConditionNode, AnkerlStringHash,
                       std::equal_to<>>
      predicates_;
  phmap::flat_hash_map<std::string, std::vector<LootFunctionNode>,
                       AnkerlStringHash, std::equal_to<>>
      itemModifiers_;
  struct PackSmelting;
  std::shared_ptr<const PackSmelting> packSmelting_;
  std::set<std::string, std::less<>> overriddenRecipes_;
  std::optional<TagLoader::ResolvedMap> instrumentTags_;
  Diagnostics diagnostics_;
};

/// 解析独立战利品谓词 / 物品修饰器 JSON（支持单对象或修饰器数组）。
bool parseLootPredicateJson(std::string_view jsonText, LootConditionNode &out,
                            std::string &outError);
bool parseLootItemModifierJson(std::string_view jsonText,
                               std::vector<LootFunctionNode> &out,
                               std::string &outError);

/// 自动定位默认 `assets/loot26_1/` 目录（优先 `TUFF_ASSET_DIR`，否则回退相对路径探测）。
std::filesystem::path discoverDefaultLootDirectory();

/// 返回默认全量 26.1 战利品表注册表单例（首次调用时从 `discoverDefaultLootDirectory()` 加载）。
const LootTableRegistry &defaultLootTableRegistry();

/// 将方块 ID（含 `*_wall_torch`、`*_wall_sign`、`*_wall_banner`、`*_coral_wall_fan`、
/// `*_wall_head`、`*_wall_skull` 等 `overrideLootTable` 变体）解析为对应的战利品表 ID；
/// 无掉落表方块（`air`、`bedrock`、`water` 等）返回空字符串。
std::string resolveBlockLootTableId(std::string_view blockName);

/// 在指定注册表中查找方块对应的 26.1 战利品表。
const LootTable *findBlockLootTable(
    std::string_view blockName,
    const LootTableRegistry &registry = defaultLootTableRegistry());

} // namespace tuff
