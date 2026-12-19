#include "tuff/world/entity/entity.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/bundle.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_tags.hpp"
#include "tuff/world/item/item_use.hpp"

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <iostream>
#include <limits>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>

using namespace tuff;

namespace {

void testFullRegistryAndMetadata() {
  const auto &items = allItems();
  assert(items.size() == 1506);
  assert(Items::AIR.id() == 0);
  assert(Items::AIR.name() == "minecraft:air");
  assert(Items::STONE.id() == 1);
  assert(itemById(0) == &Items::AIR);
  assert(itemByName("stone") == &Items::STONE);
  assert(itemByName("minecraft:redstone") == &Items::REDSTONE);
  assert(itemRegistry().size() == 1505); // excludes air in ItemType table

  // Max stack sizes aligned with 26.1
  assert(Items::ENDER_PEARL.maxStackSize() == 16);
  assert(Items::SNOWBALL.maxStackSize() == 16);
  assert(Items::EGG.maxStackSize() == 16);
  assert(Items::BUCKET.maxStackSize() == 16);
  assert(Items::DIAMOND_PICKAXE.maxStackSize() == 1);
  assert(Items::DIAMOND_PICKAXE.maxDamage() == 1561);
  assert(Items::ELYTRA.maxDamage() == 432);
  assert(Items::ELYTRA.glider());
  assert(Items::ELYTRA.rarity() == ItemRarity::Epic);
  assert(Items::NETHERITE_SWORD.fireResistant());
  assert(!Items::DIAMOND_SWORD.fireResistant());

  // 26.1 Item.BY_BLOCK coverage
  assert(itemForBlock(Blocks::REDSTONE_WIRE) == &Items::REDSTONE);
  assert(itemForBlock(Blocks::WALL_TORCH) == &Items::TORCH);
  assert(itemForBlock(Blocks::OAK_WALL_SIGN) == &Items::OAK_SIGN);
  assert(itemForBlock(Blocks::WATER_CAULDRON) == &Items::CAULDRON);
  assert(itemForBlock(Blocks::POWDER_SNOW) == &Items::POWDER_SNOW_BUCKET);
  assert(itemForBlock(Blocks::AIR) == &Items::AIR);

  assert(blockItem(Blocks::WALL_TORCH.defaultState()) == "minecraft:torch");
  assert(blockItem(Blocks::POWDER_SNOW.defaultState()).empty());
  assert(Items::TORCH.primaryBlock() == &Blocks::TORCH);
  assert(Items::TORCH.wallBlock() == &Blocks::WALL_TORCH);
  assert(Items::REDSTONE.primaryBlock() == &Blocks::REDSTONE_WIRE);
}

void testItemTagsCompostablesAndFuels() {
  ItemTagRegistry reg;
  assert(reg.entries().size() == 207);

  assert(Items::OAK_LOG.hasTag("minecraft:logs"));
  assert(Items::OAK_LOG.hasTag("minecraft:logs_that_burn"));
  assert(Items::CRIMSON_STEM.hasTag("minecraft:logs"));
  assert(Items::CRIMSON_STEM.hasTag("minecraft:non_flammable_wood"));
  assert(itemHasTag("diamond_axe", "minecraft:axes") == true);
  assert(!itemHasTag("diamond_axe", "minecraft:nonexistent_tag").has_value());

  // Fuel durations (FuelValues.vanillaBurnTimes, baseUnit = 200)
  assert(Items::LAVA_BUCKET.fuelBurnTime() == 20000);
  assert(Items::COAL_BLOCK.fuelBurnTime() == 16000);
  assert(Items::DRIED_KELP_BLOCK.fuelBurnTime() == 4001);
  assert(Items::BLAZE_ROD.fuelBurnTime() == 2400);
  assert(Items::COAL.fuelBurnTime() == 1600);
  assert(Items::OAK_BOAT.fuelBurnTime() == 1200);
  assert(Items::OAK_PLANKS.fuelBurnTime() == 300);
  assert(Items::OAK_SLAB.fuelBurnTime() == 150);
  assert(Items::STICK.fuelBurnTime() == 100);
  assert(Items::CRIMSON_PLANKS.fuelBurnTime() == 0); // NON_FLAMMABLE_WOOD removed
  assert(Items::CRIMSON_SIGN.fuelBurnTime() == 0);
  assert(isFuelItem(itemStack("coal", 1)));

  // Compostables (115 items matching ComposterBlock)
  int compostCount = 0;
  for (const Item *it : allItems()) {
    if (it->compostChance() > 0.0f)
      ++compostCount;
  }
  assert(compostCount == 115);
  assert(isCompostableItem("minecraft:cake"));
  assert(composterChance("minecraft:cake") == 1.0f);
  assert(composterChance("minecraft:wheat_seeds") > 0.29f &&
         composterChance("minecraft:wheat_seeds") < 0.31f);
}

void testItemStackComponentsAndDrops() {
  ItemStack pick = itemStack("diamond_pickaxe", 1);
  assert(pick.isDamageableItem());
  assert(!pick.hurtAndBreak(100, false));
  assert(pick.damageValue() == 100);
  assert(pick.isDamaged());

  // Unbreakable preserves durability; hurtAndBreak in creative does not mutate.
  ItemStack creativePick = pick;
  assert(!creativePick.hurtAndBreak(2000, true));
  assert(creativePick.damageValue() == 100);
  ItemStack unbr = withItemUnbreakable(pick, true);
  assert(unbr.isUnbreakable());
  assert(!unbr.hurtAndBreak(2000, false));
  assert(unbr.count == 1);

  // Breaking at max damage removes stack.
  ItemStack flint = itemStack("flint_and_steel", 1);
  assert(flint.hurtAndBreak(64, false));
  assert(flint.empty());

  // Merging checks components.
  ItemStack plainA = itemStack("stone", 1);
  ItemStack plainB = itemStack("stone", 1);
  ItemStack named = withItemCustomName(plainA, "Special Stone");
  assert(plainA.isSameItemSameComponents(plainB));
  assert(plainA.isSameItem(named));
  assert(!plainA.isSameItemSameComponents(named));

  // Tool speed & drops (Iron Ore needs stone tool, Obsidian needs diamond tool).
  ItemStack woodPick = itemStack("wooden_pickaxe", 1);
  ItemStack stonePick = itemStack("stone_pickaxe", 1);
  ItemStack diamPick = itemStack("diamond_pickaxe", 1);
  assert(diamPick.destroySpeed(Blocks::STONE.defaultState()) == 8.0f);
  assert(woodPick.isCorrectToolForDrops(Blocks::STONE.defaultState()));
  assert(!woodPick.isCorrectToolForDrops(Blocks::IRON_ORE.defaultState()));
  assert(stonePick.isCorrectToolForDrops(Blocks::IRON_ORE.defaultState()));
  assert(!stonePick.isCorrectToolForDrops(Blocks::OBSIDIAN.defaultState()));
  assert(diamPick.isCorrectToolForDrops(Blocks::OBSIDIAN.defaultState()));

  assert(blockDropsForTool(Blocks::OBSIDIAN.defaultState(), stonePick).empty());
  auto obDrop = blockDropsForTool(Blocks::OBSIDIAN.defaultState(), diamPick);
  assert(obDrop.size() == 1 && obDrop[0].is(Items::OBSIDIAN));

  ItemStack silkGlass = withItemEnchantment(diamPick, "minecraft:silk_touch", 1);
  auto glassDrop = blockDropsForTool(Blocks::GLASS.defaultState(), silkGlass);
  assert(glassDrop.size() == 1 && glassDrop[0].is(Items::GLASS));
  assert(blockDropsForTool(Blocks::GLASS.defaultState(), diamPick).empty());

  // NBT round-trip with components
  ItemStack enchanted = withItemEnchantment(
      withItemCustomName(withItemDamage(itemStack("diamond_pickaxe", 1), 42),
                         "Miner"),
      "minecraft:efficiency", 5);
  nbt::Tag nbtTag = encodeItemStackNbt(enchanted, true);
  auto decoded = decodeItemStackNbt(nbtTag);
  assert(decoded.has_value());
  assert(*decoded == enchanted);
  assert(decoded->damageValue() == 42);
  assert(decoded->enchantmentLevel("minecraft:efficiency") == 5);
}

void testItemUseOnAndInAir() {
  World world;
  world.loadChunk(0, 0);
  world.loadChunk(-1, 0);

  // Axe strip + copper scrape + honeycomb wax
  world.setBlock({2, 64, 2},
                 Blocks::OAK_LOG.defaultState().with("axis", "x"), 3);
  ItemStack axe = itemStack("iron_axe", 1);
  ItemUseOnParams p;
  p.clickedPos = {2, 64, 2};
  p.clickedFace = Direction::Up;
  p.creative = false;
  auto res = useItemOnBlock(world, axe, p);
  assert(res.outcome == InteractionOutcome::Success);
  assert(world.getBlock({2, 64, 2}).is(Blocks::STRIPPED_OAK_LOG));
  assert(world.getBlock({2, 64, 2}).getView("axis") == "x");
  assert(axe.damageValue() == 1);

  world.setBlock({3, 64, 2}, Blocks::COPPER_BLOCK.defaultState(), 3);
  ItemStack comb = itemStack("honeycomb", 2);
  p.clickedPos = {3, 64, 2};
  res = useItemOnBlock(world, comb, p);
  assert(res.outcome == InteractionOutcome::Success);
  assert(world.getBlock({3, 64, 2}).is(Blocks::WAXED_COPPER_BLOCK));
  assert(comb.count == 1);

  res = useItemOnBlock(world, axe, p);
  assert(res.outcome == InteractionOutcome::Success);
  assert(world.getBlock({3, 64, 2}).is(Blocks::COPPER_BLOCK));
  assert(axe.damageValue() == 2);

  // Shovel flatten + Hoe till
  world.setBlock({4, 64, 2}, Blocks::GRASS_BLOCK.defaultState(), 3);
  ItemStack shovel = itemStack("iron_shovel", 1);
  p.clickedPos = {4, 64, 2};
  res = useItemOnBlock(world, shovel, p);
  assert(res.outcome == InteractionOutcome::Success);
  assert(world.getBlock({4, 64, 2}).is(Blocks::DIRT_PATH));
  assert(shovel.damageValue() == 1);

  ItemStack hoe = itemStack("iron_hoe", 1);
  res = useItemOnBlock(world, hoe, p);
  assert(res.outcome == InteractionOutcome::Success);
  assert(world.getBlock({4, 64, 2}).is(Blocks::FARMLAND));
  assert(hoe.damageValue() == 1);

  // EndCrystal + ArmorStand + ChestMinecart
  world.setBlock({6, 64, 2}, Blocks::OBSIDIAN.defaultState(), 3);
  ItemStack crystal = itemStack("end_crystal", 1);
  p.clickedPos = {6, 64, 2};
  res = useItemOnBlock(world, crystal, p);
  assert(res.outcome == InteractionOutcome::Success);
  assert(crystal.empty());

  world.setBlock({8, 64, 2}, Blocks::RAIL.defaultState(), 3);
  ItemStack chestCart = itemStack("chest_minecart", 1);
  p.clickedPos = {8, 64, 2};
  res = useItemOnBlock(world, chestCart, p);
  assert(res.outcome == InteractionOutcome::Success);
  assert(chestCart.empty());

  // Boat placement in water & EnderPearl throw with cooldown & FoodData
  world.setBlock({5, 63, 5}, Blocks::WATER.defaultState(), 3);
  auto player = std::make_shared<ServerPlayer>(world, Vec3{5.5, 64.0, 5.5},
                                               "Tester");
  player->creative = false;
  player->foodData.foodLevel = 10;
  player->foodData.saturationLevel = 0.0f;
  world.addEntity(player);

  ItemStack apple = itemStack("golden_apple", 2);
  ItemUseParams up;
  up.eyePos = {5.5, 65.62, 5.5};
  up.yaw = 0.0f;
  up.pitch = 60.0f;
  up.creative = false;
  up.player = player.get();
  auto eatRes = useItemInAir(world, apple, up);
  assert(eatRes.outcome == InteractionOutcome::Consume);
  assert(apple.count == 1);
  assert(player->foodData.foodLevel == 14);
  assert(player->foodData.saturationLevel > 9.0f);

  ItemStack pearl = itemStack("ender_pearl", 2);
  auto pearlRes = useItemInAir(world, pearl, up);
  assert(pearlRes.outcome == InteractionOutcome::Success);
  assert(pearl.count == 1);
  assert(player->cooldowns.isOnCooldown("minecraft:ender_pearl"));
  // Second immediate throw blocked by cooldown
  auto pearlBlocked = useItemInAir(world, pearl, up);
  assert(pearlBlocked.outcome == InteractionOutcome::Fail);
  assert(pearl.count == 1);

  ItemStack boat = itemStack("oak_boat", 1);
  up.pitch = 90.0f;
  auto boatRes = useItemInAir(world, boat, up);
  assert(boatRes.outcome == InteractionOutcome::Success);
  assert(boat.empty());

  // BottleItem filling water potion component (on loaded water cell {5, 63, 5})
  ItemStack bottle = itemStack("glass_bottle", 1);
  auto bottleRes = useItemInAir(world, bottle, up);
  assert(bottleRes.outcome == InteractionOutcome::Success);
  assert(bottle.is(Items::POTION));
  assert(bottle.components &&
         bottle.components->get<ComponentId::PotionContents>() &&
         bottle.components->get<ComponentId::PotionContents>()->potionId == "minecraft:water");

  // Cooldown expiry tick (ender_pearl had 20 ticks = 1.0s cooldown)
  for (int t = 0; t < 20; ++t)
    player->cooldowns.tick();
  assert(!player->cooldowns.isOnCooldown("minecraft:ender_pearl"));

  // SolidBucketItem placing powder_snow and returning empty bucket
  world.setBlock({10, 64, 2}, Blocks::STONE.defaultState(), 3);
  ItemStack snowBucket = itemStack("powder_snow_bucket", 1);
  p.clickedPos = {10, 64, 2};
  p.clickedFace = Direction::Up;
  res = useItemOnBlock(world, snowBucket, p);
  assert(res.outcome == InteractionOutcome::Success);
  assert(world.getBlock({10, 65, 2}).is(Blocks::POWDER_SNOW));
  assert(snowBucket.is(Items::BUCKET));

  // FlintAndSteel lighting TNT + hurting durability
  world.setBlock({12, 64, 2}, Blocks::TNT.defaultState(), 3);
  ItemStack flint = itemStack("flint_and_steel", 1);
  p.clickedPos = {12, 64, 2};
  res = useItemOnBlock(world, flint, p);
  assert(res.outcome == InteractionOutcome::Success);
  assert(flint.damageValue() == 1);
  assert(world.getBlock({12, 64, 2}).isAir());
}

void testItemBehavioursDispatchTable() {
  static_assert(!std::is_polymorphic_v<Item>, "Item must stay zero-vtable");

  // 1. Expected bound useOn handlers
  assert(Items::IRON_AXE.behaviours().useOn != nullptr);
  assert(Items::IRON_SHOVEL.behaviours().useOn != nullptr);
  assert(Items::IRON_HOE.behaviours().useOn != nullptr);
  assert(Items::HONEYCOMB.behaviours().useOn != nullptr);
  assert(Items::FLINT_AND_STEEL.behaviours().useOn != nullptr);
  assert(Items::FIRE_CHARGE.behaviours().useOn != nullptr);
  assert(Items::BONE_MEAL.behaviours().useOn != nullptr);
  assert(Items::MINECART.behaviours().useOn != nullptr);
  assert(Items::CHEST_MINECART.behaviours().useOn != nullptr);
  assert(Items::HOPPER_MINECART.behaviours().useOn != nullptr);
  assert(Items::TNT_MINECART.behaviours().useOn != nullptr);
  assert(Items::FURNACE_MINECART.behaviours().useOn != nullptr);
  assert(Items::COMMAND_BLOCK_MINECART.behaviours().useOn != nullptr);
  assert(Items::ARMOR_STAND.behaviours().useOn != nullptr);
  assert(Items::ITEM_FRAME.behaviours().useOn != nullptr);
  assert(Items::GLOW_ITEM_FRAME.behaviours().useOn != nullptr);
  assert(Items::END_CRYSTAL.behaviours().useOn != nullptr);
  assert(Items::POWDER_SNOW_BUCKET.behaviours().useOn != nullptr);

  // 2. Expected bound use handlers
  assert(Items::OAK_BOAT.behaviours().use != nullptr);
  assert(Items::OAK_CHEST_BOAT.behaviours().use != nullptr);
  assert(Items::BAMBOO_RAFT.behaviours().use != nullptr);
  assert(Items::BAMBOO_CHEST_RAFT.behaviours().use != nullptr);
  assert(Items::LILY_PAD.behaviours().use != nullptr);
  assert(Items::FROGSPAWN.behaviours().use != nullptr);
  assert(Items::SNOWBALL.behaviours().use != nullptr);
  assert(Items::EGG.behaviours().use != nullptr);
  assert(Items::BLUE_EGG.behaviours().use != nullptr);
  assert(Items::BROWN_EGG.behaviours().use != nullptr);
  assert(Items::ENDER_PEARL.behaviours().use != nullptr);
  assert(Items::EXPERIENCE_BOTTLE.behaviours().use != nullptr);
  assert(Items::WIND_CHARGE.behaviours().use != nullptr);
  assert(Items::GLASS_BOTTLE.behaviours().use != nullptr);
  assert(Items::BUCKET.behaviours().use != nullptr);
  assert(Items::WATER_BUCKET.behaviours().use != nullptr);
  assert(Items::LAVA_BUCKET.behaviours().use != nullptr);
  assert(Items::APPLE.behaviours().use != nullptr);
  assert(Items::GOLDEN_APPLE.behaviours().use != nullptr);
  assert(Items::HONEY_BOTTLE.behaviours().use != nullptr);
  assert(Items::CARROT.behaviours().use != nullptr);

  // 3. Specialized handlers must be distinct pointers
  assert(Items::BUCKET.behaviours().use != Items::WATER_BUCKET.behaviours().use);
  assert(Items::WATER_BUCKET.behaviours().use !=
         Items::LAVA_BUCKET.behaviours().use);
  assert(Items::BUCKET.behaviours().use != Items::LAVA_BUCKET.behaviours().use);
  assert(Items::ITEM_FRAME.behaviours().useOn !=
         Items::GLOW_ITEM_FRAME.behaviours().useOn);
  assert(Items::FLINT_AND_STEEL.behaviours().useOn !=
         Items::FIRE_CHARGE.behaviours().useOn);
  assert(Items::GLASS_BOTTLE.behaviours().use !=
         Items::EXPERIENCE_BOTTLE.behaviours().use);
  assert(Items::SNOWBALL.behaviours().use !=
         Items::ENDER_PEARL.behaviours().use);
  assert(Items::ENDER_PEARL.behaviours().use !=
         Items::EXPERIENCE_BOTTLE.behaviours().use);
  assert(Items::WIND_CHARGE.behaviours().use !=
         Items::SNOWBALL.behaviours().use);

  // Unmodeled items remain unbound (nullptr)
  assert(Items::STONE.behaviours().useOn == nullptr &&
         Items::STONE.behaviours().use == nullptr);
  assert(Items::BOW.behaviours().useOn == nullptr &&
         Items::BOW.behaviours().use != nullptr &&
         Items::BOW.behaviours().releaseUsing != nullptr);
  assert(Items::SHIELD.behaviours().useOn == nullptr &&
         Items::SHIELD.behaviours().use != nullptr);
  assert(Items::FISHING_ROD.behaviours().use != nullptr &&
         Items::SPYGLASS.behaviours().use != nullptr &&
         Items::GOAT_HORN.behaviours().use != nullptr &&
         Items::BRUSH.behaviours().useOn != nullptr &&
         Items::BRUSH.behaviours().onUseTick != nullptr &&
         Items::BUNDLE.behaviours().use != nullptr &&
         Items::WRITABLE_BOOK.behaviours().use != nullptr &&
         Items::WRITTEN_BOOK.behaviours().use != nullptr &&
         Items::MAP.behaviours().use != nullptr &&
         Items::COMPASS.behaviours().useOn != nullptr &&
         Items::FIREWORK_ROCKET.behaviours().use != nullptr &&
         Items::FIREWORK_ROCKET.behaviours().useOn != nullptr);

  // 4. End-to-end Item::useOn / Item::use dispatch parity
  World world;
  world.loadChunk(0, 0);
  world.loadChunk(1, 0);

  // Minecart variants via Item::useOn + spawnEntityType
  const Pos railPos{2, 64, 2};
  world.setBlock(railPos, Blocks::RAIL.defaultState(), 3);
  ItemUseOnParams onParams;
  onParams.clickedPos = railPos;
  onParams.clickedFace = Direction::Up;
  onParams.creative = false;

  const std::pair<const Item *, std::string_view> cartVariants[] = {
      {&Items::MINECART, "minecraft:minecart"},
      {&Items::CHEST_MINECART, "minecraft:chest_minecart"},
      {&Items::HOPPER_MINECART, "minecraft:hopper_minecart"},
      {&Items::TNT_MINECART, "minecraft:tnt_minecart"},
      {&Items::FURNACE_MINECART, "minecraft:furnace_minecart"},
  };
  for (const auto &[cartItem, expectedType] : cartVariants) {
    ItemStack stack = itemStack(*cartItem, 1);
    const std::size_t beforeCount = world.entities.size();
    const auto res = cartItem->useOn(world, stack, onParams);
    assert(res.outcome == InteractionOutcome::Success);
    assert(stack.empty());
    assert(world.entities.size() == beforeCount + 1);
    assert(world.entities.back()->typeName() == expectedType);
  }
  {
    ItemStack cmdCart = itemStack(Items::COMMAND_BLOCK_MINECART, 1);
    const std::size_t beforeCount = world.entities.size();
    const auto res = Items::COMMAND_BLOCK_MINECART.useOn(world, cmdCart, onParams);
    assert(res.outcome == InteractionOutcome::Success);
    assert(cmdCart.empty());
    assert(world.entities.size() == beforeCount + 1);
    assert(world.entities.back()->typeName() == "minecraft:command_block_minecart");
  }

  // ItemFrame vs GlowItemFrame via Item::useOn
  world.setBlock({4, 64, 4}, Blocks::STONE.defaultState(), 3);
  {
    ItemStack frameStack = itemStack(Items::ITEM_FRAME, 1);
    onParams.clickedPos = {4, 64, 4};
    onParams.clickedFace = Direction::North;
    const auto res = Items::ITEM_FRAME.useOn(world, frameStack, onParams);
    assert(res.outcome == InteractionOutcome::Success);
    assert(frameStack.empty());
    auto *frame = dynamic_cast<ItemFrame *>(world.entities.back().get());
    assert(frame != nullptr && !frame->isGlow());
  }
  {
    ItemStack glowStack = itemStack(Items::GLOW_ITEM_FRAME, 1);
    onParams.clickedPos = {4, 64, 4};
    onParams.clickedFace = Direction::South;
    const auto res =
        Items::GLOW_ITEM_FRAME.useOn(world, glowStack, onParams);
    assert(res.outcome == InteractionOutcome::Success);
    assert(glowStack.empty());
    auto *frame = dynamic_cast<ItemFrame *>(world.entities.back().get());
    assert(frame != nullptr && frame->isGlow());
  }

  // FireCharge shrinks stack (unlike FlintAndSteel durability)
  world.setBlock({6, 64, 4},
                 Blocks::CAMPFIRE.defaultState().with("lit", "false"), 3);
  {
    ItemStack charge = itemStack(Items::FIRE_CHARGE, 2);
    onParams.clickedPos = {6, 64, 4};
    onParams.clickedFace = Direction::Up;
    const auto res = Items::FIRE_CHARGE.useOn(world, charge, onParams);
    assert(res.outcome == InteractionOutcome::Success);
    assert(charge.count == 1);
    assert(world.getBlock({6, 64, 4}).getView("lit") == "true");
  }

  // Boat vs ChestBoat vs BambooRaft vs BambooChestRaft via Item::use
  world.setBlock({10, 63, 10}, Blocks::WATER.defaultState(), 3);
  ItemUseParams airParams;
  airParams.eyePos = {10.5, 65.62, 10.5};
  airParams.yaw = 0.0f;
  airParams.pitch = 90.0f;
  airParams.creative = false;

  const std::tuple<const Item *, std::string_view, bool> boatCases[] = {
      {&Items::OAK_BOAT, "minecraft:oak_boat", false},
      {&Items::OAK_CHEST_BOAT, "minecraft:oak_chest_boat", true},
      {&Items::BAMBOO_RAFT, "minecraft:bamboo_raft", false},
      {&Items::BAMBOO_CHEST_RAFT, "minecraft:bamboo_chest_raft", true},
  };
  for (const auto &[boatItem, expectedType, expectChest] : boatCases) {
    ItemStack stack = itemStack(*boatItem, 1);
    const auto res = boatItem->use(world, stack, airParams);
    assert(res.outcome == InteractionOutcome::Success);
    assert(stack.empty());
    Entity *ent = world.entities.back().get();
    assert(ent->typeName() == expectedType);
    const bool isChest = dynamic_cast<ChestBoat *>(ent) != nullptr;
    const bool isPlain = dynamic_cast<Boat *>(ent) != nullptr;
    assert(isChest == expectChest && isPlain != expectChest);
    ItemStack overlapping = itemStack(*boatItem);
    assert(boatItem->use(world, overlapping, airParams).outcome ==
           InteractionOutcome::Fail);
    assert(overlapping.count == 1 && world.entities.back().get() == ent);
    ent->discard();
  }

  // Bucket empty/fill (WaterBucket -> Bucket -> WaterBucket -> LavaBucket)
  world.setBlock({12, 64, 10}, Blocks::STONE.defaultState(), 3);
  airParams.eyePos = {12.5, 66.62, 10.5};
  airParams.pitch = 90.0f;
  {
    ItemStack waterBucket = itemStack(Items::WATER_BUCKET, 1);
    const auto res = Items::WATER_BUCKET.use(world, waterBucket, airParams);
    assert(res.outcome == InteractionOutcome::Success);
    assert(waterBucket.is(Items::BUCKET));
    assert(world.getBlock({12, 65, 10}).is(Blocks::WATER));

    const auto scoopRes = Items::BUCKET.use(world, waterBucket, airParams);
    assert(scoopRes.outcome == InteractionOutcome::Success);
    assert(waterBucket.is(Items::WATER_BUCKET));
    assert(world.getBlock({12, 65, 10}).isAir());
  }
  {
    ItemStack lavaBucket = itemStack(Items::LAVA_BUCKET, 1);
    const auto res = Items::LAVA_BUCKET.use(world, lavaBucket, airParams);
    assert(res.outcome == InteractionOutcome::Success);
    assert(lavaBucket.is(Items::BUCKET));
    assert(world.getBlock({12, 65, 10}).is(Blocks::LAVA));

    const auto scoopRes = Items::BUCKET.use(world, lavaBucket, airParams);
    assert(scoopRes.outcome == InteractionOutcome::Success);
    assert(lavaBucket.is(Items::LAVA_BUCKET));
    assert(world.getBlock({12, 65, 10}).isAir());
  }

  // LilyPad on water source via Item::use
  world.setBlock({14, 63, 10}, Blocks::WATER.defaultState(), 3);
  airParams.eyePos = {14.5, 65.62, 10.5};
  {
    ItemStack lily = itemStack(Items::LILY_PAD, 1);
    const auto res = Items::LILY_PAD.use(world, lily, airParams);
    assert(res.outcome == InteractionOutcome::Success);
    assert(lily.empty());
    assert(world.getBlock({14, 64, 10}).is(Blocks::LILY_PAD));
  }

  // Throwables (ExperienceBottle + WindCharge) & Food via Item::use
  auto player =
      std::make_shared<ServerPlayer>(world, Vec3{8.5, 64.0, 8.5}, "Tester");
  player->creative = false;
  player->foodData.foodLevel = 10;
  player->foodData.saturationLevel = 0.0f;
  world.addEntity(player);
  airParams.player = player.get();
  airParams.pitch = 0.0f;
  {
    ItemStack xp = itemStack(Items::EXPERIENCE_BOTTLE, 2);
    const auto res = Items::EXPERIENCE_BOTTLE.use(world, xp, airParams);
    assert(res.outcome == InteractionOutcome::Success);
    assert(xp.count == 1);
    assert(dynamic_cast<ThrownExperienceBottle *>(
               world.entities.back().get()) != nullptr);

    ItemStack wind = itemStack(Items::WIND_CHARGE, 2);
    const auto windRes = Items::WIND_CHARGE.use(world, wind, airParams);
    assert(windRes.outcome == InteractionOutcome::Success);
    assert(wind.count == 1);
    assert(dynamic_cast<WindCharge *>(world.entities.back().get()) !=
           nullptr);
    assert(player->cooldowns.isOnCooldown("minecraft:wind_charge"));

    ItemStack food = itemStack(Items::GOLDEN_APPLE, 2);
    const auto foodRes = Items::GOLDEN_APPLE.use(world, food, airParams);
    assert(foodRes.outcome == InteractionOutcome::Consume);
    assert(food.count == 1);
    assert(player->foodData.foodLevel == 14);
  }
}

void testItemStackPointerAndAirNormalization() {
  static_assert(sizeof(ItemStack) <= 32);

  const ItemStack stack = itemStack("minecraft:diamond_pickaxe", 1);
  assert(!stack.empty());
  assert(stack.item() == &Items::DIAMOND_PICKAXE);
  assert(stack.is(Items::DIAMOND_PICKAXE));
  assert(!stack.is(Items::IRON_PICKAXE));
  assert(stack.is("minecraft:diamond_pickaxe"));
  assert(stack.id() == "minecraft:diamond_pickaxe");

  const ItemStack byRef = itemStack(Items::DIAMOND_PICKAXE, 2);
  assert(byRef.item() == &Items::DIAMOND_PICKAXE);
  assert(byRef.isSameItem(stack));

  const ItemStack airByItem = itemStack(Items::AIR, 5);
  assert(airByItem.empty());
  assert(airByItem.item() == nullptr);
  assert(airByItem.count == 0);
  assert(airByItem.id() == "");

  const ItemStack airByName = itemStack("minecraft:air", 5);
  assert(airByName.empty());
  assert(airByName.item() == nullptr);
  assert(airByName.count == 0);
  assert(airByName.id() == "");

  const ItemStack zeroCount = itemStack(Items::DIAMOND_PICKAXE, 0);
  assert(zeroCount.empty());
  assert(zeroCount.item() == nullptr);
  assert(zeroCount.id() == "");
}

nbt::Tag stackTagWithComponents(std::string_view id, nbt::Tag components) {
  nbt::Tag stack = nbt::Tag::makeCompound();
  stack.put("id", nbt::Tag::makeString(id));
  stack.put("components", std::move(components));
  return stack;
}

void testEffectiveMiningTool() {
  const auto stone = Blocks::STONE.defaultState();
  const auto ore = Blocks::IRON_ORE.defaultState();
  const auto dirt = Blocks::DIRT.defaultState();
  const auto pick = itemStack(Items::DIAMOND_PICKAXE);
  assert(pick.destroySpeed(stone) == 8.0f && pick.isCorrectToolForDrops(stone));
  assert(effectiveToolDamagePerBlock(pick) == 1);

  for (const Item *item : {&Items::DIAMOND_PICKAXE, &Items::MACE, &Items::TRIDENT}) {
    const auto stack = itemStack(*item);
    assert(itemHasComponent(stack, "tool"));
    if (item != &Items::DIAMOND_PICKAXE) {
      assert(!canDestroyBlocksInCreative(stack));
      assert(effectiveToolDamagePerBlock(stack) == 2);
    }
    const auto removed = withRemovedItemComponent(stack, "tool");
    assert(!itemHasComponent(removed, "tool"));
    assert(removed.destroySpeed(stone) == 1.0f);
    assert(!removed.isCorrectToolForDrops(stone));
    assert(effectiveToolDamagePerBlock(removed) == 0);
    assert(canDestroyBlocksInCreative(removed));
  }

  auto denyDrops = nbt::Tag::makeCompound();
  denyDrops.put("blocks", nbt::Tag::makeList(
      8, {nbt_util::strTag("stone"), nbt_util::strTag("minecraft:dirt")}));
  denyDrops.put("correct_for_drops", nbt_util::byteTag(0));
  auto mine = nbt::Tag::makeCompound();
  mine.put("blocks", nbt_util::strTag("#minecraft:mineable/pickaxe"));
  mine.put("speed", nbt_util::floatTag(12.5f));
  mine.put("correct_for_drops", nbt_util::byteTag(1));
  auto tool = nbt::Tag::makeCompound();
  tool.put("rules", nbt::Tag::makeList(10, {std::move(denyDrops), std::move(mine)}));
  tool.put("default_mining_speed", nbt_util::floatTag(2.5f));
  tool.put("damage_per_block", nbt::Tag::makeInt(3));
  tool.put("can_destroy_blocks_in_creative", nbt_util::byteTag(0));

  ItemComponentData data;
  data.setExtra(ComponentId::Tool, std::move(tool));
  const auto custom = withItemComponents(pick, std::move(data));
  assert(custom.destroySpeed(stone) == 12.5f);
  assert(!custom.isCorrectToolForDrops(stone));
  assert(custom.isCorrectToolForDrops(ore));
  assert(custom.destroySpeed(dirt) == 2.5f);
  assert(effectiveToolDamagePerBlock(custom) == 3);
  assert(!canDestroyBlocksInCreative(custom));
}

void testEffectiveMeleeWear() {
  World world(-64, 320);
  world.loadChunk(0, 0);
  auto player = std::make_shared<ServerPlayer>(
      world, Vec3{4.5, 64.0, 4.5}, "WeaponTester");
  player->creative = false;
  world.addEntity(player);
  auto target = std::make_shared<LivingEntity>("minecraft:zombie");
  target->setPos(5.5, 64.0, 4.5);
  world.addEntity(target);

  const auto attackWith = [&](const ItemStack &stack, bool landed, int wear) {
    player->setItemSlot(EquipmentSlot::MainHand, stack);
    player->attackStrengthTicker = 100;
    target->invulnerableTime = 0;
    target->setHealth(target->maxHealth());
    target->setInvulnerable(!landed);
    const bool hit = player->attack(world, *target);
    assert(hit == landed);
    assert(player->getItemBySlot(EquipmentSlot::MainHand).damageValue() == wear);
  };
  for (const Item *item : {&Items::MACE, &Items::TRIDENT}) {
    const auto stack = itemStack(*item);
    attackWith(stack, true, 1);
    attackWith(withRemovedItemComponent(stack, "weapon"), true, 0);
  }
  for (int wear : {0, 3}) {
    ItemComponentData data;
    auto weapon = nbt::Tag::makeCompound();
    weapon.put("item_damage_per_attack", nbt::Tag::makeInt(wear));
    data.setExtra(ComponentId::Weapon, std::move(weapon));
    const auto stack = withItemComponents(itemStack(Items::MACE), std::move(data));
    attackWith(stack, true, wear);
    attackWith(stack, false, 0);
  }
}

void testBundleExactWeightsAndClicks() {
  const auto sizedStack = [](int count, int limit) {
    ItemComponentData data;
    data.set<ComponentId::MaxStackSize>(limit);
    return withItemComponents(itemStack(Items::COBBLESTONE, count), std::move(data));
  };
  auto bundle = itemStack(Items::BUNDLE);
  auto large = sizedStack(99, 99);
  assert(bundleTryInsert(bundle, large) == 99);
  assert(large.empty() && bundleOccupancy(bundle) == kBundleMaxWeight);

  bundle = itemStack(Items::BUNDLE);
  auto cobble = itemStack(Items::COBBLESTONE);
  auto explicitDefault = sizedStack(1, 64);
  assert(bundleTryInsert(bundle, cobble) == 1);
  assert(bundleTryInsert(bundle, explicitDefault) == 1);
  assert(bundleRemoveOne(bundle).count == 2);

  bundle = itemStack(Items::BUNDLE);
  auto oneThird = sizedStack(1, 3);
  auto twentyThirds = sizedStack(23, 23);
  assert(bundleTryInsert(bundle, oneThird) == 1);
  assert(bundleTryInsert(bundle, twentyThirds) == 15 && twentyThirds.count == 8);

  // A non-bundle item with contents weighs 1/16 + 1/99. A stripped
  // bundle weighs 1, owing to its max stack size.
  auto nested = withItemBundleContents(itemStack(Items::STICK), {sizedStack(1, 99)});
  bundle = itemStack(Items::BUNDLE);
  assert(bundleTryInsert(bundle, nested) == 1);
  large = sizedStack(99, 99);
  assert(bundleTryInsert(bundle, large) == 91 && large.count == 8);
  auto stripped = withRemovedItemComponent(itemStack(Items::BUNDLE), "bundle_contents");
  assert(!isBundleItem(stripped));
  assert(bundleItemWeight(stripped) == kBundleMaxWeight);
  assert(bundleTryInsert(stripped, large) == 0);

  auto occupied = itemStack(Items::STONE, 2);
  auto carried = itemStack(Items::BUNDLE);
  assert(!bundleHandleSlotClick(carried, occupied, true));
  assert(occupied.count == 2 && bundleOccupancy(carried) == 0);
  assert(!bundleHandleSlotClick(stripped, occupied, false));
  assert(bundleHandleSlotClick(carried, occupied, false) && occupied.empty());
  assert(!bundleHandleSlotClick(carried, occupied, false));
  assert(bundleHandleSlotClick(carried, occupied, true) && occupied.count == 2);
  assert(!bundleHandleSlotClick(occupied, carried, true));
  assert(bundleHandleSlotClick(occupied, carried, false) && occupied.empty());
  assert(bundleHandleSlotClick(occupied, carried, true) && occupied.count == 2);
}

void testDamageLimitsAndPresence() {
  constexpr int maxDamage = std::numeric_limits<int>::max();
  ItemComponentData data;
  data.set<ComponentId::MaxDamage>(maxDamage);
  for (int damage : {maxDamage - 1, maxDamage}) {
    data.set<ComponentId::Damage>(damage);
    ItemStack pick =
        withItemComponents(itemStack(Items::DIAMOND_PICKAXE, 1), data);
    assert(pick.damageValue() == damage);
    const bool broke = pick.hurtAndBreak(2);
    assert(broke && pick.empty());
  }

  data.set<ComponentId::MaxDamage>(10);
  data.set<ComponentId::Damage>(maxDamage);
  const ItemStack overDamaged =
      withItemComponents(itemStack(Items::DIAMOND_PICKAXE, 1), data);
  assert(overDamaged.damageValue() == 10);
  auto repaired = withItemDamage(overDamaged, maxDamage);
  assert(repaired.components->damageOrZero() == 10);
  assert(!repaired.hurtAndBreak(-3) && repaired.damageValue() == 7);
  assert(!repaired.hurtAndBreak(std::numeric_limits<int>::min()));
  assert(repaired.damageValue() == 0);
  assert(withItemDamage(overDamaged, -1).damageValue() == 0);
  data.set<ComponentId::Damage>(-1);
  assert(withItemComponents(itemStack(Items::DIAMOND_PICKAXE, 1), data)
             .damageValue() == 0);

  nbt::Tag components = nbt::Tag::makeCompound();
  components.put("minecraft:max_damage", nbt::Tag::makeInt(10));
  const auto withoutDamage =
      decodeItemStackNbt(stackTagWithComponents("minecraft:stick", components));
  assert(withoutDamage && !withoutDamage->isDamageableItem());

  components.put("minecraft:damage", nbt::Tag::makeInt(0));
  auto withDamage =
      decodeItemStackNbt(stackTagWithComponents("minecraft:stick", components));
  assert(withDamage && withDamage->isDamageableItem());
  assert(withDamage->components->has(ComponentId::Damage) && !withDamage->isDamaged());
  assert(itemHasComponent(*withDamage, "minecraft:damage"));
  assert(!withDamage->isSameItemSameComponents(*withoutDamage));
  const nbt::Tag encoded = encodeItemStackNbt(*withDamage);
  const nbt::Tag *encodedComponents = encoded.get("components");
  assert(encodedComponents &&
         nbt_util::getInt(*encodedComponents, "minecraft:damage") == 0);
  assert(decodeItemStackNbt(encoded) == withDamage);

  withDamage->count = 2;
  const bool broke = withDamage->hurtAndBreak(10);
  assert(broke && withDamage->count == 1 && withDamage->isDamageableItem());
  assert(withDamage->damageValue() == 0);

  const auto implicitDamage = itemStack(Items::DIAMOND_PICKAXE, 1);
  assert(implicitDamage.isDamageableItem());
  assert(!withRemovedItemComponent(implicitDamage, "minecraft:damage")
              .isDamageableItem());
  components.erase("minecraft:max_damage");
  const auto redundantZero = decodeItemStackNbt(
      stackTagWithComponents("minecraft:diamond_pickaxe", components));
  assert(redundantZero && *redundantZero == implicitDamage);
  assert(!encodeItemStackNbt(*redundantZero).contains("components"));
}

void testCustomDataSnbtNormalization() {
  constexpr auto snbt = R"( {amount:7,meta:{label:"ore"}} )";
  nbt::Tag meta = nbt::Tag::makeCompound();
  meta.put("label", nbt::Tag::makeString("ore"));
  nbt::Tag custom = nbt::Tag::makeCompound();
  custom.put("amount", nbt::Tag::makeInt(7));
  custom.put("meta", std::move(meta));

  nbt::Tag components = nbt::Tag::makeCompound();
  components.put("minecraft:custom_data", custom);
  const auto structured =
      decodeItemStackNbt(stackTagWithComponents("minecraft:stick", components));
  components.put("minecraft:custom_data", nbt::Tag::makeString(snbt));
  const auto flattened =
      decodeItemStackNbt(stackTagWithComponents("minecraft:stick", components));
  assert(structured && flattened && *structured == *flattened);
  const auto encoded = encodeItemStackNbt(*flattened);
  const auto *savedComponents = encoded.get("components");
  assert(savedComponents);
  const auto *saved = savedComponents->get("minecraft:custom_data");
  assert(saved && nbt_util::tagsEqual(*saved, custom));

  ItemComponentData patch;
  patch.setExtra(ComponentId::CustomData, nbt::Tag::makeString(snbt));
  ItemStack inserted =
      withItemComponents(itemStack(Items::STICK), std::move(patch));
  ItemStack bundle =
      withItemBundleContents(itemStack(Items::BUNDLE), {*structured});
  assert(bundleTryInsert(bundle, inserted) == 1);
  const auto *bc = bundle.components->get<ComponentId::BundleContents>();
  assert(bc && bc->size() == 1);
  assert(bc->front().count == 2);

  components.put("minecraft:custom_data", nbt::Tag::makeString("{} trailing"));
  assert(!decodeItemStackNbt(stackTagWithComponents("minecraft:stick", components)));
}

void testNestedItemTemplates() {
  const nbt::Tag diamond = nbt::Tag::makeString("minecraft:diamond");
  nbt::Tag nestedComponents = nbt::Tag::makeCompound();
  nestedComponents.put("minecraft:custom_name", nbt::Tag::makeString("Wand"));
  nestedComponents.put("minecraft:max_stack_size", nbt::Tag::makeInt(99));
  nbt::Tag stack =
      stackTagWithComponents("minecraft:stick", std::move(nestedComponents));
  stack.put("count", nbt::Tag::makeInt(99));
  nbt::Tag wrappedDiamond = nbt::Tag::makeCompound();
  wrappedDiamond.put("", diamond);

  for (const char *key : {"minecraft:bundle_contents",
                          "minecraft:charged_projectiles", "minecraft:container"}) {
    const bool isContainer = std::string_view(key) == "minecraft:container";
    auto decode = [&](nbt::Tag list) {
      nbt::Tag components = nbt::Tag::makeCompound();
      components.put(key, std::move(list));
      return codec::decodeNbt<ItemStack>(
          stackTagWithComponents("minecraft:bundle", std::move(components)));
    };
    auto entryFor = [&](nbt::Tag item, int slot) {
      if (!isContainer)
        return item;
      nbt::Tag entry = nbt::Tag::makeCompound();
      entry.put("slot", nbt::Tag::makeInt(slot));
      entry.put("item", std::move(item));
      return entry;
    };

    nbt::Tag list = nbt::Tag::makeList(10);
    list.asList().push_back(entryFor(isContainer ? diamond : wrappedDiamond, 0));
    list.asList().push_back(entryFor(stack, 1));
    const auto valid = decode(list);
    assert(valid && valid.value().components);
    const auto &data = *valid.value().components;
    const ItemStackList *itemsPtr =
        isContainer ? data.get<ComponentId::Container>()
                    : (std::string_view(key) == "minecraft:bundle_contents"
                           ? data.get<ComponentId::BundleContents>()
                           : data.get<ComponentId::ChargedProjectiles>());
    assert(itemsPtr);
    const auto &items = *itemsPtr;
    assert(items.size() == 2 && items[0] == itemStack(Items::DIAMOND, 1));
    assert(items[1].is(Items::STICK) && items[1].count == 99 &&
           items[1].maxStackSize() == 99 && items[1].components->customNamePlain() == "Wand");
    if (!isContainer) {
      nbt::Tag strings = nbt::Tag::makeList(8);
      strings.asList().push_back(diamond);
      assert(decode(std::move(strings)));
    }

    auto replaceLast = [&](nbt::Tag item) {
      nbt::Tag invalid = list;
      if (!isContainer && !item.isCompound()) {
        nbt::Tag wrapper = nbt::Tag::makeCompound();
        wrapper.put("", std::move(item));
        item = std::move(wrapper);
      }
      invalid.asList().back() = entryFor(std::move(item), 1);
      return decode(std::move(invalid));
    };
    assert(replaceLast(nbt::Tag::makeString("minecraft:no_such_item")).code() ==
           codec::CodecErrorCode::InvalidValue);
    assert(replaceLast(nbt::Tag::makeInt(1)).code() ==
           codec::CodecErrorCode::InvalidType);
    for (const std::int64_t count : {std::int64_t{0}, std::int64_t{100},
                                     std::numeric_limits<std::int64_t>::max()}) {
      nbt::Tag badCount = stack;
      badCount.put("count", nbt::Tag::makeLong(count));
      assert(replaceLast(std::move(badCount)).code() ==
             codec::CodecErrorCode::InvalidValue);
    }
    nbt::Tag wrongCountType = stack;
    wrongCountType.put("count", nbt::Tag::makeString("2"));
    assert(replaceLast(std::move(wrongCountType)).code() ==
           codec::CodecErrorCode::InvalidType);
    for (int maxStackSize : {1, 2}) {
      nbt::Tag sword = encodeItemStackNbt(itemStack(Items::DIAMOND_SWORD, 2));
      nbt::Tag patch = nbt::Tag::makeCompound();
      patch.put("minecraft:max_stack_size", nbt::Tag::makeInt(maxStackSize));
      sword.put("components", std::move(patch));
      const auto materialized = replaceLast(std::move(sword));
      assert(materialized && materialized.value().components);
      const auto &c = *materialized.value().components;
      const ItemStackList *entriesPtr =
          isContainer ? c.get<ComponentId::Container>()
                      : (std::string_view(key) == "minecraft:bundle_contents"
                             ? c.get<ComponentId::BundleContents>()
                             : c.get<ComponentId::ChargedProjectiles>());
      assert(entriesPtr);
      const auto &entries = *entriesPtr;
      assert(entries.front() == itemStack(Items::DIAMOND));
      assert(isContainer ? entries.size() == 2 && entries[1].empty()
                         : entries.size() == 1);
    }
  }
}

void testRichNamesAndFilterableBooks() {
  nbt::Tag styled = nbt::Tag::makeCompound();
  styled.put("text", nbt::Tag::makeString("Gold"));
  styled.put("color", nbt::Tag::makeString("gold"));
  nbt::Tag selector = nbt::Tag::makeCompound();
  selector.put("selector", nbt::Tag::makeString("@p"));
  nbt::Tag translated = nbt::Tag::makeCompound();
  translated.put("translate", nbt::Tag::makeString("book.example"));
  nbt::Tag richList = nbt::Tag::makeList(10);
  richList.asList().push_back(styled);
  richList.asList().push_back(selector);

  auto filterable = [](nbt::Tag raw, nbt::Tag filtered) {
    nbt::Tag tag = nbt::Tag::makeCompound();
    tag.put("raw", std::move(raw));
    tag.put("filtered", std::move(filtered));
    return tag;
  };
  nbt::Tag writable = nbt::Tag::makeCompound();
  nbt::Tag writablePages = nbt::Tag::makeList(10);
  nbt::Tag plainPage = nbt::Tag::makeCompound();
  plainPage.put("", nbt::Tag::makeString("First"));
  writablePages.asList().push_back(std::move(plainPage));
  writablePages.asList().push_back(
      filterable(nbt::Tag::makeString("Raw"), nbt::Tag::makeString("")));
  writable.put("pages", std::move(writablePages));

  nbt::Tag written = nbt::Tag::makeCompound();
  written.put("title", filterable(nbt::Tag::makeString("Raw title"),
                                  nbt::Tag::makeString("Filtered title")));
  written.put("author", nbt::Tag::makeString("Author"));
  nbt::Tag writtenPages = nbt::Tag::makeList(10);
  writtenPages.asList().push_back(filterable(translated, richList));
  writtenPages.asList().push_back(filterable(richList, nbt::Tag::makeString("Safe")));
  written.put("pages", std::move(writtenPages));

  nbt::Tag components = nbt::Tag::makeCompound();
  components.put("minecraft:custom_name", styled);
  components.put("minecraft:item_name", richList);
  components.put("minecraft:writable_book_content", std::move(writable));
  components.put("minecraft:written_book_content", std::move(written));
  const auto decoded = decodeItemStackNbt(
      stackTagWithComponents("minecraft:written_book", std::move(components)));
  assert(decoded && decoded->components);
  const auto &data = *decoded->components;
  assert(data.customNamePlain() == "Gold" && data.customNameTag() && *data.customNameTag() == styled);
  assert(data.itemNamePlain() == "Gold@p" && data.itemNameTag() && *data.itemNameTag() == richList);
  const auto *wb = data.get<ComponentId::WritableBookContent>();
  assert(wb && (wb->pages == std::vector<std::string>{"First", "Raw"}));
  assert(wb->filteredPages.size() == 2);
  assert(!wb->filteredPages[0] && wb->filteredPages[1] == "");
  const auto *bookPtr = data.get<ComponentId::WrittenBookContent>();
  assert(bookPtr);
  const auto &book = *bookPtr;
  assert(book.title == "Raw title" && book.filteredTitle == "Filtered title");
  assert(book.pages.size() == 2 && book.pages[0] == "book.example");
  assert(book.rawPageTags.size() == 2 && book.filteredPageTags.size() == 2);
  assert(book.rawPageTags[0] == translated && book.rawPageTags[1] == richList);
  assert(book.filteredPageTags[0] == richList &&
         book.filteredPageTags[1] == nbt::Tag::makeString("Safe"));

  const nbt::Tag encoded = encodeItemStackNbt(*decoded);
  const auto reparsed = nbt::parseRoot(nbt::writeRoot(nbt::RootTag{"stack", encoded}));
  assert(decodeItemStackNbt(reparsed.value) == decoded);
  const nbt::Tag renamed = encodeItemStackNbt(withItemCustomName(*decoded, "New"));
  const nbt::Tag *renamedComponents = renamed.get("components");
  assert(renamedComponents &&
         nbt_util::getString(*renamedComponents, "minecraft:custom_name") == "New");
}

void testNumericComponentNbtBounds() {
  for (const std::uint8_t duration : {std::uint8_t{128}, std::uint8_t{255}}) {
    const ItemStack rocket = withItemFireworks(
        itemStack(Items::FIREWORK_ROCKET, 1), FireworksData{duration, {}});
    assert(decodeItemStackNbt(encodeItemStackNbt(rocket)) == rocket);
  }
  nbt::Tag levels = nbt::Tag::makeCompound();
  levels.put("unbreaking", nbt::Tag::makeInt(1));
  levels.put("quick_charge", nbt::Tag::makeInt(255));
  levels.put("mending", nbt::Tag::makeInt(0));
  levels.put("efficiency", nbt::Tag::makeInt(256));
  levels.put("fortune", nbt::Tag::makeLong(4294967297LL));
  nbt::Tag legacy = nbt::Tag::makeCompound();
  legacy.put("levels", levels);
  nbt::Tag components = nbt::Tag::makeCompound();
  components.put("minecraft:enchantments", std::move(legacy));
  components.put("minecraft:stored_enchantments", std::move(levels));
  const auto stack = decodeItemStackNbt(
      stackTagWithComponents("minecraft:crossbow", std::move(components)));
  assert(stack && stack->components);
  const auto *enchPtr = stack->components->get<ComponentId::Enchantments>();
  const auto *storedPtr = stack->components->get<ComponentId::StoredEnchantments>();
  assert(enchPtr && storedPtr);
  const auto &enchantments = *enchPtr;
  assert(enchantments.size() == 2 && enchantments.at("minecraft:unbreaking") == 1);
  assert(enchantments.at("minecraft:quick_charge") == 255);
  assert(*storedPtr == enchantments);

  for (double seconds : {0.0, -1.0, std::numeric_limits<double>::infinity(),
                         std::numeric_limits<double>::quiet_NaN(),
                         std::numeric_limits<double>::max()}) {
    nbt::Tag cd = nbt::Tag::makeCompound();
    cd.put("seconds", nbt::Tag::makeDouble(seconds));
    nbt::Tag itemComponents = nbt::Tag::makeCompound();
    itemComponents.put("minecraft:use_cooldown", std::move(cd));
    const auto rejected = decodeItemStackNbt(
        stackTagWithComponents("minecraft:stick", std::move(itemComponents)));
    assert(rejected && !itemHasComponent(*rejected, "minecraft:use_cooldown"));
  }
}

void testStage1ComponentsNbtAndWorldMaps() {
  // 1. All 8 new components NBT round-trip + withItem* helpers
  {
    static_assert(sizeof(ItemComponentData) == 48);
    static_assert(sizeof(PatchEntry) == 40);

    ItemStack filledMap = withItemMapId(itemStack(Items::FILLED_MAP, 1), 17);
    auto mapBack = decodeItemStackNbt(encodeItemStackNbt(filledMap, true));
    assert(mapBack && mapBack->components &&
           mapBack->components->get<ComponentId::MapId>() &&
           *mapBack->components->get<ComponentId::MapId>() == 17);

    ItemStack writable = withItemWritableBook(
        itemStack(Items::WRITABLE_BOOK, 1), {"Hello", "World"});
    auto writableBack = decodeItemStackNbt(encodeItemStackNbt(writable, true));
    assert(writableBack && writableBack->components &&
           writableBack->components->get<ComponentId::WritableBookContent>());
    assert((writableBack->components->get<ComponentId::WritableBookContent>()->pages ==
            std::vector<std::string>{"Hello", "World"}));

    WrittenBookContent wbContent{"Title", "Author", 2, {"P1", "P2"}, true};
    ItemStack written =
        withItemWrittenBook(itemStack(Items::WRITTEN_BOOK, 1), wbContent);
    auto writtenBack = decodeItemStackNbt(encodeItemStackNbt(written, true));
    assert(writtenBack && writtenBack->components &&
           writtenBack->components->get<ComponentId::WrittenBookContent>() &&
           *writtenBack->components->get<ComponentId::WrittenBookContent>() == wbContent);

    ItemStack horn =
        withItemInstrument(itemStack(Items::GOAT_HORN, 1), "seek_goat_horn");
    auto hornBack = decodeItemStackNbt(encodeItemStackNbt(horn, true));
    assert(hornBack && hornBack->components &&
           hornBack->components->get<ComponentId::Instrument>() &&
           *hornBack->components->get<ComponentId::Instrument>() == "minecraft:seek_goat_horn");

    LodestoneTracker tracker{
        LodestoneTracker::GlobalPos{"minecraft:overworld", Pos{10, 70, -20}},
        false};
    ItemStack compass =
        withItemLodestoneTracker(itemStack(Items::COMPASS, 1), tracker);
    auto compassBack = decodeItemStackNbt(encodeItemStackNbt(compass, true));
    assert(compassBack && compassBack->components &&
           compassBack->components->get<ComponentId::LodestoneTracker>() &&
           *compassBack->components->get<ComponentId::LodestoneTracker>() == tracker);

    FireworkExplosionData starExp{3, {16711680, 65280}, {255}, true, false};
    ItemComponentData starComp;
    starComp.set<ComponentId::FireworkExplosion>(starExp);
    ItemStack star =
        withItemComponents(itemStack(Items::FIREWORK_STAR, 1), starComp);
    auto starBack = decodeItemStackNbt(encodeItemStackNbt(star, true));
    assert(starBack && starBack->components &&
           starBack->components->get<ComponentId::FireworkExplosion>() &&
           *starBack->components->get<ComponentId::FireworkExplosion>() == starExp);

    FireworksData fwData{2, {starExp}};
    ItemStack rocket =
        withItemFireworks(itemStack(Items::FIREWORK_ROCKET, 3), fwData);
    auto rocketBack = decodeItemStackNbt(encodeItemStackNbt(rocket, true));
    assert(rocketBack && rocketBack->count == 3 && rocketBack->components &&
           rocketBack->components->get<ComponentId::Fireworks>() &&
           *rocketBack->components->get<ComponentId::Fireworks>() == fwData);

    ItemStack bundle = withItemBundleContents(
        itemStack(Items::BUNDLE, 1),
        {itemStack(Items::APPLE, 4), itemStack(Items::AIR, 1),
         withItemCustomName(itemStack(Items::STICK, 2), "Wand")});
    auto bundleBack = decodeItemStackNbt(encodeItemStackNbt(bundle, true));
    assert(bundleBack && bundleBack->components &&
           bundleBack->components->get<ComponentId::BundleContents>() &&
           bundleBack->components->get<ComponentId::BundleContents>()->size() == 2);
    assert((*bundleBack->components->get<ComponentId::BundleContents>())[1]
               .components->customNamePlain() == "Wand");
  }

  // 2. ItemUseParams targetBlock fields + onUseTickItem / finishUsingItem
  {
    World world;
    ItemStack stick = itemStack(Items::STICK, 1);
    ItemUseParams params;
    params.targetBlockPos = Pos{1, 64, 2};
    params.targetBlockFace = Direction::North;
    params.hasTargetBlock = true;
    onUseTickItem(world, stick, params, 10);
    auto res = finishUsingItem(world, stick, params);
    assert(res.outcome == InteractionOutcome::Pass);
  }

  // 3. MapItemSavedData + World map registry
  {
    World world;
    world.loadChunk(0, 0);
    for (int x = 0; x < 16; ++x) {
      for (int z = 0; z < 16; ++z) {
        world.setBlock(Pos{x, 63, z}, Blocks::GRASS_BLOCK.defaultState(), 18);
      }
    }
    world.setBlock(Pos{4, 63, 4}, Blocks::WATER.defaultState(), 18);

    MapItemSavedData data = MapItemSavedData::createFresh(
        0.0, 0.0, 0, true, false, "minecraft:overworld");
    assert(data.centerX == 0 && data.centerZ == 0);
    const int mapId = world.allocateMapId(data);
    assert(mapId == 0);
    MapItemSavedData *stored = world.getMapData(mapId);
    assert(stored != nullptr);
    stored->sampleWorldColors(world, Pos{4, 64, 4}, 8);

    // Grass (colorId=1 -> packed 4..7) at (2,2) -> img (66,66)
    const std::uint8_t grassPacked = stored->colors[66 + 66 * 128];
    assert((grassPacked >> 2) == 1);
    // Water (colorId=12 -> packed 48..51) at (4,4) -> img (68,68)
    const std::uint8_t waterPacked = stored->colors[68 + 68 * 128];
    assert((waterPacked >> 2) == 12);

    // Locked map ignores subsequent sampling
    stored->locked = true;
    world.setBlock(Pos{2, 63, 2}, Blocks::GOLD_BLOCK.defaultState(), 18);
    stored->sampleWorldColors(world, Pos{4, 64, 4}, 8);
    assert(stored->colors[66 + 66 * 128] == grassPacked);

    MapItemSavedData custom;
    custom.centerX = 128;
    custom.centerZ = -128;
    world.setMapData(5, custom);
    assert(world.getMapData(5) != nullptr);
    assert(world.getMapData(5)->centerX == 128);
    assert(world.allocateMapId(custom) == 6);
  }
}

} // namespace

int main() {
  testFullRegistryAndMetadata();
  testItemTagsCompostablesAndFuels();
  testItemStackComponentsAndDrops();
  testItemUseOnAndInAir();
  testItemBehavioursDispatchTable();
  testItemStackPointerAndAirNormalization();
  testEffectiveMiningTool();
  testEffectiveMeleeWear();
  testBundleExactWeightsAndClicks();
  testDamageLimitsAndPresence();
  testCustomDataSnbtNormalization();
  testNestedItemTemplates();
  testRichNamesAndFilterableBooks();
  testNumericComponentNbtBounds();
  testStage1ComponentsNbtAndWorldMaps();
  std::cout << "item_tests passed\n";
  return 0;
}
