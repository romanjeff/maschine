# THROWAWAY SPIKE: finds out what Maschine+ really delivers to a plug-in. Not product code.
# Reuses the build modules and VST3 helpers of NI's examples (MIT), without changing them.
cmake_minimum_required(VERSION 3.25)
project(PadProbe VERSION 0.2.1 LANGUAGES CXX)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

set(LAB_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../vendor/maschine-plus-sdk-examples" CACHE PATH "NI's examples")
list(APPEND CMAKE_MODULE_PATH ${LAB_DIR}/cmake)
include(TargetLauncher)
include(Vst3Sdk)
include(AddPlugin)

add_subdirectory(${LAB_DIR}/common common)
add_subdirectory(${LAB_DIR}/tools/vst3render vst3render)

lab_add_plugin(PadProbe VERSION 0.2.1 PadProbe.cpp Worker.cpp)
target_link_libraries(PadProbe PRIVATE asound pthread)

# Plays the part of Maschine for what vst3render cannot supply: transport, step values, plug-in output.
add_executable(hosttest hosttest.cpp)
target_link_libraries(hosttest PRIVATE sdk_hosting dl)
