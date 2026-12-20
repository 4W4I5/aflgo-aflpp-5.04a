# Top-level project for the AFLGo instrumenter (out-of-tree LLVM/Clang build).
# Mirrors the products of instrument/Makefile under CMake; does not build LLVM
# from source. Pin a toolchain with -DLLVM_DIR / -DClang_DIR, e.g.:
#   cmake -S . -B build-llvm18 \
#     -DCMAKE_C_COMPILER=/usr/lib/llvm-18/bin/clang \
#     -DCMAKE_CXX_COMPILER=/usr/lib/llvm-18/bin/clang++ \
#     -DLLVM_DIR=/usr/lib/llvm-18/lib/cmake/llvm \
#     -DClang_DIR=/usr/lib/llvm-18/lib/cmake/clang
cmake_minimum_required(VERSION 3.16)
project(aflgo_instrumenter LANGUAGES C CXX)

# ISS-024: pin the modern Boost discovery policy before any find_package()
# so CMake does not emit the "Policy CMP0167 is not set" developer warning
# (mirrors the instrument/Makefile build posture under CMake).
if(POLICY CMP0167)
  cmake_policy(SET CMP0167 NEW)
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  message(STATUS "Setting build type to Release as none was specified.")
  set(CMAKE_BUILD_TYPE "Release" CACHE STRING "Choose the type of build." FORCE)
endif()

# System LLVM CMake package (headers, libraries, module files).
find_package(LLVM REQUIRED CONFIG)
message(STATUS "LLVM ${LLVM_PACKAGE_VERSION} include dirs: ${LLVM_INCLUDE_DIRS}")

# Clang toolchain check. The distro Clang package may ship only the shared
# libclang, so imported Clang targets are not required here; validate the
# package directory passed via -DClang_DIR and record the compiler version.
if(NOT IS_DIRECTORY "${Clang_DIR}")
  message(FATAL_ERROR "Clang_DIR does not exist: ${Clang_DIR}")
endif()
execute_process(
  COMMAND ${CMAKE_CXX_COMPILER} --version
  OUTPUT_VARIABLE AFLGO_CLANG_VERSION_OUT
  OUTPUT_STRIP_TRAILING_WHITESPACE)
string(REGEX REPLACE "\n.*" "" AFLGO_CLANG_VERSION_LINE "${AFLGO_CLANG_VERSION_OUT}")
message(STATUS "Clang package dir: ${Clang_DIR}")
message(STATUS "Compiler: ${AFLGO_CLANG_VERSION_LINE}")

# Mirrors the instrument/Makefile AFLGO_TRACING knob (default OFF): enable
# per-BB profiling hooks (llvm_profiling_call) inside aflgo-pass.
option(AFLGO_TRACING "Enable AFLGO BB-name tracing hooks in aflgo-pass" OFF)

# Instrumentation pass plugin, loaded by clang with -fpass-plugin.
add_library(aflgo-pass MODULE instrument/aflgo-pass.so.cc)
set_target_properties(aflgo-pass PROPERTIES
  PREFIX ""
  SUFFIX ".so"
  CXX_STANDARD 17
  CXX_STANDARD_REQUIRED YES
  POSITION_INDEPENDENT_CODE ON)
target_include_directories(aflgo-pass SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS})
target_compile_definitions(aflgo-pass PRIVATE -D_GNU_SOURCE)
# ISS-024: match instrument/Makefile's warning posture (-Wall with
# pointer-sign relaxed) so the CMake path does not diverge from it.
target_compile_options(aflgo-pass PRIVATE -fno-rtti -Wall -Wno-pointer-sign)
if(AFLGO_TRACING)
  target_compile_definitions(aflgo-pass PRIVATE -DAFLGO_TRACING=1)
endif()

# Wrapper driver that injects the pass when compiling user code.
add_executable(aflgo-clang instrument/aflgo-clang.c)
set_target_properties(aflgo-clang PROPERTIES C_STANDARD 11)
# Stamp the LLVM major so aflgo-clang can refuse a cross-major plugin load
# (mirrors the instrument/Makefile -DAFL_PASS_LLVM_MAJOR stamp). Derive the
# major from LLVM_PACKAGE_VERSION (e.g. "23.1.8" -> 23); an empty value
# would expand to "vmajor != " in aflgo-clang.c and fail compilation.
string(REGEX REPLACE "^([0-9]+).*" "\\1" AFLGO_LLVM_MAJOR "${LLVM_PACKAGE_VERSION}")
if(NOT AFLGO_LLVM_MAJOR MATCHES "^[0-9]+$")
  message(FATAL_ERROR "Could not derive LLVM major from '${LLVM_PACKAGE_VERSION}'")
endif()
target_compile_definitions(aflgo-clang PRIVATE -D_GNU_SOURCE
  -DAFL_PASS_LLVM_MAJOR=${AFLGO_LLVM_MAJOR})
# ISS-024: match instrument/Makefile's warning posture (-Wall with the
# pointer-signedness noise C string handling legitimately produces relaxed)
# so the CMake path does not diverge from the Makefile build.
target_compile_options(aflgo-clang PRIVATE -Wall -Wno-pointer-sign)

# Distance calculator (Boost-based graph utility).
# Mirrors distance/distance_calculator/CMakeLists.txt: one C++14 executable
# linked against Boost program_options, graph and regex.
# (CMP0167 is pinned near the top of this file, before any find_package().)
find_package(Boost REQUIRED COMPONENTS program_options graph regex)
add_executable(distance.bin distance/distance_calculator/distance.bin.cc)
set_target_properties(distance.bin PROPERTIES
  CXX_STANDARD 14
  CXX_STANDARD_REQUIRED YES)
target_compile_options(distance.bin PRIVATE -Wall -Wextra)
target_link_libraries(distance.bin PRIVATE ${Boost_LIBRARIES})
