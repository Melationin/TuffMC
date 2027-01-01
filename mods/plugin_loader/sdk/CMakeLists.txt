cmake_minimum_required(VERSION 3.20)
project(TuffPlugin VERSION 1.4.0 LANGUAGES CXX)

include(CMakePackageConfigHelpers)
include(GNUInstallDirs)
add_library(SDK INTERFACE)
add_library(TuffPlugin::SDK ALIAS SDK)
target_compile_features(SDK INTERFACE cxx_std_20)
target_include_directories(SDK INTERFACE
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
  "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")

set(package_dir "${CMAKE_INSTALL_LIBDIR}/cmake/TuffPlugin")
write_basic_package_version_file(
  "${CMAKE_CURRENT_BINARY_DIR}/TuffPluginConfigVersion.cmake"
  COMPATIBILITY SameMajorVersion)
install(TARGETS SDK EXPORT TuffPluginTargets)
install(EXPORT TuffPluginTargets NAMESPACE TuffPlugin:: DESTINATION "${package_dir}")
install(DIRECTORY include/ DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
install(FILES cmake/TuffPluginConfig.cmake cmake/exports.map
  "${CMAKE_CURRENT_BINARY_DIR}/TuffPluginConfigVersion.cmake"
  DESTINATION "${package_dir}")
