# Only built when explicitly requested. Carpet checks are independent of CTest.
set(checks rules player settings gameplay persistence logger track extension rotation mechanism)
if(TARGET tuff_protocol)
  list(APPEND checks menu)
endif()

set(commands)
set(dependencies)
foreach(check IN LISTS checks)
  set(exe carpet_${check}_tests)
  add_executable(${exe} ${check}_tests.cpp)
  target_include_directories(${exe} PRIVATE .. "${PROJECT_SOURCE_DIR}/src")
  if(check STREQUAL "menu")
    target_link_libraries(${exe} PRIVATE tuff_protocol tuff_allocator)
  else()
    target_link_libraries(${exe} PRIVATE tuff_core tuff_allocator)
  endif()
  list(APPEND dependencies ${exe})
  list(APPEND commands COMMAND "$<TARGET_FILE:${exe}>")
endforeach()

if(TARGET tuff_server)
  list(APPEND dependencies tuff_server)
  foreach(script IN ITEMS server player_wire redstone)
    list(APPEND commands COMMAND "${Python3_EXECUTABLE}" -B
         "${CMAKE_CURRENT_SOURCE_DIR}/test_${script}.py" "$<TARGET_FILE:tuff_server>")
  endforeach()
endif()

add_custom_target(carpet_check
  ${commands}
  DEPENDS ${dependencies}
  USES_TERMINAL VERBATIM)
