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

# All our own sources build with -Werror; the SDK's and vendor code do not.
file(GLOB_RECURSE own_sources CONFIGURE_DEPENDS core/*.cpp io/*.cpp plugin/*.cpp tests/*.cpp tools/*.cpp)
set_source_files_properties(${own_sources} PROPERTIES COMPILE_OPTIONS -Werror)

# Everything between the pads and the MIDI messages.
set(engine_sources core/Curve.cpp core/DestinationLearner.cpp core/Engine.cpp core/PadMatcher.cpp core/PadRules.cpp
    core/PressMatcher.cpp core/PressureEngine.cpp core/PressureOut.cpp core/VelocityMap.cpp)

# The Hub and what it needs, except for the MIDI connection.
set(hub_sources ${engine_sources} core/PadReport.cpp core/Preset.cpp core/PresetOut.cpp core/SavedPlace.cpp
    io/FindIoctl.cpp io/Hub.cpp io/HubPlace.cpp io/HubSend.cpp io/HubThread.cpp io/Log.cpp io/NoteLog.cpp io/PadSource.cpp
    io/PinLibrary.cpp io/Stats.cpp io/ThreadSetup.cpp)

# For the first line of the log. build.sh gives the commit, because it builds from a copy without the repository.
set(TP_GIT "unknown commit" CACHE STRING "The commit that is built")
set_property(SOURCE io/Hub.cpp tests/hub_test.cpp APPEND PROPERTY COMPILE_DEFINITIONS TP_VERSION="${PROJECT_VERSION}" TP_GIT="${TP_GIT}")

# The built-in presets, in the order of the Preset knob: presetlist_test checks that none is forgotten.
# The files themselves go into the plug-in; the source below is written again whenever one of them changes.
set(preset_texts "")
foreach(preset peak artemis analog-four-mk2 syntakt typhon digitone-2 tonverk)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS presets/${preset}.txt)
    file(READ presets/${preset}.txt text)
    string(APPEND preset_texts "    R\"PRESET(${text})PRESET\",\n")
endforeach()
set(preset_source ${CMAKE_CURRENT_BINARY_DIR}/BuiltInPresets.cpp)
file(WRITE ${preset_source}.new "// Made by CMakeLists.txt from presets/*.txt.
#include \"io/PresetList.h\"

static constexpr std::string_view kTexts[] = {
${preset_texts}};

std::span<const std::string_view> touchingpads::builtInPresets() { return kTexts; }
")
configure_file(${preset_source}.new ${preset_source} COPYONLY)  # leaves an unchanged file alone

lab_add_plugin(TouchingPads VERSION 0.1.0 plugin/TouchingPads.cpp plugin/Controller.cpp plugin/KnobText.cpp
    ${hub_sources} io/MidiLink.cpp io/PresetList.cpp ${preset_source})
target_link_libraries(TouchingPads PRIVATE asound pthread ${CMAKE_DL_LIBS})
target_include_directories(TouchingPads PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
# Without this, std::to_string and the like leave "unique" symbols in the library, and glibc then never
# unloads it: an updated plug-in would only be loaded after a restart of Maschine.
target_compile_options(TouchingPads PRIVATE -fno-gnu-unique)

# What the plug-in's MIDI connection sees, as a program for the device. It is not part of the plug-in.
add_executable(midilink_probe tools/midilink_probe.cpp tools/ConsoleLog.cpp io/MidiLink.cpp)
target_include_directories(midilink_probe PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(midilink_probe PRIVATE cxx_std_20)
target_compile_options(midilink_probe PRIVATE -Wall -Wextra)
target_link_libraries(midilink_probe PRIVATE asound)

# Each test is one program named <name>_test; build.sh runs every such program it finds.
function(tp_add_test name)
    add_executable(${name}_test tests/${name}_test.cpp ${ARGN})
    target_include_directories(${name}_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_compile_features(${name}_test PRIVATE cxx_std_20)
    target_compile_options(${name}_test PRIVATE -Wall -Wextra)
    target_link_libraries(${name}_test PRIVATE pthread ${CMAKE_DL_LIBS})
endfunction()

tp_add_test(smoke)
tp_add_test(destination core/DestinationLearner.cpp)
# Replays every recording in tests/data: put further ones there.
tp_add_test(matcher core/PadMatcher.cpp core/PadRules.cpp core/PressMatcher.cpp core/VelocityMap.cpp)
target_compile_definitions(matcher_test PRIVATE TEST_DATA="${CMAKE_CURRENT_SOURCE_DIR}/tests/data")
tp_add_test(curve core/Curve.cpp)
tp_add_test(engine ${engine_sources})
tp_add_test(soak ${engine_sources})
tp_add_test(queue)
# What a project keeps besides the knobs; no SDK in it.
tp_add_test(state core/SavedPlace.cpp)
# The preset format, and every file in presets/.
tp_add_test(preset core/Preset.cpp)
target_compile_definitions(preset_test PRIVATE PRESETS="${CMAKE_CURRENT_SOURCE_DIR}/presets")
# What a preset sends and when.
tp_add_test(presetout core/Preset.cpp core/PresetOut.cpp)
# What the knobs show as text.
tp_add_test(knobtext core/Preset.cpp plugin/KnobText.cpp)
# Which presets there are: built in, on the card, and from a project.
tp_add_test(presetlist core/Preset.cpp io/PresetList.cpp ${preset_source})
target_compile_definitions(presetlist_test PRIVATE PRESETS="${CMAKE_CURRENT_SOURCE_DIR}/presets")
tp_add_test(porttable)
tp_add_test(log io/Log.cpp io/PinLibrary.cpp io/ThreadSetup.cpp)
# What the log says about notes and counters, with a clock of the test's own.
tp_add_test(explain core/DestinationLearner.cpp io/Log.cpp io/NoteLog.cpp io/PinLibrary.cpp io/Stats.cpp io/ThreadSetup.cpp)
tp_add_test(padreport core/PadReport.cpp)
# The Hub with a pretend MIDI connection: the build PC has no ALSA sequencer.
tp_add_test(hub tests/FakeMidiLink.cpp ${hub_sources})

# Pretend libusbs, which the tests load themselves; -rdynamic lets them find the test's own ioctl.
foreach(fake fakeusb fakeusb_without_ioctl)
    add_library(${fake} SHARED tests/fakeusb.cpp)
    target_link_options(${fake} PRIVATE -Wl,-z,now -Wl,-z,relro)
endforeach()
set_target_properties(fakeusb PROPERTIES OUTPUT_NAME usb-1.0 SOVERSION 0)
set_target_properties(fakeusb_without_ioctl PROPERTIES OUTPUT_NAME usb-1.0.so.strange)
target_compile_definitions(fakeusb_without_ioctl PRIVATE NO_IOCTL)

add_dependencies(hub_test fakeusb)
target_compile_definitions(hub_test PRIVATE FAKEUSB="$<TARGET_FILE:fakeusb>")
target_link_options(hub_test PRIVATE -rdynamic)

tp_add_test(padsource core/PadReport.cpp io/FindIoctl.cpp io/PadSource.cpp io/PinLibrary.cpp)
add_dependencies(padsource_test fakeusb fakeusb_without_ioctl)
target_compile_definitions(padsource_test PRIVATE FAKEUSB="$<TARGET_FILE:fakeusb>"
    FAKEUSB_WITHOUT_IOCTL="$<TARGET_FILE:fakeusb_without_ioctl>")
target_link_options(padsource_test PRIVATE -rdynamic)
# With the device's own libusb, if it is on this PC; otherwise the test says that it is skipped.
tp_add_test(realusb core/PadReport.cpp io/FindIoctl.cpp io/PadSource.cpp io/PinLibrary.cpp)

# Loads the built plug-in the way a host does (build.sh passes its path).
tp_add_test(plugin ${vst3sdk_SOURCE_DIR}/public.sdk/source/common/memorystream.cpp)
target_link_libraries(plugin_test PRIVATE sdk_hosting asound)
add_dependencies(plugin_test TouchingPads)
# The plug-in itself with the pretend MIDI connection: the built one has no MIDI on the build PC.
tp_add_test(pluginmidi plugin/TouchingPads.cpp plugin/Controller.cpp plugin/KnobText.cpp ${hub_sources} io/PresetList.cpp ${preset_source}
    tests/FakeMidiLink.cpp ${vst3sdk_SOURCE_DIR}/public.sdk/source/common/memorystream.cpp)
target_compile_definitions(pluginmidi_test PRIVATE LAB_PLUGIN_VERSION="0")
target_link_libraries(pluginmidi_test PRIVATE lab_vst sdk_hosting)
# The same plug-in in a process that has a libusb.
tp_add_test(hook)
target_link_libraries(hook_test PRIVATE sdk_hosting asound)
target_link_options(hook_test PRIVATE -rdynamic)
add_dependencies(hook_test TouchingPads fakeusb)
target_compile_definitions(hook_test PRIVATE FAKEUSB="$<TARGET_FILE:fakeusb>")
