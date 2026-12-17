# TouchingPads: a silent VST3 instrument that sends pad pressure and CCs to hardware synths.
# Reuses the build modules and VST3 helpers of NI's examples (MIT) without changing them.
cmake_minimum_required(VERSION 3.25)
project(TouchingPads VERSION 0.1.0 LANGUAGES CXX)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

set(LAB_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../vendor/maschine-plus-sdk-examples" CACHE PATH "NI's examples")
list(APPEND CMAKE_MODULE_PATH ${LAB_DIR}/cmake)
include(TargetLauncher)
include(Vst3Sdk)
include(AddPlugin)

add_subdirectory(${LAB_DIR}/common common)
add_subdirectory(${LAB_DIR}/tools/vst3render vst3render)

# Our own sources build with -Werror; the SDK's and vendor code do not.
lab_add_plugin(TouchingPads VERSION 0.1.0 plugin/TouchingPads.cpp)
set_source_files_properties(plugin/TouchingPads.cpp PROPERTIES COMPILE_OPTIONS -Werror)
target_include_directories(TouchingPads PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})

# Each test is one program named <name>_test; build.sh runs every such program it finds.
function(tp_add_test name)
    add_executable(${name}_test tests/${name}_test.cpp ${ARGN})
    target_include_directories(${name}_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_compile_options(${name}_test PRIVATE -Wall -Wextra)
    set_source_files_properties(tests/${name}_test.cpp PROPERTIES COMPILE_OPTIONS -Werror)
endfunction()

tp_add_test(smoke)

# Loads the built plug-in the way a host does (build.sh passes its path).
tp_add_test(plugin ${vst3sdk_SOURCE_DIR}/public.sdk/source/common/memorystream.cpp)
target_compile_features(plugin_test PRIVATE cxx_std_20)
target_link_libraries(plugin_test PRIVATE sdk_hosting ${CMAKE_DL_LIBS})
add_dependencies(plugin_test TouchingPads)
