cmake_minimum_required(VERSION 3.16)
project(distance_calculator)

# ISS-024 posture (mirrors the root CMakeLists.txt): pin the modern Boost
# discovery policy before any find_package() so CMake does not emit the
# "Policy CMP0167 is not set" developer warning.
if(POLICY CMP0167)
  cmake_policy(SET CMP0167 NEW)
endif()

if (NOT CMAKE_BUILD_TYPE)
    message(STATUS "Setting build type to 'Release' as none was specified.")
    set(CMAKE_BUILD_TYPE "Release" CACHE
        STRING "Choose the type of build." FORCE)
endif()
set(CMAKE_CXX_FLAGS "-Wall -Wextra")
set(CMAKE_CXX_FLAGS_DEBUG "-g")
set(CMAKE_CXX_FLAGS_RELEASE "-O2 -march=native")


# Boost headers/libs for the graph distance calculator (program_options,
# graph, regex components).
find_package(Boost
    REQUIRED
    COMPONENTS program_options graph regex
    )

set(CMAKE_CXX_STANDARD 14)

add_executable(distance.bin distance.bin.cc)
target_link_libraries(distance.bin ${Boost_LIBRARIES})
