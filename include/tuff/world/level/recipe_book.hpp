#pragma once
/// @file recipe_book.hpp
/// @brief 原版 26.1 玩家配方书系统（`RecipeBookType`、`RecipeBookSettings`、`ServerRecipeBook`）与 NBT 持久化。
///
/// 源码对照：`net/minecraft/world/inventory/RecipeBookType.java`、
/// `net/minecraft/stats/{RecipeBook,RecipeBookSettings,ServerRecipeBook}`、
/// `net/minecraft/world/item/KnowledgeBookItem.java`。
/// 本头文件位于 `tuff_core`，严禁引入任何 `tuff/network/*` 头文件。

#include "tuff/core/nbt.hpp"
#include "tuff/world/item/item_stack.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tuff {

/// 26.1 配方书标签页类别（枚举序数对齐 `RecipeBookType` 线格式 VarInt）。
enum class RecipeBookType : std::uint8_t {
  Crafting = 0,
  Furnace = 1,
  BlastFurnace = 2,
  Smoker = 3,
};

inline constexpr std::size_t kRecipeBookTypeCount = 4;

std::optional<RecipeBookType>
recipeBookTypeFromOrdinal(std::int32_t ordinal) noexcept;

/// 单个配方书分页的开关与过滤状态（对齐 `RecipeBookSettings.TypeSettings`）。
struct RecipeBookTypeSettings {
  bool open = false;
  bool filtering = false;

  bool operator==(const RecipeBookTypeSettings &) const = default;
};

/// 全 4 类配方书设置集合（对齐 `RecipeBookSettings`）。
struct RecipeBookSettings {
  std::array<RecipeBookTypeSettings, kRecipeBookTypeCount> byType{};

  bool isOpen(RecipeBookType type) const noexcept {
    return byType[static_cast<std::size_t>(type)].open;
  }
  void setOpen(RecipeBookType type, bool value) noexcept {
    byType[static_cast<std::size_t>(type)].open = value;
  }
  bool isFiltering(RecipeBookType type) const noexcept {
    return byType[static_cast<std::size_t>(type)].filtering;
  }
  void setFiltering(RecipeBookType type, bool value) noexcept {
    byType[static_cast<std::size_t>(type)].filtering = value;
  }
  const RecipeBookTypeSettings &get(RecipeBookType type) const noexcept {
    return byType[static_cast<std::size_t>(type)];
  }
  void set(RecipeBookType type, bool open, bool filtering) noexcept {
    byType[static_cast<std::size_t>(type)] =
        RecipeBookTypeSettings{open, filtering};
  }

  bool operator==(const RecipeBookSettings &) const = default;
};

/// 知识之书（`minecraft:knowledge_book`）使用结果。
struct KnowledgeBookApplyResult {
  bool applied = false;
  std::vector<std::string> requestedRecipes;
  std::vector<std::string> newlyAddedRecipes;
};

/// 服务端玩家配方书（对齐 26.1 `ServerRecipeBook`）。
class ServerRecipeBook {
public:
  static constexpr std::string_view kPlayerDataTag = "recipeBook";
  using RecipeValidator = std::function<bool(std::string_view)>;

  ServerRecipeBook() = default;

  // --- 设置管理 ---
  const RecipeBookSettings &settings() const noexcept { return settings_; }
  RecipeBookSettings &settings() noexcept { return settings_; }

  bool isOpen(RecipeBookType type) const noexcept {
    return settings_.isOpen(type);
  }
  void setOpen(RecipeBookType type, bool open) noexcept {
    settings_.setOpen(type, open);
  }
  bool isFiltering(RecipeBookType type) const noexcept {
    return settings_.isFiltering(type);
  }
  void setFiltering(RecipeBookType type, bool filtering) noexcept {
    settings_.setFiltering(type, filtering);
  }
  void setBookSetting(RecipeBookType type, bool open, bool filtering) noexcept {
    settings_.set(type, open, filtering);
  }
  void setSettings(const RecipeBookSettings &s) noexcept { settings_ = s; }

  // --- 已知配方与高亮管理 ---
  bool contains(std::string_view recipeId) const;
  bool isHighlighted(std::string_view recipeId) const;
  const std::set<std::string> &knownRecipes() const noexcept { return known_; }
  const std::set<std::string> &highlightedRecipes() const noexcept {
    return highlighted_;
  }

  void add(std::string_view recipeId);
  void remove(std::string_view recipeId);
  bool removeHighlight(std::string_view recipeId);

  /// 批量解锁配方并可选标记高亮（可传入 validator 过滤不存在或特殊配方）；返回本次新增的配方 ID 列表。
  std::vector<std::string> addRecipes(std::span<const std::string> recipeIds,
                                      bool markHighlight = true,
                                      const RecipeValidator &validator = {});

  /// 批量移除配方（同时清除高亮）；返回本次实际移除的配方 ID 列表。
  std::vector<std::string> removeRecipes(std::span<const std::string> recipeIds);

  /// 读取物品 `minecraft:recipes` 组件并解锁全部配方（对齐 `KnowledgeBookItem::use`）。
  /// 可传入可选 `validator` 校验配方 ID 是否存在于服务端配方表。
  KnowledgeBookApplyResult
  applyKnowledgeBook(const ItemStack &stack,
                     const RecipeValidator &validator = {});

  void clear();

  /// 序列化 / 反序列化为原版 `playerdata/<uuid>.dat` 中的 `recipeBook` Compound NBT。
  nbt::Tag saveNbt() const;
  void loadNbt(const nbt::Tag &tag, const RecipeValidator &validator = {});

private:
  RecipeBookSettings settings_{};
  std::set<std::string> known_;
  std::set<std::string> highlighted_;
};

} // namespace tuff
