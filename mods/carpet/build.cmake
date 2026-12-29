target_sources(tuff_core PRIVATE mods/carpet/settings.cpp mods/carpet/modules.cpp mods/carpet/player_persistence.cpp)
add_subdirectory(mods/carpet/tests EXCLUDE_FROM_ALL)

# Use the same version as --list-mods without linking server symbols into tuff_core.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS mods/carpet/mod.toml)
execute_process(COMMAND "${Python3_EXECUTABLE}" -c
  "import tomllib; print(tomllib.load(open('mods/carpet/mod.toml', 'rb'))['mod']['version'])"
  WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
  OUTPUT_VARIABLE carpet_version OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
set_property(SOURCE mods/carpet/settings.cpp APPEND PROPERTY COMPILE_DEFINITIONS
  TUFF_CARPET_VERSION="${carpet_version}")
