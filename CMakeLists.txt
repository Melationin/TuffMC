cmake_minimum_required(VERSION 3.24)
project(tuff VERSION 0.1.0 LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(TUFF_USE_PCH "Use precompiled headers to accelerate compilation" ON)
option(TUFF_FAST_TEST_COMPILE "Compile test driver TUs with -O0 (MSVC /Od) in non-Debug builds while keeping libraries optimized" ON)
option(TUFF_UNITY_BUILD "Enable CMake Unity Build for core libraries to speed up cold/CI builds" OFF)
set(TUFF_UNITY_BATCH_SIZE 8 CACHE STRING "Number of source files per Unity Build batch")
set(TUFF_RELEASE_OPT_LEVEL "O3" CACHE STRING "Optimization level for Release builds on GCC/Clang (O2 or O3)")
set_property(CACHE TUFF_RELEASE_OPT_LEVEL PROPERTY STRINGS O2 O3)
if(NOT MSVC)
  if(TUFF_RELEASE_OPT_LEVEL STREQUAL "O2")
    string(REGEX REPLACE "(^| )-O3( |$)" "\\1-O2\\2" CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE}")
    string(REGEX REPLACE "(^| )-O3( |$)" "\\1-O2\\2" CMAKE_C_FLAGS_RELEASE "${CMAKE_C_FLAGS_RELEASE}")
  elseif(TUFF_RELEASE_OPT_LEVEL STREQUAL "O3")
    string(REGEX REPLACE "(^| )-O2( |$)" "\\1-O3\\2" CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE}")
    string(REGEX REPLACE "(^| )-O2( |$)" "\\1-O3\\2" CMAKE_C_FLAGS_RELEASE "${CMAKE_C_FLAGS_RELEASE}")
  else()
    message(FATAL_ERROR "TUFF_RELEASE_OPT_LEVEL must be O2 or O3 (got: ${TUFF_RELEASE_OPT_LEVEL})")
  endif()
endif()
option(TUFF_USE_FAST_LINKER "Use mold/lld/gold fast linker when available" ON)
option(TUFF_USE_CCACHE "Use sccache or ccache compiler launcher when available" ON)
set(TUFF_MAX_WORLD_HEIGHT 384 CACHE STRING "Compile-time maximum world height in blocks (multiple of 16, 16..1024)")
if(NOT TUFF_MAX_WORLD_HEIGHT MATCHES "^[0-9]+$")
  message(FATAL_ERROR "TUFF_MAX_WORLD_HEIGHT must be a positive integer (got: ${TUFF_MAX_WORLD_HEIGHT})")
endif()
math(EXPR _tuff_max_h_mod "${TUFF_MAX_WORLD_HEIGHT} % 16")
if(TUFF_MAX_WORLD_HEIGHT LESS 16 OR TUFF_MAX_WORLD_HEIGHT GREATER 1024 OR NOT _tuff_max_h_mod EQUAL 0)
  message(FATAL_ERROR "TUFF_MAX_WORLD_HEIGHT must be a multiple of 16 in 16..1024 (got: ${TUFF_MAX_WORLD_HEIGHT})")
endif()
message(STATUS "TuffMC max world height: ${TUFF_MAX_WORLD_HEIGHT} (${TUFF_MAX_WORLD_HEIGHT}/16 sections)")
option(BUILD_TESTING "Build TuffMC test suite" OFF)
option(TUFF_BUILD_TESTS "Build TuffMC test suite (alias for BUILD_TESTING)" OFF)
if(TUFF_BUILD_TESTS)
  set(BUILD_TESTING ON)
endif()

if(TUFF_USE_CCACHE AND NOT CMAKE_CXX_COMPILER_LAUNCHER)
  find_program(TUFF_CCACHE_PROGRAM NAMES sccache ccache)
  if(TUFF_CCACHE_PROGRAM)
    set(CMAKE_C_COMPILER_LAUNCHER "${TUFF_CCACHE_PROGRAM}")
    set(CMAKE_CXX_COMPILER_LAUNCHER "${TUFF_CCACHE_PROGRAM}")
    message(STATUS "TuffMC compiler cache: ${TUFF_CCACHE_PROGRAM}")
  endif()
endif()

if(TUFF_USE_FAST_LINKER AND NOT MSVC AND NOT APPLE)
  include(CheckLinkerFlag)
  foreach(_tuff_ld IN ITEMS mold lld gold)
    check_linker_flag(CXX "-fuse-ld=${_tuff_ld}" TUFF_HAS_LD_${_tuff_ld})
    if(TUFF_HAS_LD_${_tuff_ld})
      add_link_options("-fuse-ld=${_tuff_ld}")
      message(STATUS "TuffMC linker: ${_tuff_ld}")
      break()
    endif()
  endforeach()
endif()
if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/assets/protocol775/manifest.json"
   OR NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/assets/loot26_1/manifest.json"
   OR NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/assets/worldgen26_1/noise_settings/overworld.json")
  message(WARNING
    "TuffMC vanilla 26.1 assets are not extracted yet. Run:\n"
    "  python3 scripts/extract_assets.py --server-jar /path/to/minecraft_server_26.1.jar\n"
    "before running tuff_server, worldgen, or the full CTest suite.")
endif()
find_package(Threads REQUIRED)
set(TUFF_ALLOCATOR "jemalloc" CACHE STRING "Allocation backend: jemalloc or system")
set_property(CACHE TUFF_ALLOCATOR PROPERTY STRINGS jemalloc system)
option(TUFF_FETCH_ZLIB "Fetch pinned zlib if not installed" ON)
if(MSVC)
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()
find_package(ZLIB QUIET)
if(NOT ZLIB_FOUND)
  if(NOT TUFF_FETCH_ZLIB)
    message(FATAL_ERROR "zlib required; provide ZLIB_ROOT or enable TUFF_FETCH_ZLIB")
  endif()
  include(FetchContent)
  set(ZLIB_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/zlib-github.tar.gz")
    set(zlib_url "${CMAKE_CURRENT_SOURCE_DIR}/third_party/zlib-github.tar.gz")
  else()
    set(zlib_url "https://github.com/madler/zlib/archive/refs/tags/v1.3.1.tar.gz")
  endif()
  FetchContent_Declare(zlib URL "${zlib_url}" URL_HASH SHA256=17e88863f3600672ab49182f217281b6fc4d3c762bde361935e436a95214d05c DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
  FetchContent_MakeAvailable(zlib)
  add_library(ZLIB::ZLIB ALIAS zlibstatic)
  target_include_directories(zlibstatic PUBLIC "${zlib_SOURCE_DIR}" "${zlib_BINARY_DIR}")
endif()
add_library(tuff_allocator OBJECT src/core/allocator.cpp)
target_include_directories(tuff_allocator PUBLIC include)
if(TUFF_ALLOCATOR STREQUAL "jemalloc")
  find_path(JEMALLOC_INCLUDE_DIR jemalloc/jemalloc.h)
  find_library(JEMALLOC_LIBRARY NAMES jemalloc jemalloc_s)
  if(NOT JEMALLOC_INCLUDE_DIR OR NOT JEMALLOC_LIBRARY)
    message(FATAL_ERROR "Default jemalloc backend requires jemalloc. Set CMAKE_PREFIX_PATH to its installation, or explicitly use -DTUFF_ALLOCATOR=system for comparisons.")
  endif()
  target_compile_definitions(tuff_allocator PUBLIC TUFF_USE_JEMALLOC)
  target_include_directories(tuff_allocator PUBLIC "${JEMALLOC_INCLUDE_DIR}")
  target_link_libraries(tuff_allocator PUBLIC "${JEMALLOC_LIBRARY}")
  if(WIN32)
    # jemalloc's generated Windows header defaults to dllimport even fo
    # vcpkg's static package; its documented override is JEMALLOC_EXPORT.
    target_compile_definitions(tuff_allocator PUBLIC JEMALLOC_EXPORT=)
    target_link_libraries(tuff_allocator PUBLIC psapi)
  endif()
elseif(NOT TUFF_ALLOCATOR STREQUAL "system")
  message(FATAL_ERROR "Unknown allocator: ${TUFF_ALLOCATOR}")
endif()
add_library(tuff_block_data STATIC
  src/world/block/state.cpp
  src/world/block/blocks.cpp
  src/world/block/block_state_info.cpp
  src/world/light/optical.cpp
  src/core/nbt.cpp
)
set_source_files_properties(src/world/light/optical.cpp PROPERTIES
  OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/generated/light_metadata.inc;${CMAKE_CURRENT_SOURCE_DIR}/src/generated/light_occlusion.inc")
set_source_files_properties(src/world/block/blocks.cpp PROPERTIES
  OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/generated/blocks_registry.inc"
  SKIP_PRECOMPILE_HEADERS ON)
set_source_files_properties(src/world/block/block_state_info.cpp PROPERTIES
  OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/generated/block_shapes.inc")
target_include_directories(tuff_block_data PUBLIC include PRIVATE src)
target_include_directories(tuff_block_data SYSTEM PUBLIC vendor vendor/lz4)
target_compile_definitions(tuff_block_data PUBLIC TUFF_MAX_WORLD_HEIGHT=${TUFF_MAX_WORLD_HEIGHT})
target_link_libraries(tuff_block_data PUBLIC ZLIB::ZLIB Threads::Threads)
set_target_properties(tuff_block_data PROPERTIES DISABLE_PRECOMPILE_HEADERS ON)
if(MSVC)
  target_compile_options(tuff_block_data PRIVATE /W4 /utf-8)
else()
  target_compile_options(tuff_block_data PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_library(tuff_item_data STATIC
  src/world/item/items.cpp
  src/world/item/items_registry.cpp
)
set_source_files_properties(src/world/item/items.cpp PROPERTIES
  OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/include/tuff/world/item/items_decl.inc")
set_source_files_properties(src/world/item/items_registry.cpp PROPERTIES
  OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/include/tuff/world/item/items_decl.inc;${CMAKE_CURRENT_SOURCE_DIR}/src/generated/items_registry.inc"
  SKIP_PRECOMPILE_HEADERS ON)
target_include_directories(tuff_item_data PUBLIC include PRIVATE src)
target_link_libraries(tuff_item_data PUBLIC tuff_block_data)
set_target_properties(tuff_item_data PROPERTIES DISABLE_PRECOMPILE_HEADERS ON)
if(MSVC)
  target_compile_options(tuff_item_data PRIVATE /W4 /utf-8)
else()
  target_compile_options(tuff_item_data PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_library(tuff_scheduling STATIC
  src/simulation/scheduled_tick.cpp
  src/simulation/block_event.cpp
)
target_include_directories(tuff_scheduling PUBLIC include)
target_link_libraries(tuff_scheduling PUBLIC tuff_block_data)
set_target_properties(tuff_scheduling PROPERTIES DISABLE_PRECOMPILE_HEADERS ON)
if(MSVC)
  target_compile_options(tuff_scheduling PRIVATE /W4 /utf-8)
else()
  target_compile_options(tuff_scheduling PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_library(tuff_simulation STATIC
  src/core/geometry.cpp
  src/simulation/block_mutation.cpp
  src/simulation/collision_kernel.cpp
  src/simulation/container_inventory.cpp
  src/simulation/entity_spatial_index.cpp
  src/simulation/entity_tick_pass.cpp
  src/simulation/fire_core.cpp
  src/simulation/fixed_grid_world.cpp
  src/simulation/fixed_grid_world_64.cpp
  src/simulation/fluid_flow_core.cpp
  src/simulation/neighbor_updater.cpp
  src/simulation/rail_core.cpp
  src/simulation/shapes_core.cpp
  src/simulation/simple_entity_kernels.cpp
  src/world/block/block_transform.cpp
  src/world/block/block_transform_overrides.cpp
  src/world/block/copper_family.cpp
  src/world/fluid/fluid.cpp
)
target_include_directories(tuff_simulation PUBLIC include PRIVATE src)
target_link_libraries(tuff_simulation PUBLIC tuff_scheduling tuff_item_data)
set_target_properties(tuff_simulation PROPERTIES DISABLE_PRECOMPILE_HEADERS ON)
if(MSVC)
  target_compile_options(tuff_simulation PRIVATE /W4 /utf-8)
else()
  target_compile_options(tuff_simulation PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_library(tuff_core
  src/core/tag_registry.cpp
  src/world/biome/biome_registry.cpp
  src/world/chunk/chunk_section.cpp
  src/world/block/block_tags.cpp
  src/world/gameplay_bindings.cpp
  src/world/item/items_gameplay.cpp
  src/world/item/item_nbt_codec.cpp
  src/world/item/item_tags.cpp
  src/world/item/item_use.cpp
  src/world/item/bundle.cpp
  src/world/item/item_combat_use.cpp
  src/world/item/item_special_use.cpp
  src/world/item/enchantment.cpp
  src/world/item/potion.cpp
  src/world/item/potion_brewing.cpp
  src/world/item/recipe.cpp
  src/world/block/random_tick.cpp
  src/world/fluid/fluid_flow.cpp
  src/world/fluid/fluid_random_tick.cpp
  src/world/light/chunk_input.cpp
  src/world/light/snapshot.cpp
  src/world/light/common.cpp
  src/world/light/block_light_engine.cpp
  src/world/light/sky_light_engine.cpp
  src/world/light/service.cpp
  src/core/periodic_cleanup.cpp
  src/world/level/dimension.cpp
  src/world/level/poi.cpp
  src/world/level/collision_context.cpp
  src/world/level/portal.cpp
  src/world/level/server_worlds.cpp
  src/world/level/tickets.cpp
  src/world/chunk/heightmap.cpp
  src/world/level/types.cpp
  src/world/level/level_ticks.cpp
  src/world/level/chunk_storage.cpp
  src/world/level/chunk_map.cpp
  src/world/level/block_updates.cpp
  src/world/level/random_tick_world.cpp
  src/world/level/world_tick.cpp
  src/world/level/level_effects.cpp
  src/world/level/weather.cpp
  src/world/level/world_border.cpp
  src/world/level/datapack_state.cpp
  src/world/level/map_data.cpp
  src/world/level/advancement_system.cpp
  src/world/level/stats_counter.cpp
  src/world/level/recipe_book.cpp
  src/world/level/gameevent/game_event.cpp
  src/world/level/gameevent/vibration_system.cpp
  src/world/block/block_behaviours.cpp
  src/world/block/blocks/aquatic_blocks.cpp
  src/world/block/blocks/building_blocks.cpp
  src/world/block/blocks/crop_and_stem_blocks.cpp
  src/world/block/blocks/decor_and_furniture_blocks.cpp
  src/world/block/blocks/dripstone_and_crystal_blocks.cpp
  src/world/block/blocks/fire_block.cpp
  src/world/block/blocks/growing_plant_blocks.cpp
  src/world/block/blocks/mechanism_and_misc_blocks.cpp
  src/world/block/blocks/plant_and_flora_blocks.cpp
  src/world/block/blocks/sculk_blocks.cpp
  src/world/block/blocks/sign_and_copper_blocks.cpp
  src/world/block/block_leaves.cpp
  src/world/block/block_eyeblossom.cpp
  src/world/block/block_drops.cpp
  src/world/block/bonemeal.cpp
  src/world/block/entity_behaviours.cpp
  src/world/block/interaction_behaviours.cpp
  src/world/entity/entity_type_registry.cpp
  src/world/entity/entity_data.cpp
  src/world/entity/entity_base.cpp
  src/world/entity/area_effect_cloud.cpp
  src/world/entity/inside_block_effects.cpp
  src/world/entity/item/item_entity.cpp
  src/world/entity/item/primed_tnt.cpp
  src/world/entity/item/falling_block.cpp
  src/world/entity/item/experience_orb.cpp
  src/world/entity/projectile/projectile.cpp
  src/world/entity/projectile/thrown_potion.cpp
  src/world/entity/projectile/fireballs.cpp
  src/world/entity/projectile/shulker_bullet.cpp
  src/world/entity/vehicle/boat.cpp
  src/world/entity/vehicle/minecart.cpp
  src/world/entity/decoration/hanging.cpp
  src/world/entity/decoration/display_entities.cpp
  src/world/entity/decoration/end_crystal.cpp
  src/world/entity/decoration/armor_stand.cpp
  src/world/entity/living_entity.cpp
  src/world/entity/mob.cpp
  src/world/entity/mob/pathfinder_mob.cpp
  src/world/entity/mob/ageable_mob.cpp
  src/world/entity/mob/livestock.cpp
  src/world/entity/mob/bee.cpp
  src/world/entity/mob/water_animal.cpp
  src/world/entity/mob/npc.cpp
  src/world/entity/npc/merchant_offers.cpp
  src/world/entity/ai/gossip/gossip_container.cpp
  src/world/entity/ai/brain/villager_schedule.cpp
  src/world/entity/mob/villager.cpp
  src/world/entity/mob/villager_ai.cpp
  src/world/entity/mob/monster.cpp
  src/world/entity/mob/overworld_monsters.cpp
  src/world/entity/mob/aquatic_mobs.cpp
  src/world/entity/mob/flying_and_witch.cpp
  src/world/entity/mob/tamable_and_pets.cpp
  src/world/entity/mob/wave2_animals.cpp
  src/world/entity/mob/golems.cpp
  src/world/entity/mob/nether_mobs.cpp
  src/world/entity/mob/piglin_bartering.cpp
  src/world/entity/mob/piglin.cpp
  src/world/entity/mob/piglin_ai.cpp
  src/world/entity/mob/end_mobs.cpp
  src/world/entity/mob/slime.cpp
  src/world/entity/mob/neutral_mob.cpp
  src/world/entity/mob/wither.cpp
  src/world/entity/mob/warden.cpp
  src/world/entity/mob/breeze.cpp
  src/world/entity/mob/creaking.cpp
  src/world/entity/mob/allay.cpp
  src/world/entity/mob/sniffer.cpp
  src/world/entity/mob/tadpole_and_nautilus.cpp
  src/world/entity/mob/equine.cpp
  src/world/entity/mob/happy_ghast.cpp
  src/world/entity/mob/illagers.cpp
  src/world/entity/mob/ender_dragon.cpp
  src/world/level/raid.cpp
  src/world/level/end_dragon_fight.cpp
  src/world/entity/ai/pathfinder/binary_heap.cpp
  src/world/entity/ai/pathfinder/node.cpp
  src/world/entity/ai/pathfinder/node_evaluator.cpp
  src/world/entity/ai/pathfinder/path.cpp
  src/world/entity/ai/pathfinder/path_finder.cpp
  src/world/entity/ai/pathfinder/path_type.cpp
  src/world/entity/ai/pathfinder/walk_node_evaluator.cpp
  src/world/entity/ai/pathfinder/swim_node_evaluator.cpp
  src/world/entity/ai/control/body_rotation_control.cpp
  src/world/entity/ai/control/jump_control.cpp
  src/world/entity/ai/control/look_control.cpp
  src/world/entity/ai/control/move_control.cpp
  src/world/entity/ai/control/smooth_swimming_move_control.cpp
  src/world/entity/ai/navigation/path_navigation.cpp
  src/world/entity/ai/navigation/ground_path_navigation.cpp
  src/world/entity/ai/navigation/wall_climber_navigation.cpp
  src/world/entity/ai/navigation/water_bound_path_navigation.cpp
  src/world/entity/ai/util/random_pos.cpp
  src/world/entity/ai/goal/goal.cpp
  src/world/entity/ai/goal/goal_selector.cpp
  src/world/entity/ai/goal/common_goals.cpp
  src/world/entity/ai/goal/combat_goals.cpp
  src/world/entity/ai/goal/target_goals.cpp
  src/world/entity/ai/goal/animal_goals.cpp
  src/world/entity/ai/goal/ranged_and_special_goals.cpp
  src/world/entity/ai/goal/water_goals.cpp
  src/world/entity/ai/sensing/sensing.cpp
  src/world/entity/ai/brain/brain.cpp
  src/world/entity/player.cpp
  src/world/entity/entity_codec_general.cpp
  src/world/entity/entity_section_manager.cpp
  src/world/entity/player_spatial_grid.cpp
  src/world/entity/world_entities.cpp
  src/world/entity/explosion.cpp
  src/world/block/rail.cpp
  src/world/block/entity/block_entity.cpp
  src/world/block/entity/piston.cpp
  src/world/block/entity/containers.cpp
  src/world/block/entity/storage_entities.cpp
  src/world/block/entity/storage_entities_ticks_trial_vault.cpp
  src/world/block/entity/storage_entities_interactions.cpp
  src/world/block/entity/storage_entities_structure_jigsaw.cpp
  src/world/block/entity/sculk_entities.cpp
  src/world/block/entity/test_block_entities.cpp
  src/world/block/redstone/signal.cpp
  src/world/block/redstone/wire.cpp
  src/world/block/redstone/torch.cpp
  src/world/block/redstone/diode.cpp
  src/world/block/redstone/controls.cpp
  src/world/block/redstone/consumers.cpp
  src/core/shapes.cpp
  src/core/json.cpp
  src/core/asset_locator.cpp
  src/world/level/saved_data.cpp
  src/world/level/player_data_storage.cpp
  src/world/storage/world_layout.cpp
  src/world/storage/world_compat.cpp
  src/world/storage/world_upgrader.cpp
  src/world/chunk/data_fixer.cpp
  src/world/chunk/atomic_journal.cpp
  src/world/chunk/storage.cpp
  src/world/chunk/region.cpp
  src/world/chunk/terrain_codec.cpp
  src/world/entity/entity_codec.cpp
  src/world/level/chunk_lifecycle.cpp
  src/world/level/chunk_manager/lifecycle.cpp
  src/world/level/chunk_manager/residency_persistence.cpp
  src/world/levelgen/chunk_status.cpp
  src/world/levelgen/proto_chunk.cpp
  src/world/levelgen/chunk_generator.cpp
  src/world/levelgen/generator_factory.cpp
  src/world/levelgen/worldgen_scheduler.cpp
  src/world/levelgen/random_source.cpp
  src/world/levelgen/noise.cpp
  src/world/levelgen/density_function.cpp
  src/world/levelgen/noise_router.cpp
  src/world/levelgen/climate.cpp
  src/world/levelgen/biome_source.cpp
  src/world/levelgen/aquifer.cpp
  src/world/levelgen/noise_chunk.cpp
  src/world/levelgen/surface_rules.cpp
  src/world/levelgen/value_providers.cpp
  src/world/levelgen/carver.cpp
  src/world/levelgen/structure.cpp
  src/world/levelgen/structure_pieces_common.cpp
  src/world/levelgen/structures/surface_structures.cpp
  src/world/levelgen/structures/dungeon_structures.cpp
  src/world/levelgen/structures/monument_structure.cpp
  src/world/levelgen/structures/mansion_endcity_structures.cpp
  src/world/levelgen/jigsaw.cpp
  src/world/levelgen/feature.cpp
  src/world/levelgen/feature_extra.cpp
  src/world/levelgen/tree_feature.cpp
  src/world/levelgen/noise_chunk_generator.cpp
  src/world/level/spawning/spawn_placement.cpp
  src/world/level/spawning/mobs_at.cpp
  src/world/level/spawning/natural_spawner.cpp
  src/world/level/spawning/custom_spawners.cpp
  src/world/loot/random_sequences.cpp
  src/world/loot/loot_context.cpp
  src/world/loot/number_provider.cpp
  src/world/loot/loot_table.cpp
  src/world/loot/loot_table_registry.cpp
  src/world/chunk/litematic.cpp
  src/world/scores/boss_bar.cpp
  src/world/scores/scoreboard.cpp
  src/commands/string_reader.cpp
  src/commands/command_arguments.cpp
  src/commands/command_arguments_nbt_and_types.cpp
  src/commands/command_dispatcher.cpp
  src/commands/command.cpp
  src/commands/builtin/world_commands.cpp
  src/commands/builtin/entity_and_execute_commands.cpp
  src/commands/builtin/world_border_and_pack_commands.cpp
  src/commands/builtin/scoreboard_and_data_commands.cpp
  src/commands/builtin/scoreboard_and_team_commands.cpp
  src/commands/builtin/attribute_bossbar_misc_commands.cpp
  vendor/lz4/lz4.c
  vendor/lz4/xxhash.c
  vendor/yyjson/yyjson.c)
if(MSVC)
  set_source_files_properties(src/world/storage/world_compat.cpp PROPERTIES COMPILE_OPTIONS "/FImap")
endif()
# Static registry tables (1,168 Block + 1,506 Item global constructors, zero
# hot-path runtime methods): compiling at -O0 avoids GCC/Clang quadratic/cubic
# optimizer passes on the giant static-init function (~180s -> ~12s) with zero
# runtime hot-path cost.
set_source_files_properties(
  src/world/block/blocks.cpp
  src/world/item/items_registry.cpp
  PROPERTIES COMPILE_OPTIONS "$<IF:$<CXX_COMPILER_ID:MSVC>,/Od,-O0>")
set_source_files_properties(
  vendor/lz4/lz4.c
  vendor/lz4/xxhash.c
  vendor/yyjson/yyjson.c
  PROPERTIES SKIP_PRECOMPILE_HEADERS ON)
set_source_files_properties(
  vendor/yyjson/yyjson.c
  PROPERTIES COMPILE_OPTIONS "$<IF:$<C_COMPILER_ID:MSVC>,/W0,-w>")
set_source_files_properties(src/core/tag_registry.cpp PROPERTIES
  OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/generated/vanilla_tags_data.inc")
target_include_directories(tuff_core PUBLIC include PRIVATE src)
target_include_directories(tuff_core SYSTEM PUBLIC vendor vendor/lz4)
target_compile_definitions(tuff_core
  PUBLIC TUFF_MAX_WORLD_HEIGHT=${TUFF_MAX_WORLD_HEIGHT}
  PRIVATE
    TUFF_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/assets"
    TUFF_ASSETS_DIR_DEFAULT="${CMAKE_CURRENT_SOURCE_DIR}/assets")
target_link_libraries(tuff_core PUBLIC tuff_simulation tuff_scheduling tuff_item_data tuff_block_data ZLIB::ZLIB Threads::Threads)
if(MSVC)
  target_compile_options(tuff_core PRIVATE /W4 /utf-8)
else()
  target_compile_options(tuff_core PRIVATE -Wall -Wextra -Wpedantic)
endif()
if(TUFF_USE_PCH)
  target_precompile_headers(tuff_core PRIVATE
    $<$<COMPILE_LANGUAGE:CXX>:<algorithm>>
    $<$<COMPILE_LANGUAGE:CXX>:<array>>
    $<$<COMPILE_LANGUAGE:CXX>:<chrono>>
    $<$<COMPILE_LANGUAGE:CXX>:<cmath>>
    $<$<COMPILE_LANGUAGE:CXX>:<cstdint>>
    $<$<COMPILE_LANGUAGE:CXX>:<filesystem>>
    $<$<COMPILE_LANGUAGE:CXX>:<functional>>
    $<$<COMPILE_LANGUAGE:CXX>:<limits>>
    $<$<COMPILE_LANGUAGE:CXX>:<map>>
    $<$<COMPILE_LANGUAGE:CXX>:<memory>>
    $<$<COMPILE_LANGUAGE:CXX>:<optional>>
    $<$<COMPILE_LANGUAGE:CXX>:<span>>
    $<$<COMPILE_LANGUAGE:CXX>:<string>>
    $<$<COMPILE_LANGUAGE:CXX>:<string_view>>
    $<$<COMPILE_LANGUAGE:CXX>:<unordered_map>>
    $<$<COMPILE_LANGUAGE:CXX>:<utility>>
    $<$<COMPILE_LANGUAGE:CXX>:<vector>>
    $<$<COMPILE_LANGUAGE:CXX>:<fstream>>
    $<$<COMPILE_LANGUAGE:CXX>:<numbers>>
    $<$<COMPILE_LANGUAGE:CXX>:<set>>
    $<$<COMPILE_LANGUAGE:CXX>:<sstream>>
    $<$<COMPILE_LANGUAGE:CXX>:<stdexcept>>
    $<$<COMPILE_LANGUAGE:CXX>:<parallel_hashmap/phmap.h>>
    $<$<COMPILE_LANGUAGE:CXX>:<tuff/core/nbt.hpp>>
    $<$<COMPILE_LANGUAGE:CXX>:<tuff/world/block/block.hpp>>
    $<$<COMPILE_LANGUAGE:CXX>:<tuff/world/level/engine_types.hpp>>
    $<$<COMPILE_LANGUAGE:CXX>:<tuff/world/item/item.hpp>>
    $<$<COMPILE_LANGUAGE:CXX>:<tuff/world/entity/entity_base.hpp>>
    $<$<COMPILE_LANGUAGE:CXX>:<tuff/world/entity/living_entity.hpp>>
    $<$<COMPILE_LANGUAGE:CXX>:<tuff/world/entity/player.hpp>>
    $<$<COMPILE_LANGUAGE:CXX>:<tuff/world/entity/mob_base.hpp>>
    $<$<COMPILE_LANGUAGE:CXX>:<tuff/world/level/world.hpp>>
  )
endif()
option(TUFF_BUILD_TOOLS "Build offline CLI and world utility tools (tuff_cli, tuff_create_test_world, tuff_fill_tnt)" OFF)
if(TUFF_BUILD_TOOLS)
  add_executable(tuff_cli src/main.cpp)
  target_link_libraries(tuff_cli PRIVATE tuff_core tuff_allocator)
  add_executable(tuff_fill_tnt tools/fill_tnt_cube.cpp)
  target_link_libraries(tuff_fill_tnt PRIVATE tuff_core tuff_allocator)
endif()
if(TUFF_BUILD_TOOLS OR BUILD_TESTING)
  add_executable(tuff_create_test_world tools/create_test_world.cpp)
  target_link_libraries(tuff_create_test_world PRIVATE tuff_core tuff_allocator)
  if(MSVC)
    target_compile_options(tuff_create_test_world PRIVATE /W4 /utf-8)
  else()
    target_compile_options(tuff_create_test_world PRIVATE -Wall -Wextra -Wpedantic)
  endif()
endif()
option(TUFF_BUILD_BENCHMARKS "Build offline tick benchmarks" OFF)
option(TUFF_BENCHMARK_COUNT_ALLOCATIONS "Count global new allocations in the tick benchmark" OFF)
if(TUFF_BUILD_BENCHMARKS)
  add_executable(tuff_tick_benchmark benchmarks/tick_benchmark.cpp)
  target_link_libraries(tuff_tick_benchmark PRIVATE tuff_core)
  add_executable(tuff_world_eater_grid_benchmark benchmarks/world_eater_grid_benchmark.cpp)
  target_link_libraries(tuff_world_eater_grid_benchmark PRIVATE tuff_core tuff_allocator)
  add_executable(tuff_fluid_perf_benchmark benchmarks/fluid_perf_benchmark.cpp)
  target_link_libraries(tuff_fluid_perf_benchmark PRIVATE tuff_core tuff_allocator)
  add_executable(tuff_block_light_benchmark benchmarks/block_light_benchmark.cpp)
  target_link_libraries(tuff_block_light_benchmark PRIVATE tuff_core tuff_allocator)
  add_executable(tuff_random_tick_benchmark benchmarks/random_tick_benchmark.cpp)
  target_link_libraries(tuff_random_tick_benchmark PRIVATE tuff_core tuff_allocator)
  add_executable(worldgen_throughput_benchmark benchmarks/worldgen_throughput_benchmark.cpp)
  target_link_libraries(worldgen_throughput_benchmark PRIVATE tuff_core tuff_allocator)
  add_executable(tuff_player_roam_benchmark benchmarks/player_roam_benchmark.cpp)
  target_link_libraries(tuff_player_roam_benchmark PRIVATE tuff_core tuff_allocator)
  # S-6: runtime natural-spawn cost (dark-room plate fixture, 1 player steady state
  # and the no-player zero-cost regression). Offline, no protocol, no save files.
  add_executable(natural_spawn_benchmark benchmarks/natural_spawn_benchmark.cpp)
  target_link_libraries(natural_spawn_benchmark PRIVATE tuff_core tuff_allocator)
  add_executable(tuff_storage_codec_benchmark benchmarks/storage_codec_benchmark.cpp)
  target_link_libraries(tuff_storage_codec_benchmark PRIVATE tuff_core tuff_allocator)
  if(MSVC)
    target_compile_options(tuff_storage_codec_benchmark PRIVATE /W4 /utf-8)
  else()
    target_compile_options(tuff_storage_codec_benchmark PRIVATE -Wall -Wextra -Wpedantic)
  endif()
  add_executable(tuff_creeper_cramming_benchmark benchmarks/creeper_cramming_benchmark.cpp)
  target_link_libraries(tuff_creeper_cramming_benchmark PRIVATE tuff_core tuff_allocator)
  if(MSVC)
    target_compile_options(tuff_creeper_cramming_benchmark PRIVATE /W4 /utf-8)
  else()
    target_compile_options(tuff_creeper_cramming_benchmark PRIVATE -Wall -Wextra -Wpedantic)
  endif()
  if(TUFF_BENCHMARK_COUNT_ALLOCATIONS)
    add_library(tuff_counted_allocator OBJECT src/core/allocator.cpp)
    target_include_directories(tuff_counted_allocator PUBLIC include)
    target_compile_definitions(tuff_counted_allocator PUBLIC TUFF_COUNT_ALLOCATIONS)
    if(TUFF_ALLOCATOR STREQUAL "jemalloc")
      target_compile_definitions(tuff_counted_allocator PUBLIC TUFF_USE_JEMALLOC)
      target_include_directories(tuff_counted_allocator PUBLIC "${JEMALLOC_INCLUDE_DIR}")
      target_link_libraries(tuff_counted_allocator PUBLIC "${JEMALLOC_LIBRARY}")
      if(WIN32)
        target_compile_definitions(tuff_counted_allocator PUBLIC JEMALLOC_EXPORT=)
        target_link_libraries(tuff_counted_allocator PUBLIC psapi)
      endif()
    endif()
    target_link_libraries(tuff_tick_benchmark PRIVATE tuff_counted_allocator)
  else()
    target_link_libraries(tuff_tick_benchmark PRIVATE tuff_allocator)
  endif()
endif()
option(TUFF_BUILD_CLIENT "Build the lightweight Windows OpenGL debug client" OFF)
if(WIN32 AND TUFF_BUILD_CLIENT)
  add_executable(tuff_client WIN32 src/client/client_win32.cpp)
  target_include_directories(tuff_client PRIVATE src)
  target_compile_definitions(tuff_client PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN TUFF_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/assets")
  target_link_libraries(tuff_client PRIVATE tuff_core tuff_allocator opengl32 gdi32 user32 shell32 ole32 windowscodecs)
  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/assets/textures/block")
    add_custom_command(TARGET tuff_client POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_directory
      "${CMAKE_CURRENT_SOURCE_DIR}/assets" "$<TARGET_FILE_DIR:tuff_client>/assets")
  endif()
  if(MSVC)
    target_compile_options(tuff_client PRIVATE /W4 /utf-8)
  elseif(MINGW)
    target_link_options(tuff_client PRIVATE -municode)
  endif()
endif()
option(TUFF_BUILD_VK_CLIENT "Build the Vulkan 1.3 GPU-driven world renderer" OFF)
if(WIN32 AND TUFF_BUILD_VK_CLIENT)
  if(DEFINED ENV{VULKAN_SDK} AND EXISTS "$ENV{VULKAN_SDK}/Include/vulkan/vulkan.h")
    set(TUFF_VULKAN_SDK "$ENV{VULKAN_SDK}")
  elseif(EXISTS "D:/VulkanSDK/1.4.321.1/Include/vulkan/vulkan.h")
    set(TUFF_VULKAN_SDK "D:/VulkanSDK/1.4.321.1")
  else()
    message(FATAL_ERROR "Vulkan SDK not found. Set VULKAN_SDK or install to D:/VulkanSDK/1.4.321.1.")
  endif()
  file(TO_CMAKE_PATH "${TUFF_VULKAN_SDK}" TUFF_VULKAN_SDK)
  find_program(TUFF_GLSLC_EXECUTABLE NAMES glslc HINTS "${TUFF_VULKAN_SDK}/Bin" REQUIRED)

  include(FetchContent)
  FetchContent_Declare(
    imgui
    URL "https://github.com/ocornut/imgui/archive/refs/tags/v1.91.8.tar.gz"
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  )
  FetchContent_MakeAvailable(imgui)

  set(TUFF_VK_IMGUI_SOURCES
    "${imgui_SOURCE_DIR}/imgui.cpp"
    "${imgui_SOURCE_DIR}/imgui_draw.cpp"
    "${imgui_SOURCE_DIR}/imgui_tables.cpp"
    "${imgui_SOURCE_DIR}/imgui_widgets.cpp"
    "${imgui_SOURCE_DIR}/backends/imgui_impl_win32.cpp"
    "${imgui_SOURCE_DIR}/backends/imgui_impl_vulkan.cpp"
  )

  add_executable(tuff_vk_client
    src/vk_client/main.cpp
    src/vk_client/win32_window.cpp
    src/vk_client/assets.cpp
    src/vk_client/model_baker.cpp
    src/vk_client/entity_mesher.cpp
    src/vk_client/world_source.cpp
    src/vk_client/schematic_loader.cpp
    src/vk_client/vma_impl.cpp
    src/vk_client/vk_renderer.cpp
    src/vk_client/headless_snapshot.cpp
    src/vk_client/cpu_snapshot.cpp
    src/vk_client/svg_exporter.cpp
    src/core/nbt.cpp
    src/world/chunk/region.cpp
    vendor/lz4/lz4.c
    vendor/lz4/xxhash.c
    ${TUFF_VK_IMGUI_SOURCES}
  )
  target_include_directories(tuff_vk_client PRIVATE include src)
  target_include_directories(tuff_vk_client SYSTEM PRIVATE
    vendor
    vendor/lz4
    "${TUFF_VULKAN_SDK}/Include"
    "${imgui_SOURCE_DIR}"
    "${imgui_SOURCE_DIR}/backends"
  )
  target_compile_definitions(tuff_vk_client PRIVATE
    UNICODE
    _UNICODE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    VK_USE_PLATFORM_WIN32_KHR
    TUFF_MAX_WORLD_HEIGHT=${TUFF_MAX_WORLD_HEIGHT}
    TUFF_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/assets"
  )
  target_link_libraries(tuff_vk_client PRIVATE
    ZLIB::ZLIB
    Threads::Threads
    tuff_allocator
    "${TUFF_VULKAN_SDK}/Lib/vulkan-1.lib"
    user32
    gdi32
    shell32
    ole32
    comdlg32
    windowscodecs
    psapi
  )
  if(EXISTS "C:/vcpkg/vcpkg/installed/x64-windows-static/include/zlib-ng.h" AND
     EXISTS "C:/vcpkg/vcpkg/installed/x64-windows-static/lib/zlibstatic-ng.lib")
    target_include_directories(tuff_vk_client SYSTEM PRIVATE "C:/vcpkg/vcpkg/installed/x64-windows-static/include")
    target_compile_definitions(tuff_vk_client PRIVATE TUFF_USE_ZLIB_NG=1)
    target_link_libraries(tuff_vk_client PRIVATE "C:/vcpkg/vcpkg/installed/x64-windows-static/lib/zlibstatic-ng.lib")
    message(STATUS "tuff_vk_client: using SIMD-accelerated zlib-ng")
  endif()
  if(MSVC)
    target_compile_options(tuff_vk_client PRIVATE /W4 /utf-8)
    set_source_files_properties(src/vk_client/vma_impl.cpp ${TUFF_VK_IMGUI_SOURCES}
      PROPERTIES COMPILE_OPTIONS "/W0;/utf-8")
  elseif(MINGW)
    target_link_options(tuff_vk_client PRIVATE -municode)
  endif()

  set(TUFF_VK_SHADERS
    mesh_section.comp
    mesh_lod_section.comp
    cull_sections.comp
    cull_lod_sections.comp
    hiz_build.comp
    sort_translucent.comp
    sort_translucent_faces.comp
    sort_custom_translucent_faces.comp
    terrain.vert
    terrain.mesh
    terrain_custom.vert
    terrain_custom_inst.vert
    terrain_lod.vert
    terrain_opaque.frag
    terrain_cutout.frag
    terrain_lod_cutout.frag
    terrain.frag
    ssao.vert
    ssao.frag
    raymarch.frag
    raymarch_snapshot.comp
    sky.vert
    sky.frag
    debug_lines.vert
    debug_lines.frag
    entity_instanced.vert
    entity_instanced.frag
  )
  set(TUFF_VK_SPV_DIR "${CMAKE_CURRENT_BINARY_DIR}/vk_shaders")
  set(TUFF_VK_SPV_OUTPUTS)
  foreach(_vk_shader IN LISTS TUFF_VK_SHADERS)
    set(_vk_src "${CMAKE_CURRENT_SOURCE_DIR}/src/vk_client/shaders/${_vk_shader}")
    set(_vk_dst "${TUFF_VK_SPV_DIR}/${_vk_shader}.spv")
    add_custom_command(
      OUTPUT "${_vk_dst}"
      COMMAND ${CMAKE_COMMAND} -E make_directory "${TUFF_VK_SPV_DIR}"
      COMMAND "${TUFF_GLSLC_EXECUTABLE}" --target-env=vulkan1.3 -O "${_vk_src}" -o "${_vk_dst}"
      DEPENDS "${_vk_src}"
      COMMENT "Compiling Vulkan 1.3 SPIR-V shader ${_vk_shader}"
      VERBATIM
    )
    list(APPEND TUFF_VK_SPV_OUTPUTS "${_vk_dst}")
  endforeach()
  add_custom_target(tuff_vk_client_shaders
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:tuff_vk_client>/shaders"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${TUFF_VK_SPV_DIR}" "$<TARGET_FILE_DIR:tuff_vk_client>/shaders"
    DEPENDS ${TUFF_VK_SPV_OUTPUTS}
    VERBATIM
  )
  add_dependencies(tuff_vk_client tuff_vk_client_shaders)

  # TuffMC C++ Online Client v1 (pure Vulkan 1.3 rasterization + hardware-instanced entities + Creative Inventory + tuff_core)
  add_executable(tuff_cpp_client
    src/vk_client/client_main.cpp
    src/vk_client/win32_window.cpp
    src/vk_client/assets.cpp
    src/vk_client/model_baker.cpp
    src/vk_client/entity_mesher.cpp
    src/vk_client/schematic_loader.cpp
    src/vk_client/tuff_world_bridge.cpp
    src/vk_client/creative_inventory_ui.cpp
    src/vk_client/vma_impl.cpp
    src/vk_client/vk_renderer.cpp
    vendor/lz4/lz4.c
    vendor/lz4/xxhash.c
    ${TUFF_VK_IMGUI_SOURCES}
  )
  target_include_directories(tuff_cpp_client PRIVATE include src)
  target_include_directories(tuff_cpp_client SYSTEM PRIVATE
    vendor
    vendor/lz4
    "${TUFF_VULKAN_SDK}/Include"
    "${imgui_SOURCE_DIR}"
    "${imgui_SOURCE_DIR}/backends"
  )
  target_compile_definitions(tuff_cpp_client PRIVATE
    UNICODE
    _UNICODE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    VK_USE_PLATFORM_WIN32_KHR
    TUFF_MAX_WORLD_HEIGHT=${TUFF_MAX_WORLD_HEIGHT}
    TUFF_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/assets"
  )
  target_link_libraries(tuff_cpp_client PRIVATE
    tuff_core
    tuff_allocator
    ZLIB::ZLIB
    Threads::Threads
    "${TUFF_VULKAN_SDK}/Lib/vulkan-1.lib"
    user32
    gdi32
    shell32
    ole32
    comdlg32
    windowscodecs
    psapi
  )
  if(EXISTS "C:/vcpkg/vcpkg/installed/x64-windows-static/include/zlib-ng.h" AND
     EXISTS "C:/vcpkg/vcpkg/installed/x64-windows-static/lib/zlibstatic-ng.lib")
    target_include_directories(tuff_cpp_client SYSTEM PRIVATE "C:/vcpkg/vcpkg/installed/x64-windows-static/include")
    target_compile_definitions(tuff_cpp_client PRIVATE TUFF_USE_ZLIB_NG=1)
    target_link_libraries(tuff_cpp_client PRIVATE "C:/vcpkg/vcpkg/installed/x64-windows-static/lib/zlibstatic-ng.lib")
  endif()
  if(MSVC)
    target_compile_options(tuff_cpp_client PRIVATE /W4 /utf-8)
    set_source_files_properties(src/vk_client/vma_impl.cpp ${TUFF_VK_IMGUI_SOURCES}
      PROPERTIES COMPILE_OPTIONS "/W0;/utf-8")
  endif()
  add_dependencies(tuff_cpp_client tuff_vk_client_shaders)
endif()
include(CTest)
option(TUFF_BUILD_VANILLA_SERVER "Build the protocol 775 native server (tuff_server)" ON)
if(TUFF_BUILD_VANILLA_SERVER)
  add_library(tuff_protocol
    src/world/item/item_wire_codec.cpp
    src/world/item/item_wire_codec_tables.cpp
    src/world/item/item_wire_codec_hash.cpp
    src/network/crypto.cpp
    src/network/wire.cpp
    src/network/session.cpp
    src/network/session_gameplay_and_peers.cpp
    src/network/session_world_interaction.cpp
    src/network/container_menu/container_menu.cpp
    src/network/container_menu/crafting_menu.cpp
    src/network/container_menu/station_menu.cpp
    src/network/container_menu/merchant_menu.cpp
    src/network/container_menu/beacon_menu.cpp
    src/network/container_menu/lectern_ender_menu.cpp
    src/network/command_block_packet.cpp
    src/network/structure_block_packet.cpp
    src/network/test_block_packets.cpp
    src/network/jigsaw_packet.cpp
    src/network/protocol_sync.cpp
    src/network/progression_sync.cpp
    src/network/session_progression.cpp
    src/network/session_tracking.cpp
    src/network/server_properties.cpp
    src/network/player_list_store.cpp
    src/server/cli/dialect.cpp
    src/server/config/toml_lite.cpp
    src/server/config/effective_config.cpp
    src/server/eula.cpp
    src/server/session_lock.cpp
    src/server/logging.cpp
    src/server/console_input.cpp
    src/server/shutdown.cpp)
  target_include_directories(tuff_protocol PRIVATE src)
  target_link_libraries(tuff_protocol PUBLIC tuff_core)
  if(MSVC)
    target_compile_options(tuff_protocol PRIVATE /W4 /utf-8)
  else()
    target_compile_options(tuff_protocol PRIVATE -Wall -Wextra -Wpedantic)
  endif()
  if(TUFF_USE_PCH)
    target_precompile_headers(tuff_protocol PRIVATE
      <algorithm> <array> <chrono> <cmath> <cstdint> <filesystem>
      <functional> <limits> <map> <memory> <optional> <span>
      <string> <string_view> <unordered_map> <utility> <vector>
      <fstream> <numbers> <set> <sstream> <stdexcept>
      <parallel_hashmap/phmap.h>
      <tuff/core/nbt.hpp>
      <tuff/world/block/block.hpp>
      <tuff/world/level/engine_types.hpp>
      <tuff/world/item/item.hpp>
      <tuff/world/entity/entity_base.hpp>
      <tuff/world/entity/living_entity.hpp>
      <tuff/world/entity/player.hpp>
      <tuff/world/entity/mob_base.hpp>
      <tuff/world/level/world.hpp>
      <tuff/network/wire.hpp>
    )
  endif()

if(TUFF_UNITY_BUILD)
  set_source_files_properties(
    vendor/lz4/lz4.c
    vendor/lz4/xxhash.c
    vendor/yyjson/yyjson.c
    src/simulation/fixed_grid_world.cpp
    src/simulation/fixed_grid_world_64.cpp
    src/world/levelgen/noise_router.cpp
    src/commands/builtin/entity_and_execute_commands.cpp
    src/commands/builtin/world_border_and_pack_commands.cpp
    src/commands/builtin/world_commands.cpp
    src/network/player_list_store.cpp
    src/network/progression_sync.cpp
    src/network/server_properties.cpp
    src/network/session_progression.cpp
    src/world/biome/biome_registry.cpp
    src/world/block/interaction_behaviours.cpp
    src/world/block/entity/sculk_entities.cpp
    src/world/entity/ai/pathfinder/swim_node_evaluator.cpp
    src/world/entity/mob/breeze.cpp
    src/world/entity/mob/ender_dragon.cpp
    src/world/entity/mob/equine.cpp
    src/world/entity/mob/illagers.cpp
    src/world/entity/mob/sniffer.cpp
    src/world/entity/mob/villager.cpp
    src/world/item/item_combat_use.cpp
    src/world/item/item_nbt_codec.cpp
    src/world/level/end_dragon_fight.cpp
    src/world/level/gameevent/vibration_system.cpp
    src/world/level/raid.cpp
    src/world/level/recipe_book.cpp
    src/world/level/spawning/custom_spawners.cpp
    src/world/levelgen/feature_extra.cpp
    src/world/levelgen/jigsaw.cpp
    src/world/levelgen/proto_chunk.cpp
    src/world/levelgen/structure.cpp
    src/world/levelgen/structures/mansion_endcity_structures.cpp
    src/world/levelgen/structures/monument_structure.cpp
    src/world/levelgen/structures/surface_structures.cpp
    src/world/levelgen/surface_rules.cpp
    src/world/levelgen/tree_feature.cpp
    src/world/light/sky_light_engine.cpp
    src/commands/builtin/attribute_bossbar_misc_commands.cpp
    src/commands/builtin/scoreboard_and_data_commands.cpp
    src/world/block/entity/storage_entities_interactions.cpp
    src/world/entity/ai/gossip/gossip_container.cpp
    src/world/entity/mob/bee.cpp
    src/world/entity/mob/creaking.cpp
    src/world/entity/mob/monster.cpp
    src/world/entity/mob/tadpole_and_nautilus.cpp
    src/world/item/item_use.cpp
    src/world/levelgen/carver.cpp
    src/world/levelgen/structures/dungeon_structures.cpp
    src/world/storage/world_upgrader.cpp
    src/world/block/entity/storage_entities.cpp
    src/world/entity/explosion.cpp
    src/world/entity/mob/nether_mobs.cpp
    src/world/entity/mob/neutral_mob.cpp
    src/world/entity/mob/warden.cpp
    src/world/levelgen/feature.cpp
    src/world/levelgen/noise_chunk_generator.cpp
    src/world/block/redstone/signal.cpp
    PROPERTIES SKIP_UNITY_BUILD_INCLUSION ON
  )
  set_target_properties(tuff_simulation tuff_core PROPERTIES
    UNITY_BUILD ON
    UNITY_BUILD_BATCH_SIZE ${TUFF_UNITY_BATCH_SIZE}
  )
  if(TARGET tuff_protocol)
    set_target_properties(tuff_protocol PROPERTIES
      UNITY_BUILD ON
      UNITY_BUILD_BATCH_SIZE ${TUFF_UNITY_BATCH_SIZE}
    )
  endif()
endif()

  add_executable(tuff_server src/network/server_main.cpp)
  target_link_libraries(tuff_server PRIVATE tuff_protocol tuff_allocator)
  target_compile_definitions(tuff_server PRIVATE TUFF_PROTOCOL_DIR="${CMAKE_CURRENT_SOURCE_DIR}/assets/protocol775" TUFF_ALLOCATOR_NAME="${TUFF_ALLOCATOR}")
  if(WIN32)
    target_link_libraries(tuff_server PRIVATE ws2_32)
  endif()
  if(MSVC)
    target_compile_options(tuff_server PRIVATE /W4 /utf-8)
  elseif(MINGW)
    target_link_options(tuff_server PRIVATE -municode)
  endif()
  if(BUILD_TESTING)
    foreach(name wire protocol protocol_auth_compression_hash outbox light_protocol world_clock_protocol player_protocol player_physics_and_sleep vanilla_parity_stage_d station_menus_stage1 station_menus_stage2 block_entities_beacon block_entities_command_block block_entities_structure_block block_entities_jigsaw block_entities_test_blocks audit_fixes_net blocks_clear_be_completion todo_final_16_blocks)
      add_executable(${name}_tests tests/${name}_tests.cpp)
      target_link_libraries(${name}_tests PRIVATE tuff_protocol tuff_allocator)
      if(MSVC)
        target_compile_options(${name}_tests PRIVATE /UNDEBUG /utf-8)
      else()
        target_compile_options(${name}_tests PRIVATE -UNDEBUG)
      endif()
      add_test(NAME ${name} COMMAND ${name}_tests "${CMAKE_CURRENT_SOURCE_DIR}/assets/protocol775")
    endforeach()
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/batch1_gameplay_fixes_test.cpp")
      add_executable(batch1_gameplay_fixes_test tests/batch1_gameplay_fixes_test.cpp)
      target_link_libraries(batch1_gameplay_fixes_test PRIVATE tuff_protocol tuff_allocator)
      if(MSVC)
        target_compile_options(batch1_gameplay_fixes_test PRIVATE /UNDEBUG /W4 /utf-8)
      else()
        target_compile_options(batch1_gameplay_fixes_test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic)
      endif()
      add_test(NAME batch1_gameplay_fixes COMMAND batch1_gameplay_fixes_test
        "${CMAKE_CURRENT_SOURCE_DIR}/assets/protocol775")
    endif()
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/batch4_net_chat_auth_test.cpp")
      add_executable(batch4_net_chat_auth_test tests/batch4_net_chat_auth_test.cpp)
      target_link_libraries(batch4_net_chat_auth_test PRIVATE tuff_protocol tuff_allocator)
      if(MSVC)
        target_compile_options(batch4_net_chat_auth_test PRIVATE /UNDEBUG /W4 /utf-8)
      else()
        target_compile_options(batch4_net_chat_auth_test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic)
      endif()
      add_test(NAME batch4_net_chat_auth COMMAND batch4_net_chat_auth_test
        "${CMAKE_CURRENT_SOURCE_DIR}/assets/protocol775")
    endif()
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/batch4_server_persist_test.cpp")
      add_executable(batch4_server_persist_test tests/batch4_server_persist_test.cpp)
      target_link_libraries(batch4_server_persist_test PRIVATE tuff_protocol tuff_allocator)
      if(MSVC)
        target_compile_options(batch4_server_persist_test PRIVATE /UNDEBUG /W4 /utf-8)
      else()
        target_compile_options(batch4_server_persist_test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic)
      endif()
      add_test(NAME batch4_server_persist COMMAND batch4_server_persist_test
        "${CMAKE_CURRENT_BINARY_DIR}/batch4-server-persist-scratch")
    endif()
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/server_config_cli_eula_test.cpp")
      add_executable(server_config_cli_eula_test tests/server_config_cli_eula_test.cpp)
      target_link_libraries(server_config_cli_eula_test PRIVATE tuff_protocol tuff_allocator)
      if(MSVC)
        target_compile_options(server_config_cli_eula_test PRIVATE /UNDEBUG /W4 /utf-8)
      else()
        target_compile_options(server_config_cli_eula_test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic)
      endif()
      add_test(NAME server_config_cli_eula COMMAND server_config_cli_eula_test
        "${CMAKE_CURRENT_BINARY_DIR}/server-config-cli-eula-scratch")
    endif()
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/batch4_item_wire_components_test.cpp")
      add_executable(batch4_item_wire_components_test tests/batch4_item_wire_components_test.cpp)
      target_link_libraries(batch4_item_wire_components_test PRIVATE tuff_protocol tuff_allocator)
      if(MSVC)
        target_compile_options(batch4_item_wire_components_test PRIVATE /UNDEBUG /W4 /utf-8)
      else()
        target_compile_options(batch4_item_wire_components_test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic)
      endif()
      add_test(NAME batch4_item_wire_components COMMAND batch4_item_wire_components_test
        "${CMAKE_CURRENT_SOURCE_DIR}/assets/protocol775")
    endif()
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/batch4_client_sync_packets_test.cpp")
      add_executable(batch4_client_sync_packets_test tests/batch4_client_sync_packets_test.cpp)
      target_link_libraries(batch4_client_sync_packets_test PRIVATE tuff_protocol tuff_allocator)
      if(MSVC)
        target_compile_options(batch4_client_sync_packets_test PRIVATE /UNDEBUG /W4 /utf-8)
      else()
        target_compile_options(batch4_client_sync_packets_test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic)
      endif()
      add_test(NAME batch4_client_sync_packets COMMAND batch4_client_sync_packets_test
        "${CMAKE_CURRENT_SOURCE_DIR}/assets/protocol775"
        "${CMAKE_CURRENT_BINARY_DIR}/batch4-client-sync-scratch")
    endif()
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/batch5_adv_stats_recipebook_test.cpp")
      add_executable(batch5_adv_stats_recipebook_test tests/batch5_adv_stats_recipebook_test.cpp)
      target_link_libraries(batch5_adv_stats_recipebook_test PRIVATE tuff_protocol tuff_allocator)
      if(MSVC)
        target_compile_options(batch5_adv_stats_recipebook_test PRIVATE /UNDEBUG /W4 /utf-8)
      else()
        target_compile_options(batch5_adv_stats_recipebook_test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic)
      endif()
      add_test(NAME batch5_adv_stats_recipebook COMMAND batch5_adv_stats_recipebook_test
        "${CMAKE_CURRENT_SOURCE_DIR}/assets/protocol775"
        "${CMAKE_CURRENT_BINARY_DIR}/batch5-adv-stats-scratch")
    endif()
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/batch6_session_sync_test.cpp")
      add_executable(batch6_session_sync_test tests/batch6_session_sync_test.cpp)
      target_link_libraries(batch6_session_sync_test PRIVATE tuff_protocol tuff_allocator)
      if(MSVC)
        target_compile_options(batch6_session_sync_test PRIVATE /UNDEBUG /W4 /utf-8)
      else()
        target_compile_options(batch6_session_sync_test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic)
      endif()
      add_test(NAME batch6_session_sync COMMAND batch6_session_sync_test
        "${CMAKE_CURRENT_SOURCE_DIR}/assets/protocol775"
        "${CMAKE_CURRENT_BINARY_DIR}/batch6-session-sync-scratch")
    endif()
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/batch6_progression_live_test.cpp")
      add_executable(batch6_progression_live_test tests/batch6_progression_live_test.cpp)
      target_link_libraries(batch6_progression_live_test PRIVATE tuff_protocol tuff_allocator)
      if(MSVC)
        target_compile_options(batch6_progression_live_test PRIVATE /UNDEBUG /W4 /utf-8)
      else()
        target_compile_options(batch6_progression_live_test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic)
      endif()
      add_test(NAME batch6_progression_live COMMAND batch6_progression_live_test
        "${CMAKE_CURRENT_SOURCE_DIR}/assets/protocol775"
        "${CMAKE_CURRENT_BINARY_DIR}/batch6-progression-live-scratch")
    endif()
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/todo_net_world_spawn_tests.cpp")
      add_executable(todo_net_world_spawn_tests tests/todo_net_world_spawn_tests.cpp)
      target_link_libraries(todo_net_world_spawn_tests PRIVATE tuff_protocol tuff_allocator)
      if(MSVC)
        target_compile_options(todo_net_world_spawn_tests PRIVATE /UNDEBUG /utf-8)
      else()
        target_compile_options(todo_net_world_spawn_tests PRIVATE -UNDEBUG)
      endif()
      add_test(NAME todo_net_world_spawn COMMAND todo_net_world_spawn_tests
        "${CMAKE_CURRENT_SOURCE_DIR}/assets/protocol775"
        "${CMAKE_CURRENT_SOURCE_DIR}/assets/worldgen26_1"
        "${CMAKE_CURRENT_BINARY_DIR}/todo-net-world-spawn-scratch")
    endif()
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/server_runtime_ux_test.cpp")
      add_executable(server_runtime_ux_test tests/server_runtime_ux_test.cpp)
      target_link_libraries(server_runtime_ux_test PRIVATE tuff_protocol tuff_allocator)
      if(MSVC)
        target_compile_options(server_runtime_ux_test PRIVATE /UNDEBUG /W4 /utf-8)
      else()
        target_compile_options(server_runtime_ux_test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic)
      endif()
      add_test(NAME server_runtime_ux COMMAND server_runtime_ux_test
        "${CMAKE_CURRENT_BINARY_DIR}/server-runtime-ux-scratch")
    endif()
  endif()
endif()
if(BUILD_TESTING)
  add_executable(standalone_registry_link_test tests/standalone_registry_link_test.cpp)
  target_link_libraries(standalone_registry_link_test PRIVATE tuff_item_data tuff_block_data tuff_allocator)
  set_target_properties(standalone_registry_link_test PROPERTIES DISABLE_PRECOMPILE_HEADERS ON)
  if(MSVC)
    target_compile_options(standalone_registry_link_test PRIVATE /UNDEBUG /W4 /utf-8)
  else()
    target_compile_options(standalone_registry_link_test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic)
  endif()
  add_test(NAME standalone_registry_link COMMAND standalone_registry_link_test)

  add_executable(standalone_scheduling_test tests/standalone_scheduling_test.cpp)
  target_link_libraries(standalone_scheduling_test PRIVATE tuff_scheduling tuff_allocator)
  set_target_properties(standalone_scheduling_test PROPERTIES DISABLE_PRECOMPILE_HEADERS ON)
  if(MSVC)
    target_compile_options(standalone_scheduling_test PRIVATE /UNDEBUG /W4 /utf-8)
  else()
    target_compile_options(standalone_scheduling_test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic)
  endif()
  add_test(NAME standalone_scheduling COMMAND standalone_scheduling_test)

  add_executable(standalone_neighbor_updater_test tests/standalone_neighbor_updater_test.cpp)
  target_link_libraries(standalone_neighbor_updater_test PRIVATE tuff_simulation tuff_allocator)
  set_target_properties(standalone_neighbor_updater_test PROPERTIES DISABLE_PRECOMPILE_HEADERS ON)
  if(MSVC)
    target_compile_options(standalone_neighbor_updater_test PRIVATE /UNDEBUG /W4 /utf-8)
  else()
    target_compile_options(standalone_neighbor_updater_test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic)
  endif()
  add_test(NAME standalone_neighbor_updater COMMAND standalone_neighbor_updater_test)

  add_executable(standalone_block_mutation_test tests/standalone_block_mutation_test.cpp)
  target_link_libraries(standalone_block_mutation_test PRIVATE tuff_simulation tuff_allocator)
  set_target_properties(standalone_block_mutation_test PROPERTIES DISABLE_PRECOMPILE_HEADERS ON)
  if(MSVC)
    target_compile_options(standalone_block_mutation_test PRIVATE /UNDEBUG /W4 /utf-8)
  else()
    target_compile_options(standalone_block_mutation_test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic)
  endif()
  add_test(NAME standalone_block_mutation COMMAND standalone_block_mutation_test)

  add_executable(standalone_entity_tick_test tests/standalone_entity_tick_test.cpp)
  target_link_libraries(standalone_entity_tick_test PRIVATE tuff_simulation tuff_allocator)
  set_target_properties(standalone_entity_tick_test PROPERTIES DISABLE_PRECOMPILE_HEADERS ON)
  if(MSVC)
    target_compile_options(standalone_entity_tick_test PRIVATE /UNDEBUG /W4 /utf-8)
  else()
    target_compile_options(standalone_entity_tick_test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic)
  endif()
  add_test(NAME standalone_entity_tick COMMAND standalone_entity_tick_test)

  add_executable(standalone_collision_test tests/standalone_collision_test.cpp)
  target_link_libraries(standalone_collision_test PRIVATE tuff_simulation tuff_allocator)
  set_target_properties(standalone_collision_test PROPERTIES DISABLE_PRECOMPILE_HEADERS ON)
  if(MSVC)
    target_compile_options(standalone_collision_test PRIVATE /UNDEBUG /W4 /utf-8)
  else()
    target_compile_options(standalone_collision_test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic)
  endif()
  add_test(NAME standalone_collision COMMAND standalone_collision_test)

  add_executable(standalone_entity_spatial_test tests/standalone_entity_spatial_test.cpp)
  target_link_libraries(standalone_entity_spatial_test PRIVATE tuff_simulation tuff_allocator)
  set_target_properties(standalone_entity_spatial_test PROPERTIES DISABLE_PRECOMPILE_HEADERS ON)
  if(MSVC)
    target_compile_options(standalone_entity_spatial_test PRIVATE /UNDEBUG /W4 /utf-8)
  else()
    target_compile_options(standalone_entity_spatial_test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic)
  endif()
  add_test(NAME standalone_entity_spatial COMMAND standalone_entity_spatial_test)

  add_executable(standalone_simple_entities_test tests/standalone_simple_entities_test.cpp)
  target_link_libraries(standalone_simple_entities_test PRIVATE tuff_simulation tuff_allocator)
  set_target_properties(standalone_simple_entities_test PROPERTIES DISABLE_PRECOMPILE_HEADERS ON)
  if(MSVC)
    target_compile_options(standalone_simple_entities_test PRIVATE /UNDEBUG /W4 /utf-8)
  else()
    target_compile_options(standalone_simple_entities_test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic)
  endif()
  add_test(NAME standalone_simple_entities COMMAND standalone_simple_entities_test)

  add_executable(standalone_fixed_grid_world_test tests/standalone_fixed_grid_world_test.cpp)
  target_link_libraries(standalone_fixed_grid_world_test PRIVATE tuff_simulation tuff_allocator)
  set_target_properties(standalone_fixed_grid_world_test PROPERTIES DISABLE_PRECOMPILE_HEADERS ON)
  if(MSVC)
    target_compile_options(standalone_fixed_grid_world_test PRIVATE /UNDEBUG /W4 /utf-8)
  else()
    target_compile_options(standalone_fixed_grid_world_test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic)
  endif()
  add_test(NAME standalone_fixed_grid_world COMMAND standalone_fixed_grid_world_test)

  add_executable(standalone_redstone_full_test tests/standalone_redstone_full_test.cpp)
  target_link_libraries(standalone_redstone_full_test PRIVATE tuff_simulation tuff_allocator)
  set_target_properties(standalone_redstone_full_test PROPERTIES DISABLE_PRECOMPILE_HEADERS ON)
  if(MSVC)
    target_compile_options(standalone_redstone_full_test PRIVATE /UNDEBUG /W4 /utf-8)
  else()
    target_compile_options(standalone_redstone_full_test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic)
  endif()
  add_test(NAME standalone_redstone_full COMMAND standalone_redstone_full_test)

  add_executable(standalone_building_decor_test tests/standalone_building_decor_test.cpp)
  target_link_libraries(standalone_building_decor_test PRIVATE tuff_simulation tuff_allocator)
  set_target_properties(standalone_building_decor_test PROPERTIES DISABLE_PRECOMPILE_HEADERS ON)
  if(MSVC)
    target_compile_options(standalone_building_decor_test PRIVATE /UNDEBUG /W4 /utf-8)
  else()
    target_compile_options(standalone_building_decor_test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic)
  endif()
  add_test(NAME standalone_building_decor COMMAND standalone_building_decor_test)

  add_executable(standalone_fluid_env_test tests/standalone_fluid_env_test.cpp)
  target_link_libraries(standalone_fluid_env_test PRIVATE tuff_simulation tuff_allocator)
  set_target_properties(standalone_fluid_env_test PROPERTIES DISABLE_PRECOMPILE_HEADERS ON)
  if(MSVC)
    target_compile_options(standalone_fluid_env_test PRIVATE /UNDEBUG /W4 /utf-8)
  else()
    target_compile_options(standalone_fluid_env_test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic)
  endif()
  add_test(NAME standalone_fluid_env COMMAND standalone_fluid_env_test)

  add_executable(standalone_plant_flora_test tests/standalone_plant_flora_test.cpp)
  target_link_libraries(standalone_plant_flora_test PRIVATE tuff_simulation tuff_allocator)
  set_target_properties(standalone_plant_flora_test PROPERTIES DISABLE_PRECOMPILE_HEADERS ON)
  if(MSVC)
    target_compile_options(standalone_plant_flora_test PRIVATE /UNDEBUG /W4 /utf-8)
  else()
    target_compile_options(standalone_plant_flora_test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic)
  endif()
  add_test(NAME standalone_plant_flora COMMAND standalone_plant_flora_test)

  add_executable(standalone_mechanism_sculk_test tests/standalone_mechanism_sculk_test.cpp)
  target_link_libraries(standalone_mechanism_sculk_test PRIVATE tuff_simulation tuff_allocator)
  set_target_properties(standalone_mechanism_sculk_test PROPERTIES DISABLE_PRECOMPILE_HEADERS ON)
  if(MSVC)
    target_compile_options(standalone_mechanism_sculk_test PRIVATE /UNDEBUG /W4 /utf-8)
  else()
    target_compile_options(standalone_mechanism_sculk_test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic)
  endif()
  add_test(NAME standalone_mechanism_sculk COMMAND standalone_mechanism_sculk_test)

  add_executable(standalone_container_storage_test tests/standalone_container_storage_test.cpp)
  target_link_libraries(standalone_container_storage_test PRIVATE tuff_simulation tuff_allocator)
  set_target_properties(standalone_container_storage_test PROPERTIES DISABLE_PRECOMPILE_HEADERS ON)
  if(MSVC)
    target_compile_options(standalone_container_storage_test PRIVATE /UNDEBUG /W4 /utf-8)
  else()
    target_compile_options(standalone_container_storage_test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic)
  endif()
  add_test(NAME standalone_container_storage COMMAND standalone_container_storage_test)

  add_executable(standalone_hopper_test tests/standalone_hopper_test.cpp)
  target_link_libraries(standalone_hopper_test PRIVATE tuff_simulation tuff_allocator)
  set_target_properties(standalone_hopper_test PROPERTIES DISABLE_PRECOMPILE_HEADERS ON)
  if(MSVC)
    target_compile_options(standalone_hopper_test PRIVATE /UNDEBUG /W4 /utf-8)
  else()
    target_compile_options(standalone_hopper_test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic)
  endif()
  add_test(NAME standalone_hopper COMMAND standalone_hopper_test)

  add_executable(standalone_dispenser_dropper_test tests/standalone_dispenser_dropper_test.cpp)
  target_link_libraries(standalone_dispenser_dropper_test PRIVATE tuff_simulation tuff_allocator)
  set_target_properties(standalone_dispenser_dropper_test PROPERTIES DISABLE_PRECOMPILE_HEADERS ON)
  if(MSVC)
    target_compile_options(standalone_dispenser_dropper_test PRIVATE /UNDEBUG /W4 /utf-8)
  else()
    target_compile_options(standalone_dispenser_dropper_test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic)
  endif()
  add_test(NAME standalone_dispenser_dropper COMMAND standalone_dispenser_dropper_test)

  add_executable(standalone_crafter_furnace_test tests/standalone_crafter_furnace_test.cpp)
  target_link_libraries(standalone_crafter_furnace_test PRIVATE tuff_simulation tuff_allocator)
  set_target_properties(standalone_crafter_furnace_test PROPERTIES DISABLE_PRECOMPILE_HEADERS ON)
  if(MSVC)
    target_compile_options(standalone_crafter_furnace_test PRIVATE /UNDEBUG /W4 /utf-8)
  else()
    target_compile_options(standalone_crafter_furnace_test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic)
  endif()
  add_test(NAME standalone_crafter_furnace COMMAND standalone_crafter_furnace_test)

  add_executable(fixed_grid_differential_test tests/fixed_grid_differential_test.cpp)
  target_link_libraries(fixed_grid_differential_test PRIVATE tuff_core tuff_simulation tuff_allocator)
  if(MSVC)
    target_compile_options(fixed_grid_differential_test PRIVATE /UNDEBUG /W4 /utf-8)
  else()
    target_compile_options(fixed_grid_differential_test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic)
  endif()
  add_test(NAME fixed_grid_differential COMMAND fixed_grid_differential_test)

  add_executable(block_tags_tests tests/block_tags_tests.cpp)
  target_link_libraries(block_tags_tests PRIVATE tuff_core tuff_allocator)
  if(MSVC)
    target_compile_options(block_tags_tests PRIVATE /UNDEBUG /utf-8)
  else()
    target_compile_options(block_tags_tests PRIVATE -UNDEBUG)
  endif()
  add_test(NAME block_tags_lookup COMMAND block_tags_tests
    "${CMAKE_CURRENT_SOURCE_DIR}/assets/block26_1/block_tags.tsv"
    "${CMAKE_CURRENT_SOURCE_DIR}/assets/protocol775/blocks.tsv")
  add_executable(tag_registry_test tests/tag_registry_test.cpp)
  target_link_libraries(tag_registry_test PRIVATE tuff_core tuff_allocator)
  if(MSVC)
    target_compile_options(tag_registry_test PRIVATE /UNDEBUG /W4 /utf-8)
  else()
    target_compile_options(tag_registry_test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic)
  endif()
  add_test(NAME tag_registry COMMAND tag_registry_test)
  add_executable(batch2_tag_migration_test tests/batch2_tag_migration_test.cpp)
  target_link_libraries(batch2_tag_migration_test PRIVATE tuff_core tuff_allocator)
  if(MSVC)
    target_compile_options(batch2_tag_migration_test PRIVATE /UNDEBUG /W4 /utf-8)
  else()
    target_compile_options(batch2_tag_migration_test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic)
  endif()
  add_test(NAME batch2_tag_migration COMMAND batch2_tag_migration_test)
  add_executable(safesave_order_probe tests/safesave_order_probe.cpp)
  target_link_libraries(safesave_order_probe PRIVATE tuff_core tuff_allocator)
  # F-7 differential: the C++ half of the same fixture the vanilla harness runs.
  add_executable(fluid_differential_probe tests/fluid_differential_probe.cpp)
  target_link_libraries(fluid_differential_probe PRIVATE tuff_core tuff_allocator)
  add_executable(fluid_fixture_probe tests/fluid_fixture_probe.cpp)
  target_link_libraries(fluid_fixture_probe PRIVATE tuff_core tuff_allocator)
    add_executable(block_light_probe tests/block_light_probe.cpp)
    target_link_libraries(block_light_probe PRIVATE tuff_core tuff_allocator)
    add_executable(sky_light_probe tests/sky_light_probe.cpp)
    target_link_libraries(sky_light_probe PRIVATE tuff_core tuff_allocator)
    add_executable(worldgen_differential_probe tests/worldgen_differential_probe.cpp)
    target_link_libraries(worldgen_differential_probe PRIVATE tuff_core tuff_allocator)
  find_package(Python3 COMPONENTS Interpreter QUIET)
  if(Python3_Interpreter_FOUND)
    add_test(NAME block_inventory COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/validation/vanilla26_1/check_block_inventory.py"
      "${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME block_tags COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/validation/vanilla26_1/check_block_tags.py"
      "${CMAKE_CURRENT_SOURCE_DIR}")
    if(TUFF_BUILD_VANILLA_SERVER)
      add_test(NAME block_tags_server_smoke COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/validation/vanilla26_1/block_tags_server_smoke.py"
        "$<TARGET_FILE:tuff_server>")
      add_test(NAME protocol_socket COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/validation/protocol775/socket_test.py"
        --server "$<TARGET_FILE:tuff_server>")
      add_test(NAME protocol_backpressure COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/validation/protocol775/backpressure_test.py"
        --server "$<TARGET_FILE:tuff_server>"
        --assets "${CMAKE_CURRENT_SOURCE_DIR}/assets/protocol775")
      set_tests_properties(protocol_backpressure PROPERTIES TIMEOUT 60)
    endif()
    add_test(NAME safesave_order_parity COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/validation/safesave_order/compare.py"
      --native "$<TARGET_FILE:safesave_order_probe>"
      --output "${CMAKE_CURRENT_BINARY_DIR}/safesave-order-comparison.json")
    # F-7 differential against the checked-in vanilla golden states. This is a
    # regression pin: it re-runs the C++ side of the same fixture and compares
    # to the recorded 26.1 output. It does NOT re-run the vanilla server.
    add_test(NAME fluid_differential COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/validation/vanilla26_1/fluid_differential_test.py"
      --probe "$<TARGET_FILE:fluid_differential_probe>"
      --golden "${CMAKE_CURRENT_SOURCE_DIR}/validation/vanilla26_1/fluid-vanilla-states.json")
    # M-01 real-server differential: the golden holds the transition and stable
    # endpoints produced by fluid_mixing_validation.py on official 26.1.
    add_test(NAME fluid_mixing_differential COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/validation/vanilla26_1/fluid_mixing_differential_test.py"
      --probe "$<TARGET_FILE:fluid_differential_probe>"
      --golden "${CMAKE_CURRENT_SOURCE_DIR}/validation/vanilla26_1/fluid-vanilla-mixing.json")
    # W-02, M-03 and the H-01 real-container slice. The checked-in golden is
    # produced by fluid_relative_validation.py against official 26.1; this test
    # only reruns the C++ half and checks every recorded cell at every tick.
    add_test(NAME fluid_fixture_differential COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/validation/vanilla26_1/fluid_fixture_differential_test.py"
      --probe "$<TARGET_FILE:fluid_fixture_probe>"
      --golden "${CMAKE_CURRENT_SOURCE_DIR}/validation/vanilla26_1/fluid-relative-golden.json")
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/validation/vanilla26_1/block-light-golden.json")
      add_test(NAME block_light_differential COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/validation/vanilla26_1/block_light_differential_test.py"
        --probe "$<TARGET_FILE:block_light_probe>"
        --golden "${CMAKE_CURRENT_SOURCE_DIR}/validation/vanilla26_1/block-light-golden.json")
    endif()
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/validation/vanilla26_1/sky-light-golden.json")
      add_test(NAME sky_light_differential COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/validation/vanilla26_1/sky_light_differential_test.py"
        --probe "$<TARGET_FILE:sky_light_probe>"
        --golden "${CMAKE_CURRENT_SOURCE_DIR}/validation/vanilla26_1/sky-light-golden.json")
    endif()
    add_test(NAME light_metadata_asset COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/validation/light_metadata/check.py"
      --tsv "${CMAKE_CURRENT_SOURCE_DIR}/assets/light26_1/block_light.tsv"
      --names "${CMAKE_CURRENT_SOURCE_DIR}/assets/light26_1/block_names.txt"
      --manifest "${CMAKE_CURRENT_SOURCE_DIR}/assets/light26_1/manifest.json"
      --source "${CMAKE_CURRENT_SOURCE_DIR}/src/generated/light_metadata.inc"
      --faces "${CMAKE_CURRENT_SOURCE_DIR}/assets/light26_1/block_light_faces.tsv"
      --faces-source "${CMAKE_CURRENT_SOURCE_DIR}/src/generated/light_occlusion.inc")
    add_test(NAME create_test_world_safety COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/validation/create_test_world_safety_test.py"
      --tool "$<TARGET_FILE:tuff_create_test_world>")
  endif()
  foreach(name dimension poi portal end_portal_and_gateway engine game_event level_effects sculk_blocks fire_and_growth chunk_map periodic_cleanup entity entity_core entity_stage2 living_entity player_entity player_spatial_grid codec item piston block_entity block_behaviours block_transform block_drops block_tick bonemeal collision_context block_entity_registry storage_block_entities block_entities_batch1a block_entities_spawner block_entities_creaking_heart block_entities_conduit block_entities_trial_spawner block_entities_vault storage datafixer_and_atomic_save litematic allocator shapes client_inventory command world_and_datapack_commands entity_data_scoreboard_commands weather fluid_tick fluid_flow fluid_params fluid_block heightmap tickets region terrain_codec entity_codec chunk_lifecycle world_chunk_manager chunk_generation world_clock worldgen_g0 worldgen_g1_noise worldgen_g1_router worldgen_g2_biome worldgen_g2_terrain worldgen_carver worldgen_g3_structures worldgen_g3_features worldgen_scheduler worldgen_spawn_stage natural_spawner custom_spawner mob_spawning_metadata mob_spawning mob_spawning_placement pathfinder ai_framework mob_ai livestock_ai overworld_mobs_o1 overworld_mobs_o2 overworld_mobs_o3 nether_mobs piglin_ai end_mobs villager_ai boss_and_warden wave1b_mobs wave1c_mobs illagers_and_raid ender_dragon redstone_components containers item_registry item_use item_behaviors entity_movement entity_simple entity_vehicle entity_projectile entity_living entity_nbt section_cache loot recipe enchantment potion sponge_turtle_misc vanilla_parity_stage_a vanilla_parity_stage_b vanilla_parity_stage_c entity_event_and_synched_data_stage1 entity_game_events untested_gaps audit_fixes_be audit_fixes_world blocks_clear_doors_decor blocks_clear_flora blocks_clear_env_special blocks_clear_signs_copper_coral todo_loot_items_mobs todo_copper_golem)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/${name}_tests.cpp")
      add_executable(${name}_tests tests/${name}_tests.cpp)
      target_link_libraries(${name}_tests PRIVATE tuff_core tuff_allocator)
      # Behavior assertions must remain active in Release, too, and the tests
      # get the same warning level as the core library so dead code in a test
      # is reported instead of silently kept.
      if(MSVC)
        target_compile_options(${name}_tests PRIVATE /UNDEBUG /W4 /utf-8)
      else()
        target_compile_options(${name}_tests PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic)
      endif()
      if(name STREQUAL "region")
        add_test(NAME ${name} COMMAND ${name}_tests
                 "${CMAKE_CURRENT_BINARY_DIR}/region-test-scratch")
      elseif(name STREQUAL "terrain_codec")
        add_test(NAME ${name} COMMAND ${name}_tests
                 "${CMAKE_CURRENT_BINARY_DIR}/terrain-codec-test-scratch")
      elseif(name STREQUAL "chunk_lifecycle")
        add_test(NAME ${name} COMMAND ${name}_tests
                 "${CMAKE_CURRENT_BINARY_DIR}/chunk-lifecycle-test-scratch")
      elseif(name STREQUAL "world_chunk_manager")
        add_test(NAME ${name} COMMAND ${name}_tests
                 "${CMAKE_CURRENT_BINARY_DIR}/world-chunk-manager-test-scratch")
        set_tests_properties(${name} PROPERTIES PROCESSORS 2)
      elseif(name STREQUAL "chunk_generation")
        add_test(NAME ${name} COMMAND ${name}_tests
                 "${CMAKE_CURRENT_SOURCE_DIR}/assets/worldgen26_1")
        # 生成测试内部使用并行 worker；向 ctest -j 声明多槽位，避免与其它
        # 世界生成测试共同过订阅 CPU 造成 I/O 等待型测试饥饿。
        set_tests_properties(${name} PROPERTIES TIMEOUT 600 PROCESSORS 4)
      elseif(name STREQUAL "poi")
        add_test(NAME ${name} COMMAND ${name}_tests
                 "${CMAKE_CURRENT_BINARY_DIR}/poi-test-scratch")
      elseif(name STREQUAL "datafixer_and_atomic_save")
        add_test(NAME ${name} COMMAND ${name}_tests
                 "${CMAKE_CURRENT_BINARY_DIR}/datafixer-atomic-save-scratch")
      elseif(name STREQUAL "worldgen_g0")
        add_test(NAME ${name} COMMAND ${name}_tests
                 "${CMAKE_CURRENT_BINARY_DIR}/worldgen-g0-test-scratch")
      elseif(name STREQUAL "worldgen_g1_router")
        add_test(NAME ${name} COMMAND ${name}_tests
                 "${CMAKE_CURRENT_SOURCE_DIR}/assets/worldgen26_1")
      elseif(name STREQUAL "worldgen_g2_biome")
        add_test(NAME ${name} COMMAND ${name}_tests
                 "${CMAKE_CURRENT_SOURCE_DIR}/assets/worldgen26_1"
                 "${CMAKE_CURRENT_SOURCE_DIR}/assets/protocol775")
      elseif(name STREQUAL "worldgen_g2_terrain")
        add_test(NAME ${name} COMMAND ${name}_tests
                 "${CMAKE_CURRENT_SOURCE_DIR}/assets/worldgen26_1")
      elseif(name STREQUAL "worldgen_carver")
        add_test(NAME ${name} COMMAND ${name}_tests
                 "${CMAKE_CURRENT_SOURCE_DIR}/assets/worldgen26_1")
      elseif(name STREQUAL "worldgen_g3_structures")
        add_test(NAME ${name} COMMAND ${name}_tests
                 "${CMAKE_CURRENT_SOURCE_DIR}/assets/worldgen26_1")
      elseif(name STREQUAL "worldgen_g3_features")
        add_test(NAME ${name} COMMAND ${name}_tests
                 "${CMAKE_CURRENT_SOURCE_DIR}/assets/worldgen26_1")
      elseif(name STREQUAL "worldgen_scheduler")
        add_test(NAME ${name} COMMAND ${name}_tests
                 "${CMAKE_CURRENT_SOURCE_DIR}/assets/worldgen26_1")
        set_tests_properties(${name} PROPERTIES PROCESSORS 4)
      elseif(name STREQUAL "worldgen_spawn_stage")
        # S-3: G-01..G-05 need the 26.1 worldgen data pack and a scratch
        # directory for the generated-chunk save/reload round trip (G-05).
        add_test(NAME ${name} COMMAND ${name}_tests
                 "${CMAKE_CURRENT_SOURCE_DIR}/assets/worldgen26_1"
                 "${CMAKE_CURRENT_BINARY_DIR}/worldgen-spawn-stage-scratch")
        set_tests_properties(${name} PROPERTIES TIMEOUT 600 PROCESSORS 4)
      elseif(name STREQUAL "natural_spawner")
        # S-4: N-01..N-07 need the 26.1 worldgen registries (biome spawners,
        # spawn_costs and structure spawn_overrides) plus a real LightService
        # fixture for N-07, but not the protocol export.
        add_test(NAME ${name} COMMAND ${name}_tests
                 "${CMAKE_CURRENT_SOURCE_DIR}/assets/worldgen26_1")
        set_tests_properties(${name} PROPERTIES TIMEOUT 120)
      elseif(name STREQUAL "custom_spawner")
        # S-5: CustomSpawner / finalizeSpawn need the 26.1 worldgen registries
        # (biome spawners, structure spawn_overrides) but not the protocol export.
        add_test(NAME ${name} COMMAND ${name}_tests
                 "${CMAKE_CURRENT_SOURCE_DIR}/assets/worldgen26_1")
        set_tests_properties(${name} PROPERTIES TIMEOUT 120)
      elseif(name STREQUAL "mob_spawning")
        # S-1: E-01..E-05 need the 26.1 worldgen spawn tables and the
        # protocol 775 packet/serializer registry export.
        add_test(NAME ${name} COMMAND ${name}_tests
                 "${CMAKE_CURRENT_SOURCE_DIR}/assets/worldgen26_1"
                 "${CMAKE_CURRENT_SOURCE_DIR}/assets/protocol775")
      elseif(name STREQUAL "mob_spawning_placement")
        # S-2: P-01..P-07 need the 26.1 worldgen registries (biome spawners
        # and structure spawn_overrides) but not the protocol export.
        add_test(NAME ${name} COMMAND ${name}_tests
                 "${CMAKE_CURRENT_SOURCE_DIR}/assets/worldgen26_1")
      elseif(name STREQUAL "mob_spawning_metadata")
        # S-0 metadata: biome spawners / spawn_costs / structure spawn_overrides
        # are read from the exported 26.1 worldgen data pack.
        add_test(NAME ${name} COMMAND ${name}_tests
                 "${CMAKE_CURRENT_SOURCE_DIR}/assets/worldgen26_1")
      elseif(name STREQUAL "weather")
        add_test(NAME ${name} COMMAND ${name}_tests
                 "${CMAKE_CURRENT_SOURCE_DIR}/assets/protocol775"
                 "${CMAKE_CURRENT_BINARY_DIR}/weather-test-scratch")
      elseif(name STREQUAL "block_entity")
        add_test(NAME ${name} COMMAND ${name}_tests
                 "${CMAKE_CURRENT_SOURCE_DIR}/assets/protocol775")
      elseif(name STREQUAL "livestock_ai")
        add_test(NAME ${name} COMMAND ${name}_tests
                 "${CMAKE_CURRENT_SOURCE_DIR}/assets/protocol775")
      elseif(name STREQUAL "item_behaviors")
        add_test(NAME ${name} COMMAND ${name}_tests
                 "${CMAKE_CURRENT_SOURCE_DIR}/assets/protocol775")
      elseif(name STREQUAL "level_effects")
        add_test(NAME ${name} COMMAND ${name}_tests
                 "${CMAKE_CURRENT_SOURCE_DIR}/assets/protocol775")
      elseif(name STREQUAL "entity_event_and_synched_data_stage1")
        add_test(NAME ${name} COMMAND ${name}_tests
                 "${CMAKE_CURRENT_SOURCE_DIR}/assets/protocol775")
      elseif(name STREQUAL "world_and_datapack_commands")
        add_test(NAME ${name} COMMAND ${name}_tests
                 "${CMAKE_CURRENT_SOURCE_DIR}/assets/worldgen26_1"
                 "${CMAKE_CURRENT_BINARY_DIR}/world-datapack-commands-scratch")
      elseif(name STREQUAL "entity_data_scoreboard_commands")
        add_test(NAME ${name} COMMAND ${name}_tests
                 "${CMAKE_CURRENT_SOURCE_DIR}/assets/protocol775")
      else()
        add_test(NAME ${name} COMMAND ${name}_tests)
      endif()
    endif()
  endforeach()
  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/batch1_blocks_containers_test.cpp")
    add_executable(batch1_blocks_containers_test tests/batch1_blocks_containers_test.cpp)
    target_link_libraries(batch1_blocks_containers_test PRIVATE tuff_core tuff_allocator)
    if(MSVC)
      target_compile_options(batch1_blocks_containers_test PRIVATE /UNDEBUG /W4 /utf-8)
    else()
      target_compile_options(batch1_blocks_containers_test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME batch1_blocks_containers COMMAND batch1_blocks_containers_test)
  endif()
  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/batch5_entities_mobs_test.cpp")
    add_executable(batch5_entities_mobs_test tests/batch5_entities_mobs_test.cpp)
    target_link_libraries(batch5_entities_mobs_test PRIVATE tuff_core tuff_allocator)
    if(MSVC)
      target_compile_options(batch5_entities_mobs_test PRIVATE /UNDEBUG /W4 /utf-8)
    else()
      target_compile_options(batch5_entities_mobs_test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME batch5_entities_mobs COMMAND batch5_entities_mobs_test)
    set_tests_properties(batch5_entities_mobs PROPERTIES TIMEOUT 120)
  endif()
  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/batch5_dispenser_cmds_rules_test.cpp")
    add_executable(batch5_dispenser_cmds_rules_test tests/batch5_dispenser_cmds_rules_test.cpp)
    target_link_libraries(batch5_dispenser_cmds_rules_test PRIVATE tuff_core tuff_allocator)
    if(MSVC)
      target_compile_options(batch5_dispenser_cmds_rules_test PRIVATE /UNDEBUG /W4 /utf-8)
    else()
      target_compile_options(batch5_dispenser_cmds_rules_test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME batch5_dispenser_cmds_rules COMMAND batch5_dispenser_cmds_rules_test
      "${CMAKE_CURRENT_BINARY_DIR}/batch5-dispenser-cmds-rules-scratch")
    set_tests_properties(batch5_dispenser_cmds_rules PROPERTIES TIMEOUT 120)
  endif()
  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/light_tests.cpp")
    add_executable(light_tests tests/light_tests.cpp)
    target_link_libraries(light_tests PRIVATE tuff_core tuff_allocator)
    if(MSVC)
      target_compile_options(light_tests PRIVATE /UNDEBUG /W4 /utf-8)
    else()
      target_compile_options(light_tests PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME light COMMAND light_tests "${CMAKE_CURRENT_SOURCE_DIR}/assets/light26_1")
    set_tests_properties(light PROPERTIES TIMEOUT 60 PROCESSORS 2)
  endif()
  # fluid_tests reads the exported 26.1 block-state table to pin the water/lava
  # protocol ids, so it takes the assets directory as its argument. The timeout
  # turns the FluidState::getAmount() dispatch recursion into a failure instead
  # of a hung run, and /W4 keeps it as strict as the core library.
  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/fluid_tests.cpp")
    add_executable(fluid_tests tests/fluid_tests.cpp)
    target_link_libraries(fluid_tests PRIVATE tuff_core tuff_allocator)
    if(MSVC)
      target_compile_options(fluid_tests PRIVATE /UNDEBUG /W4 /utf-8)
    else()
      target_compile_options(fluid_tests PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME fluid COMMAND fluid_tests "${CMAKE_CURRENT_SOURCE_DIR}/assets/protocol775")
    set_tests_properties(fluid PROPERTIES TIMEOUT 60)
  endif()
  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/batch1_worldgen_fixes_test.cpp")
    add_executable(batch1_worldgen_fixes_test tests/batch1_worldgen_fixes_test.cpp)
    target_link_libraries(batch1_worldgen_fixes_test PRIVATE tuff_core tuff_allocator)
    if(MSVC)
      target_compile_options(batch1_worldgen_fixes_test PRIVATE /UNDEBUG /W4 /utf-8)
    else()
      target_compile_options(batch1_worldgen_fixes_test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME batch1_worldgen_fixes COMMAND batch1_worldgen_fixes_test
      "${CMAKE_CURRENT_SOURCE_DIR}/assets/worldgen26_1"
      "${CMAKE_CURRENT_BINARY_DIR}/batch1-worldgen-fixes-scratch")
    set_tests_properties(batch1_worldgen_fixes PROPERTIES TIMEOUT 120)
  endif()
  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/batch3_dragon_raid_spawn_test.cpp")
    add_executable(batch3_dragon_raid_spawn_test tests/batch3_dragon_raid_spawn_test.cpp)
    target_link_libraries(batch3_dragon_raid_spawn_test PRIVATE tuff_core tuff_allocator)
    if(MSVC)
      target_compile_options(batch3_dragon_raid_spawn_test PRIVATE /UNDEBUG /W4 /utf-8)
    else()
      target_compile_options(batch3_dragon_raid_spawn_test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME batch3_dragon_raid_spawn COMMAND batch3_dragon_raid_spawn_test
      "${CMAKE_CURRENT_SOURCE_DIR}/assets/worldgen26_1"
      "${CMAKE_CURRENT_BINARY_DIR}/batch3-dragon-raid-spawn-scratch")
    set_tests_properties(batch3_dragon_raid_spawn PROPERTIES TIMEOUT 120)
  endif()
  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/batch3_features_test.cpp")
    add_executable(batch3_features_test tests/batch3_features_test.cpp)
    target_link_libraries(batch3_features_test PRIVATE tuff_core tuff_allocator)
    if(MSVC)
      target_compile_options(batch3_features_test PRIVATE /UNDEBUG /W4 /utf-8)
    else()
      target_compile_options(batch3_features_test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME batch3_features COMMAND batch3_features_test
      "${CMAKE_CURRENT_SOURCE_DIR}/assets/worldgen26_1")
    set_tests_properties(batch3_features PROPERTIES TIMEOUT 120)
  endif()
  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/batch3_pipeline_gens_test.cpp")
    add_executable(batch3_pipeline_gens_test tests/batch3_pipeline_gens_test.cpp)
    target_link_libraries(batch3_pipeline_gens_test PRIVATE tuff_core tuff_allocator)
    if(MSVC)
      target_compile_options(batch3_pipeline_gens_test PRIVATE /UNDEBUG /W4 /utf-8)
    else()
      target_compile_options(batch3_pipeline_gens_test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME batch3_pipeline_gens COMMAND batch3_pipeline_gens_test
      "${CMAKE_CURRENT_SOURCE_DIR}/assets/worldgen26_1"
      "${CMAKE_CURRENT_BINARY_DIR}/batch3-pipeline-gens-scratch")
    set_tests_properties(batch3_pipeline_gens PROPERTIES TIMEOUT 120)
  endif()
  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/batch3_structures_test.cpp")
    add_executable(batch3_structures_test tests/batch3_structures_test.cpp)
    target_link_libraries(batch3_structures_test PRIVATE tuff_core tuff_allocator)
    if(MSVC)
      target_compile_options(batch3_structures_test PRIVATE /UNDEBUG /W4 /utf-8)
    else()
      target_compile_options(batch3_structures_test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME batch3_structures COMMAND batch3_structures_test
      "${CMAKE_CURRENT_SOURCE_DIR}/assets/worldgen26_1"
      "${CMAKE_CURRENT_SOURCE_DIR}/assets/loot26_1")
    set_tests_properties(batch3_structures PROPERTIES TIMEOUT 120)
  endif()
  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/batch5_weapons_leash_test.cpp")
    add_executable(batch5_weapons_leash_test tests/batch5_weapons_leash_test.cpp)
    target_link_libraries(batch5_weapons_leash_test PRIVATE tuff_core tuff_allocator)
    if(MSVC)
      target_compile_options(batch5_weapons_leash_test PRIVATE /UNDEBUG /W4 /utf-8)
    else()
      target_compile_options(batch5_weapons_leash_test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME batch5_weapons_leash COMMAND batch5_weapons_leash_test)
    set_tests_properties(batch5_weapons_leash PROPERTIES TIMEOUT 60)
  endif()
  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/batch6_world_gameplay_test.cpp")
    add_executable(batch6_world_gameplay_test tests/batch6_world_gameplay_test.cpp)
    target_link_libraries(batch6_world_gameplay_test PRIVATE tuff_core tuff_allocator)
    if(MSVC)
      target_compile_options(batch6_world_gameplay_test PRIVATE /UNDEBUG /W4 /utf-8)
    else()
      target_compile_options(batch6_world_gameplay_test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME batch6_world_gameplay COMMAND batch6_world_gameplay_test)
    set_tests_properties(batch6_world_gameplay PROPERTIES TIMEOUT 60)
  endif()
  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/server_world_layout_compat_test.cpp")
    add_executable(server_world_layout_compat_test tests/server_world_layout_compat_test.cpp)
    target_link_libraries(server_world_layout_compat_test PRIVATE tuff_core tuff_allocator)
    if(MSVC)
      target_compile_options(server_world_layout_compat_test PRIVATE /UNDEBUG /W4 /utf-8)
    else()
      target_compile_options(server_world_layout_compat_test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME server_world_layout_compat COMMAND server_world_layout_compat_test
      "${CMAKE_CURRENT_BINARY_DIR}/server-world-layout-compat-scratch")
  endif()
  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/batch6_cmds_loot_worldgen_test.cpp")
    add_executable(batch6_cmds_loot_worldgen_test tests/batch6_cmds_loot_worldgen_test.cpp)
    target_link_libraries(batch6_cmds_loot_worldgen_test PRIVATE tuff_core tuff_allocator)
    if(MSVC)
      target_compile_options(batch6_cmds_loot_worldgen_test PRIVATE /UNDEBUG /W4 /utf-8)
    else()
      target_compile_options(batch6_cmds_loot_worldgen_test PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME batch6_cmds_loot_worldgen COMMAND batch6_cmds_loot_worldgen_test
      "${CMAKE_CURRENT_SOURCE_DIR}/assets/loot26_1")
    set_tests_properties(batch6_cmds_loot_worldgen PROPERTIES TIMEOUT 120)
  endif()
  # The clientbound command tree is encoded by the protocol library, so the
  # command tests exercise it only when the optional server is part of the build.
  if(TARGET tuff_protocol AND TARGET command_tests)
    target_link_libraries(command_tests PRIVATE tuff_protocol)
    target_compile_definitions(command_tests PRIVATE TUFF_HAVE_PROTOCOL=1)
  endif()
  if(TARGET tuff_protocol AND TARGET world_and_datapack_commands_tests)
    target_link_libraries(world_and_datapack_commands_tests PRIVATE tuff_protocol)
    target_compile_definitions(world_and_datapack_commands_tests PRIVATE TUFF_HAVE_PROTOCOL=1)
  endif()
  if(TARGET tuff_protocol AND TARGET entity_data_scoreboard_commands_tests)
    target_link_libraries(entity_data_scoreboard_commands_tests PRIVATE tuff_protocol)
    target_compile_definitions(entity_data_scoreboard_commands_tests PRIVATE TUFF_HAVE_PROTOCOL=1)
  endif()
  if(TARGET tuff_protocol AND TARGET mob_spawning_tests)
    target_link_libraries(mob_spawning_tests PRIVATE tuff_protocol)
    target_compile_definitions(mob_spawning_tests PRIVATE TUFF_HAVE_PROTOCOL=1)
  endif()
  if(TARGET tuff_protocol AND TARGET worldgen_g2_biome_tests)
    target_link_libraries(worldgen_g2_biome_tests PRIVATE tuff_protocol)
    target_compile_definitions(worldgen_g2_biome_tests PRIVATE TUFF_HAVE_PROTOCOL=1)
  endif()
  if(TARGET tuff_protocol AND TARGET weather_tests)
    target_link_libraries(weather_tests PRIVATE tuff_protocol)
    target_compile_definitions(weather_tests PRIVATE TUFF_HAVE_PROTOCOL=1)
  endif()
  if(TARGET tuff_protocol AND TARGET block_entity_tests)
    target_link_libraries(block_entity_tests PRIVATE tuff_protocol)
    target_compile_definitions(block_entity_tests PRIVATE TUFF_HAVE_PROTOCOL=1)
  endif()
  if(TARGET tuff_protocol AND TARGET livestock_ai_tests)
    target_link_libraries(livestock_ai_tests PRIVATE tuff_protocol)
    target_compile_definitions(livestock_ai_tests PRIVATE TUFF_HAVE_PROTOCOL=1)
  endif()
  if(TARGET tuff_protocol AND TARGET item_behaviors_tests)
    target_link_libraries(item_behaviors_tests PRIVATE tuff_protocol)
    target_compile_definitions(item_behaviors_tests PRIVATE TUFF_HAVE_PROTOCOL=1)
  endif()
  if(TARGET tuff_protocol AND TARGET entity_event_and_synched_data_stage1_tests)
    target_link_libraries(entity_event_and_synched_data_stage1_tests PRIVATE tuff_protocol)
    target_compile_definitions(entity_event_and_synched_data_stage1_tests PRIVATE TUFF_HAVE_PROTOCOL=1)
  endif()

  # Accelerate test suite compilation:
  # 1) Optional -O0 (/Od) on test driver TUs in non-Debug builds (libraries stay optimized).
  # 2) Shared PCH anchors reused across compatible test executables via REUSE_FROM.
  set(_tuff_test_opt_flag "")
  if(TUFF_FAST_TEST_COMPILE)
    if(MSVC)
      set(_tuff_test_opt_flag "$<$<NOT:$<CONFIG:Debug>>:/Od>")
    else()
      set(_tuff_test_opt_flag "$<$<NOT:$<CONFIG:Debug>>:-O0>")
    endif()
  endif()

  set(_tuff_pch_anchor_src "${CMAKE_CURRENT_BINARY_DIR}/tuff_test_pch_anchor.cpp")
  if(NOT EXISTS "${_tuff_pch_anchor_src}")
    file(WRITE "${_tuff_pch_anchor_src}" "// Shared PCH anchor translation unit for test targets.\n")
  endif()

  if(TUFF_USE_PCH)
    set(_tuff_test_stl_pch
      <algorithm> <array> <cassert> <chrono> <cmath> <cstdint> <filesystem>
      <fstream> <functional> <iostream> <limits> <map> <memory> <numbers>
      <optional> <set> <span> <sstream> <stdexcept> <string> <string_view>
      <unordered_map> <utility> <vector>
    )

    add_library(tuff_test_core_pch OBJECT "${_tuff_pch_anchor_src}")
    target_link_libraries(tuff_test_core_pch PRIVATE tuff_core tuff_allocator)
    if(MSVC)
      target_compile_options(tuff_test_core_pch PRIVATE /UNDEBUG /W4 /utf-8 ${_tuff_test_opt_flag})
    else()
      target_compile_options(tuff_test_core_pch PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic ${_tuff_test_opt_flag})
    endif()
    target_precompile_headers(tuff_test_core_pch PRIVATE
      ${_tuff_test_stl_pch}
      <parallel_hashmap/phmap.h>
      <tuff/core/nbt.hpp>
      <tuff/world/block/block.hpp>
      <tuff/world/level/engine_types.hpp>
      <tuff/world/item/item.hpp>
      <tuff/world/entity/entity_base.hpp>
      <tuff/world/entity/living_entity.hpp>
      <tuff/world/entity/player.hpp>
      <tuff/world/entity/mob_base.hpp>
      <tuff/world/level/world.hpp>
      <tuff/world/level/world_observers.hpp>
    )

    add_library(tuff_test_sim_pch OBJECT "${_tuff_pch_anchor_src}")
    target_link_libraries(tuff_test_sim_pch PRIVATE tuff_simulation tuff_allocator)
    if(MSVC)
      target_compile_options(tuff_test_sim_pch PRIVATE /UNDEBUG /W4 /utf-8 ${_tuff_test_opt_flag})
    else()
      target_compile_options(tuff_test_sim_pch PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic ${_tuff_test_opt_flag})
    endif()
    target_precompile_headers(tuff_test_sim_pch PRIVATE
      ${_tuff_test_stl_pch}
      <tuff/world/block/block.hpp>
      <tuff/world/item/item.hpp>
      <tuff/simulation/fixed_grid_world.hpp>
      <tuff/simulation/standard_blocks_pack.hpp>
    )

    if(TARGET tuff_protocol)
      add_library(tuff_test_protocol_pch OBJECT "${_tuff_pch_anchor_src}")
      target_link_libraries(tuff_test_protocol_pch PRIVATE tuff_protocol tuff_allocator)
      if(MSVC)
        target_compile_options(tuff_test_protocol_pch PRIVATE /UNDEBUG /W4 /utf-8 ${_tuff_test_opt_flag})
      else()
        target_compile_options(tuff_test_protocol_pch PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic ${_tuff_test_opt_flag})
      endif()
      target_precompile_headers(tuff_test_protocol_pch PRIVATE
        ${_tuff_test_stl_pch}
        <parallel_hashmap/phmap.h>
        <tuff/core/nbt.hpp>
        <tuff/world/block/block.hpp>
        <tuff/world/level/engine_types.hpp>
        <tuff/world/item/item.hpp>
        <tuff/world/entity/entity_base.hpp>
      <tuff/world/entity/living_entity.hpp>
      <tuff/world/entity/player.hpp>
      <tuff/world/entity/mob_base.hpp>
        <tuff/world/level/world.hpp>
        <tuff/network/wire.hpp>
      )

      add_library(tuff_test_protocol_have_pch OBJECT "${_tuff_pch_anchor_src}")
      target_link_libraries(tuff_test_protocol_have_pch PRIVATE tuff_core tuff_protocol tuff_allocator)
      target_compile_definitions(tuff_test_protocol_have_pch PRIVATE TUFF_HAVE_PROTOCOL=1)
      if(MSVC)
        target_compile_options(tuff_test_protocol_have_pch PRIVATE /UNDEBUG /W4 /utf-8 ${_tuff_test_opt_flag})
      else()
        target_compile_options(tuff_test_protocol_have_pch PRIVATE -UNDEBUG -Wall -Wextra -Wpedantic ${_tuff_test_opt_flag})
      endif()
      target_precompile_headers(tuff_test_protocol_have_pch PRIVATE
        ${_tuff_test_stl_pch}
        <parallel_hashmap/phmap.h>
        <tuff/core/nbt.hpp>
        <tuff/world/block/block.hpp>
        <tuff/world/level/engine_types.hpp>
        <tuff/world/item/item.hpp>
        <tuff/world/entity/entity_base.hpp>
      <tuff/world/entity/living_entity.hpp>
      <tuff/world/entity/player.hpp>
      <tuff/world/entity/mob_base.hpp>
        <tuff/world/level/world.hpp>
        <tuff/world/level/world_observers.hpp>
        <tuff/network/wire.hpp>
      )

      add_library(tuff_test_protocol_nowarn_pch OBJECT "${_tuff_pch_anchor_src}")
      target_link_libraries(tuff_test_protocol_nowarn_pch PRIVATE tuff_protocol tuff_allocator)
      if(MSVC)
        target_compile_options(tuff_test_protocol_nowarn_pch PRIVATE /UNDEBUG /utf-8 ${_tuff_test_opt_flag})
      else()
        target_compile_options(tuff_test_protocol_nowarn_pch PRIVATE -UNDEBUG ${_tuff_test_opt_flag})
      endif()
      target_precompile_headers(tuff_test_protocol_nowarn_pch PRIVATE
        ${_tuff_test_stl_pch}
        <parallel_hashmap/phmap.h>
        <tuff/core/nbt.hpp>
        <tuff/world/block/block.hpp>
        <tuff/world/level/engine_types.hpp>
        <tuff/world/item/item.hpp>
        <tuff/world/entity/entity_base.hpp>
      <tuff/world/entity/living_entity.hpp>
      <tuff/world/entity/player.hpp>
      <tuff/world/entity/mob_base.hpp>
        <tuff/world/level/world.hpp>
        <tuff/network/wire.hpp>
      )
    endif()
  endif()

  get_directory_property(_tuff_all_targets BUILDSYSTEM_TARGETS)
  foreach(_t IN LISTS _tuff_all_targets)
    get_target_property(_ttype "${_t}" TYPE)
    if(NOT _ttype STREQUAL "EXECUTABLE")
      continue()
    endif()
    get_target_property(_tsrcs "${_t}" SOURCES)
    if(NOT _tsrcs MATCHES "(^|;)tests/")
      continue()
    endif()
    if(_tuff_test_opt_flag)
      target_compile_options("${_t}" PRIVATE ${_tuff_test_opt_flag})
    endif()
    if(NOT TUFF_USE_PCH)
      continue()
    endif()
    get_target_property(_tlibs "${_t}" LINK_LIBRARIES)
    get_target_property(_topts "${_t}" COMPILE_OPTIONS)
    get_target_property(_tdefs "${_t}" COMPILE_DEFINITIONS)
    get_target_property(_tincs "${_t}" INCLUDE_DIRECTORIES)
    if(NOT _tlibs)
      set(_tlibs "")
    endif()
    if(NOT _topts)
      set(_topts "")
    endif()
    if(NOT _tdefs)
      set(_tdefs "")
    endif()
    if(NOT _tincs)
      set(_tincs "")
    endif()
    # Skip targets with custom include dirs (e.g. PRIVATE src) so PCH flags stay exact.
    if(_tincs)
      continue()
    endif()
    set(_has_strict_warn FALSE)
    if(_topts MATCHES "(-Wall|/W4)")
      set(_has_strict_warn TRUE)
    endif()
    set(_has_undebug FALSE)
    if(_topts MATCHES "(-UNDEBUG|/UNDEBUG)")
      set(_has_undebug TRUE)
    endif()
    if(NOT _has_undebug)
      continue()
    endif()

    if(_tdefs STREQUAL "TUFF_HAVE_PROTOCOL=1" AND TARGET tuff_test_protocol_have_pch AND _has_strict_warn)
      target_precompile_headers("${_t}" REUSE_FROM tuff_test_protocol_have_pch)
    elseif(NOT _tdefs)
      if(_tlibs MATCHES "(^|;)tuff_protocol(;|$)" AND TARGET tuff_test_protocol_pch)
        if(_has_strict_warn)
          target_precompile_headers("${_t}" REUSE_FROM tuff_test_protocol_pch)
        else()
          target_precompile_headers("${_t}" REUSE_FROM tuff_test_protocol_nowarn_pch)
        endif()
      elseif(_tlibs MATCHES "(^|;)tuff_core(;|$)" AND _has_strict_warn AND NOT _tlibs MATCHES "(^|;)tuff_simulation(;|$)")
        target_precompile_headers("${_t}" REUSE_FROM tuff_test_core_pch)
      elseif(_tlibs MATCHES "(^|;)tuff_simulation(;|$)" AND _has_strict_warn AND NOT _tlibs MATCHES "(^|;)tuff_core(;|$)")
        target_precompile_headers("${_t}" REUSE_FROM tuff_test_sim_pch)
      endif()
    endif()
  endforeach()
endif()
