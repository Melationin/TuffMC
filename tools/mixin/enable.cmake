# Optional, isolated from builds that do not select any Mods.
if(NOT CMAKE_GENERATOR STREQUAL "Ninja" OR NOT CMAKE_SYSTEM_NAME STREQUAL "Linux"
   OR NOT CMAKE_CXX_COMPILER_ID STREQUAL "GNU" OR TUFF_UNITY_BUILD OR CMAKE_UNITY_BUILD)
  message(FATAL_ERROR "Mixin emission needs Linux, GCC, Ninja and Unity OFF")
endif()
if(NOT TUFF_MIXIN_TARGET OR NOT TARGET "${TUFF_MIXIN_TARGET}" OR NOT TUFF_MIXIN_SOURCES)
  message(FATAL_ERROR "Set TUFF_MIXIN_TARGET and TUFF_MIXIN_SOURCES for the selected Mods")
endif()

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set_property(TARGET "${TUFF_MIXIN_TARGET}" PROPERTY EXPORT_COMPILE_COMMANDS ON)
find_package(Python3 3.11 REQUIRED COMPONENTS Interpreter)
add_subdirectory(tools/mixin)
set(_mx_home "${CMAKE_CURRENT_LIST_DIR}")
set(_mx_base "${CMAKE_BINARY_DIR}/tuff-mixin/${TUFF_MIXIN_TARGET}")
set(_mx_args)
set(_mx_includes "${_mx_home}/include")
set(_mx_outputs)
foreach(_mod IN LISTS TUFF_MIXIN_MODS)
  get_filename_component(_path "${_mod}" ABSOLUTE BASE_DIR "${CMAKE_SOURCE_DIR}")
  list(APPEND _mx_args --mod "${_path}")
  list(APPEND _mx_includes "${_path}")
endforeach()
get_target_property(_mx_originals "${TUFF_MIXIN_TARGET}" SOURCES)
foreach(_file IN LISTS TUFF_MIXIN_SOURCES)
  list(FIND _mx_originals "${_file}" _pos)
  if(_pos EQUAL -1 OR NOT _file MATCHES "^src/.*[.]cpp$")
    message(FATAL_ERROR "Expected an original .cpp from ${TUFF_MIXIN_TARGET}: ${_file}")
  endif()
  set(_out "${_mx_base}/${_file}")
  get_filename_component(_dir "${CMAKE_SOURCE_DIR}/${_file}" DIRECTORY)
  list(REMOVE_AT _mx_originals ${_pos})
  list(INSERT _mx_originals ${_pos} "${_out}")
  list(APPEND _mx_outputs "${_out}")
  list(APPEND _mx_args --source "${_file}")
  set_source_files_properties("${_out}" PROPERTIES
    GENERATED TRUE INCLUDE_DIRECTORIES "${_mx_includes}" COMPILE_OPTIONS "-iquote${_dir}")
endforeach()

# Only advertise targets that are actually linked into the server.
set(_mx_catalog "${_mx_base}/compiled_mods.cpp")
if(TARGET tuff_server AND TUFF_MIXIN_TARGET MATCHES "^(tuff_protocol|tuff_core|tuff_server)$")
  set(_mx_server_manifest "${_mx_catalog}")
  set(_mx_server_report "${_mx_base}/report.json")
  add_dependencies(tuff_server tuff-mixin-scan)
endif()

# Revalidate on every build, including transitive header and manifest changes.
# Identical generated files keep their timestamps so Ninja can skip compilation.
add_custom_target(tuff_mixin_generate
  COMMAND "${Python3_EXECUTABLE}" -B "${_mx_home}/plan.py" --emit --mapped
          --root "${CMAKE_SOURCE_DIR}" --build "${CMAKE_BINARY_DIR}"
          --target "${TUFF_MIXIN_TARGET}" --scanner "$<TARGET_FILE:tuff-mixin-scan>"
          --resource-dir "${LLVM18_LIB_ROOT}/llvm-18/lib/clang/18" ${_mx_args}
  BYPRODUCTS ${_mx_outputs} "${_mx_base}/report.json" "${_mx_catalog}"
  DEPENDS tuff-mixin-scan
  VERBATIM)
set_property(TARGET "${TUFF_MIXIN_TARGET}" PROPERTY SOURCES "${_mx_originals}")
add_dependencies("${TUFF_MIXIN_TARGET}" tuff_mixin_generate)
