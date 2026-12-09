#include "tuff/world/level/recipe_book.hpp"

#include "tuff/world/item/item.hpp"
#include "tuff/world/item/recipe.hpp"

#include <array>
#include <filesystem>
#include <unordered_set>
#include <utility>

namespace tuff {
namespace {

struct TypeNbtFieldNames {
  std::string_view openField;
  std::string_view filteringField;
};

constexpr std::array<TypeNbtFieldNames, kRecipeBookTypeCount> kTypeNbtFields = {{
    {"isGuiOpen", "isFilteringCraftable"},
    {"isFurnaceGuiOpen", "isFurnaceFilteringCraftable"},
    {"isBlastingFurnaceGuiOpen", "isBlastingFurnaceFilteringCraftable"},
    {"isSmokerGuiOpen", "isSmokerFilteringCraftable"},
}};

std::string normalizeId(std::string_view raw) {
  if (raw.empty())
    return {};
  if (raw.find(':') != std::string_view::npos)
    return std::string(raw);
  std::string out;
  out.reserve(10 + raw.size());
  out.append("minecraft:");
  out.append(raw);
  return out;
}

const std::unordered_set<std::string> &defaultVanillaRecipeIds() {
  static const std::unordered_set<std::string> kIds = []() {
    std::unordered_set<std::string> ids;
    const auto dir = discoverDefaultRecipeDirectory();
    std::error_code ec;
    if (!std::filesystem::exists(dir, ec) ||
        !std::filesystem::is_directory(dir, ec)) {
      return ids;
    }
    for (const auto &entry :
         std::filesystem::recursive_directory_iterator(dir, ec)) {
      if (ec)
        break;
      if (!entry.is_regular_file(ec) || entry.path().extension() != ".json")
        continue;
      auto rel = std::filesystem::relative(entry.path(), dir, ec);
      if (ec)
        continue;
      rel.replace_extension();
      ids.emplace("minecraft:" + rel.generic_string());
    }
    return ids;
  }();
  return kIds;
}

bool readBoolField(const nbt::Tag &compound, std::string_view key,
                   bool fallback) noexcept {
  const nbt::Tag *t = compound.get(key);
  if (!t || !t->isInteger())
    return fallback;
  return t->asNumber() != 0;
}

} // namespace

std::optional<RecipeBookType>
recipeBookTypeFromOrdinal(std::int32_t ordinal) noexcept {
  if (ordinal < 0 || ordinal >= static_cast<std::int32_t>(kRecipeBookTypeCount))
    return std::nullopt;
  return static_cast<RecipeBookType>(ordinal);
}

bool ServerRecipeBook::contains(std::string_view recipeId) const {
  return known_.contains(normalizeId(recipeId));
}

bool ServerRecipeBook::isHighlighted(std::string_view recipeId) const {
  return highlighted_.contains(normalizeId(recipeId));
}

void ServerRecipeBook::add(std::string_view recipeId) {
  const std::string norm = normalizeId(recipeId);
  if (!norm.empty())
    known_.insert(norm);
}

void ServerRecipeBook::remove(std::string_view recipeId) {
  const std::string norm = normalizeId(recipeId);
  known_.erase(norm);
  highlighted_.erase(norm);
}

bool ServerRecipeBook::removeHighlight(std::string_view recipeId) {
  return highlighted_.erase(normalizeId(recipeId)) > 0;
}

std::vector<std::string>
ServerRecipeBook::addRecipes(std::span<const std::string> recipeIds,
                             bool markHighlight,
                             const RecipeValidator &validator) {
  std::vector<std::string> added;
  for (const auto &raw : recipeIds) {
    const std::string norm = normalizeId(raw);
    if (norm.empty())
      continue;
    if (validator && !validator(norm))
      continue;
    if (known_.insert(norm).second) {
      if (markHighlight)
        highlighted_.insert(norm);
      added.push_back(norm);
    }
  }
  return added;
}

std::vector<std::string>
ServerRecipeBook::removeRecipes(std::span<const std::string> recipeIds) {
  std::vector<std::string> removed;
  for (const auto &raw : recipeIds) {
    const std::string norm = normalizeId(raw);
    if (norm.empty())
      continue;
    if (known_.erase(norm) > 0) {
      highlighted_.erase(norm);
      removed.push_back(norm);
    }
  }
  return removed;
}

KnowledgeBookApplyResult
ServerRecipeBook::applyKnowledgeBook(const ItemStack &stack,
                                     const RecipeValidator &validator) {
  KnowledgeBookApplyResult result;
  if (stack.empty() || !stack.components ||
      itemIsComponentRemoved(stack, "minecraft:recipes")) {
    return result;
  }

  const nbt::Tag *recipesTag = nullptr;
  if (auto it = stack.components->extraComponents.find("minecraft:recipes");
      it != stack.components->extraComponents.end()) {
    recipesTag = &it->second;
  } else if (auto it2 = stack.components->extraComponents.find("recipes");
             it2 != stack.components->extraComponents.end()) {
    recipesTag = &it2->second;
  }
  if (!recipesTag || !recipesTag->isList())
    return result;

  const auto &list = recipesTag->asList();
  if (list.empty())
    return result;

  const auto &vanillaIds = defaultVanillaRecipeIds();
  std::vector<std::string> requested;
  requested.reserve(list.size());
  for (const auto &entry : list) {
    if (!entry.isString())
      return KnowledgeBookApplyResult{};
    const std::string norm = normalizeId(entry.asString());
    if (norm.empty())
      return KnowledgeBookApplyResult{};
    if (validator) {
      if (!validator(norm))
        return KnowledgeBookApplyResult{};
    } else if (!vanillaIds.empty() && !vanillaIds.contains(norm)) {
      return KnowledgeBookApplyResult{};
    }
    requested.push_back(norm);
  }
  if (requested.empty())
    return result;

  result.applied = true;
  result.requestedRecipes = requested;
  result.newlyAddedRecipes = addRecipes(requested, true);
  return result;
}

void ServerRecipeBook::clear() {
  settings_ = RecipeBookSettings{};
  known_.clear();
  highlighted_.clear();
}

nbt::Tag ServerRecipeBook::saveNbt() const {
  nbt::Tag root = nbt::Tag::makeCompound();

  std::vector<nbt::Tag> knownList;
  knownList.reserve(known_.size());
  for (const auto &id : known_)
    knownList.push_back(nbt::Tag::makeString(id));
  root.put("recipes", nbt::Tag::makeList(8, std::move(knownList)));

  std::vector<nbt::Tag> highlightList;
  highlightList.reserve(highlighted_.size());
  for (const auto &id : highlighted_)
    highlightList.push_back(nbt::Tag::makeString(id));
  root.put("toBeDisplayed", nbt::Tag::makeList(8, std::move(highlightList)));

  for (std::size_t i = 0; i < kRecipeBookTypeCount; ++i) {
    const auto &fields = kTypeNbtFields[i];
    const auto &ts = settings_.byType[i];
    root.put(std::string(fields.openField),
             nbt::Tag::makeByte(static_cast<std::int8_t>(ts.open ? 1 : 0)));
    root.put(
        std::string(fields.filteringField),
        nbt::Tag::makeByte(static_cast<std::int8_t>(ts.filtering ? 1 : 0)));
  }

  return root;
}

void ServerRecipeBook::loadNbt(const nbt::Tag &tag,
                               const RecipeValidator &validator) {
  clear();
  if (!tag.isCompound())
    return;

  for (std::size_t i = 0; i < kRecipeBookTypeCount; ++i) {
    const auto &fields = kTypeNbtFields[i];
    settings_.byType[i].open = readBoolField(tag, fields.openField, false);
    settings_.byType[i].filtering =
        readBoolField(tag, fields.filteringField, false);
  }

  if (const nbt::Tag *recipesTag = tag.get("recipes");
      recipesTag && recipesTag->isList()) {
    for (const auto &entry : recipesTag->asList()) {
      if (!entry.isString())
        continue;
      const std::string norm = normalizeId(entry.asString());
      if (norm.empty())
        continue;
      if (!validator || validator(norm))
        known_.insert(norm);
    }
  }

  if (const nbt::Tag *hlTag = tag.get("toBeDisplayed");
      hlTag && hlTag->isList()) {
    for (const auto &entry : hlTag->asList()) {
      if (!entry.isString())
        continue;
      const std::string norm = normalizeId(entry.asString());
      if (norm.empty())
        continue;
      if (!validator || validator(norm))
        highlighted_.insert(norm);
    }
  }
}

} // namespace tuff
