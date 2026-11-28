#include "redstone/world/item/item.hpp"
#include "redstone/world/item/recipe.hpp"

#include <array>
#include <cassert>
#include <cmath>
#include <iostream>
#include <vector>

namespace {
using namespace redstone;

void testAll1515OfficialRecipesLoad() {
  const auto recipeDir = discoverDefaultRecipeDirectory();
  RecipeRegistry reg;
  assert(reg.load(recipeDir));
  const auto &diag = reg.diagnostics();
  assert(diag.filesScanned == 1515);
  assert(diag.parseErrors == 0);
  assert(diag.errors.empty());
  assert(reg.craftingRecipeCount() > 1050);
  assert(reg.cookingRecipeCount() == 107);
  assert(reg.hasRepairItemRecipe());
}

void testCrafting2x2And3x3ShapedShapelessAndMirror() {
  const RecipeRegistry &reg = defaultRecipeRegistry();

  // 2x2 log -> 4 oak_planks (tag + shapeless)
  {
    std::array<ItemStack, 4> grid{
        itemStack("minecraft:oak_log", 1),
        {},
        {},
        {},
    };
    auto m = reg.matchCrafting(2, 2, grid);
    assert(m && m->result.id() == "minecraft:oak_planks" && m->result.count == 4);
  }

  // 2x2 crafting_table
  {
    std::array<ItemStack, 4> grid{
        itemStack("minecraft:oak_planks", 1),
        itemStack("minecraft:oak_planks", 1),
        itemStack("minecraft:oak_planks", 1),
        itemStack("minecraft:oak_planks", 1),
    };
    auto m = reg.matchCrafting(2, 2, grid);
    assert(m && m->result.id() == "minecraft:crafting_table" &&
           m->result.count == 1);
  }

  // 3x3 mirrored shaped: oak_stairs facing right vs mirrored left
  {
    std::array<ItemStack, 9> rightStairs{{
        {}, {}, itemStack("minecraft:oak_planks", 1),
        {}, itemStack("minecraft:oak_planks", 1), itemStack("minecraft:oak_planks", 1),
        itemStack("minecraft:oak_planks", 1), itemStack("minecraft:oak_planks", 1),
        itemStack("minecraft:oak_planks", 1),
    }};
    auto m = reg.matchCrafting(3, 3, rightStairs);
    assert(m && m->result.id() == "minecraft:oak_stairs" && m->result.count == 4);
  }

  // 3x3 wooden_pickaxe using #minecraft:planks + sticks
  {
    std::array<ItemStack, 9> pickGrid{
        itemStack("minecraft:birch_planks", 1),
        itemStack("minecraft:oak_planks", 1),
        itemStack("minecraft:spruce_planks", 1),
        {},
        itemStack("minecraft:stick", 1),
        {},
        {},
        itemStack("minecraft:stick", 1),
        {},
    };
    auto m = reg.matchCrafting(3, 3, pickGrid);
    assert(m && m->result.id() == "minecraft:wooden_pickaxe" &&
           m->result.count == 1);
  }
}

void testRemaindersTransmuteImbueAndRepairSpecial() {
  const RecipeRegistry &reg = defaultRecipeRegistry();

  // Cake -> milk_bucket remainders become buckets
  {
    std::array<ItemStack, 9> cakeGrid{
        itemStack("minecraft:milk_bucket", 1),
        itemStack("minecraft:milk_bucket", 1),
        itemStack("minecraft:milk_bucket", 1),
        itemStack("minecraft:sugar", 1),
        itemStack("minecraft:egg", 1),
        itemStack("minecraft:sugar", 1),
        itemStack("minecraft:wheat", 1),
        itemStack("minecraft:wheat", 1),
        itemStack("minecraft:wheat", 1),
    };
    auto m = reg.matchCrafting(3, 3, cakeGrid);
    assert(m && m->result.id() == "minecraft:cake" && m->result.count == 1);
    auto rems = RecipeRegistry::remainingItemsForCrafting(cakeGrid, m->repairSpecial);
    assert(rems.size() == 9);
    assert(rems[0].id() == "minecraft:bucket");
    assert(rems[1].id() == "minecraft:bucket");
    assert(rems[2].id() == "minecraft:bucket");
    assert(rems[3].empty());
  }

  // Transmute: shulker box dyeing preserves customName and containerItems
  {
    ItemStack box = itemStack("minecraft:shulker_box", 1);
    box = withItemCustomName(box, "Loot Stash");
    ItemComponentData comp =
        box.components ? *box.components : ItemComponentData{};
    comp.containerItems.push_back(itemStack("minecraft:diamond", 3));
    box = withItemComponents(box, std::move(comp));

    std::array<ItemStack, 4> grid{
        box,
        itemStack("minecraft:red_dye", 1),
        {},
        {},
    };
    auto m = reg.matchCrafting(2, 2, grid);
    assert(m && m->result.id() == "minecraft:red_shulker_box" &&
           m->result.count == 1);
    assert(m->result.components && m->result.components->customName &&
           *m->result.components->customName == "Loot Stash");
    assert(m->result.components->containerItems.size() == 1 &&
           m->result.components->containerItems[0].id() == "minecraft:diamond" &&
           m->result.components->containerItems[0].count == 3);
  }

  // Imbue: 8 arrows around lingering_potion -> 8 tipped_arrow with same potionId
  {
    ItemStack linger = itemStack("minecraft:lingering_potion", 1);
    ItemComponentData pcomp;
    pcomp.potionId = "minecraft:strong_healing";
    linger = withItemComponents(linger, std::move(pcomp));

    std::array<ItemStack, 9> grid{
        itemStack("minecraft:arrow", 1),
        itemStack("minecraft:arrow", 1),
        itemStack("minecraft:arrow", 1),
        itemStack("minecraft:arrow", 1),
        linger,
        itemStack("minecraft:arrow", 1),
        itemStack("minecraft:arrow", 1),
        itemStack("minecraft:arrow", 1),
        itemStack("minecraft:arrow", 1),
    };
    auto m = reg.matchCrafting(3, 3, grid);
    assert(m && m->result.id() == "minecraft:tipped_arrow" &&
           m->result.count == 8);
    assert(m->result.components &&
           m->result.components->potionId == "minecraft:strong_healing");
  }

  // RepairItem: two damaged iron_sword -> combined remaining + 5%, keeps curses only
  {
    ItemStack s1 = withItemDamage(itemStack("minecraft:iron_sword", 1), 200);
    s1 = withItemEnchantment(s1, "minecraft:sharpness", 3);
    s1 = withItemEnchantment(s1, "minecraft:binding_curse", 1);
    ItemStack s2 = withItemDamage(itemStack("minecraft:iron_sword", 1), 200);
    s2 = withItemEnchantment(s2, "minecraft:vanishing_curse", 1);

    std::array<ItemStack, 4> grid{s1, s2, {}, {}};
    auto m = reg.matchCrafting(2, 2, grid);
    assert(m && m->repairSpecial && m->result.id() == "minecraft:iron_sword");
    const int maxDmg = s1.item()->maxDamage(); // 250 for iron_sword
    const int expectedRemaining =
        std::min(maxDmg, (maxDmg - 200) + (maxDmg - 200) + maxDmg * 5 / 100);
    const int actualDamage = m->result.components ? m->result.components->damage : 0;
    assert(actualDamage == std::max(0, maxDmg - expectedRemaining));
    assert(m->result.components);
    assert(m->result.components->enchantments.count("minecraft:sharpness") == 0);
    assert(m->result.components->enchantments.at("minecraft:binding_curse") == 1);
    assert(m->result.components->enchantments.at("minecraft:vanishing_curse") == 1);
  }
}

void testCookingLookups() {
  const RecipeRegistry &reg = defaultRecipeRegistry();

  const auto *smeltIron =
      reg.matchCooking(RecipeKind::Smelting, itemStack("minecraft:raw_iron", 1));
  assert(smeltIron && smeltIron->result.id() == "minecraft:iron_ingot" &&
         smeltIron->cookingTime == 200 &&
         std::abs(smeltIron->experience - 0.7f) < 1e-4f);

  const auto *blastIron =
      reg.matchCooking(RecipeKind::Blasting, itemStack("minecraft:raw_iron", 1));
  assert(blastIron && blastIron->result.id() == "minecraft:iron_ingot" &&
         blastIron->cookingTime == 100 &&
         std::abs(blastIron->experience - 0.7f) < 1e-4f);
  assert(reg.matchCooking(RecipeKind::Blasting, itemStack("minecraft:beef", 1)) ==
         nullptr);

  const auto *smokeBeef =
      reg.matchCooking(RecipeKind::Smoking, itemStack("minecraft:beef", 1));
  assert(smokeBeef && smokeBeef->result.id() == "minecraft:cooked_beef" &&
         smokeBeef->cookingTime == 100 &&
         std::abs(smokeBeef->experience - 0.35f) < 1e-4f);
  assert(reg.matchCooking(RecipeKind::Smoking,
                          itemStack("minecraft:raw_iron", 1)) == nullptr);
}

} // namespace

int main() {
  testAll1515OfficialRecipesLoad();
  testCrafting2x2And3x3ShapedShapelessAndMirror();
  testRemaindersTransmuteImbueAndRepairSpecial();
  testCookingLookups();
  std::cout << "recipe tests passed\n";
  return 0;
}
