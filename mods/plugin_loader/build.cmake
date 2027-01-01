if(NOT TARGET tuff_server OR NOT TUFF_MIXIN_TARGET STREQUAL "tuff_core")
  message(FATAL_ERROR "tuff.plugin_loader requires tuff_server and TUFF_MIXIN_TARGET=tuff_core")
endif()

target_sources(tuff_core PRIVATE mods/plugin_loader/bridge/commands.cpp
  mods/plugin_loader/bridge/mining.cpp mods/plugin_loader/bridge/action.cpp
  mods/plugin_loader/bridge/interaction.cpp)
set_property(SOURCE mods/plugin_loader/bridge/interaction.cpp APPEND PROPERTY
  INCLUDE_DIRECTORIES "${CMAKE_SOURCE_DIR}")
set_property(SOURCE mods/plugin_loader/host/inventory.cpp mods/plugin_loader/host/gui.cpp APPEND PROPERTY
  INCLUDE_DIRECTORIES "${CMAKE_SOURCE_DIR}/src")
set(_pl_hooks
  src/network/container_menu/container_menu.cpp
  src/network/container_menu/crafting_menu.cpp
  src/network/container_menu/merchant_menu.cpp
  src/network/container_menu/station_menu.cpp
  src/network/session.cpp
  src/network/session_gameplay_and_peers.cpp
  src/network/session_world_interaction.cpp
  src/world/block/entity/containers.cpp
  src/world/block/entity/piston.cpp
  src/world/block/redstone/diode.cpp
  src/world/entity/entity_base.cpp
  src/world/entity/explosion.cpp
  src/world/entity/inside_block_effects.cpp
  src/world/entity/item/item_entity.cpp
  src/world/entity/living_entity.cpp
  src/world/entity/mob.cpp
  src/world/entity/mob/allay.cpp
  src/world/entity/mob/end_mobs.cpp
  src/world/entity/mob/illagers.cpp
  src/world/entity/mob/overworld_monsters.cpp
  src/world/entity/mob/piglin.cpp
  src/world/entity/mob/piglin_ai.cpp
  src/world/entity/mob/tamable_and_pets.cpp
  src/world/entity/mob/villager.cpp
  src/world/entity/mob/wave2_animals.cpp
  src/world/entity/player_block_interaction.cpp
  src/world/entity/player_game_mode.cpp
  src/world/entity/projectile/projectile.cpp
  src/world/entity/vehicle/boat.cpp
  src/world/entity/vehicle/minecart.cpp
  src/world/entity/world_entities.cpp
  src/world/fluid/fluid_flow.cpp
  src/world/item/item_combat_use.cpp
  src/world/item/item_use.cpp
  src/world/level/block_updates.cpp
  src/world/level/chunk_storage.cpp
  src/world/level/player_data_storage.cpp
  src/world/level/spawning/natural_spawner.cpp
  src/world/level/weather.cpp)
foreach(_pl_hook IN LISTS _pl_hooks)
  if(_pl_hook IN_LIST TUFF_MIXIN_SOURCES)
    # Use a uniform profile on generated translation units.
    list(APPEND _pl_units_hook ${_mx_outputs})
  else()
    list(APPEND _pl_units_hook ${_pl_hook})
  endif()
endforeach()
list(REMOVE_DUPLICATES _pl_units_hook)
set_property(SOURCE ${_pl_units_hook} APPEND PROPERTY COMPILE_DEFINITIONS TUFF_PLUGIN_LOADER)
set_property(SOURCE ${_pl_units_hook} APPEND PROPERTY INCLUDE_DIRECTORIES
  "${CMAKE_SOURCE_DIR}" "${CMAKE_CURRENT_LIST_DIR}")
target_sources(tuff_server PRIVATE
  mods/plugin_loader/host/gui.cpp
  mods/plugin_loader/host/server.cpp
  mods/plugin_loader/host/inventory.cpp
  mods/plugin_loader/host/world.cpp
  mods/plugin_loader/host/entity.cpp
  mods/plugin_loader/host/host.cpp
  mods/plugin_loader/host/hub.cpp
  mods/plugin_loader/runtime/storage.cpp
  mods/plugin_loader/runtime/worker.cpp
  mods/plugin_loader/runtime/services.cpp
  mods/plugin_loader/runtime/events.cpp
  mods/plugin_loader/host/instance.cpp
  mods/plugin_loader/host/game.cpp
  mods/plugin_loader/host/commands.cpp
  mods/plugin_loader/runtime/catalog.cpp
  mods/plugin_loader/runtime/library.cpp)
target_link_libraries(tuff_server PRIVATE ${CMAKE_DL_LIBS})
target_compile_definitions(tuff_server PRIVATE TUFF_PLUGIN_LOADER)
target_include_directories(tuff_server PRIVATE "${CMAKE_CURRENT_LIST_DIR}"
  "${CMAKE_CURRENT_LIST_DIR}/sdk/include")
add_custom_target(plugin_loader_probe
  COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_LIST_DIR}/tests/probe/run.py"
  VERBATIM)

add_executable(plugin_catalog_test EXCLUDE_FROM_ALL
  mods/plugin_loader/tests/catalog.cpp mods/plugin_loader/runtime/catalog.cpp)
add_executable(plugin_scheduler_test EXCLUDE_FROM_ALL mods/plugin_loader/tests/scheduler.cpp)
target_compile_options(plugin_scheduler_test PRIVATE -UNDEBUG)
add_executable(plugin_commands_test EXCLUDE_FROM_ALL
  mods/plugin_loader/tests/commands.cpp mods/plugin_loader/host/commands.cpp
  mods/plugin_loader/runtime/catalog.cpp)
target_include_directories(plugin_commands_test PRIVATE "${CMAKE_CURRENT_LIST_DIR}/sdk/include")
target_link_libraries(plugin_commands_test PRIVATE tuff_core tuff_allocator)
set(_pl_units)
foreach(_part IN ITEMS storage events worker services)
  add_executable(plugin_${_part}_test EXCLUDE_FROM_ALL
    mods/plugin_loader/tests/${_part}.cpp mods/plugin_loader/runtime/${_part}.cpp)
  target_include_directories(plugin_${_part}_test PRIVATE "${CMAKE_CURRENT_LIST_DIR}/sdk/include")
  target_compile_options(plugin_${_part}_test PRIVATE -UNDEBUG)
  list(APPEND _pl_units plugin_${_part}_test)
endforeach()
add_executable(plugin_server_loader EXCLUDE_FROM_ALL
  mods/plugin_loader/tests/server_loader.cpp mods/plugin_loader/runtime/library.cpp
  mods/plugin_loader/runtime/catalog.cpp)
target_link_libraries(plugin_server_loader PRIVATE ${CMAKE_DL_LIBS})
target_include_directories(plugin_server_loader PRIVATE "${CMAKE_CURRENT_LIST_DIR}"
  "${CMAKE_CURRENT_LIST_DIR}/sdk/include")
add_executable(plugin_actions_test EXCLUDE_FROM_ALL mods/plugin_loader/tests/events_live.cpp)
target_link_libraries(plugin_actions_test PRIVATE tuff_core tuff_allocator)
add_executable(plugin_inventory_test EXCLUDE_FROM_ALL
  mods/plugin_loader/tests/inventory.cpp mods/plugin_loader/host/inventory.cpp
  mods/plugin_loader/host/game.cpp mods/plugin_loader/host/commands.cpp
  mods/plugin_loader/runtime/catalog.cpp)
target_link_libraries(plugin_inventory_test PRIVATE tuff_protocol tuff_allocator)
target_compile_options(plugin_inventory_test PRIVATE -UNDEBUG)
target_compile_definitions(plugin_inventory_test PRIVATE TUFF_INVENTORY_FIXTURE)
target_include_directories(plugin_inventory_test PRIVATE "${CMAKE_CURRENT_LIST_DIR}"
  "${CMAKE_CURRENT_LIST_DIR}/host" "${CMAKE_CURRENT_LIST_DIR}/sdk/include")
foreach(_part IN ITEMS vital_core weather combat_events combat_paths physics_events craft travel)
  add_executable(plugin_${_part}_test EXCLUDE_FROM_ALL mods/plugin_loader/tests/${_part}.cpp)
  target_link_libraries(plugin_${_part}_test PRIVATE tuff_protocol tuff_allocator)
  target_compile_options(plugin_${_part}_test PRIVATE -UNDEBUG)
  target_include_directories(plugin_${_part}_test PRIVATE "${CMAKE_CURRENT_LIST_DIR}/sdk/include")
  list(APPEND _pl_units plugin_${_part}_test)
endforeach()
add_executable(plugin_gui_test EXCLUDE_FROM_ALL
  mods/plugin_loader/tests/gui_live.cpp mods/plugin_loader/host/gui.cpp
  mods/plugin_loader/host/inventory.cpp mods/plugin_loader/host/game.cpp
  mods/plugin_loader/host/commands.cpp mods/plugin_loader/runtime/catalog.cpp)
target_link_libraries(plugin_gui_test PRIVATE tuff_protocol tuff_allocator)
target_compile_options(plugin_gui_test PRIVATE -UNDEBUG)
target_compile_definitions(plugin_gui_test PRIVATE TUFF_INVENTORY_FIXTURE)
target_include_directories(plugin_gui_test PRIVATE "${CMAKE_CURRENT_LIST_DIR}"
  "${CMAKE_CURRENT_LIST_DIR}/host" "${CMAKE_CURRENT_LIST_DIR}/sdk/include")
list(APPEND _pl_units plugin_gui_test)
add_custom_target(plugin_loader_tests
  COMMAND "$<TARGET_FILE:plugin_vital_core_test>"
  COMMAND "$<TARGET_FILE:plugin_weather_test>"
  COMMAND "$<TARGET_FILE:plugin_combat_events_test>"
  COMMAND "$<TARGET_FILE:plugin_combat_paths_test>"
          "${CMAKE_SOURCE_DIR}/assets/worldgen26_1" "${CMAKE_SOURCE_DIR}/assets/protocol775"
  COMMAND "$<TARGET_FILE:plugin_physics_events_test>"
  COMMAND "$<TARGET_FILE:plugin_craft_test>"
  COMMAND "$<TARGET_FILE:plugin_travel_test>"
  COMMAND "$<TARGET_FILE:plugin_gui_test>" "${CMAKE_SOURCE_DIR}/assets/protocol775"
  COMMAND "$<TARGET_FILE:plugin_actions_test>"
  COMMAND "$<TARGET_FILE:plugin_inventory_test>" "${CMAKE_SOURCE_DIR}/assets/protocol775"
  COMMAND "$<TARGET_FILE:plugin_storage_test>"
  COMMAND "$<TARGET_FILE:plugin_events_test>"
  COMMAND "$<TARGET_FILE:plugin_worker_test>"
  COMMAND "$<TARGET_FILE:plugin_services_test>"
  COMMAND "$<TARGET_FILE:plugin_catalog_test>"
  COMMAND "$<TARGET_FILE:plugin_scheduler_test>"
  COMMAND "$<TARGET_FILE:plugin_commands_test>"
  COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_LIST_DIR}/tests/sdk/run.py"
  COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_LIST_DIR}/tests/library.py"
  DEPENDS plugin_server_loader plugin_actions_test plugin_inventory_test ${_pl_units} plugin_catalog_test plugin_scheduler_test plugin_commands_test plugin_loader_probe
  VERBATIM)
