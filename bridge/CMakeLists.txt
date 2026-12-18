# The USB bridge: bridged (root program on the Maschine+) and, later, the VST3 plug-ins.
cmake_minimum_required(VERSION 3.25)
project(Bridge VERSION 0.1.0 LANGUAGES C CXX)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

# Third-party sources, kept out of the repository (git-ignored): libsamplerate/ and overwitch/ below this folder.
set(BRIDGE_VENDOR "${CMAKE_CURRENT_SOURCE_DIR}/../vendor" CACHE PATH "Third-party sources")
set(SAMPLERATE_DIR "${BRIDGE_VENDOR}/libsamplerate/libsamplerate-0.2.2")
if(NOT EXISTS ${SAMPLERATE_DIR}/src/samplerate.c)
    message(FATAL_ERROR "libsamplerate 0.2.2 not found at ${SAMPLERATE_DIR} (set BRIDGE_VENDOR)")
endif()

# The plug-ins: NI's build modules and VST3 helpers (MIT, vendor/maschine-plus-sdk-examples) and the Steinberg SDK,
# as in touchingpads/. Configure with -DFETCHCONTENT_SOURCE_DIR_VST3SDK=<checkout> to build without network access.
set(LAB_DIR "${BRIDGE_VENDOR}/maschine-plus-sdk-examples" CACHE PATH "NI's examples")
if(NOT EXISTS ${LAB_DIR}/cmake/AddPlugin.cmake)
    message(FATAL_ERROR "NI's examples not found at ${LAB_DIR} (set LAB_DIR or BRIDGE_VENDOR)")
endif()
list(APPEND CMAKE_MODULE_PATH ${LAB_DIR}/cmake)
include(TargetLauncher)
include(Vst3Sdk)
include(AddPlugin)
add_subdirectory(${LAB_DIR}/common lab_common)
# The SDK sends programs to bin/<config> (its validator stays there); ours stay at the top of the build folder.
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})

# Our own sources build with -Werror; the vendored ones do not.
file(GLOB_RECURSE own_sources CONFIGURE_DEPENDS core/*.cpp shm/*.cpp daemon/*.cpp plugin/*.cpp tests/*.cpp tools/*.cpp)
set_source_files_properties(${own_sources} PROPERTIES COMPILE_OPTIONS -Werror)

# libsamplerate: only src/*.c, with the config in third_party/samplerate/config.h; none of its build system runs.
add_library(samplerate_static STATIC
    ${SAMPLERATE_DIR}/src/samplerate.c ${SAMPLERATE_DIR}/src/src_linear.c
    ${SAMPLERATE_DIR}/src/src_sinc.c ${SAMPLERATE_DIR}/src/src_zoh.c)
target_include_directories(samplerate_static PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/third_party/samplerate ${SAMPLERATE_DIR}/src)
target_include_directories(samplerate_static PUBLIC ${SAMPLERATE_DIR}/include)
target_compile_definitions(samplerate_static PRIVATE HAVE_CONFIG_H)
target_compile_options(samplerate_static PRIVATE -w)
set_target_properties(samplerate_static PROPERTIES POSITION_INDEPENDENT_CODE ON)

# What the plug-ins and the daemon share: no GPL code, no I/O.
add_library(bridge_core STATIC core/Frames.cpp core/Ring.cpp core/Dll.cpp core/DriftLoop.cpp)
target_include_directories(bridge_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(bridge_core PUBLIC cxx_std_20)
target_compile_options(bridge_core PRIVATE -Wall -Wextra)
set_target_properties(bridge_core PROPERTIES POSITION_INDEPENDENT_CODE ON)

# The resampler, apart from bridge_core so that a plug-in can link bridge_core without libsamplerate.
add_library(bridge_dsp STATIC core/Resampler.cpp)
target_compile_options(bridge_dsp PRIVATE -Wall -Wextra)
target_link_libraries(bridge_dsp PUBLIC bridge_core PRIVATE samplerate_static)
set_target_properties(bridge_dsp PROPERTIES POSITION_INDEPENDENT_CODE ON)

# Shared memory between bridged and the plug-ins: device segments, the clock share, the plug-in side client.
# Links bridge_core only: never libsamplerate, libusb or ALSA, so the plug-ins can link it.
add_library(bridge_shm STATIC shm/Segment.cpp shm/ClockShare.cpp shm/BridgeClient.cpp)
target_compile_options(bridge_shm PRIVATE -Wall -Wextra)
target_link_libraries(bridge_shm PUBLIC bridge_core)
set_target_properties(bridge_shm PROPERTIES POSITION_INDEPENDENT_CODE ON)

# The simulated device, for the device-engine tests (daemon side, GPLv3).
add_library(bridge_sim STATIC daemon/SimBackend.cpp)
target_compile_options(bridge_sim PRIVATE -Wall -Wextra)
target_link_libraries(bridge_sim PUBLIC bridge_core pthread)

# Each test is one program named <name>_test; build.sh and sanitize.sh run every such program.
function(bridge_add_test name)
    add_executable(${name}_test tests/${name}_test.cpp ${ARGN})
    target_include_directories(${name}_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_compile_features(${name}_test PRIVATE cxx_std_20)
    target_compile_options(${name}_test PRIVATE -Wall -Wextra)
    target_link_libraries(${name}_test PRIVATE bridge_core pthread)
endfunction()

bridge_add_test(frames)
bridge_add_test(ring)
bridge_add_test(dll)
bridge_add_test(driftloop)
bridge_add_test(resampler_bench)
target_link_libraries(resampler_bench_test PRIVATE bridge_dsp)
bridge_add_test(segment)
target_link_libraries(segment_test PRIVATE bridge_shm)
bridge_add_test(client)
target_link_libraries(client_test PRIVATE bridge_shm)
bridge_add_test(simbackend)
target_link_libraries(simbackend_test PRIVATE bridge_sim)

# The device engine: back end -> drift loop -> resampler -> rings (daemon side, GPLv3).
add_library(bridge_engine STATIC daemon/DeviceEngine.cpp)
target_compile_options(bridge_engine PRIVATE -Wall -Wextra)
target_link_libraries(bridge_engine PUBLIC bridge_core bridge_dsp bridge_shm pthread)

bridge_add_test(engine)
target_link_libraries(engine_test PRIVATE bridge_engine bridge_sim bridge_shm)

# bridged's own parts (GPLv3): config.json, the log, the supervisor and its workers. No libusb here, so that the
# tests build on the PC without it; the libusb hotplug watcher is in bridged only.
add_library(bridge_daemon STATIC daemon/Config.cpp daemon/Log.cpp daemon/Realtime.cpp daemon/Supervisor.cpp
    daemon/Worker.cpp daemon/Daemon.cpp)
target_compile_options(bridge_daemon PRIVATE -Wall -Wextra)
target_link_libraries(bridge_daemon PUBLIC bridge_engine bridge_shm bridge_core pthread)

# The daemon (GPLv3, see daemon/LICENSE-GPLv3).
add_executable(bridged daemon/main.cpp daemon/UsbWatcher.cpp)
target_compile_options(bridged PRIVATE -Wall -Wextra)
target_link_libraries(bridged PRIVATE bridge_daemon usb-1.0 asound pthread)

bridge_add_test(config)
target_link_libraries(config_test PRIVATE bridge_daemon)
bridge_add_test(log)
target_link_libraries(log_test PRIVATE bridge_daemon)
bridge_add_test(supervisor)
target_link_libraries(supervisor_test PRIVATE bridge_daemon bridge_sim bridge_shm)
bridge_add_test(install)
target_compile_definitions(install_test PRIVATE BRIDGE_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")

# The bridge plug-ins, all in ONE library (Bridge.vst3), so that a Maschine process has one ClockShare (Task 4).
# Ruling 6: they link bridge_shm and bridge_core only: no libsamplerate, no libusb, no ALSA, nothing of daemon/.
lab_add_plugin(Bridge VERSION ${PROJECT_VERSION} plugin/Factory.cpp plugin/Receiver.cpp plugin/ProcessClock.cpp
    plugin/DeviceList.cpp)
target_include_directories(Bridge PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(Bridge PRIVATE bridge_shm pthread)
# Without this, inline statics leave "unique" symbols, and glibc never unloads the library (see touchingpads).
# The same for every static library linked into it: one "unique" symbol anywhere pins the whole library (bridge_shm
# has std::to_string's digit table; the PC compiler makes std::piecewise_construct one in the VST3 SDK's objects).
# build.sh checks that none is left; receiver_test checks that the library really goes on dlclose.
target_compile_options(Bridge PRIVATE -fno-gnu-unique)
foreach(lib bridge_shm bridge_core lab_vst sdk sdk_common base pluginterfaces)
    get_target_property(type ${lib} TYPE)
    if(NOT type STREQUAL "INTERFACE_LIBRARY")
        target_compile_options(${lib} PRIVATE -fno-gnu-unique)
    endif()
endforeach()

# Loads the built plug-in the way a host does.
bridge_add_test(receiver ${vst3sdk_SOURCE_DIR}/public.sdk/source/common/memorystream.cpp)
target_link_libraries(receiver_test PRIVATE bridge_shm sdk_hosting ${CMAKE_DL_LIBS})
add_dependencies(receiver_test Bridge)
target_compile_definitions(receiver_test PRIVATE BRIDGE_PLUGIN_SO="$<TARGET_FILE:Bridge>")

# A PC host for the plug-in: two instances on two real-time threads (see tools/hostclock.cpp).
add_executable(hostclock tools/hostclock.cpp
    ${vst3sdk_SOURCE_DIR}/public.sdk/source/common/memorystream.cpp
    ${vst3sdk_SOURCE_DIR}/public.sdk/source/vst/hosting/module_linux.cpp
    ${vst3sdk_SOURCE_DIR}/public.sdk/source/vst/hosting/plugprovider.cpp)
target_compile_features(hostclock PRIVATE cxx_std_20)
target_compile_options(hostclock PRIVATE -Wall -Wextra)
target_link_libraries(hostclock PRIVATE sdk_hosting pthread ${CMAKE_DL_LIBS})
add_dependencies(hostclock Bridge)
