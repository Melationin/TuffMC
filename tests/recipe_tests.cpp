#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/item/experience_orb.hpp"
#include "tuff/world/entity/projectile/projectile.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/recipe.hpp"
#include "tuff/world/level/world.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {
using namespace tuff;

nbt::Tag makeBannerPatterns(std::size_t count) {
  nbt::Tag list = nbt::Tag::makeList(10);
  for (std::size_t i = 0; i < count; ++i) {
    nbt::Tag entry = nbt_util::compoundTag();
    nbt_util::putTag(entry, "pattern", nbt_util::strTag("minecraft:stripe_top"));
    nbt_util::putTag(entry, "color", nbt_util::strTag("white"));
    list.asList().push_back(std::move(entry));
  }
  return list;
}

ItemStack makeWrittenBook(int generation, std::string title = "Guide") {
  ItemStack book = itemStack("minecraft:written_book", 1);
  return withItemWrittenBook(
      std::move(book),
      WrittenBookContent{std::move(title), "Steve", generation, {"Page 1"}, false});
}

void testAll1515OfficialRecipesLoad() {
  const auto recipeDir = discoverDefaultRecipeDirectory();
  RecipeRegistry reg;
  assert(reg.load(recipeDir));
  const auto &diag = reg.diagnostics();
  assert(diag.filesScanned == 1515);
  assert(diag.parseErrors == 0);
  assert(diag.deferredCounts.empty());
  assert(diag.loadedCount == diag.filesScanned);
  assert(diag.typeCounts.size() == 21);
  assert(diag.errors.empty());
  assert(reg.craftingRecipeCount() == 1093);
  assert(reg.cookingRecipeCount() == 116);
  assert(reg.stonecutterRecipeCount() == 275);
  assert(reg.smithingRecipeCount() == 30);
  assert(reg.hasRepairItemRecipe());
}

void testInvalidRecipeIngredientsAndKeys() {
  RecipeRegistry reg;
  for (std::string_view fields : {
           R"("type":"crafting_shaped","pattern":["A"],"key":{"A":"stone","B":"stick"})",
           R"("type":"crafting_shaped","pattern":["A"],"key":{"A":"air"})",
           R"("type":"crafting_shapeless","ingredients":["tuff:unknown_item"])",
           R"("type":"crafting_shapeless","ingredients":[["stone","minecraft:air"]])",
           R"("type":"crafting_shapeless","ingredients":[[]])",
           R"("type":"crafting_shapeless","ingredients":[])",
       }) {
    std::string error;
    const std::string recipe = "{" + std::string(fields) + R"(,"result":{"id":"stick"}})";
    assert(!reg.loadSingleJson("invalid", recipe, error));
    assert(!error.empty());
  }
  assert(reg.diagnostics().parseErrors == 6 && reg.craftingRecipeCount() == 0);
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

void testRecipeNumericBounds() {
  RecipeRegistry reg;
  std::string err;
  const std::string cooking =
      R"({"type":"minecraft:smelting","ingredient":"minecraft:raw_iron","result":{"id":"minecraft:iron_ingot")";
  for (std::string_view invalid : {"0", "100", "1.5", "1e100", "1e309"}) {
    const std::string json =
        cooking + R"(,"count":)" + std::string(invalid) + "}}";
    assert(!reg.loadSingleJson("test_count", json, err));
  }
  for (std::string_view invalid :
       {R"("cookingtime":-1)", R"("cookingtime":2147483648)",
        R"("cookingtime":1e309)", R"("experience":-0.1)",
        R"("experience":1e100)", R"("experience":1e309)"}) {
    const std::string json = cooking + "}," + std::string(invalid) + "}";
    assert(!reg.loadSingleJson("test_cooking", json, err));
  }
  assert(reg.cookingRecipeCount() == 0);
  assert(reg.loadSingleJson(
      "test_cooking_limits",
      cooking + R"(,"count":99},"cookingtime":2147483647,"experience":0})", err));
  const CookingRecipe &recipe = reg.cookingRecipes().front();
  assert(recipe.result.count == 99 &&
         recipe.cookingTime == std::numeric_limits<int>::max() &&
         recipe.experience == 0.0f);
  assert(reg.loadSingleJson("test_zero_cooking_time",
                            cooking + R"(},"cookingtime":0})", err));
  assert(reg.cookingRecipes().back().cookingTime == 1);

  const std::string transmute =
      R"({"type":"minecraft:crafting_transmute","input":"minecraft:oak_log","material":"minecraft:stick","result":"minecraft:oak_planks","material_count":)";
  for (std::string_view invalid :
       {"0", "9", "1.5", "2147483647", R"({"min":1,"max":2147483647})",
        R"({"min":8,"max":1})", R"({"min":1,"max":"8"})", R"({"min":1})"}) {
    assert(!reg.loadSingleJson("test_material_count",
                               transmute + std::string(invalid) + "}", err));
  }
  assert(reg.craftingRecipeCount() == 0);
  assert(reg.loadSingleJson("test_material_range",
                            transmute + R"({"min":1,"max":8}})", err));
  std::array<ItemStack, 9> grid;
  grid.fill(itemStack("minecraft:stick"));
  grid.front() = itemStack("minecraft:oak_log");
  const auto match = reg.matchCrafting(3, 3, grid);
  assert(match && match->kind == RecipeKind::CraftingTransmute);
}

void testCraftingGridAndShapelessBounds() {
  RecipeRegistry reg;
  std::string err;
  const std::string shapeless =
      R"({"type":"minecraft:crafting_shapeless","result":"minecraft:oak_planks","ingredients":[)";
  assert(!reg.loadSingleJson("test_empty_shapeless", shapeless + "]}", err));
  std::string ingredients = R"("minecraft:stick")";
  for (int i = 1; i < 9; ++i)
    ingredients += R"(,"minecraft:stick")";
  assert(!reg.loadSingleJson("test_oversized_shapeless",
                             shapeless + ingredients + R"(,"minecraft:stick"]})",
                             err));
  assert(reg.loadSingleJson("test_full_shapeless",
                            shapeless + ingredients + "]}", err));
  std::array<ItemStack, 9> grid;
  grid.fill(itemStack("minecraft:stick"));
  assert(reg.matchCrafting(3, 3, grid));
  assert(!reg.matchCrafting(std::numeric_limits<int>::max(), 2, grid));
  assert(!reg.matchCrafting(2, std::numeric_limits<int>::max(), grid));
  assert(!reg.matchCrafting(0, 3, grid));
  assert(!reg.matchCrafting(3, 3, std::span<const ItemStack>(grid).first(8)));

  assert(reg.loadSingleJson("test_single_shapeless",
                            shapeless + R"("minecraft:stick"]})", err));
  grid.fill(ItemStack{});
  grid.front() = itemStack("minecraft:stick");
  assert(reg.matchCrafting(1, 1, grid));
  assert(!reg.matchCrafting(4, 1, grid));
  assert(!reg.matchCrafting(1, 4, grid));
}

void testCrafterCache() {
  World world;
  const auto &vanilla = defaultRecipeRegistry();
  std::array<ItemStack, 9> grid{};
  assert(!vanilla.matchCrafter(grid, world));
  grid[0] = grid[1] = itemStack("oak_planks");
  for (int i = 0; i < 2; ++i) {
    const auto plate = vanilla.matchCrafter(grid, world);
    assert(plate && plate->result.is("oak_pressure_plate"));
    grid.fill({});
    grid[7] = grid[8] = itemStack("oak_planks", 24);
  }
  // Same items in a vertical grid, then a grid with an internal hole.
  grid[7] = {};
  grid[5] = grid[8];
  assert(vanilla.matchCrafter(grid, world)->result.is("stick"));
  grid[5] = {};
  grid[2] = grid[8];
  assert(!vanilla.matchCrafter(grid, world));
  assert(!vanilla.matchCrafter(grid, world));

  // A cached negative result must not survive appending or reloading recipes.
  auto reg = std::make_shared<RecipeRegistry>();
  std::string err;
  assert(reg->loadSingleJson("test:first",
      R"({"type":"minecraft:crafting_shapeless","result":"minecraft:dirt","ingredients":["minecraft:stick"]})", err));
  grid.fill({});
  grid[0] = itemStack("bedrock", 3);
  assert(!reg->matchCrafter(grid, world));
  assert(!reg->matchCrafter(grid, world));
  assert(reg->loadSingleJson("test:bedrock",
      R"({"type":"minecraft:crafting_shapeless","result":"minecraft:diamond","ingredients":["minecraft:bedrock"]})", err));
  assert(reg->matchCrafter(grid, world)->result.is("diamond"));
  assert(!vanilla.matchCrafter(grid, world));

  // Exercise the block entry point across registry changes, not just lookup.
  world.loadChunk(0, 0);
  const Pos p{4, 64, 4};
  world.setBlock(p, Blocks::CRAFTER.defaultState(), 3);
  auto crafter = crafterEntityAt(world, p);
  assert(crafter);
  crafter->setItem(0, grid[0]);
  Random random(42);
  world.setRecipes(reg);
  crafterTick(world, p, world.getBlock(p), random);
  assert(crafter->getItem(0).count == 2);
  world.setRecipes(nullptr);
  crafterTick(world, p, world.getBlock(p), random);
  assert(crafter->getItem(0).count == 2);
  assert(reg->matchCrafter(grid, world));
  assert(reg->load(discoverDefaultRecipeDirectory()));
  assert(!reg->matchCrafter(grid, world));
}

void testCraftingRepairCustomDurability() {
  const RecipeRegistry &reg = defaultRecipeRegistry();
  ItemComponentData first;
  first.set<ComponentId::MaxDamage>(1'000'000'000);
first.set<ComponentId::Damage>(900'000'000);
first.setUnbreakable(true);
  ItemComponentData second;
  second.set<ComponentId::MaxDamage>(2'000'000'000);
second.set<ComponentId::Damage>(1'900'000'000);
  const ItemStack sword = itemStack("minecraft:iron_sword");
  std::array<ItemStack, 2> grid{withItemComponents(sword, first),
                                withItemComponents(sword, second)};
  const auto match = reg.matchCrafting(2, 1, grid);
  assert(match && match->repairSpecial && match->result.components);
  assert(match->result.components->get<ComponentId::MaxDamage>() && *match->result.components->get<ComponentId::MaxDamage>() == 2'000'000'000);
  assert(match->result.damageValue() == 1'700'000'000);
  assert(!match->result.isUnbreakable());
  World world;
  std::array<ItemStack, 9> repair{grid[0], grid[1]};
  assert(reg.matchCrafter(repair, world)->repairSpecial);
  repair[0].count = 2;
  assert(!reg.matchCrafter(repair, world));
  repair[0].count = 1;
  assert(reg.matchCrafter(repair, world)->repairSpecial);

  for (std::string_view component : {"minecraft:max_damage", "minecraft:damage"}) {
    ItemComponentData removed = second;
    removed.markComponentRemoved(component);
    grid[1] = withItemComponents(sword, std::move(removed));
    assert(!reg.matchCrafting(2, 1, grid));
  }

  second.set<ComponentId::Damage>(0);
  grid.fill(withItemComponents(sword, second));
  const auto undamaged = reg.matchCrafting(2, 1, grid);
  assert(undamaged && undamaged->result.maxDamage() == 2'000'000'000);
  assert(undamaged->result.damageValue() == 0);
}

void testFurnaceExperiencePayout() {
  const RecipeRegistry &reg = defaultRecipeRegistry();
  const Vec3 dropPos{0.5, 64.0, 0.5};
  const auto checkPayout = [&](std::string_view ingredient, int count,
                              int expectedXp) {
    const auto *recipe =
        reg.matchCooking(RecipeKind::Smelting, itemStack(ingredient));
    assert(recipe);
    World world;
    world.loadChunk(0, 0);
    AbstractFurnaceBlockEntity furnace(BlockEntityType::Furnace, Pos{0, 64, 0});
    furnace.recipesUsed[recipe->id] = count;
    Random expected = world.random;
    awardFurnaceXpAndClear(world, furnace, dropPos);
    assert(furnace.recipesUsed.empty());
    std::map<int, int> denominations;
    std::int64_t total = 0;
    for (const auto &entity : world.entities) {
      const auto *orb = dynamic_cast<const ExperienceOrb *>(entity.get());
      assert(orb);
      denominations[orb->xpValue] += orb->count;
      total += std::int64_t{orb->xpValue} * orb->count;
    }
    assert(total == expectedXp);
    for (int remaining = expectedXp; remaining > 0;) {
      const int value = ExperienceOrb::getExperienceValue(remaining);
      const int orbs = remaining / value;
      assert(denominations.at(value) == orbs);
      denominations.erase(value);
      remaining %= value;
    }
    assert(denominations.empty());
    if (expectedXp == 1) {
      (void)expected.nextInt(40); // Merge check for the single orb.
      (void)expected.nextFloat(); // Orb yaw.
      for (int i = 0; i < 3; ++i)
        (void)expected.nextDouble(); // Orb movement.
      assert(world.random.nextInt() == expected.nextInt());
    }
  };

  checkPayout("minecraft:coal_ore", 10, 1);
  checkPayout("minecraft:coal_ore", 40, 4);
  // Converting the amount to float first drops two crafts at this magnitude.
  checkPayout("minecraft:raw_iron", 33'554'434, 23'488'102);
  checkPayout("minecraft:ancient_debris", std::numeric_limits<int>::max(),
              std::numeric_limits<int>::max());

  World world;
  world.loadChunk(0, 0);
  auto mergeTarget = std::make_shared<ExperienceOrb>(world, dropPos, 3);
  Random expected = world.random;
  assert(world.addEntityWithId(mergeTarget, 40 + expected.nextInt(40)));
  mergeTarget->age = 20;
  AbstractFurnaceBlockEntity furnace(BlockEntityType::Furnace, Pos{0, 64, 0});
  const auto *coal =
      reg.matchCooking(RecipeKind::Smelting, itemStack("minecraft:coal_ore"));
  assert(coal);
  furnace.recipesUsed[coal->id] = 40;
  awardFurnaceXpAndClear(world, furnace, dropPos);
  assert(mergeTarget->count == 2 && mergeTarget->age == 0);
  assert(world.entities.size() == 2);
  const auto *remainder =
      dynamic_cast<const ExperienceOrb *>(world.entities.back().get());
  assert(remainder && remainder->xpValue == 1 && remainder->count == 1);
}

void testFireworkRocketLifetime() {
  const auto rocket = itemStack(Items::FIREWORK_ROCKET);
  for (const auto &[stack, baseLifetime] :
       std::array{std::pair{rocket, 20},
                  std::pair{withRemovedItemComponent(rocket, "fireworks"), 10},
                  std::pair{withItemFireworks(rocket, FireworksData{0, {}}), 10},
                  std::pair{withItemFireworks(rocket, FireworksData{3, {}}), 40}}) {
    World world;
    Random expected = world.random;
    for (int i = 0; i < 4; ++i)
      (void)expected.nextDouble();
    const int first = expected.nextInt(6);
    const int second = expected.nextInt(7);
    const FireworkRocketEntity entity(world, Vec3{}, stack);
    assert(entity.lifetime == baseLifetime + first + second);
  }
}

void testResultTemplateComponents() {
  RecipeRegistry reg;
  std::string error;
  assert(reg.loadSingleJson("stew", R"({
    "type":"crafting_shapeless","ingredients":["bowl"],
    "result":{"id":"suspicious_stew","components":{
      "suspicious_stew_effects":[{"id":"minecraft:night_vision","duration":100}]
    }}
  })", error));
  const std::array stewGrid{itemStack("bowl")};
  const auto stew = reg.matchCrafting(1, 1, stewGrid);
  assert(stew && stew->result.components);
  const auto &effects = stew->result.components->getExtra("minecraft:suspicious_stew_effects")->asList();
  assert(effects.size() == 1 && nbt_util::getInt(effects.front(), "duration") == 100);

  assert(reg.loadSingleJson("transform", R"({
    "type":"smithing_transform","base":"diamond_sword",
    "result":{"id":"netherite_sword","components":{
      "damage":10, "enchantments":{}, "!custom_name":{},
      "custom_data":{"from_template":true}
    }}
  })", error));
  auto base = withItemCustomName(itemStack("diamond_sword"), "Original");
  base = withItemDamage(base, 25);
  base = withItemEnchantment(base, "sharpness", 3);
  auto baseComponents = *base.components;
  baseComponents.set<ComponentId::RepairCost>(7);
  base = withItemComponents(base, std::move(baseComponents));
  const auto transform = reg.matchSmithing({}, base, {});
  assert(transform && transform->result.damageValue() == 10);
  assert(transform->result.enchantmentLevel("sharpness") == 0);
  assert(!itemHasComponent(transform->result, "custom_name"));
  assert(transform->result.components->get<ComponentId::RepairCost>() && *transform->result.components->get<ComponentId::RepairCost>() == 7);
assert(transform->result.components->hasExtra("minecraft:custom_data"));

  assert(reg.loadSingleJson("imbue", R"({
    "type":"crafting_imbue","source":"lingering_potion","material":"arrow",
    "result":{"id":"tipped_arrow","count":8,"components":{
      "custom_name":"Infused", "potion_contents":"minecraft:poison"
    }}
  })", error));
  std::array<ItemStack, 9> arrows;
  arrows.fill(itemStack("arrow"));
  ItemComponentData potion;
  potion.getOrEmplace<ComponentId::PotionContents>().potionId = "minecraft:strong_healing";
  arrows[4] = withItemComponents(itemStack("lingering_potion"), std::move(potion));
  auto imbue = reg.matchCrafting(3, 3, arrows);
  assert(imbue && imbue->result.components->customNamePlain() == "Infused" &&
imbue->result.components->get<ComponentId::PotionContents>() && imbue->result.components->get<ComponentId::PotionContents>()->potionId == "minecraft:strong_healing");
  arrows[4] = withRemovedItemComponent(arrows[4], "minecraft:potion_contents");
  imbue = reg.matchCrafting(3, 3, arrows);
  assert(imbue && !itemHasComponent(imbue->result, "minecraft:potion_contents"));

  assert(reg.loadSingleJson("oversized_result", R"({
    "type":"crafting_shapeless","ingredients":["stick"],
    "result":{"id":"paper","count":2,"components":{"max_stack_size":1}}
  })", error));
  const std::array stickGrid{itemStack("stick")};
  assert(!reg.matchCrafting(1, 1, stickGrid));
}

void testMapCloningAndTransmuteInputPrecedence() {
  const auto &vanilla = defaultRecipeRegistry();
  const auto map = withItemMapId(itemStack("filled_map"), 42);
  std::array inputs{itemStack("map", 8), map};
  const auto clone = vanilla.matchCrafting(2, 1, inputs);
  assert(clone && clone->result.count == 2 &&
         clone->result.isSameItemSameComponents(map));
  inputs[1] = withItemMapId(map, 43);
  const auto nextClone = vanilla.matchCrafting(2, 1, inputs);
  assert(nextClone && nextClone->result.components->get<ComponentId::MapId>() && *nextClone->result.components->get<ComponentId::MapId>() == 43);
  auto patch = *map.components;
  patch.set<ComponentId::MaxStackSize>(1);
  inputs[1] = withItemComponents(map, std::move(patch));
  assert(!vanilla.matchCrafting(2, 1, inputs));

  for (const bool changeComponents : {false, true}) {
    RecipeRegistry reg;
    std::string error;
    const std::string result = changeComponents
        ? R"({"id":"filled_map","components":{"map_id":43}})"
        : R"("filled_map")";
    assert(reg.loadSingleJson("same_item", R"({
      "type":"crafting_transmute","input":"filled_map",
      "material":["filled_map","map"],"result":)" + result + "}", error));
    inputs = {map, itemStack("map")};
    const auto match = reg.matchCrafting(2, 1, inputs);
    assert(match.has_value() == changeComponents);
    inputs[1] = map;
    assert(!reg.matchCrafting(2, 1, inputs));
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
    comp.getOrEmplace<ComponentId::Container>().push_back(itemStack("minecraft:diamond", 3));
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
    assert(m->result.components && m->result.components->customNamePlain() == "Loot Stash");
assert(m->result.components->get<ComponentId::Container>() &&
m->result.components->get<ComponentId::Container>()->size() == 1 &&
(*m->result.components->get<ComponentId::Container>())[0].id() == "minecraft:diamond" &&
(*m->result.components->get<ComponentId::Container>())[0].count == 3);
  }

  // Imbue: 8 arrows around lingering_potion -> 8 tipped_arrow with same potionId
  {
    ItemStack linger = itemStack("minecraft:lingering_potion", 1);
    ItemComponentData pcomp;
    pcomp.getOrEmplace<ComponentId::PotionContents>().potionId = "minecraft:strong_healing";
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
           m->result.components->get<ComponentId::PotionContents>() && m->result.components->get<ComponentId::PotionContents>()->potionId == "minecraft:strong_healing");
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
    const int actualDamage = m->result.components ? m->result.components->damageOrZero() : 0;
    assert(actualDamage == std::max(0, maxDmg - expectedRemaining));
    assert(m->result.components);
    assert(m->result.components->get<ComponentId::Enchantments>() &&
m->result.components->get<ComponentId::Enchantments>()->count("minecraft:sharpness") == 0);
assert(m->result.components->get<ComponentId::Enchantments>()->at("minecraft:binding_curse") == 1);
assert(m->result.components->get<ComponentId::Enchantments>()->at("minecraft:vanishing_curse") == 1);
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

  // CampfireCooking: vanilla 600 ticks + default 100 ticks when omitted
  const auto *campPotato = reg.matchCooking(RecipeKind::CampfireCooking,
                                            itemStack("minecraft:potato", 1));
  assert(campPotato && campPotato->result.id() == "minecraft:baked_potato" &&
         campPotato->cookingTime == 600 &&
         std::abs(campPotato->experience - 0.35f) < 1e-4f);
  assert(reg.matchCooking(RecipeKind::CampfireCooking,
                          itemStack("minecraft:raw_iron", 1)) == nullptr);

  RecipeRegistry customCamp;
  std::string err;
  assert(customCamp.loadSingleJson(
      "minecraft:test_campfire_default",
      R"({"type":"minecraft:campfire_cooking","ingredient":"minecraft:beef","result":{"id":"minecraft:cooked_beef"}})",
      err));
  const auto *campDefault = customCamp.matchCooking(
      RecipeKind::CampfireCooking, itemStack("minecraft:beef", 1));
  assert(campDefault && campDefault->cookingTime == 100);
}

void testStonecuttingAndSmithing() {
  const RecipeRegistry &reg = defaultRecipeRegistry();

  // Stonecutting
  {
    auto matches = reg.matchStonecutting(itemStack("minecraft:andesite", 1));
    assert(matches.size() >= 4);
    bool foundSlab = false;
    bool foundStairs = false;
    for (const StonecutterRecipe *r : matches) {
      if (r->result.id() == "minecraft:andesite_slab") {
        assert(r->result.count == 2);
        foundSlab = true;
      }
      if (r->result.id() == "minecraft:andesite_stairs") {
        assert(r->result.count == 1);
        foundStairs = true;
      }
    }
    assert(foundSlab && foundStairs);
    assert(reg.matchStonecutting(itemStack("minecraft:stick", 1)).empty());
    assert(reg.matchStonecutting(ItemStack{}).empty());
  }

  // SmithingTransform: diamond_pickaxe -> netherite_pickaxe preserving components
  {
    ItemStack pick = withItemDamage(itemStack("minecraft:diamond_pickaxe", 1), 42);
    pick = withItemEnchantment(pick, "minecraft:efficiency", 5);
    pick = withItemCustomName(pick, "Tunnel Bore");

    auto m = reg.matchSmithing(
        itemStack("minecraft:netherite_upgrade_smithing_template", 1), pick,
        itemStack("minecraft:netherite_ingot", 1));
    assert(m && m->kind == RecipeKind::SmithingTransform);
    assert(m->result.id() == "minecraft:netherite_pickaxe" &&
           m->result.count == 1);
    assert(m->result.damageValue() == 42);
    assert(m->result.enchantmentLevel("minecraft:efficiency") == 5);
    assert(m->result.components && m->result.components->customNamePlain() == "Tunnel Bore");

    // Missing template or wrong addition -> no match
    assert(!reg.matchSmithing(ItemStack{}, pick,
                              itemStack("minecraft:netherite_ingot", 1)));
    assert(!reg.matchSmithing(
        itemStack("minecraft:netherite_upgrade_smithing_template", 1), pick,
        itemStack("minecraft:diamond", 1)));
  }

  // SmithingTrim: bolt trim + emerald on enchanted chestplate; identical trim rejected
  {
    ItemStack chest =
        withItemEnchantment(itemStack("minecraft:diamond_chestplate", 1),
                            "minecraft:protection", 4);
    auto m = reg.matchSmithing(
        itemStack("minecraft:bolt_armor_trim_smithing_template", 1), chest,
        itemStack("minecraft:emerald", 1));
    assert(m && m->kind == RecipeKind::SmithingTrim);
    assert(m->result.id() == "minecraft:diamond_chestplate" &&
           m->result.count == 1);
    assert(m->result.enchantmentLevel("minecraft:protection") == 4);
    assert(m->result.components);
    const auto *trimPtr = m->result.components->getExtra("minecraft:trim");
assert(trimPtr != nullptr && trimPtr->type() == 10);
assert(nbt_util::getString(*trimPtr, "material") ==
"minecraft:emerald");
assert(nbt_util::getString(*trimPtr, "pattern") ==
"minecraft:bolt");

    // Re-applying identical trim returns nullopt
    assert(!reg.matchSmithing(
        itemStack("minecraft:bolt_armor_trim_smithing_template", 1), m->result,
        itemStack("minecraft:emerald", 1)));

    // Applying a different material/pattern succeeds and replaces trim
    auto m2 = reg.matchSmithing(
        itemStack("minecraft:silence_armor_trim_smithing_template", 1),
        m->result, itemStack("minecraft:diamond", 1));
    assert(m2 && m2->kind == RecipeKind::SmithingTrim);
    const auto &trim2 =
        *m2->result.components->getExtra("minecraft:trim");
    assert(nbt_util::getString(trim2, "material") == "minecraft:diamond");
    assert(nbt_util::getString(trim2, "pattern") == "minecraft:silence");
  }
}

void testEffectiveTrimMaterial() {
  const auto &vanilla = defaultRecipeRegistry();
  const auto pattern = itemStack("bolt_armor_trim_smithing_template");
  const auto base = itemStack("diamond_chestplate");
  RecipeRegistry reg;
  std::string error;
  const std::array input{itemStack("stick")};
  for (const std::string_view patch : {
           R"("!provides_trim_material":{})",
           R"("provides_trim_material":"diamond")",
           R"("provides_trim_material":{"asset_name":"test","description":"Test"})"}) {
    reg = RecipeRegistry{};
    assert(reg.loadSingleJson("material", R"({"type":"crafting_shapeless",
      "ingredients":["stick"],"result":{"id":"emerald","components":{)"
      + std::string(patch) + "}}}", error));
    const auto addition = reg.matchCrafting(1, 1, input);
    assert(addition);
    const auto trimmed = vanilla.matchSmithing(pattern, base, addition->result);
    if (patch.starts_with(R"("!)")) {
      assert(!trimmed);
      continue;
    }
    assert(trimmed && trimmed->result.components);
    const auto &trim = *trimmed->result.components->getExtra("minecraft:trim");
    const auto *material = nbt_util::getField(trim, "material");
    assert(material);
    if (material->isString())
      assert(material->asStringView() == "minecraft:diamond");
    else
      assert(nbt_util::getString(*material, "asset_name") == "test");
    assert(!vanilla.matchSmithing(pattern, trimmed->result, addition->result));
  }
}

void testCraftingDyeAndDecoratedPot() {
  const RecipeRegistry &reg = defaultRecipeRegistry();

  // CraftingDye: single dye + cumulative mixing math matching DyedItemColor.applyDyes
  {
    ItemStack boots = withItemDamage(itemStack("minecraft:leather_boots", 1), 7);
    boots = withItemCustomName(boots, "Swift Boots");
    std::array<ItemStack, 4> grid1{
        boots,
        itemStack("minecraft:red_dye", 1),
        {},
        {},
    };
    auto m1 = reg.matchCrafting(2, 2, grid1);
    assert(m1 && m1->kind == RecipeKind::CraftingDye &&
           m1->result.id() == "minecraft:leather_boots");
    assert(m1->result.damageValue() == 7);
    assert(m1->result.components && m1->result.components->customNamePlain() == "Swift Boots");
    // Red dye diffuse color: 11546150 (0xB02E26: r=176, g=46, b=38)
    assert(m1->result.components->get<ComponentId::DyedColor>() && *m1->result.components->get<ComponentId::DyedColor>() == 11546150u);

    // Re-dye with blue_dye (0x3C44AA: r=60, g=68, b=170):
    // avg = (118, 57, 104), avgInt = (176+170)/2 = 173, resInt = 118
    // -> r = (int)(118*173/118) = 173, g = (int)(57*173/118) = 83, b = (int)(104*173/118) = 152
    std::array<ItemStack, 4> grid2{
        m1->result,
        itemStack("minecraft:blue_dye", 1),
        {},
        {},
    };
    auto m2 = reg.matchCrafting(2, 2, grid2);
    assert(m2 && m2->result.components && m2->result.components->has(ComponentId::DyedColor));
    const std::uint32_t expectedMixed = (173u << 16) | (83u << 8) | 152u;
    assert(*m2->result.components->get<ComponentId::DyedColor>() == expectedMixed);

    // Negative: two leather boots cannot dye together
    std::array<ItemStack, 4> bad{
        itemStack("minecraft:leather_boots", 1),
        itemStack("minecraft:leather_boots", 1),
        itemStack("minecraft:red_dye", 1),
        {},
    };
    assert(!reg.matchCrafting(2, 2, bad));
  }

  // DecoratedPot: 3x3 cross (1,0)=back, (0,1)=left, (2,1)=right, (1,2)=front
  {
    std::array<ItemStack, 9> potGrid{{
        {},
        itemStack("minecraft:angler_pottery_sherd", 1),
        {},
        itemStack("minecraft:brick", 1),
        {},
        itemStack("minecraft:blade_pottery_sherd", 1),
        {},
        itemStack("minecraft:prize_pottery_sherd", 1),
        {},
    }};
    auto m = reg.matchCrafting(3, 3, potGrid);
    assert(m && m->kind == RecipeKind::CraftingDecoratedPot);
    assert(m->result.id() == "minecraft:decorated_pot" && m->result.count == 1);
    assert(m->result.components);
    const auto &dec =
        *m->result.components->getExtra("minecraft:pot_decorations");
    assert(dec.type() == 9 && dec.asList().size() == 4);
    assert(dec.asList()[0].asStringView() == "minecraft:angler_pottery_sherd");
    assert(dec.asList()[1].asStringView() == "minecraft:brick");
    assert(dec.asList()[2].asStringView() == "minecraft:blade_pottery_sherd");
    assert(dec.asList()[3].asStringView() == "minecraft:prize_pottery_sherd");

    // Negative: extra item in corner invalidates cross
    potGrid[0] = itemStack("minecraft:brick", 1);
    assert(!reg.matchCrafting(3, 3, potGrid));
  }
}

void testBannerBookAndShieldSpecials() {
  const RecipeRegistry &reg = defaultRecipeRegistry();

  // BannerDuplicate
  {
    ItemStack patterned = itemStack("minecraft:red_banner", 1);
    patterned = withItemCustomName(patterned, "Royal Standard");
    ItemComponentData pComp = *patterned.components;
    pComp.setExtra("minecraft:banner_patterns", makeBannerPatterns(2));
    patterned = withItemComponents(patterned, std::move(pComp));

    ItemStack blank = itemStack("minecraft:red_banner", 1);
    std::array<ItemStack, 4> grid{blank, patterned, {}, {}};
    auto m = reg.matchCrafting(2, 2, grid);
    assert(m && m->kind == RecipeKind::CraftingSpecialBannerDuplicate);
    assert(m->result.id() == "minecraft:red_banner" && m->result.count == 1);
    assert(m->result.components && m->result.components->customNamePlain() == "Royal Standard");
assert((*m->result.components->getExtra("minecraft:banner_patterns"))
               .asList().size() == 2);

    auto rems = RecipeRegistry::remainingItemsForCrafting(grid, *m);
    assert(rems.size() == 4);
    assert(rems[0].empty());
    assert(rems[1].id() == "minecraft:red_banner" && rems[1].count == 1);
    assert(rems[1].components &&
           (*rems[1].components->getExtra("minecraft:banner_patterns"))
               .asList().size() == 2);

    // Negative: > 6 layers, two blank, or mismatched color
    ItemStack over7 = itemStack("minecraft:red_banner", 1);
    ItemComponentData c7;
    c7.setExtra("minecraft:banner_patterns", makeBannerPatterns(7));
    over7 = withItemComponents(over7, std::move(c7));
    std::array<ItemStack, 4> bad7{blank, over7, {}, {}};
    assert(!reg.matchCrafting(2, 2, bad7));
    std::array<ItemStack, 4> badBlank{blank, blank, {}, {}};
    assert(!reg.matchCrafting(2, 2, badBlank));
    std::array<ItemStack, 4> badColor{itemStack("minecraft:blue_banner", 1),
                                      patterned, {}, {}};
    assert(!reg.matchCrafting(2, 2, badColor));
  }

  // BookCloning
  {
    ItemStack orig = makeWrittenBook(0, "Redstone Manual");
    orig = withItemCustomName(orig, "Signed Copy");
    std::array<ItemStack, 4> grid{
        itemStack("minecraft:writable_book", 1),
        orig,
        itemStack("minecraft:writable_book", 1),
        itemStack("minecraft:writable_book", 1),
    };
    auto m = reg.matchCrafting(2, 2, grid);
    assert(m && m->kind == RecipeKind::CraftingSpecialBookCloning);
    assert(m->result.id() == "minecraft:written_book" && m->result.count == 3);
    assert(m->result.components && m->result.components->customNamePlain() == "Signed Copy");
assert(m->result.components->has(ComponentId::WrittenBookContent));
assert(m->result.components->get<ComponentId::WrittenBookContent>()->generation == 1);
assert(m->result.components->get<ComponentId::WrittenBookContent>()->title == "Redstone Manual");

    auto rems = RecipeRegistry::remainingItemsForCrafting(grid, *m);
    assert(rems[0].empty());
    assert(rems[1].id() == "minecraft:written_book" && rems[1].count == 1);
    assert(rems[1].components && rems[1].components->get<ComponentId::WrittenBookContent>() &&
rems[1].components->get<ComponentId::WrittenBookContent>()->generation == 0);
    assert(rems[2].empty() && rems[3].empty());

    // Generation 2 cannot be cloned
    ItemStack gen2 = makeWrittenBook(2, "Copy of Copy");
    std::array<ItemStack, 4> badGen{gen2, itemStack("minecraft:writable_book", 1),
                                    {}, {}};
    assert(!reg.matchCrafting(2, 2, badGen));
  }

  // ShieldDecoration
  {
    ItemStack shield = withItemDamage(itemStack("minecraft:shield", 1), 15);
    shield = withItemEnchantment(shield, "minecraft:unbreaking", 3);
    ItemStack banner = itemStack("minecraft:blue_banner", 1);
    ItemComponentData bComp;
    bComp.setExtra("minecraft:banner_patterns", makeBannerPatterns(1));
    banner = withItemComponents(banner, std::move(bComp));

    std::array<ItemStack, 4> grid{shield, banner, {}, {}};
    auto m = reg.matchCrafting(2, 2, grid);
    assert(m && m->kind == RecipeKind::CraftingSpecialShieldDecoration);
    assert(m->result.id() == "minecraft:shield" && m->result.count == 1);
    assert(m->result.damageValue() == 15);
    assert(m->result.enchantmentLevel("minecraft:unbreaking") == 3);
    assert(m->result.components);
    assert(m->result.components->getExtra("minecraft:base_color")->asStringView() == "blue");
assert(m->result.components->getExtra("minecraft:banner_patterns")->asList().size() == 1);

    // Already decorated shield cannot be decorated again
    std::array<ItemStack, 4> bad{m->result, banner, {}, {}};
    assert(!reg.matchCrafting(2, 2, bad));
  }
}

void testEffectiveDyeComponents() {
  const auto &reg = defaultRecipeRegistry();
  World world;
  ItemComponentData overrideDye;
  overrideDye.setExtra("minecraft:dye", nbt::Tag::makeString("blue"));
  ItemComponentData removedDye;
  removedDye.markComponentRemoved("minecraft:dye");

  for (std::string_view input : {"leather_boots", "gunpowder", "firework_star"}) {
    std::array grid{
        itemStack(input),
        withItemComponents(itemStack("red_dye"), overrideDye),
    };
    const auto dyed = reg.matchCrafting(2, 1, grid);
    assert(dyed && dyed->result.components);
    const auto &data = *dyed->result.components;
    if (input == "leather_boots") {
      assert(data.get<ComponentId::DyedColor>() && *data.get<ComponentId::DyedColor>() == 3949738u);
    } else {
      assert(data.has(ComponentId::FireworkExplosion));
const auto &colors = input == "gunpowder" ? data.get<ComponentId::FireworkExplosion>()->colors
: data.get<ComponentId::FireworkExplosion>()->fadeColors;
      assert(colors.size() == 1 && colors.front() == 2437522);
    }
    std::array<ItemStack, 9> cached{grid[0], grid[1]};
    auto result = reg.matchCrafter(cached, world);
    assert(result && result->result == dyed->result);
    grid[1] = withItemComponents(itemStack("red_dye"), removedDye);
    cached[1] = grid[1];
    assert(!reg.matchCrafter(cached, world));
    cached[1] = withItemComponents(itemStack("red_dye"), overrideDye);
    assert(reg.matchCrafter(cached, world)->result == dyed->result);
    assert(!reg.matchCrafting(2, 1, grid));
  }
}

void testFireworksAndMapExtending() {
  const RecipeRegistry &reg = defaultRecipeRegistry();

  // FireworkStar
  ItemStack star;
  {
    std::array<ItemStack, 9> starGrid{
        itemStack("minecraft:gunpowder", 1),
        itemStack("minecraft:red_dye", 1),
        itemStack("minecraft:blue_dye", 1),
        itemStack("minecraft:gold_nugget", 1),
        itemStack("minecraft:diamond", 1),
        itemStack("minecraft:glowstone_dust", 1),
        {},
        {},
        {},
    };
    auto m = reg.matchCrafting(3, 3, starGrid);
    assert(m && m->kind == RecipeKind::CraftingSpecialFireworkStar);
    assert(m->result.id() == "minecraft:firework_star" && m->result.count == 1);
    assert(m->result.components && m->result.components->has(ComponentId::FireworkExplosion));
const auto &exp = *m->result.components->get<ComponentId::FireworkExplosion>();
    assert(exp.shape == 2); // star
    assert(exp.colors.size() == 2);
    assert(exp.colors[0] == 11743532); // red firework color
    assert(exp.colors[1] == 2437522);  // blue firework color
    assert(exp.hasTrail);
    assert(exp.hasTwinkle);
    star = m->result;

    // Negative: two shape modifiers invalid
    starGrid[6] = itemStack("minecraft:feather", 1);
    assert(!reg.matchCrafting(3, 3, starGrid));
  }

  // FireworkStarFade
  ItemStack fadedStar;
  {
    std::array<ItemStack, 4> fadeGrid{
        star,
        itemStack("minecraft:lime_dye", 1),
        itemStack("minecraft:yellow_dye", 1),
        {},
    };
    auto m = reg.matchCrafting(2, 2, fadeGrid);
    assert(m && m->kind == RecipeKind::CraftingSpecialFireworkStarFade);
    assert(m->result.id() == "minecraft:firework_star" && m->result.count == 1);
    assert(m->result.components && m->result.components->has(ComponentId::FireworkExplosion));
const auto &exp = *m->result.components->get<ComponentId::FireworkExplosion>();
    assert(exp.shape == 2); // star
    assert(exp.fadeColors.size() == 2);
    assert(exp.fadeColors[0] == 4312372);
    assert(exp.fadeColors[1] == 14602026);
    fadedStar = m->result;
  }

  // FireworkRocket
  {
    std::array<ItemStack, 4> rocketGrid{
        itemStack("minecraft:paper", 1),
        itemStack("minecraft:gunpowder", 1),
        itemStack("minecraft:gunpowder", 1),
        fadedStar,
    };
    auto m = reg.matchCrafting(2, 2, rocketGrid);
    assert(m && m->kind == RecipeKind::CraftingSpecialFireworkRocket);
    assert(m->result.id() == "minecraft:firework_rocket" && m->result.count == 3);
    assert(m->result.components && m->result.components->has(ComponentId::Fireworks));
const auto &fw = *m->result.components->get<ComponentId::Fireworks>();
    assert(fw.flightDuration == 2);
    assert(fw.explosions.size() == 1);

    // Negative: 4 gunpowder (> 3) invalid
    std::array<ItemStack, 9> tooMuchFuel{
        itemStack("minecraft:paper", 1),
        itemStack("minecraft:gunpowder", 1),
        itemStack("minecraft:gunpowder", 1),
        itemStack("minecraft:gunpowder", 1),
        itemStack("minecraft:gunpowder", 1),
        {}, {}, {}, {},
    };
    assert(!reg.matchCrafting(3, 3, tooMuchFuel));
  }

  // MapExtending
  {
    World world;
    std::array<ItemStack, 9> mapGrid;
    mapGrid.fill(itemStack("paper"));
    mapGrid[4] = withItemMapId(itemStack("filled_map"), 17);
    assert(!reg.matchCrafting(3, 3, mapGrid));
    assert(!reg.matchCrafting(3, 3, mapGrid, &world));

    assert(!reg.matchCrafter(mapGrid, world));
    MapItemSavedData data;
    data.scale = 4;
    world.setMapData(17, data);
    assert(!reg.matchCrafting(3, 3, mapGrid, &world));
    data.scale = 1;
    for (const auto type : std::array<std::uint8_t, 4>{8, 9, 27, 34}) {
      data.decorations = {{type, 0, 0, 0, std::nullopt}};
      world.setMapData(17, data);
      assert(!reg.matchCrafting(3, 3, mapGrid, &world));
    }

    // A locked map with a non-exploration decoration can still be extended.
    data.locked = true;
    data.decorations = {{26, 0, 0, 0, std::nullopt}};
    world.setMapData(17, data);
    assert(reg.matchCrafter(mapGrid, world));
    World other;
    assert(!reg.matchCrafter(mapGrid, other));
    assert(reg.matchCrafter(mapGrid, world));
    auto m = reg.matchCrafting(3, 3, mapGrid, &world);
    assert(m && m->kind == RecipeKind::CraftingSpecialMapExtending);
    assert(m->result.id() == "minecraft:filled_map" && m->result.count == 1);
    assert(m->result.components);
    assert(m->result.components->get<ComponentId::MapId>() && *m->result.components->get<ComponentId::MapId>() == 17);
assert(m->result.components->getExtra("minecraft:map_post_processing")->asNumber() == 1);

    applyMapPostProcessing(world, m->result);
    assert(!itemHasComponent(m->result, "minecraft:map_post_processing"));
    const int scaledId = *m->result.components->get<ComponentId::MapId>();
    assert(scaledId != 17 && world.getMapData(17)->scale == 1);
    assert(world.getMapData(scaledId) && world.getMapData(scaledId)->scale == 2);
  }
}

void testFurnaceQuickCheckLastRecipePreference() {
  // S3C-P1-10: Furnace quickCheck preserves last-matched overlapping cooking recipe
  // and does not clear cookingTimer on missing-recipe ticks.
  RecipeRegistry customReg;
  std::string err;
  assert(customReg.loadSingleJson(
      "test:smelt_first",
      R"({"type":"minecraft:smelting","ingredient":["minecraft:oak_log","minecraft:spruce_log"],"result":{"id":"minecraft:charcoal"},"experience":0.1,"cookingtime":100})",
      err));
  assert(customReg.loadSingleJson(
      "test:smelt_second",
      R"({"type":"minecraft:smelting","ingredient":["minecraft:birch_log","minecraft:spruce_log"],"result":{"id":"minecraft:coal"},"experience":0.5,"cookingtime":40})",
      err));

  World w;
  w.loadChunk(0, 0);
  const Pos fPos{4, 64, 4};
  w.setBlock(fPos, Blocks::FURNACE.defaultState(), 3);
  auto furnace = furnaceEntityAt(w, fPos);
  assert(furnace != nullptr);
  furnace->recipeRegistryOverride = &customReg;

  // First match birch_log -> locks lastRecipeId to test:smelt_second (40 ticks, coal).
  furnace->setItem(0, itemStack(Items::BIRCH_LOG, 1));
  assert(furnace->lastRecipeId == "test:smelt_second");
  assert(furnace->cookingTotalTime == 40);

  // Switching to spruce_log (shared by both recipes) keeps test:smelt_second preference!
  furnace->setItem(0, itemStack(Items::SPRUCE_LOG, 1));
  assert(furnace->lastRecipeId == "test:smelt_second");
  assert(furnace->cookingTotalTime == 40);
  furnace->setItem(1, itemStack(Items::COAL, 1));
  for (int t = 0; t < 40; ++t)
    w.tick();
  assert(furnace->getItem(2).is(Items::COAL));
  assert(furnace->recipesUsed["test:smelt_second"] == 1);

  // S3C-P1-11: getFurnaceRecipesToAwardAndPopExperience resolves recipe keys
  // without clearing recipesUsed until caller clears it.
  const std::vector<std::string> awarded =
      getFurnaceRecipesToAwardAndPopExperience(w, *furnace, {4.5, 65.0, 4.5});
  assert(awarded.size() == 1 && awarded[0] == "test:smelt_second");
  assert(furnace->recipesUsed["test:smelt_second"] == 1);
  furnace->recipesUsed.clear();
  assert(furnace->recipesUsed.empty());
}

} // namespace

int main() {
  testAll1515OfficialRecipesLoad();
  testInvalidRecipeIngredientsAndKeys();
  testCrafting2x2And3x3ShapedShapelessAndMirror();
  testRecipeNumericBounds();
  testCraftingGridAndShapelessBounds();
  testCrafterCache();
  testCraftingRepairCustomDurability();
  testFurnaceExperiencePayout();
  testFireworkRocketLifetime();
  testResultTemplateComponents();
  testMapCloningAndTransmuteInputPrecedence();
  testRemaindersTransmuteImbueAndRepairSpecial();
  testCookingLookups();
  testStonecuttingAndSmithing();
  testEffectiveTrimMaterial();
  testCraftingDyeAndDecoratedPot();
  testBannerBookAndShieldSpecials();
  testFireworksAndMapExtending();
  testEffectiveDyeComponents();
  testFurnaceQuickCheckLastRecipePreference();
  std::cout << "recipe tests passed\n";
  return 0;
}
