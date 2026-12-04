"""Generate C++ block declarations, definitions, and state shape tables from 26.1 official exports."""
from __future__ import annotations

import itertools
import pathlib
import re

ROOT = pathlib.Path(__file__).resolve().parent.parent
BASICS_TSV = ROOT / "assets/block26_1/block_basics.tsv"
INVENTORY_TSV = ROOT / "assets/block26_1/block_inventory.tsv"
STATES_TSV = ROOT / "assets/block26_1/block_state_basics.tsv"
PROTOCOL_STATES_TSV = ROOT / "assets/protocol775/block_states.tsv"
BLOCKS_CPP = ROOT / "src/world/block/blocks.cpp"

DECL_INC = ROOT / "include/tuff/world/block/blocks_decl.inc"
REG_INC = ROOT / "src/generated/blocks_registry.inc"
SHAPES_INC = ROOT / "src/generated/block_shapes.inc"

FLAG_MAP = {
    "air_like": 0,
    "rail": 1,
    "liquid": 2,
    "carpet": 3,
    "wall": 4,
    "fence": 5,
    "fence_gate": 6,
    "stairs": 7,
    "slab": 8,
    "door": 9,
    "trapdoor": 10,
    "button": 11,
    "pressure_plate": 12,
    "sign": 13,
    "leaves": 14,
    "sapling": 15,
    "falling": 16,
    "coral_fan": 17,
    "coral_wall_fan": 18,
    "snowy": 19,
    "flower": 20,
    "vegetation": 21,
    "dry_vegetation": 22,
    "rotated_pillar": 23,
    "bed": 24,
    "chest": 25,
    "shulker_box": 26,
    "piston": 27,
    "moving_piston": 28,
    "copper_bulb": 29,
    "candle": 30,
    "cauldron": 31,
    "banner": 32,
    "skull": 33,
    "waterlogged_host": 34,
    "has_block_entity": 35,
    "iron_bars": 36,
    "wool": 37,
    "candle_cake": 38,
}

PUSH_REACTION_MAP = {
    "normal": "PushReaction::Normal",
    "destroy": "PushReaction::Destroy",
    "block": "PushReaction::Block",
    "ignore": "PushReaction::Ignore",
    "push_only": "PushReaction::PushOnly",
}

IRON_BARS_JAVA_CLASSES = {
    "IronBarsBlock",
    "StainedGlassPaneBlock",
    "WeatheringCopperBarsBlock",
}

INSTRUMENT_MAP = {
    "harp": "Instrument::Harp",
    "basedrum": "Instrument::Basedrum",
    "snare": "Instrument::Snare",
    "hat": "Instrument::Hat",
    "bass": "Instrument::Bass",
    "flute": "Instrument::Flute",
    "bell": "Instrument::Bell",
    "guitar": "Instrument::Guitar",
    "chime": "Instrument::Chime",
    "xylophone": "Instrument::Xylophone",
    "iron_xylophone": "Instrument::IronXylophone",
    "cow_bell": "Instrument::CowBell",
    "didgeridoo": "Instrument::Didgeridoo",
    "bit": "Instrument::Bit",
    "banjo": "Instrument::Banjo",
    "pling": "Instrument::Pling",
    "trumpet": "Instrument::Trumpet",
    "trumpet_exposed": "Instrument::TrumpetExposed",
    "trumpet_oxidized": "Instrument::TrumpetOxidized",
    "trumpet_weathered": "Instrument::TrumpetWeathered",
    "zombie": "Instrument::Zombie",
    "skeleton": "Instrument::Skeleton",
    "creeper": "Instrument::Creeper",
    "dragon": "Instrument::Dragon",
    "wither_skeleton": "Instrument::WitherSkeleton",
    "piglin": "Instrument::Piglin",
    "custom_head": "Instrument::CustomHead",
}


SUPPORTED_BLOCKS = {
    "minecraft:air",
    "minecraft:stone",
    "minecraft:granite",
    "minecraft:polished_granite",
    "minecraft:diorite",
    "minecraft:polished_diorite",
    "minecraft:andesite",
    "minecraft:polished_andesite",
    "minecraft:grass_block",
    "minecraft:dirt",
    "minecraft:coarse_dirt",
    "minecraft:podzol",
    "minecraft:cobblestone",
    "minecraft:oak_planks",
    "minecraft:spruce_planks",
    "minecraft:birch_planks",
    "minecraft:jungle_planks",
    "minecraft:acacia_planks",
    "minecraft:cherry_planks",
    "minecraft:dark_oak_planks",
    "minecraft:pale_oak_wood",
    "minecraft:pale_oak_planks",
    "minecraft:mangrove_planks",
    "minecraft:bamboo_planks",
    "minecraft:bamboo_mosaic",
    "minecraft:bedrock",
    "minecraft:water",
    "minecraft:lava",
    "minecraft:sand",
    "minecraft:red_sand",
    "minecraft:gravel",
    "minecraft:gold_ore",
    "minecraft:deepslate_gold_ore",
    "minecraft:iron_ore",
    "minecraft:deepslate_iron_ore",
    "minecraft:coal_ore",
    "minecraft:deepslate_coal_ore",
    "minecraft:nether_gold_ore",
    "minecraft:oak_log",
    "minecraft:spruce_log",
    "minecraft:birch_log",
    "minecraft:jungle_log",
    "minecraft:acacia_log",
    "minecraft:cherry_log",
    "minecraft:dark_oak_log",
    "minecraft:pale_oak_log",
    "minecraft:mangrove_log",
    "minecraft:mangrove_roots",
    "minecraft:muddy_mangrove_roots",
    "minecraft:bamboo_block",
    "minecraft:stripped_spruce_log",
    "minecraft:stripped_birch_log",
    "minecraft:stripped_jungle_log",
    "minecraft:stripped_acacia_log",
    "minecraft:stripped_cherry_log",
    "minecraft:stripped_dark_oak_log",
    "minecraft:stripped_pale_oak_log",
    "minecraft:stripped_oak_log",
    "minecraft:stripped_mangrove_log",
    "minecraft:stripped_bamboo_block",
    "minecraft:oak_wood",
    "minecraft:spruce_wood",
    "minecraft:birch_wood",
    "minecraft:jungle_wood",
    "minecraft:acacia_wood",
    "minecraft:cherry_wood",
    "minecraft:dark_oak_wood",
    "minecraft:mangrove_wood",
    "minecraft:stripped_oak_wood",
    "minecraft:stripped_spruce_wood",
    "minecraft:stripped_birch_wood",
    "minecraft:stripped_jungle_wood",
    "minecraft:stripped_acacia_wood",
    "minecraft:stripped_cherry_wood",
    "minecraft:stripped_dark_oak_wood",
    "minecraft:stripped_pale_oak_wood",
    "minecraft:stripped_mangrove_wood",
    "minecraft:glass",
    "minecraft:lapis_ore",
    "minecraft:deepslate_lapis_ore",
    "minecraft:lapis_block",
    "minecraft:sandstone",
    "minecraft:chiseled_sandstone",
    "minecraft:cut_sandstone",
    "minecraft:note_block",
    "minecraft:powered_rail",
    "minecraft:detector_rail",
    "minecraft:sticky_piston",
    "minecraft:piston",
    "minecraft:piston_head",
    "minecraft:white_wool",
    "minecraft:orange_wool",
    "minecraft:magenta_wool",
    "minecraft:light_blue_wool",
    "minecraft:yellow_wool",
    "minecraft:lime_wool",
    "minecraft:pink_wool",
    "minecraft:gray_wool",
    "minecraft:light_gray_wool",
    "minecraft:cyan_wool",
    "minecraft:purple_wool",
    "minecraft:blue_wool",
    "minecraft:brown_wool",
    "minecraft:green_wool",
    "minecraft:red_wool",
    "minecraft:black_wool",
    "minecraft:moving_piston",
    "minecraft:tnt",
    "minecraft:obsidian",
    "minecraft:rail",
    "minecraft:soul_soil",
    "minecraft:basalt",
    "minecraft:stone_bricks",
    "minecraft:oak_fence_gate",
    "minecraft:redstone_lamp",
    "minecraft:cobblestone_wall",
    "minecraft:redstone_block",
    "minecraft:activator_rail",
    "minecraft:white_terracotta",
    "minecraft:slime_block",
    "minecraft:white_carpet",
    "minecraft:orange_carpet",
    "minecraft:magenta_carpet",
    "minecraft:light_blue_carpet",
    "minecraft:yellow_carpet",
    "minecraft:lime_carpet",
    "minecraft:pink_carpet",
    "minecraft:gray_carpet",
    "minecraft:light_gray_carpet",
    "minecraft:cyan_carpet",
    "minecraft:purple_carpet",
    "minecraft:blue_carpet",
    "minecraft:brown_carpet",
    "minecraft:green_carpet",
    "minecraft:red_carpet",
    "minecraft:black_carpet",
    "minecraft:smooth_stone",
    "minecraft:birch_fence_gate",
    "minecraft:observer",
    "minecraft:dead_tube_coral_fan",
    "minecraft:dead_brain_coral_fan",
    "minecraft:dead_bubble_coral_fan",
    "minecraft:dead_fire_coral_fan",
    "minecraft:dead_horn_coral_fan",
    "minecraft:dead_tube_coral_wall_fan",
    "minecraft:dead_brain_coral_wall_fan",
    "minecraft:dead_bubble_coral_wall_fan",
    "minecraft:dead_fire_coral_wall_fan",
    "minecraft:dead_horn_coral_wall_fan",
    "minecraft:blue_ice",
    "minecraft:stone_brick_wall",
    "minecraft:honey_block",
    "minecraft:moss_block",
    # Audited and completed beyond the original 153:
    "minecraft:mycelium",
    "minecraft:budding_amethyst",
    "minecraft:copper_block",
    "minecraft:exposed_copper",
    "minecraft:weathered_copper",
    "minecraft:oxidized_copper",
    "minecraft:cut_copper",
    "minecraft:exposed_cut_copper",
    "minecraft:weathered_cut_copper",
    "minecraft:oxidized_cut_copper",
    "minecraft:chiseled_copper",
    "minecraft:exposed_chiseled_copper",
    "minecraft:weathered_chiseled_copper",
    "minecraft:oxidized_chiseled_copper",
    # Building-block families audited with placement / shape / fluid rules:
    "minecraft:crimson_planks",
    "minecraft:warped_planks",
    "minecraft:moss_carpet",
    "minecraft:mossy_cobblestone",
    "minecraft:mossy_stone_bricks",
    "minecraft:cracked_stone_bricks",
    "minecraft:chiseled_stone_bricks",
    "minecraft:packed_mud",
    "minecraft:mud_bricks",
    "minecraft:mud",
    "minecraft:rooted_dirt",
    "minecraft:resin_block",
    "minecraft:resin_bricks",
    "minecraft:chiseled_resin_bricks",
    "minecraft:nether_bricks",
    "minecraft:red_nether_bricks",
    "minecraft:chiseled_nether_bricks",
    "minecraft:cracked_nether_bricks",
    "minecraft:quartz_block",
    "minecraft:chiseled_quartz_block",
    "minecraft:quartz_bricks",
    "minecraft:smooth_quartz",
    "minecraft:prismarine",
    "minecraft:prismarine_bricks",
    "minecraft:dark_prismarine",
    "minecraft:red_sandstone",
    "minecraft:chiseled_red_sandstone",
    "minecraft:cut_red_sandstone",
    "minecraft:smooth_sandstone",
    "minecraft:smooth_red_sandstone",
    "minecraft:purpur_block",
    "minecraft:end_stone",
    "minecraft:end_stone_bricks",
    "minecraft:blackstone",
    "minecraft:polished_blackstone",
    "minecraft:polished_blackstone_bricks",
    "minecraft:cracked_polished_blackstone_bricks",
    "minecraft:chiseled_polished_blackstone",
    "minecraft:tuff",
    "minecraft:polished_tuff",
    "minecraft:chiseled_tuff",
    "minecraft:tuff_bricks",
    "minecraft:chiseled_tuff_bricks",
    "minecraft:calcite",
    "minecraft:cobbled_deepslate",
    "minecraft:polished_deepslate",
    "minecraft:deepslate_tiles",
    "minecraft:deepslate_bricks",
    "minecraft:chiseled_deepslate",
    "minecraft:cracked_deepslate_bricks",
    "minecraft:cracked_deepslate_tiles",
    "minecraft:smooth_basalt",
    "minecraft:dripstone_block",
    "minecraft:clay",
    "minecraft:netherrack",
    "minecraft:nether_wart_block",
    "minecraft:warped_wart_block",
    "minecraft:dried_kelp_block",
    "minecraft:honeycomb_block",
    "minecraft:amethyst_block",
    "minecraft:pale_moss_block",
    "minecraft:glowstone",
    "minecraft:sea_lantern",
    "minecraft:shroomlight",
    "minecraft:coal_block",
    "minecraft:diamond_block",
    "minecraft:emerald_block",
    "minecraft:netherite_block",
    "minecraft:raw_iron_block",
    "minecraft:raw_copper_block",
    "minecraft:raw_gold_block",
    "minecraft:dead_tube_coral_block",
    "minecraft:dead_brain_coral_block",
    "minecraft:dead_bubble_coral_block",
    "minecraft:dead_fire_coral_block",
    "minecraft:dead_horn_coral_block",
    "minecraft:waxed_copper_block",
    "minecraft:waxed_exposed_copper",
    "minecraft:waxed_weathered_copper",
    "minecraft:waxed_oxidized_copper",
    "minecraft:waxed_cut_copper",
    "minecraft:waxed_exposed_cut_copper",
    "minecraft:waxed_weathered_cut_copper",
    "minecraft:waxed_oxidized_cut_copper",
    "minecraft:waxed_chiseled_copper",
    "minecraft:waxed_exposed_chiseled_copper",
    "minecraft:waxed_weathered_chiseled_copper",
    "minecraft:waxed_oxidized_chiseled_copper",
    "minecraft:copper_grate",
    "minecraft:exposed_copper_grate",
    "minecraft:weathered_copper_grate",
    "minecraft:oxidized_copper_grate",
    "minecraft:waxed_copper_grate",
    "minecraft:waxed_exposed_copper_grate",
    "minecraft:waxed_weathered_copper_grate",
    "minecraft:waxed_oxidized_copper_grate",
    "minecraft:iron_bars",
    "minecraft:glass_pane",
    "minecraft:copper_bars",
    "minecraft:exposed_copper_bars",
    "minecraft:weathered_copper_bars",
    "minecraft:oxidized_copper_bars",
    "minecraft:waxed_copper_bars",
    "minecraft:waxed_exposed_copper_bars",
    "minecraft:waxed_weathered_copper_bars",
    "minecraft:waxed_oxidized_copper_bars",
    "minecraft:tinted_glass",
    "minecraft:terracotta",
    # Redstone, fire/portal, and container blocks audited and supported:
    "minecraft:dispenser",
    "minecraft:fire",
    "minecraft:soul_fire",
    "minecraft:chest",
    "minecraft:trapped_chest",
    "minecraft:copper_chest",
    "minecraft:exposed_copper_chest",
    "minecraft:weathered_copper_chest",
    "minecraft:oxidized_copper_chest",
    "minecraft:waxed_copper_chest",
    "minecraft:waxed_exposed_copper_chest",
    "minecraft:waxed_weathered_copper_chest",
    "minecraft:waxed_oxidized_copper_chest",
    "minecraft:redstone_wire",
    "minecraft:lever",
    "minecraft:redstone_torch",
    "minecraft:redstone_wall_torch",
    "minecraft:nether_portal",
    "minecraft:repeater",
    "minecraft:comparator",
    "minecraft:hopper",
    "minecraft:dropper",
    "minecraft:barrel",
    "minecraft:composter",
    "minecraft:target",
    # Audited and completed in sponge_turtle_misc:
    "minecraft:sponge",
    "minecraft:wet_sponge",
    "minecraft:turtle_egg",
    "minecraft:pale_moss_carpet",
    "minecraft:glow_lichen",
    "minecraft:frogspawn",
    "minecraft:sniffer_egg",
    "minecraft:dried_ghast",
    # Batch 5 修补：以下 23 个方块在更早的批次里是**手工**标成 supported=true 的
    # （furnace 族的 3 个、brewing_stand、enchanting_table、frosted_ice，以及
    # 17 个 shulker_box），但从未写进本集合。重跑 generator 会让它们的
    # supported 退回 false，而 `terrain_codec.cpp::parseBlockStates` 对
    # supported=false 的调色板项直接判定整段"unsupported block state"并拒绝整块
    # ——已经存盘、含这些方块的区块会变得**无法读取**。
    # 这里把它们补进集合，使重跑 generator 后的 supported=true 集合是改动前集合的
    # **超集**（校验脚本见 docs/batch5-storage-block-entities.md）。
    "minecraft:furnace",
    "minecraft:smoker",
    "minecraft:blast_furnace",
    "minecraft:brewing_stand",
    "minecraft:enchanting_table",
    "minecraft:frosted_ice",
    "minecraft:shulker_box",
    "minecraft:white_shulker_box",
    "minecraft:orange_shulker_box",
    "minecraft:magenta_shulker_box",
    "minecraft:light_blue_shulker_box",
    "minecraft:yellow_shulker_box",
    "minecraft:lime_shulker_box",
    "minecraft:pink_shulker_box",
    "minecraft:gray_shulker_box",
    "minecraft:light_gray_shulker_box",
    "minecraft:cyan_shulker_box",
    "minecraft:purple_shulker_box",
    "minecraft:blue_shulker_box",
    "minecraft:brown_shulker_box",
    "minecraft:green_shulker_box",
    "minecraft:red_shulker_box",
    "minecraft:black_shulker_box",
    # Audited 26.1 promotions (behavior coverage audit):
    # Plain Block (no server overrides in Java; loot/tool/POI/piston verified):
    "minecraft:gold_block",
    "minecraft:iron_block",
    "minecraft:bricks",
    "minecraft:bookshelf",
    "minecraft:snow_block",
    "minecraft:melon",
    "minecraft:packed_ice",
    "minecraft:fletching_table",
    "minecraft:ancient_debris",
    "minecraft:lodestone",
    "minecraft:gilded_blackstone",
    "minecraft:reinforced_deepslate",
    # AirBlock variants (zero server overrides; air_like/NBT normalization):
    "minecraft:cave_air",
    "minecraft:void_air",
    # Simple verified single-override / waterlogged / entityInside blocks:
    "minecraft:crying_obsidian",
    "minecraft:soul_sand",
    "minecraft:structure_void",
    "minecraft:heavy_core",
    "minecraft:cobweb",
    "minecraft:pumpkin",
    # Remaining DropExperienceBlock ores (block_drops.cpp oreExperienceRange):
    "minecraft:diamond_ore",
    "minecraft:deepslate_diamond_ore",
    "minecraft:emerald_ore",
    "minecraft:deepslate_emerald_ore",
    "minecraft:nether_quartz_ore",
    "minecraft:copper_ore",
    "minecraft:deepslate_copper_ore",
    # InfestedBlock (block_drops.cpp infestedSpawnAfterBreak + Silverfish AI):
    "minecraft:infested_stone",
    "minecraft:infested_cobblestone",
    "minecraft:infested_stone_bricks",
    "minecraft:infested_mossy_stone_bricks",
    "minecraft:infested_cracked_stone_bricks",
    "minecraft:infested_chiseled_stone_bricks",
    # Workstations / station menus & functional BlockEntity blocks:
    "minecraft:crafting_table",
    "minecraft:cartography_table",
    "minecraft:smithing_table",
    "minecraft:loom",
    "minecraft:stonecutter",
    "minecraft:grindstone",
    "minecraft:anvil",
    "minecraft:chipped_anvil",
    "minecraft:damaged_anvil",
    "minecraft:beacon",
    "minecraft:crafter",
    # End portals (EndPortalBlock / EndGatewayBlock + portal.cpp + BEs):
    "minecraft:end_portal",
    "minecraft:end_gateway",
    # Active sculk blocks (SculkSensor/CalibratedSculkSensor/Shrieker/Catalyst BEs + GameEvent):
    "minecraft:sculk_sensor",
    "minecraft:calibrated_sculk_sensor",
    "minecraft:sculk_shrieker",
    "minecraft:sculk_catalyst",
    # DaylightDetector / Conduit / Vault (complete BEs + interaction + signal/waterlog):
    "minecraft:daylight_detector",
    "minecraft:conduit",
    "minecraft:vault",
}

SUPPORTED_CLASS_FLAGS = {
    "slab",
    "stairs",
    "wall",
    "fence",
    "fence_gate",
    "rotated_pillar",
    "button",
    "pressure_plate",
    "copper_bulb",
}

DYED_COLORS = (
    "white",
    "orange",
    "magenta",
    "light_blue",
    "yellow",
    "lime",
    "pink",
    "gray",
    "light_gray",
    "cyan",
    "purple",
    "blue",
    "brown",
    "green",
    "red",
    "black",
)


# Waves 1-5 verified promotions (+455 blocks -> 1,149 / 1,168 supported;
# 19 blocks remain honestly unsupported with explicit // TODOs).
WAVE_1_TO_5_PROMOTED_BLOCKS = {
    "minecraft:acacia_door",
    "minecraft:acacia_hanging_sign",
    "minecraft:acacia_leaves",
    "minecraft:acacia_sapling",
    "minecraft:acacia_shelf",
    "minecraft:acacia_sign",
    "minecraft:acacia_trapdoor",
    "minecraft:acacia_wall_hanging_sign",
    "minecraft:acacia_wall_sign",
    "minecraft:allium",
    "minecraft:amethyst_cluster",
    "minecraft:attached_melon_stem",
    "minecraft:attached_pumpkin_stem",
    "minecraft:azalea",
    "minecraft:azalea_leaves",
    "minecraft:azure_bluet",
    "minecraft:bamboo",
    "minecraft:bamboo_door",
    "minecraft:bamboo_hanging_sign",
    "minecraft:bamboo_sapling",
    "minecraft:bamboo_shelf",
    "minecraft:bamboo_sign",
    "minecraft:bamboo_trapdoor",
    "minecraft:bamboo_wall_hanging_sign",
    "minecraft:bamboo_wall_sign",
    "minecraft:barrier",
    "minecraft:bee_nest",
    "minecraft:beehive",
    "minecraft:beetroots",
    "minecraft:bell",
    "minecraft:big_dripleaf",
    "minecraft:big_dripleaf_stem",
    "minecraft:birch_door",
    "minecraft:birch_hanging_sign",
    "minecraft:birch_leaves",
    "minecraft:birch_sapling",
    "minecraft:birch_shelf",
    "minecraft:birch_sign",
    "minecraft:birch_trapdoor",
    "minecraft:birch_wall_hanging_sign",
    "minecraft:birch_wall_sign",
    "minecraft:black_banner",
    "minecraft:black_bed",
    "minecraft:black_candle",
    "minecraft:black_candle_cake",
    "minecraft:black_concrete_powder",
    "minecraft:black_wall_banner",
    "minecraft:blue_banner",
    "minecraft:blue_bed",
    "minecraft:blue_candle",
    "minecraft:blue_candle_cake",
    "minecraft:blue_concrete_powder",
    "minecraft:blue_orchid",
    "minecraft:blue_wall_banner",
    "minecraft:brain_coral",
    "minecraft:brain_coral_block",
    "minecraft:brain_coral_fan",
    "minecraft:brain_coral_wall_fan",
    "minecraft:brown_banner",
    "minecraft:brown_bed",
    "minecraft:brown_candle",
    "minecraft:brown_candle_cake",
    "minecraft:brown_concrete_powder",
    "minecraft:brown_mushroom_block",
    "minecraft:brown_wall_banner",
    "minecraft:bubble_column",
    "minecraft:bubble_coral",
    "minecraft:bubble_coral_block",
    "minecraft:bubble_coral_fan",
    "minecraft:bubble_coral_wall_fan",
    "minecraft:bush",
    "minecraft:cactus",
    "minecraft:cactus_flower",
    "minecraft:cake",
    "minecraft:campfire",
    "minecraft:candle",
    "minecraft:candle_cake",
    "minecraft:carrots",
    "minecraft:cauldron",
    "minecraft:cave_vines",
    "minecraft:cave_vines_plant",
    "minecraft:chain_command_block",
    "minecraft:cherry_door",
    "minecraft:cherry_hanging_sign",
    "minecraft:cherry_leaves",
    "minecraft:cherry_sapling",
    "minecraft:cherry_shelf",
    "minecraft:cherry_sign",
    "minecraft:cherry_trapdoor",
    "minecraft:cherry_wall_hanging_sign",
    "minecraft:cherry_wall_sign",
    "minecraft:chiseled_bookshelf",
    "minecraft:chorus_flower",
    "minecraft:chorus_plant",
    "minecraft:closed_eyeblossom",
    "minecraft:cocoa",
    "minecraft:command_block",
    "minecraft:copper_door",
    "minecraft:copper_lantern",
    "minecraft:copper_torch",
    "minecraft:copper_trapdoor",
    "minecraft:copper_wall_torch",
    "minecraft:cornflower",
    "minecraft:creaking_heart",
    "minecraft:creeper_head",
    "minecraft:creeper_wall_head",
    "minecraft:crimson_door",
    "minecraft:crimson_hanging_sign",
    "minecraft:crimson_roots",
    "minecraft:crimson_shelf",
    "minecraft:crimson_sign",
    "minecraft:crimson_trapdoor",
    "minecraft:crimson_wall_hanging_sign",
    "minecraft:crimson_wall_sign",
    "minecraft:cyan_banner",
    "minecraft:cyan_bed",
    "minecraft:cyan_candle",
    "minecraft:cyan_candle_cake",
    "minecraft:cyan_concrete_powder",
    "minecraft:cyan_wall_banner",
    "minecraft:dandelion",
    "minecraft:dark_oak_door",
    "minecraft:dark_oak_hanging_sign",
    "minecraft:dark_oak_leaves",
    "minecraft:dark_oak_sapling",
    "minecraft:dark_oak_shelf",
    "minecraft:dark_oak_sign",
    "minecraft:dark_oak_trapdoor",
    "minecraft:dark_oak_wall_hanging_sign",
    "minecraft:dark_oak_wall_sign",
    "minecraft:dead_brain_coral",
    "minecraft:dead_bubble_coral",
    "minecraft:dead_bush",
    "minecraft:dead_fire_coral",
    "minecraft:dead_horn_coral",
    "minecraft:dead_tube_coral",
    "minecraft:decorated_pot",
    "minecraft:dirt_path",
    "minecraft:dragon_head",
    "minecraft:dragon_wall_head",
    "minecraft:end_portal_frame",
    "minecraft:end_rod",
    "minecraft:ender_chest",
    "minecraft:exposed_copper_door",
    "minecraft:exposed_copper_golem_statue",
    "minecraft:exposed_copper_lantern",
    "minecraft:exposed_copper_trapdoor",
    "minecraft:exposed_lightning_rod",
    "minecraft:farmland",
    "minecraft:fern",
    "minecraft:fire_coral",
    "minecraft:fire_coral_block",
    "minecraft:fire_coral_fan",
    "minecraft:fire_coral_wall_fan",
    "minecraft:firefly_bush",
    "minecraft:flower_pot",
    "minecraft:flowering_azalea",
    "minecraft:flowering_azalea_leaves",
    "minecraft:golden_dandelion",
    "minecraft:gray_banner",
    "minecraft:gray_bed",
    "minecraft:gray_candle",
    "minecraft:gray_candle_cake",
    "minecraft:gray_concrete_powder",
    "minecraft:gray_wall_banner",
    "minecraft:green_banner",
    "minecraft:green_bed",
    "minecraft:green_candle",
    "minecraft:green_candle_cake",
    "minecraft:green_concrete_powder",
    "minecraft:green_wall_banner",
    "minecraft:hanging_roots",
    "minecraft:horn_coral",
    "minecraft:horn_coral_block",
    "minecraft:horn_coral_fan",
    "minecraft:horn_coral_wall_fan",
    "minecraft:infested_deepslate",
    "minecraft:iron_door",
    "minecraft:iron_trapdoor",
    "minecraft:jigsaw",
    "minecraft:jukebox",
    "minecraft:jungle_door",
    "minecraft:jungle_hanging_sign",
    "minecraft:jungle_leaves",
    "minecraft:jungle_sapling",
    "minecraft:jungle_shelf",
    "minecraft:jungle_sign",
    "minecraft:jungle_trapdoor",
    "minecraft:jungle_wall_hanging_sign",
    "minecraft:jungle_wall_sign",
    "minecraft:kelp",
    "minecraft:kelp_plant",
    "minecraft:ladder",
    "minecraft:lantern",
    "minecraft:large_amethyst_bud",
    "minecraft:large_fern",
    "minecraft:lava_cauldron",
    "minecraft:leaf_litter",
    "minecraft:lectern",
    "minecraft:light_blue_banner",
    "minecraft:light_blue_bed",
    "minecraft:light_blue_candle",
    "minecraft:light_blue_candle_cake",
    "minecraft:light_blue_concrete_powder",
    "minecraft:light_blue_wall_banner",
    "minecraft:light_gray_banner",
    "minecraft:light_gray_bed",
    "minecraft:light_gray_candle",
    "minecraft:light_gray_candle_cake",
    "minecraft:light_gray_concrete_powder",
    "minecraft:light_gray_wall_banner",
    "minecraft:lightning_rod",
    "minecraft:lilac",
    "minecraft:lily_of_the_valley",
    "minecraft:lily_pad",
    "minecraft:lime_banner",
    "minecraft:lime_bed",
    "minecraft:lime_candle",
    "minecraft:lime_candle_cake",
    "minecraft:lime_concrete_powder",
    "minecraft:lime_wall_banner",
    "minecraft:magenta_banner",
    "minecraft:magenta_bed",
    "minecraft:magenta_candle",
    "minecraft:magenta_candle_cake",
    "minecraft:magenta_concrete_powder",
    "minecraft:magenta_wall_banner",
    "minecraft:mangrove_door",
    "minecraft:mangrove_hanging_sign",
    "minecraft:mangrove_leaves",
    "minecraft:mangrove_propagule",
    "minecraft:mangrove_shelf",
    "minecraft:mangrove_sign",
    "minecraft:mangrove_trapdoor",
    "minecraft:mangrove_wall_hanging_sign",
    "minecraft:mangrove_wall_sign",
    "minecraft:medium_amethyst_bud",
    "minecraft:mushroom_stem",
    "minecraft:nether_sprouts",
    "minecraft:nether_wart",
    "minecraft:oak_door",
    "minecraft:oak_hanging_sign",
    "minecraft:oak_leaves",
    "minecraft:oak_sapling",
    "minecraft:oak_shelf",
    "minecraft:oak_sign",
    "minecraft:oak_trapdoor",
    "minecraft:oak_wall_hanging_sign",
    "minecraft:oak_wall_sign",
    "minecraft:open_eyeblossom",
    "minecraft:orange_banner",
    "minecraft:orange_bed",
    "minecraft:orange_candle",
    "minecraft:orange_candle_cake",
    "minecraft:orange_concrete_powder",
    "minecraft:orange_tulip",
    "minecraft:orange_wall_banner",
    "minecraft:oxeye_daisy",
    "minecraft:oxidized_copper_door",
    "minecraft:oxidized_copper_golem_statue",
    "minecraft:oxidized_copper_lantern",
    "minecraft:oxidized_copper_trapdoor",
    "minecraft:oxidized_lightning_rod",
    "minecraft:pale_hanging_moss",
    "minecraft:pale_oak_door",
    "minecraft:pale_oak_hanging_sign",
    "minecraft:pale_oak_leaves",
    "minecraft:pale_oak_sapling",
    "minecraft:pale_oak_shelf",
    "minecraft:pale_oak_sign",
    "minecraft:pale_oak_trapdoor",
    "minecraft:pale_oak_wall_hanging_sign",
    "minecraft:pale_oak_wall_sign",
    "minecraft:peony",
    "minecraft:piglin_head",
    "minecraft:piglin_wall_head",
    "minecraft:pink_banner",
    "minecraft:pink_bed",
    "minecraft:pink_candle",
    "minecraft:pink_candle_cake",
    "minecraft:pink_concrete_powder",
    "minecraft:pink_petals",
    "minecraft:pink_tulip",
    "minecraft:pink_wall_banner",
    "minecraft:pitcher_crop",
    "minecraft:pitcher_plant",
    "minecraft:player_head",
    "minecraft:player_wall_head",
    "minecraft:pointed_dripstone",
    "minecraft:poppy",
    "minecraft:potatoes",
    "minecraft:potted_acacia_sapling",
    "minecraft:potted_allium",
    "minecraft:potted_azalea_bush",
    "minecraft:potted_azure_bluet",
    "minecraft:potted_bamboo",
    "minecraft:potted_birch_sapling",
    "minecraft:potted_blue_orchid",
    "minecraft:potted_brown_mushroom",
    "minecraft:potted_cactus",
    "minecraft:potted_cherry_sapling",
    "minecraft:potted_closed_eyeblossom",
    "minecraft:potted_cornflower",
    "minecraft:potted_crimson_fungus",
    "minecraft:potted_crimson_roots",
    "minecraft:potted_dandelion",
    "minecraft:potted_dark_oak_sapling",
    "minecraft:potted_dead_bush",
    "minecraft:potted_fern",
    "minecraft:potted_flowering_azalea_bush",
    "minecraft:potted_golden_dandelion",
    "minecraft:potted_jungle_sapling",
    "minecraft:potted_lily_of_the_valley",
    "minecraft:potted_mangrove_propagule",
    "minecraft:potted_oak_sapling",
    "minecraft:potted_open_eyeblossom",
    "minecraft:potted_orange_tulip",
    "minecraft:potted_oxeye_daisy",
    "minecraft:potted_pale_oak_sapling",
    "minecraft:potted_pink_tulip",
    "minecraft:potted_poppy",
    "minecraft:potted_red_mushroom",
    "minecraft:potted_red_tulip",
    "minecraft:potted_spruce_sapling",
    "minecraft:potted_torchflower",
    "minecraft:potted_warped_fungus",
    "minecraft:potted_warped_roots",
    "minecraft:potted_white_tulip",
    "minecraft:potted_wither_rose",
    "minecraft:powder_snow",
    "minecraft:powder_snow_cauldron",
    "minecraft:purple_banner",
    "minecraft:purple_bed",
    "minecraft:purple_candle",
    "minecraft:purple_candle_cake",
    "minecraft:purple_concrete_powder",
    "minecraft:purple_wall_banner",
    "minecraft:red_banner",
    "minecraft:red_bed",
    "minecraft:red_candle",
    "minecraft:red_candle_cake",
    "minecraft:red_concrete_powder",
    "minecraft:red_mushroom_block",
    "minecraft:red_tulip",
    "minecraft:red_wall_banner",
    "minecraft:repeating_command_block",
    "minecraft:resin_clump",
    "minecraft:rose_bush",
    "minecraft:scaffolding",
    "minecraft:sculk",
    "minecraft:sculk_vein",
    "minecraft:sea_pickle",
    "minecraft:seagrass",
    "minecraft:short_dry_grass",
    "minecraft:short_grass",
    "minecraft:skeleton_skull",
    "minecraft:skeleton_wall_skull",
    "minecraft:small_amethyst_bud",
    "minecraft:small_dripleaf",
    "minecraft:snow",
    "minecraft:soul_campfire",
    "minecraft:soul_lantern",
    "minecraft:soul_torch",
    "minecraft:soul_wall_torch",
    "minecraft:spawner",
    "minecraft:spore_blossom",
    "minecraft:spruce_door",
    "minecraft:spruce_hanging_sign",
    "minecraft:spruce_leaves",
    "minecraft:spruce_sapling",
    "minecraft:spruce_shelf",
    "minecraft:spruce_sign",
    "minecraft:spruce_trapdoor",
    "minecraft:spruce_wall_hanging_sign",
    "minecraft:spruce_wall_sign",
    "minecraft:structure_block",
    "minecraft:sugar_cane",
    "minecraft:sunflower",
    "minecraft:suspicious_gravel",
    "minecraft:suspicious_sand",
    "minecraft:sweet_berry_bush",
    "minecraft:tall_dry_grass",
    "minecraft:tall_grass",
    "minecraft:tall_seagrass",
    "minecraft:test_block",
    "minecraft:test_instance_block",
    "minecraft:torch",
    "minecraft:torchflower",
    "minecraft:torchflower_crop",
    "minecraft:trial_spawner",
    "minecraft:tripwire_hook",
    "minecraft:tube_coral",
    "minecraft:tube_coral_block",
    "minecraft:tube_coral_fan",
    "minecraft:tube_coral_wall_fan",
    "minecraft:twisting_vines",
    "minecraft:twisting_vines_plant",
    "minecraft:vine",
    "minecraft:wall_torch",
    "minecraft:warped_door",
    "minecraft:warped_hanging_sign",
    "minecraft:warped_roots",
    "minecraft:warped_shelf",
    "minecraft:warped_sign",
    "minecraft:warped_trapdoor",
    "minecraft:warped_wall_hanging_sign",
    "minecraft:warped_wall_sign",
    "minecraft:water_cauldron",
    "minecraft:waxed_copper_door",
    "minecraft:waxed_copper_golem_statue",
    "minecraft:waxed_copper_lantern",
    "minecraft:waxed_copper_trapdoor",
    "minecraft:waxed_exposed_copper_door",
    "minecraft:waxed_exposed_copper_golem_statue",
    "minecraft:waxed_exposed_copper_lantern",
    "minecraft:waxed_exposed_copper_trapdoor",
    "minecraft:waxed_exposed_lightning_rod",
    "minecraft:waxed_lightning_rod",
    "minecraft:waxed_oxidized_copper_door",
    "minecraft:waxed_oxidized_copper_golem_statue",
    "minecraft:waxed_oxidized_copper_lantern",
    "minecraft:waxed_oxidized_copper_trapdoor",
    "minecraft:waxed_oxidized_lightning_rod",
    "minecraft:waxed_weathered_copper_door",
    "minecraft:waxed_weathered_copper_golem_statue",
    "minecraft:waxed_weathered_copper_lantern",
    "minecraft:waxed_weathered_copper_trapdoor",
    "minecraft:waxed_weathered_lightning_rod",
    "minecraft:weathered_copper_door",
    "minecraft:weathered_copper_golem_statue",
    "minecraft:weathered_copper_lantern",
    "minecraft:weathered_copper_trapdoor",
    "minecraft:weathered_lightning_rod",
    "minecraft:weeping_vines",
    "minecraft:weeping_vines_plant",
    "minecraft:wheat",
    "minecraft:white_banner",
    "minecraft:white_bed",
    "minecraft:white_candle",
    "minecraft:white_candle_cake",
    "minecraft:white_concrete_powder",
    "minecraft:white_tulip",
    "minecraft:white_wall_banner",
    "minecraft:wildflowers",
    "minecraft:wither_rose",
    "minecraft:wither_skeleton_skull",
    "minecraft:wither_skeleton_wall_skull",
    "minecraft:yellow_banner",
    "minecraft:yellow_bed",
    "minecraft:yellow_candle",
    "minecraft:yellow_candle_cake",
    "minecraft:yellow_concrete_powder",
    "minecraft:yellow_wall_banner",
    "minecraft:zombie_head",
    "minecraft:zombie_wall_head",
}

# Final 19 verified promotions (TODO Waves A & B -> 1,168 / 1,168 = 100% supported!).
FINAL_19_PROMOTED_BLOCKS = {
    "minecraft:brown_mushroom",
    "minecraft:carved_pumpkin",
    "minecraft:copper_golem_statue",
    "minecraft:crimson_fungus",
    "minecraft:crimson_nylium",
    "minecraft:deepslate_redstone_ore",
    "minecraft:dragon_egg",
    "minecraft:ice",
    "minecraft:jack_o_lantern",
    "minecraft:light",
    "minecraft:magma_block",
    "minecraft:melon_stem",
    "minecraft:pumpkin_stem",
    "minecraft:red_mushroom",
    "minecraft:redstone_ore",
    "minecraft:respawn_anchor",
    "minecraft:tripwire",
    "minecraft:warped_fungus",
    "minecraft:warped_nylium",
}

def extract_currently_supported(basics_lines: list[str]) -> set[str]:
    supported = set(SUPPORTED_BLOCKS) | WAVE_1_TO_5_PROMOTED_BLOCKS | FINAL_19_PROMOTED_BLOCKS
    for color in DYED_COLORS:
        supported.add(f"minecraft:{color}_stained_glass")
        supported.add(f"minecraft:{color}_stained_glass_pane")
        supported.add(f"minecraft:{color}_terracotta")
        supported.add(f"minecraft:{color}_glazed_terracotta")
        supported.add(f"minecraft:{color}_concrete")
    for row in basics_lines:
        cols = row.split("\t")
        mc_name = cols[1]
        flags = set(cols[14].split(",")) if cols[14] else set()
        if flags & SUPPORTED_CLASS_FLAGS:
            supported.add(mc_name)
    return supported


def cpp_ident(mc_name: str) -> str:
    assert mc_name.startswith("minecraft:")
    return mc_name[len("minecraft:") :].upper()


def fmt_float(text: str) -> str:
    if "." not in text and "e" not in text and "E" not in text:
        return text + ".0f"
    return text + "f"


def main() -> None:
    basics_lines = BASICS_TSV.read_text(encoding="utf-8").splitlines()
    inventory_lines = INVENTORY_TSV.read_text(encoding="utf-8").splitlines()
    supported_set = extract_currently_supported(basics_lines)
    state_basics_lines = STATES_TSV.read_text(encoding="utf-8").splitlines()
    proto_state_lines = PROTOCOL_STATES_TSV.read_text(encoding="utf-8").splitlines()

    assert len(state_basics_lines) == len(proto_state_lines) == 29873
    assert len(basics_lines) == len(inventory_lines) == 1168

    block_entity_blocks: set[str] = set()
    iron_bars_blocks: set[str] = set()
    candle_cake_blocks: set[str] = set()
    for inv_row in inventory_lines:
        inv_cols = inv_row.split("\t")
        if int(inv_cols[6]) > 0:
            block_entity_blocks.add(inv_cols[1])
        java_simple_name = inv_cols[2].rsplit(".", 1)[-1]
        if java_simple_name in IRON_BARS_JAVA_CLASSES:
            iron_bars_blocks.add(inv_cols[1])
        if java_simple_name == "CandleCakeBlock":
            candle_cake_blocks.add(inv_cols[1])

    # Map (block_name, sorted_prop_tuple) -> (rand_tick, blocks_motion, conductor, col_shape, out_shape)
    state_lookup: dict[tuple[str, tuple[tuple[str, str], ...]], tuple[int, int, int, str, str]] = {}
    for p_line, b_line in zip(proto_state_lines, state_basics_lines):
        _, b_name, p_str = p_line.split("\t")
        _, rt, bm, cond, col_s, out_s = b_line.split("\t")
        if p_str:
            kv = tuple(sorted(tuple(item.split("=", 1)) for item in p_str.split(",")))
        else:
            kv = ()
        state_lookup[(b_name, kv)] = (int(rt), int(bm), int(cond), col_s, out_s)

    decl_out: list[str] = ["// Auto-generated by scripts/generate_blocks_data.py. Do not edit manually."]
    reg_out: list[str] = ["// Auto-generated by scripts/generate_blocks_data.py. Do not edit manually."]

    shape_pool: dict[str, int] = {"": 0}
    shape_boxes: list[str] = []
    shape_spans: list[tuple[int, int]] = [(0, 0)]

    def intern_shape(shape_str: str) -> int:
        if shape_str in shape_pool:
            return shape_pool[shape_str]
        boxes = shape_str.split(";")
        offset = len(shape_boxes)
        for b in boxes:
            shape_boxes.append(b)
        idx = len(shape_spans)
        shape_spans.append((offset, len(boxes)))
        shape_pool[shape_str] = idx
        return idx

    cpp_state_rows: list[tuple[int, int, int]] = []

    for row in basics_lines:
        cols = row.split("\t")
        (
            _bid,
            mc_name,
            hardness,
            res,
            friction,
            speed,
            push,
            conductor,
            liquid,
            liq_container,
            force_solid,
            replaceable,
            ignited,
            instrument,
            flags_str,
            props_str,
        ) = cols
        ident = cpp_ident(mc_name)
        decl_out.append(f"extern const Block {ident};")

        is_sup = mc_name in supported_set
        # Blocks.COBWEB has .forceSolidOn() in 26.1 (Blocks.java:626)
        if mc_name == "minecraft:cobweb":
            force_solid = "1"

        flag_mask = 0
        if flags_str:
            for fl in flags_str.split(","):
                flag_mask |= 1 << FLAG_MAP[fl]
        if mc_name in block_entity_blocks:
            flag_mask |= 1 << FLAG_MAP["has_block_entity"]
        if mc_name in iron_bars_blocks:
            flag_mask |= 1 << FLAG_MAP["iron_bars"]
        if mc_name.endswith("_wool"):
            flag_mask |= 1 << FLAG_MAP["wool"]
        if mc_name in candle_cake_blocks:
            flag_mask |= 1 << FLAG_MAP["candle_cake"]

        inst_cpp = INSTRUMENT_MAP[instrument]
        push_cpp = PUSH_REACTION_MAP[push]
        meta_cpp = (
            f"BlockMetadata{{{fmt_float(hardness)}, {'true' if conductor == '1' else 'false'}, "
            f"{push_cpp}, {'true' if is_sup else 'false'}, {fmt_float(friction)}, {fmt_float(speed)}, "
            f"{fmt_float(res)}, {'true' if liquid == '1' else 'false'}, "
            f"{'true' if force_solid == '1' else 'false'}, "
            f"{'true' if liq_container == '1' else 'false'}, "
            f"{'true' if replaceable == '1' else 'false'}, "
            f"{'true' if ignited == '1' else 'false'}, "
            f"{inst_cpp}, 0x{flag_mask:x}ULL}}"
        )

        parsed_props: list[tuple[str, list[str], str]] = []
        if props_str:
            for p in props_str.split(";"):
                pname, pvals, pdef = p.split("=")
                parsed_props.append((pname, pvals.split("|"), pdef))

        # Sort by property name to match C++ StateDefinition::StateDefinition
        sorted_props = sorted(parsed_props, key=lambda x: x[0])

        if sorted_props:
            prop_decls = []
            for pname, vals, pdef in sorted_props:
                vals_cpp = ", ".join(f'"{v}"' for v in vals)
                prop_decls.append(f'Property{{"{pname}", {{{vals_cpp}}}, "{pdef}"}}')
            reg_out.append(
                f'const Block {ident}{{"{mc_name}", {meta_cpp},\n'
                f'    StateDefinition{{{{{", ".join(prop_decls)}}}}}}};'
            )
        else:
            reg_out.append(f'const Block {ident}{{"{mc_name}", {meta_cpp}}};')

        # Emit state rows in exact C++ StateDefinition variant order
        if sorted_props:
            value_lists = [[(pname, v) for v in vals] for pname, vals, _ in sorted_props]
            for combo in itertools.product(*value_lists):
                kv = tuple(combo)  # already sorted by pname
                rt, bm, cond, col_s, out_s = state_lookup[(mc_name, kv)]
                col_id = intern_shape(col_s)
                out_id = intern_shape(out_s)
                sflags = (rt & 1) | ((bm & 1) << 1) | ((cond & 1) << 2)
                cpp_state_rows.append((col_id, out_id, sflags))
        else:
            rt, bm, cond, col_s, out_s = state_lookup[(mc_name, ())]
            col_id = intern_shape(col_s)
            out_id = intern_shape(out_s)
            sflags = (rt & 1) | ((bm & 1) << 1) | ((cond & 1) << 2)
            cpp_state_rows.append((col_id, out_id, sflags))

    assert len(cpp_state_rows) == 29873

    shapes_out: list[str] = [
        "// Auto-generated by scripts/generate_blocks_data.py. Do not edit manually.",
        "struct ShapeSpan { std::uint16_t offset; std::uint16_t count; };",
        "struct StateBasicInfo { std::uint16_t collisionShape; std::uint16_t outlineShape; std::uint8_t flags; };",
        "inline constexpr ShapeBox kBlockShapeBoxes[] = {",
    ]
    for b in shape_boxes:
        shapes_out.append(f"  {{{b}}},")
    shapes_out.append("};")
    shapes_out.append("inline constexpr ShapeSpan kBlockShapeSpans[] = {")
    for off, cnt in shape_spans:
        shapes_out.append(f"  {{{off}u, {cnt}u}},")
    shapes_out.append("};")
    shapes_out.append("inline constexpr StateBasicInfo kStateBasicInfo[] = {")
    for col_id, out_id, sflags in cpp_state_rows:
        shapes_out.append(f"  {{{col_id}u, {out_id}u, {sflags}u}},")
    shapes_out.append("};")

    DECL_INC.write_text("\n".join(decl_out) + "\n", encoding="utf-8")
    REG_INC.write_text("\n".join(reg_out) + "\n", encoding="utf-8")
    SHAPES_INC.write_text("\n".join(shapes_out) + "\n", encoding="utf-8")
    print(f"Generated {len(basics_lines)} blocks, {len(cpp_state_rows)} states, {len(shape_spans)} unique shapes ({len(shape_boxes)} boxes)")


if __name__ == "__main__":
    main()
