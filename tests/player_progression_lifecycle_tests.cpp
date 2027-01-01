#include "tuff/network/session_progression.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/level/dimension.hpp"
#include "tuff/world/level/world.hpp"

#include <stdexcept>
#include <vector>

using namespace tuff;
using namespace tuff::net;

namespace {
void require(bool ok, const char *message) {
  if (!ok)
    throw std::runtime_error(message);
}
} // namespace

int main() {
  World world(overworldDimensionType(), 100000, "minecraft:overworld");
  ServerPlayer player(world, {0.5, 64.0, 0.5}, "Alex");
  ServerPlayer replacement(world, {0.5, 80.0, 0.5}, "Alex");
  replacement.uuid = player.uuid;
  ServerPlayer other(world, {}, "Steve");
  AdvancementRegistry registry;
  require(registry.loadSingleJson("test:portal", R"({
    "criteria":{"cross":{"trigger":"minecraft:changed_dimension",
      "conditions":{"from":"minecraft:overworld","to":"minecraft:the_nether",
                    "player":{"location":{"position":{"y":{"min":70}}}}}}},
    "rewards":{"experience":7}
  })"), "register portal advancement");
  RecipeDisplayCatalog catalog;
  constexpr auto recipe = "minecraft:crafting_table";
  constexpr auto book = RecipeBookType::Crafting;
  {
    SessionProgression adapter(registry, &catalog);
    adapter.recipeBook().setBookSetting(book, true, true);
    adapter.recipeBook().addRecipes(std::vector<std::string>{recipe}, true);
    adapter.onBlockMined("minecraft:stone");
    adapter.bindPlayer(player);
    require(player.progression &&
                &player.progression->stats == &adapter.stats() &&
                &player.progression->recipeBook == &adapter.recipeBook() &&
                &player.progression->advancements == &adapter.advancements(),
            "bind must publish the pre-login stores");
    player.position.y = 75.0;
    adapter.onDimensionChanged("minecraft:overworld", "minecraft:the_nether",
                               player);
    require(player.progression->advancements.isDone("test:portal"),
            "use arrival position for changed_dimension");
    replacement.progression = player.progression;
    adapter.bindPlayer(replacement);
    require(adapter.stats().getValue(StatCategory::Mined, "minecraft:stone") == 1 &&
                adapter.recipeBook().isHighlighted(recipe) &&
                adapter.recipeBook().isFiltering(book) &&
                adapter.recipeBook().isOpen(book),
            "respawn must preserve stats and the complete book");
  }

  SessionProgression next(registry, &catalog);
  next.bindPlayer(replacement);
  require(next.takePendingRewardExperience() == 7 &&
              next.takePendingRewardExperience() == 0,
          "pending reward must survive adapter replacement exactly once");
  auto root = nbt::Tag::makeCompound();
  root.put("recipeBook", next.saveRecipeBookNbt());
  next.bindPlayer(other);
  require(next.recipeBook().knownRecipes().empty() &&
              next.stats().getValue(StatCategory::Mined, "minecraft:stone") == 0 &&
              !next.advancements().isDone("test:portal"),
          "unrelated player must have fresh stores");
  auto &old = replacement.progression->advancements;
  require(old.revokeAdvancement(registry, "test:portal") &&
              old.grantAdvancement(registry, "test:portal") &&
              next.takePendingRewardExperience() == 0,
          "old callbacks must not reward a different player");
  next.loadForPlayer({}, {}, &root);
  require(other.progression->recipeBook.isHighlighted(recipe) &&
              other.progression->recipeBook.isOpen(book) &&
              other.progression->recipeBook.isFiltering(book),
          "player data must restore highlights and settings in place");
  require(next.advancements().grantAdvancement(registry, "test:portal") &&
              next.takePendingRewardExperience() == 7,
          "loading must restore reward delivery");
}
