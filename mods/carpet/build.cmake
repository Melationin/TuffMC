target_sources(tuff_core PRIVATE mods/carpet/settings.cpp mods/carpet/modules.cpp mods/carpet/player_persistence.cpp)
add_subdirectory(mods/carpet/tests EXCLUDE_FROM_ALL)
