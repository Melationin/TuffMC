#pragma once

#include "tuff/world/level/advancement_system.hpp"
#include "tuff/world/level/recipe_book.hpp"
#include "tuff/world/level/stats_counter.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tuff {

// ServerPlayer.java:384-386, 1608 and PlayerList.java:757-799. One live
// player identity across world changes and respawn. TUFF reuses the player
// on respawn, so the book, including settings and highlights, survives too.
// Only the three stores below are serialized. No connection or packet types.
struct PlayerProgression {
  PlayerAdvancements advancements;
  ServerStatsCounter stats;
  ServerRecipeBook recipeBook;

  struct Context {
    std::string dimension = "minecraft:overworld";
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
    std::vector<std::string> activeEffects;
  } context;

  std::optional<std::string> selectedAdvancementTab;
  int pendingRewardXp = 0;
  std::vector<std::string> pendingRewardFunctions;
  std::vector<std::string> pendingRewardLoot;
  std::vector<adv::AdvancementDefinition> pendingAnnouncements;

  void clearPendingRewards() {
    pendingRewardXp = 0;
    pendingRewardFunctions.clear();
    pendingRewardLoot.clear();
    pendingAnnouncements.clear();
  }

  // Login only. Keep the stores at stable addresses for existing observers.
  void reset() {
    advancements.reset();
    stats.clear();
    recipeBook.clear();
    context = {};
    selectedAdvancementTab.reset();
    clearPendingRewards();
  }

  // PlayerList owns the two UUID files in Java. The recipe book is embedded
  // in player data and uses the caller's current recipe registry for validation.
  void load(const std::filesystem::path &worldDir, std::string_view uuid,
            const AdvancementRegistry *registry, const nbt::Tag *root,
            const ServerRecipeBook::RecipeValidator &validator) {
    reset();
    const auto id = sanitizeUuidFilename(uuid);
    if (!worldDir.empty() && !id.empty()) {
      if (registry) {
        (void)advancements.loadFromFile(
            PlayerAdvancements::advancementFilePath(worldDir, id), *registry);
        advancements.markAllDirty(*registry);
      }
      (void)stats.loadFromFile(ServerStatsCounter::statsFilePath(worldDir, id));
    }
    if (root && root->isCompound()) {
      if (const auto *book = root->get(ServerRecipeBook::kPlayerDataTag);
          book && book->isCompound())
        recipeBook.loadNbt(*book, validator);
      else if (root->get("recipes") || root->get("isGuiOpen"))
        recipeBook.loadNbt(*root, validator);
    }
  }

  void save(const std::filesystem::path &worldDir, std::string_view uuid) const {
    const auto id = sanitizeUuidFilename(uuid);
    if (worldDir.empty() || id.empty())
      return;
    advancements.saveToFile(PlayerAdvancements::advancementFilePath(worldDir, id));
    stats.saveToFile(ServerStatsCounter::statsFilePath(worldDir, id));
  }

private:
  static std::string sanitizeUuidFilename(std::string_view uuid) {
    std::string out;
    out.reserve(uuid.size());
    for (char c : uuid) {
      if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
          (c >= 'A' && c <= 'F') || c == '-') {
        out.push_back(static_cast<char>(
            (c >= 'A' && c <= 'F') ? (c - 'A' + 'a') : c));
      }
    }
    return out;
  }
};

} // namespace tuff
