#include "tuff/core/nbt.hpp"
#include "tuff/core/tag_registry.hpp"
#include "tuff/network/progression_sync.hpp"
#include "tuff/network/session_progression.hpp"
#include "tuff/network/wire.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_stack.hpp"
#include "tuff/world/level/advancement_system.hpp"
#include "tuff/world/level/dimension.hpp"
#include "tuff/world/level/player_data_storage.hpp"
#include "tuff/world/level/recipe_book.hpp"
#include "tuff/world/level/stats_counter.hpp"
#include "tuff/world/level/world.hpp"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

using namespace tuff;
using namespace tuff::net;

namespace {

void require(bool condition, const std::string &msg) {
  if (!condition)
    throw std::runtime_error(msg);
}

std::filesystem::path resolveProtocolDir(const char *arg) {
  std::filesystem::path p = arg ? std::filesystem::path(arg)
                                : std::filesystem::path("assets/protocol775");
  if (!std::filesystem::exists(p / "packet_ids.tsv")) {
    const std::filesystem::path fallback(
        "/home/zhddsj/cpp/redstone-cpp/assets/protocol775");
    if (std::filesystem::exists(fallback / "packet_ids.tsv"))
      return fallback;
  }
  return p;
}

Bytes extractPayloadAndCheckId(Bytes frameBytes, int expectedPacketId) {
  auto body = popFrame(frameBytes);
  require(body.has_value() && frameBytes.empty(),
          "expected exactly one valid framed packet");
  Reader r(*body);
  const int pid = r.varInt();
  require(pid == expectedPacketId,
          "packet id mismatch: got " + std::to_string(pid) + ", expected " +
              std::to_string(expectedPacketId));
  auto rest = r.raw(r.remaining());
  return Bytes(rest.begin(), rest.end());
}

int readPacketId(Bytes frameBytes) {
  auto body = popFrame(frameBytes);
  require(body.has_value() && frameBytes.empty(),
          "expected valid framed packet");
  Reader r(*body);
  return r.varInt();
}

void writeTextFile(const std::filesystem::path &path, std::string_view text) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary);
  require(static_cast<bool>(out), "failed to open for write: " + path.string());
  out.write(text.data(), static_cast<std::streamsize>(text.size()));
  require(static_cast<bool>(out), "failed writing: " + path.string());
}

void testPlayerDataAndSessionPersistence(const std::filesystem::path &scratch,
                                         const ProtocolData &protocol) {
  const std::filesystem::path worldDir = scratch / "world_persist";
  std::filesystem::create_directories(worldDir);

  AdvancementRegistry advReg = AdvancementRegistry::createBuiltinVanilla();
  const std::string uuidStr = "11223344-5566-4777-8899-aabbccddeeff";

  // 1. Seed initial SessionProgression state and save to worldDir + PlayerDataStorage.
  World world(overworldDimensionType(), 100000, "minecraft:overworld");
  world.loadChunk(0, 0);
  ServerPlayer player(world, {8.5, 64.0, 8.5}, "Alex");
  player.uuid = {0x11223344, 0x55664777, static_cast<std::int32_t>(0x8899aabb),
                 static_cast<std::int32_t>(0xccddeeff)};

  SessionProgression prog(advReg);
  prog.recipeBook().setBookSetting(RecipeBookType::Crafting, true, true);
  prog.recipeBook().setBookSetting(RecipeBookType::Smoker, false, true);
  prog.recipeBook().addRecipes(
      std::vector<std::string>{"minecraft:crafting_table",
                               "minecraft:oak_planks"},
      true);
  prog.onInventoryChanged([&]() -> const ServerPlayer & {
    player.setInventoryItem(0, itemStack("minecraft:crafting_table", 1));
    return player;
  }());
  prog.onBlockMined("minecraft:stone");
  prog.onItemCrafted("minecraft:crafting_table", 1, &player);
  prog.onEntityKilled("minecraft:zombie");
  prog.saveForPlayer(worldDir, uuidStr);
  require(std::filesystem::exists(worldDir / "players" / "advancements" /
                                  (uuidStr + ".json")),
          "players/advancements/<uuid>.json created");
  require(std::filesystem::exists(worldDir / "players" / "stats" /
                                  (uuidStr + ".json")),
          "players/stats/<uuid>.json created");

  // Save players/data/<uuid>.dat with recipeBook + preserved custom field.
  nbt::RootTag existingDoc;
  existingDoc.value = nbt::Tag::makeCompound();
  existingDoc.value.put("CustomUnknownTag", nbt::Tag::makeInt(98765));

  PlayerDataStorage pds(worldDir);
  const nbt::Tag rbNbt = prog.saveRecipeBookNbt();
  pds.save(uuidStr, player, "minecraft:overworld", false, &existingDoc, &rbNbt);
  require(std::filesystem::exists(worldDir / "players" / "data" /
                                  (uuidStr + ".dat")),
          "players/data/<uuid>.dat created");

  // 2. Reload into fresh ServerPlayer + SessionProgression.
  ServerPlayer restoredPlayer(world, {0.0, 64.0, 0.0}, "Alex");
  auto loaded = pds.load(uuidStr, restoredPlayer);
  require(loaded.has_value(), "PlayerDataStorage::load must succeed");
  require(loaded->recipeBook.has_value() && loaded->recipeBook->isCompound(),
          "LoadedPlayerData must expose recipeBook compound");
  const nbt::Tag *unknownField =
      loaded->rawDocument.value.get("CustomUnknownTag");
  require(unknownField && unknownField->isInteger() &&
              unknownField->asNumber() == 98765,
          "unknown playerdata field must be preserved");

  SessionProgression reloaded(advReg);
  reloaded.loadForPlayer(worldDir, uuidStr, &loaded->rawDocument.value);

  require(reloaded.advancements().isDone("minecraft:story/root"),
          "reloaded advancements must keep story/root");
  require(reloaded.stats().getValue(StatCategory::Mined, "minecraft:stone") == 1,
          "reloaded mined stone stat mismatch");
  require(reloaded.stats().getValue(StatCategory::Crafted,
                                    "minecraft:crafting_table") == 1,
          "reloaded crafted crafting_table stat mismatch");
  require(reloaded.stats().getValue(StatCategory::Killed, "minecraft:zombie") == 1,
          "reloaded killed zombie stat mismatch");
  require(reloaded.recipeBook().isOpen(RecipeBookType::Crafting) &&
              reloaded.recipeBook().isFiltering(RecipeBookType::Crafting) &&
              reloaded.recipeBook().isFiltering(RecipeBookType::Smoker),
          "reloaded recipeBook settings mismatch");
  require(reloaded.recipeBook().contains("minecraft:crafting_table") &&
              reloaded.recipeBook().contains("minecraft:oak_planks"),
          "reloaded recipeBook known recipes mismatch");
  require(reloaded.recipeBook().isHighlighted("minecraft:crafting_table"),
          "reloaded recipeBook highlight mismatch");

  // 3. Initial join sync frames: update_advancements(reset=true), recipe_book_settings, recipe_book_add(replace=true).
  const auto initFrames = reloaded.buildInitialSyncFrames(protocol, true);
  require(initFrames.size() == 3,
          "buildInitialSyncFrames must produce exactly 3 frames");
  {
    const Bytes advPayload = extractPayloadAndCheckId(
        initFrames[0],
        protocol.packet("play", "clientbound", "update_advancements"));
    Reader r(advPayload);
    require(r.bool_() == true, "initial update_advancements must have reset=true");
    require(r.varInt() >= 1, "initial update_advancements must include visible nodes");
  }
  {
    const Bytes setPayload = extractPayloadAndCheckId(
        initFrames[1],
        protocol.packet("play", "clientbound", "recipe_book_settings"));
    Reader r(setPayload);
    require(r.bool_() == true && r.bool_() == true,
            "initial recipe_book_settings crafting open/filtering mismatch");
  }
  {
    const Bytes addPayload = extractPayloadAndCheckId(
        initFrames[2],
        protocol.packet("play", "clientbound", "recipe_book_add"));
    Reader r(addPayload);
    const int count = r.varInt();
    require(count == 2,
            "initial recipe_book_add must contain 2 unlocked recipes");
    // Verify replace=true at end by checking last byte of frame payload.
    require(!addPayload.empty() && addPayload.back() == 1,
            "initial recipe_book_add must have replace=true");
  }

  // Subsequent flushDirtyFrames with no changes must be empty.
  require(reloaded.flushDirtyFrames(protocol, true).empty(),
          "flushDirtyFrames immediately after initial sync must be empty");
}

void testActionHooksAndStatsAndPackets(const ProtocolData &protocol) {
  AdvancementRegistry advReg = AdvancementRegistry::createBuiltinVanilla();
  {
    tuff::adv::AdvancementDefinition tickAdv;
    tickAdv.id = "custom:tick_and_loc";
    tickAdv.criteria.emplace(
        "t", AdvancementCriterion{"t", CriteriaTriggerId::Tick, {}});
    AdvancementCriterion locCrit;
    locCrit.name = "l";
    locCrit.trigger = CriteriaTriggerId::Location;
    locCrit.conditions.location = AdvLocationPredicate{};
    locCrit.conditions.location->dimension = "minecraft:overworld";
    tickAdv.criteria.emplace("l", std::move(locCrit));
    require(advReg.add(std::move(tickAdv)), "add custom:tick_and_loc");
  }

  World world(overworldDimensionType(), 100000, "minecraft:overworld");
  world.loadChunk(0, 0);
  ServerPlayer player(world, {4.5, 65.0, 4.5}, "Steve");
  player.setShiftKeyDown(true);

  SessionProgression prog(advReg);
  require(prog.buildInitialSyncFrames(protocol, true).size() == 3,
          "expected 3 initial frames");

  // Action hooks: mine, craft, use, kill, killed_by, dimension, consume, place, tick
  prog.onBlockMined("minecraft:diamond_ore");
  prog.onItemCrafted("minecraft:stick", 4);
  prog.onItemUsed("minecraft:iron_pickaxe", 2);
  prog.onEntityKilled("minecraft:ender_dragon");
  prog.onPlayerKilledBy("minecraft:creeper");
  prog.onDimensionChanged("minecraft:overworld", "minecraft:the_nether");
  prog.onConsumeItem(itemStack("minecraft:apple", 1));
  prog.onBlockPlaced("minecraft:wheat");
  prog.onTick(player, &world);

  require(prog.advancements().isDone("minecraft:end/kill_dragon"),
          "onEntityKilled must complete end/kill_dragon");
  require(prog.advancements().isDone("minecraft:adventure/root"),
          "onPlayerKilledBy must complete adventure/root");
  require(prog.advancements().isDone("minecraft:nether/root"),
          "onDimensionChanged must complete nether/root");
  require(prog.advancements().isDone("minecraft:husbandry/root"),
          "onConsumeItem must complete husbandry/root");
  require(prog.advancements().isDone("minecraft:husbandry/plant_seed"),
          "onBlockPlaced must complete husbandry/plant_seed");
  require(prog.advancements().isDone("custom:tick_and_loc"),
          "onTick must trigger tick and location criteria");

  // Flush dirty incremental update_advancements (reset=false).
  const auto dirtyFrames = prog.flushDirtyFrames(protocol, true);
  require(dirtyFrames.size() == 1,
          "expected 1 incremental update_advancements frame");
  {
    const Bytes payload = extractPayloadAndCheckId(
        dirtyFrames[0],
        protocol.packet("play", "clientbound", "update_advancements"));
    Reader r(payload);
    require(r.bool_() == false,
            "incremental update_advancements must have reset=false");
  }

  // REQUEST_STATS -> award_stats
  const Bytes statsFrame = prog.buildStatsResponseFrame(protocol);
  const Bytes statsPayload = extractPayloadAndCheckId(
      statsFrame, protocol.packet("play", "clientbound", "award_stats"));
  Reader sr(statsPayload);
  const int statCount = sr.varInt();
  require(statCount >= 10,
          "expected at least 10 encoded stat entries in award_stats");
  bool sawPlayTime = false;
  bool sawSneakTime = false;
  bool sawDeaths = false;
  bool sawMobKills = false;
  for (int i = 0; i < statCount; ++i) {
    const int cat = sr.varInt();
    const int keyId = sr.varInt();
    const int val = sr.varInt();
    if (cat == statCategoryProtocolId(StatCategory::Custom)) {
      if (keyId == customStatProtocolId("minecraft:play_time") && val == 1)
        sawPlayTime = true;
      if (keyId == customStatProtocolId("minecraft:sneak_time") && val == 1)
        sawSneakTime = true;
      if (keyId == customStatProtocolId("minecraft:deaths") && val == 1)
        sawDeaths = true;
      if (keyId == customStatProtocolId("minecraft:mob_kills") && val == 1)
        sawMobKills = true;
    }
  }
  require(sr.empty(), "trailing bytes in award_stats");
  require(sawPlayTime && sawSneakTime && sawDeaths && sawMobKills,
          "missing expected custom stats in award_stats");

  // Serverbound handlers: recipe_book_change_settings, recipe_book_seen_recipe, seen_advancements
  {
    Writer w;
    w.varInt(static_cast<int>(RecipeBookType::BlastFurnace));
    w.bool_(true);
    w.bool_(true);
    Reader r(w.data);
    (void)prog.handleRecipeBookChangeSettings(protocol, r);
    require(prog.recipeBook().isOpen(RecipeBookType::BlastFurnace) &&
                prog.recipeBook().isFiltering(RecipeBookType::BlastFurnace),
            "handleRecipeBookChangeSettings must update settings");
  }
  {
    Writer w;
    w.varInt(0); // OpenedTab
    w.string("minecraft:nether/root");
    Reader r(w.data);
    prog.handleSeenAdvancements(r);
    require(prog.selectedAdvancementTab() == "minecraft:nether/root",
            "handleSeenAdvancements must update selected tab");
    const auto tabFrames = prog.flushDirtyFrames(protocol, true);
    require(tabFrames.size() == 1 &&
                readPacketId(tabFrames[0]) ==
                    protocol.packet("play", "clientbound",
                                    "select_advancements_tab"),
            "flushDirtyFrames must emit select_advancements_tab");
  }
}

void testRecipeCommandsAndPlaceRecipe(const ProtocolData &protocol) {
  AdvancementRegistry advReg = AdvancementRegistry::createBuiltinVanilla();
  {
    tuff::adv::AdvancementDefinition recAdv;
    recAdv.id = "custom:unlock_table";
    AdvancementCriterion c;
    c.name = "unlock";
    c.trigger = CriteriaTriggerId::RecipeUnlocked;
    c.conditions.recipeId = "minecraft:crafting_table";
    recAdv.criteria.emplace("unlock", std::move(c));
    require(advReg.add(std::move(recAdv)), "add custom:unlock_table");
  }

  SessionProgression prog(advReg);
  const auto *tableEntry =
      prog.recipeCatalog().findById("minecraft:crafting_table");
  require(tableEntry != nullptr,
          "RecipeDisplayCatalog must load minecraft:crafting_table");

  // /recipe give
  std::vector<Bytes> grantFrames;
  const int granted =
      prog.grantRecipes({"minecraft:crafting_table"}, protocol, grantFrames);
  require(granted == 1 && grantFrames.size() == 1 &&
              readPacketId(grantFrames[0]) ==
                  protocol.packet("play", "clientbound", "recipe_book_add"),
          "/recipe give must unlock and emit recipe_book_add");
  require(prog.advancements().isDone("custom:unlock_table"),
          "/recipe give must trigger RecipeUnlocked criterion");
  require(prog.recipeBook().isHighlighted("minecraft:crafting_table"),
          "newly granted recipe must be highlighted");

  // recipe_book_seen_recipe clears highlight
  {
    Writer w;
    w.varInt(tableEntry->displayEntry.id);
    Reader r(w.data);
    prog.handleRecipeBookSeenRecipe(r);
    require(!prog.recipeBook().isHighlighted("minecraft:crafting_table"),
            "handleRecipeBookSeenRecipe must clear highlight");
  }

  // /recipe take
  std::vector<Bytes> revokeFrames;
  const int revoked =
      prog.revokeRecipes({"minecraft:crafting_table"}, protocol, revokeFrames);
  require(revoked == 1 && revokeFrames.size() == 1 &&
              readPacketId(revokeFrames[0]) ==
                  protocol.packet("play", "clientbound", "recipe_book_remove"),
          "/recipe take must revoke and emit recipe_book_remove");
  require(!prog.recipeBook().contains("minecraft:crafting_table"),
          "revoked recipe must no longer be in recipeBook");

  // place_recipe with limitedCrafting
  World world(overworldDimensionType(), 100000, "minecraft:overworld");
  world.loadChunk(0, 0);
  ServerPlayer player(world, {0.5, 64.0, 0.5}, "Crafter");
  player.creative = false;

  auto makePlacePacket = [&](std::int32_t cid, std::int32_t dispId, bool max) {
    Writer w;
    w.varInt(cid);
    w.varInt(dispId);
    w.bool_(max);
    return w.data;
  };

  // 1) limitedCrafting=true while locked -> rejected (no packets)
  {
    const Bytes raw = makePlacePacket(0, tableEntry->displayEntry.id, false);
    Reader r(raw);
    const auto out =
        prog.handlePlaceRecipe(protocol, r, player, world, /*limitedCrafting=*/true);
    require(out.empty(),
            "limitedCrafting=true must reject locked recipe");
  }

  // Grant recipe, still missing ingredients -> place_ghost_recipe
  grantFrames.clear();
  require(prog.grantRecipes({"minecraft:crafting_table"}, protocol,
                            grantFrames) == 1,
          "re-grant crafting_table");
  {
    const Bytes raw = makePlacePacket(0, tableEntry->displayEntry.id, false);
    Reader r(raw);
    const auto out =
        prog.handlePlaceRecipe(protocol, r, player, world, /*limitedCrafting=*/true);
    require(out.size() == 1 &&
                readPacketId(out[0]) ==
                    protocol.packet("play", "clientbound", "place_ghost_recipe"),
            "missing ingredients must emit place_ghost_recipe");
  }

  // Give 8 oak planks -> place_recipe (useMaxItems=true) moves all 8 (2 per slot)
  player.setInventoryItem(0, itemStack("minecraft:oak_planks", 8));
  {
    const Bytes raw = makePlacePacket(0, tableEntry->displayEntry.id, true);
    Reader r(raw);
    const auto out =
        prog.handlePlaceRecipe(protocol, r, player, world, /*limitedCrafting=*/true);
    require(out.size() == 1 &&
                readPacketId(out[0]) ==
                    protocol.packet("play", "clientbound",
                                    "container_set_content"),
            "successful place_recipe must emit container_set_content");
    require(player.getInventoryItem(0).empty(),
            "all 8 planks must be moved from inventory into 2x2 grid");
    const auto &grid = prog.lastPlacedCraftingGrid();
    require(grid[0].count == 2 && grid[1].count == 2 && grid[2].count == 2 &&
                grid[3].count == 2,
            "expected 2 planks in each of the 4 crafting slots");
  }

  // /recipe give * unlocks bulk recipes
  grantFrames.clear();
  const int bulkCount = prog.grantRecipes({"*"}, protocol, grantFrames);
  require(bulkCount > 100 && !grantFrames.empty(),
          "grantRecipes(\"*\") must unlock vanilla catalog recipes");
}

void testTransactionalReloadAndRollback(const std::filesystem::path &scratch,
                                        const ProtocolData &protocol) {
  const std::filesystem::path packOk = scratch / "pack_ok";
  // 5 tag types: block, item, entity_type, worldgen/biome, worldgen/structure
  writeTextFile(packOk / "pack.mcmeta",
                R"({"pack":{"pack_format":61,"description":"ok"}})");
  writeTextFile(packOk / "data/custom/tags/block/my_blocks.json",
                R"({"replace":false,"values":["minecraft:stone"]})");
  writeTextFile(packOk / "data/custom/tags/item/my_items.json",
                R"({"replace":false,"values":["minecraft:diamond"]})");
  writeTextFile(packOk / "data/custom/tags/entity_type/my_mobs.json",
                R"({"replace":false,"values":["minecraft:zombie"]})");
  writeTextFile(packOk / "data/custom/tags/worldgen/biome/my_biomes.json",
                R"({"replace":false,"values":["minecraft:plains"]})");
  writeTextFile(packOk / "data/custom/tags/worldgen/structure/my_structs.json",
                R"({"replace":false,"values":["minecraft:village_plains"]})");
  writeTextFile(packOk / "data/custom/advancement/pack_adv.json",
                R"({
                  "criteria": { "tick": { "trigger": "minecraft:tick" } }
                })");
  writeTextFile(packOk / "data/custom/function/on_load.mcfunction",
                "# comment\nsay loaded\n");
  writeTextFile(packOk / "data/custom/function/on_tick.mcfunction",
                "say ticked\n");
  writeTextFile(packOk / "data/minecraft/tags/function/load.json",
                R"({"values":["custom:on_load"]})");
  writeTextFile(packOk / "data/minecraft/tags/function/tick.json",
                R"({"values":["custom:on_tick"]})");

  World overworld(overworldDimensionType(), 100000, "minecraft:overworld");
  World nether(netherDimensionType(), 100000, "minecraft:the_nether");
  AdvancementRegistry advReg = AdvancementRegistry::createBuiltinVanilla();
  RecipeDisplayCatalog recCat = RecipeDisplayCatalog::defaultCatalog();

  TransactionalReloadTargets targets;
  targets.worlds = {&overworld, &nether};
  targets.advancements = &advReg;
  targets.recipeCatalog = &recCat;

  const auto resOk = reloadDataPacksTransactional(targets, {packOk});
  if (!resOk.applied) {
    std::string msg = "valid datapack reload must succeed:";
    for (const auto &d : resOk.diagnostics)
      msg += " [" + d + "]";
    throw std::runtime_error(msg);
  }
  for (World *w : targets.worlds) {
    require(w->tagBundle().blocks.hasTag("custom:my_blocks") &&
                w->tagBundle().items.hasTag("custom:my_items") &&
                w->tagBundle().entityTypes.hasTag("custom:my_mobs") &&
                w->tagBundle().biomes.hasTag("custom:my_biomes") &&
                w->tagBundle().structures.hasTag("custom:my_structs"),
            "all 5 tag registries must be loaded on all dimensions");
    require(w->findFunction("custom:on_load") != nullptr &&
                w->findFunctionTag("minecraft:load") != nullptr &&
                w->findFunctionTag("minecraft:tick") != nullptr,
            "functions and #minecraft:load/#minecraft:tick must be loaded");
  }
  require(advReg.contains("custom:pack_adv"),
          "datapack advancement must be loaded");

  // Verify play/clientbound/update_tags encodes all updated registries cleanly.
  const Bytes playTagsFrame = encodePlayUpdateTags(protocol, overworld.tagBundle());
  const Bytes playTagsPayload = extractPayloadAndCheckId(
      playTagsFrame, protocol.packet("play", "clientbound", "update_tags"));
  require(!playTagsPayload.empty(), "play update_tags payload must not be empty");

  // Now simulate multi-dimension failure during reload (overworld passes, nether fails)!
  const std::filesystem::path packNext = scratch / "pack_next";
  writeTextFile(packNext / "pack.mcmeta",
                R"({"pack":{"pack_format":61,"description":"next"}})");
  writeTextFile(packNext / "data/custom/tags/block/next_only.json",
                R"({"replace":false,"values":["minecraft:dirt"]})");
  writeTextFile(packNext / "data/custom/advancement/next_adv.json",
                R"({"criteria":{"tick":{"trigger":"minecraft:tick"}}})");
  writeTextFile(packNext / "data/custom/function/next_fn.mcfunction",
                "say next\n");

  targets.previousPacks = {packOk};
  targets.extraWorldValidator = [&](World &w,
                                    const std::vector<std::filesystem::path> &,
                                    std::string *err) -> bool {
    if (w.dimensionId() == "minecraft:the_nether") {
      if (err)
        *err = "simulated nether failure";
      return false;
    }
    return true;
  };

  const auto resFail = reloadDataPacksTransactional(targets, {packOk, packNext});
  require(!resFail.applied,
          "reload must fail when second dimension rejects");
  for (World *w : targets.worlds) {
    require(!w->tagBundle().blocks.hasTag("custom:next_only"),
            "rolled-back worlds must NOT retain packNext block tags");
    require(w->tagBundle().blocks.hasTag("custom:my_blocks") &&
                w->tagBundle().items.hasTag("custom:my_items") &&
                w->tagBundle().entityTypes.hasTag("custom:my_mobs") &&
                w->tagBundle().biomes.hasTag("custom:my_biomes") &&
                w->tagBundle().structures.hasTag("custom:my_structs"),
            "rolled-back worlds must keep all 5 previous tag registries");
    require(w->findFunction("custom:next_fn") == nullptr &&
                w->findFunction("custom:on_load") != nullptr,
            "rolled-back worlds must keep previous functions");
  }
  require(!advReg.contains("custom:next_adv") &&
              advReg.contains("custom:pack_adv"),
          "rolled-back AdvancementRegistry must keep previous state");

  // Also test cyclic/broken tag JSON failure without extraWorldValidator.
  targets.extraWorldValidator = {};
  const std::filesystem::path packBadTag = scratch / "pack_bad_tag";
  writeTextFile(packBadTag / "data/custom/tags/block/cycle_a.json",
                R"({"values":["#custom:cycle_b"]})");
  writeTextFile(packBadTag / "data/custom/tags/block/cycle_b.json",
                R"({"values":["#custom:cycle_a"]})");
  const auto resCycle =
      reloadDataPacksTransactional(targets, {packOk, packBadTag});
  require(!resCycle.applied, "cyclic tag pack must fail reload");
  require(overworld.tagBundle().blocks.hasTag("custom:my_blocks") &&
              !overworld.tagBundle().blocks.hasTag("custom:cycle_a"),
          "previous tags must remain intact after cyclic tag failure");
}

} // namespace

int main(int argc, char **argv) {
  try {
    const std::filesystem::path protocolDir =
        resolveProtocolDir(argc > 1 ? argv[1] : nullptr);
    const std::filesystem::path scratch =
        argc > 2 ? std::filesystem::path(argv[2])
                 : std::filesystem::temp_directory_path() /
                       "batch6-progression-live-scratch";
    std::error_code ec;
    std::filesystem::remove_all(scratch, ec);
    std::filesystem::create_directories(scratch, ec);

    const ProtocolData protocol(protocolDir);

    testPlayerDataAndSessionPersistence(scratch, protocol);
    testActionHooksAndStatsAndPackets(protocol);
    testRecipeCommandsAndPlaceRecipe(protocol);
    testTransactionalReloadAndRollback(scratch, protocol);

    std::filesystem::remove_all(scratch, ec);
    std::cout << "batch6_progression_live_test: ALL PASSED\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << "FAILED: " << e.what() << "\n";
    return 1;
  }
}
