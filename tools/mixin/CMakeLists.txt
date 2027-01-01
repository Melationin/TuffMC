# Standalone analysis tool. Do not add LLVM to the game's dependency graph.
cmake_minimum_required(VERSION 3.24)
project(tuff_mixin LANGUAGES CXX)
set(LLVM18_LIB_ROOT /usr/lib CACHE PATH "Ubuntu lib directory containing llvm-18")
set(LLVM18 "${LLVM18_LIB_ROOT}/llvm-18")
find_library(CLANG_CPP NAMES libclang-cpp.so.18.1 PATHS "${LLVM18}/lib" NO_DEFAULT_PATH REQUIRED)
find_library(LLVM_CPP NAMES libLLVM.so.18.1 libLLVM-18.so
             PATHS "${LLVM18_LIB_ROOT}/x86_64-linux-gnu" "${LLVM18}/lib" NO_DEFAULT_PATH REQUIRED)
add_executable(tuff-mixin-scan scan.cpp)
target_compile_features(tuff-mixin-scan PRIVATE cxx_std_20)
target_include_directories(tuff-mixin-scan SYSTEM PRIVATE "${LLVM18}/include")
target_compile_options(tuff-mixin-scan PRIVATE -Wall -Wextra)
target_link_libraries(tuff-mixin-scan PRIVATE "${CLANG_CPP}" "${LLVM_CPP}")
include(CTest)
if(BUILD_TESTING)
  find_package(Python3 3.11 REQUIRED COMPONENTS Interpreter)
  add_test(NAME mixin_plan COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/test_plan.py"
           "$<TARGET_FILE:tuff-mixin-scan>" "${LLVM18}/lib/clang/18")
endif()
