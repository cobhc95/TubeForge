cmake_minimum_required(VERSION 3.22)
project(TubForgeUnified VERSION 0.2.5 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(FetchContent)

# a JUCE copy in third_party/ is used when present (no download); otherwise JUCE 8.0.9 is fetched from GitHub
if(EXISTS "${CMAKE_SOURCE_DIR}/third_party/JUCE/CMakeLists.txt" AND NOT FETCHCONTENT_SOURCE_DIR_JUCE)
    set(FETCHCONTENT_SOURCE_DIR_JUCE "${CMAKE_SOURCE_DIR}/third_party/JUCE")
endif()

FetchContent_Declare(
    JUCE
    GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
    GIT_TAG 8.0.9
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(JUCE)

set(TUBFORGE_FORMATS VST3 Standalone)
if(APPLE)
    list(APPEND TUBFORGE_FORMATS AU)
endif()

# Release builds (the GitHub downloads): file named TubeForge.vst3 and no path of this machine inside the plugin.
# Local builds keep the file name the owner's REAPER projects use and find the engine in this folder.
option(TUBFORGE_RELEASE "Build the public release" OFF)
if(TUBFORGE_RELEASE)
    set(TUBFORGE_FILE_NAME "TubeForge")
else()
    set(TUBFORGE_FILE_NAME "TubeForge - Unified")
endif()

# The reverb's recorded rooms (made by Tools/prepare_reverb_ir.py; credits in Resources/reverb/CREDITS.md), built in
juce_add_binary_data(TubForgeReverbData HEADER_NAME BinaryData.h NAMESPACE BinaryData SOURCES
    Resources/reverb/room.flac   Resources/reverb/room.json
    Resources/reverb/studio.flac Resources/reverb/studio.json
    Resources/reverb/hall.flac   Resources/reverb/hall.json
    Resources/reverb/arena.flac  Resources/reverb/arena.json
    Resources/logo/tubeforge.svg)

juce_add_plugin(TubForge
    COMPANY_NAME "TubeForge Audio"
    BUNDLE_ID "com.tubeforge.unified"
    IS_SYNTH FALSE
    NEEDS_MIDI_INPUT FALSE
    NEEDS_MIDI_OUTPUT FALSE
    IS_MIDI_EFFECT FALSE
    EDITOR_WANTS_KEYBOARD_FOCUS FALSE
    COPY_PLUGIN_AFTER_BUILD FALSE
    PLUGIN_MANUFACTURER_CODE Tbfg
    PLUGIN_CODE TfUn
    FORMATS ${TUBFORGE_FORMATS}
    PRODUCT_NAME "${TUBFORGE_FILE_NAME}"
    PLUGIN_NAME "TubeForge"
    VST3_CATEGORIES "Fx" "Distortion"
    ICON_BIG "${CMAKE_SOURCE_DIR}/Resources/logo/tubeforge-256.png"
    ICON_SMALL "${CMAKE_SOURCE_DIR}/Resources/logo/tubeforge-32.png"
)

target_sources(TubForge
    PRIVATE
        Source/PluginProcessor.cpp
        Source/dsp/NamKernelAvx.cpp
        Source/dsp/NamKernelAvx2.cpp
        Source/PluginEditor.cpp
        Source/gate/SmartGatePanel.cpp
        Source/tuner/TunerStrip.cpp
        Source/CapturesPanel.cpp
        Source/reverb/RoomIR.cpp
        Source/reverb/ReverbPanel.cpp
)

target_include_directories(TubForge
    PRIVATE
        Source
)

target_compile_definitions(TubForge
    PUBLIC
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        JUCE_VST3_CAN_REPLACE_VST2=0
        JUCE_DISPLAY_SPLASH_SCREEN=0
        JUCE_MODAL_LOOPS_PERMITTED=1
)
if(TUBFORGE_RELEASE)
    target_compile_definitions(TubForge PUBLIC TUBFORGE_PRESETS_FOLDER="TubeForge")
else()
    target_compile_definitions(TubForge PUBLIC TUBFORGE_PROJECT_ROOT="${CMAKE_SOURCE_DIR}")
endif()

target_link_libraries(TubForge
    PRIVATE
        juce::juce_audio_utils
        juce::juce_dsp
        TubForgeReverbData
    PUBLIC
        juce::juce_recommended_config_flags
        juce::juce_recommended_lto_flags
        juce::juce_recommended_warning_flags
)

# The program of its own (TubeForge.exe): JUCE's standalone window with ASIO, so a guitar can be played through an
# audio interface without a DAW.  external/asiosdk holds the three ASIO headers of Steinberg's ASIO SDK 2.3.4, used
# under its GPL v3 licence (external/asiosdk/LICENSE.txt); the start-up is Source/standalone/StandaloneApp.cpp.
if(WIN32)
    target_compile_definitions(TubForge PUBLIC JUCE_ASIO=1)
    target_include_directories(TubForge PUBLIC "${CMAKE_SOURCE_DIR}/external/asiosdk")
endif()
if(TARGET TubForge_Standalone)
    target_compile_definitions(TubForge PUBLIC JUCE_USE_CUSTOM_PLUGIN_STANDALONE_APP=1)
    target_sources(TubForge_Standalone PRIVATE Source/standalone/StandaloneApp.cpp)
endif()

# The neural amp's inner loops for processors with AVX: this one file is compiled for AVX and only called after a
# run-time check (OfficialNamEngine.h).  No whole-program optimisation for it, so its code stays in its own file.
if (MSVC)
    set_source_files_properties(Source/dsp/NamKernelAvx.cpp PROPERTIES COMPILE_OPTIONS "/arch:AVX;/GL-")
    set_source_files_properties(Source/dsp/NamKernelAvx2.cpp PROPERTIES COMPILE_OPTIONS "/arch:AVX2;/GL-")
else()
    set_source_files_properties(Source/dsp/NamKernelAvx.cpp PROPERTIES COMPILE_OPTIONS "-mavx")
    set_source_files_properties(Source/dsp/NamKernelAvx2.cpp PROPERTIES COMPILE_OPTIONS "-mavx2;-mfma")
endif()

# Offline bench of the REAL plugin processor (CPU use + output for null tests against the engine)
juce_add_console_app(TubForgeBench PRODUCT_NAME "TubForgeBench")
target_sources(TubForgeBench PRIVATE Tools/BenchMain.cpp Tools/UiTest.cpp Tools/AmpTest.cpp Tools/GateTest.cpp Tools/GateBenchEntry.cpp Tools/ReverbTest.cpp Source/PluginProcessor.cpp Source/PluginEditor.cpp
    Source/dsp/NamKernelAvx.cpp
    Source/dsp/NamKernelAvx2.cpp
    Source/gate/SmartGatePanel.cpp Source/tuner/TunerStrip.cpp Source/CapturesPanel.cpp
    Source/reverb/RoomIR.cpp Source/reverb/ReverbPanel.cpp)
target_include_directories(TubForgeBench PRIVATE Source)
target_compile_definitions(TubForgeBench PRIVATE
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_DISPLAY_SPLASH_SCREEN=0 JUCE_MODAL_LOOPS_PERMITTED=1
    TUBFORGE_PROJECT_ROOT="${CMAKE_SOURCE_DIR}" TUBFORGE_BENCH=1 JUCE_PLUGINHOST_VST3=1
    JucePlugin_Name="TubeForge" JucePlugin_VersionString="${PROJECT_VERSION}" JucePlugin_IsSynth=0 JucePlugin_WantsMidiInput=0 JucePlugin_ProducesMidiOutput=0
    JucePlugin_IsMidiEffect=0 JucePlugin_EditorRequiresKeyboardFocus=0 JucePlugin_Build_Standalone=0)
if(MSVC)
    target_link_options(TubForgeBench PRIVATE /STACK:16777216)   # tests keep whole plugin instances on the stack
endif()
target_link_libraries(TubForgeBench PRIVATE juce::juce_audio_utils juce::juce_dsp TubForgeReverbData
    PUBLIC juce::juce_recommended_config_flags juce::juce_recommended_lto_flags)

# TubeForge Gate: the Smart Gate as a plugin of its own, to put in front of any amp
juce_add_plugin(TubeForgeGate
    COMPANY_NAME "TubeForge Audio"
    BUNDLE_ID "com.tubeforge.gate"
    IS_SYNTH FALSE
    NEEDS_MIDI_INPUT FALSE
    NEEDS_MIDI_OUTPUT FALSE
    IS_MIDI_EFFECT FALSE
    EDITOR_WANTS_KEYBOARD_FOCUS FALSE
    COPY_PLUGIN_AFTER_BUILD FALSE
    PLUGIN_MANUFACTURER_CODE Tbfg
    PLUGIN_CODE TfGt
    FORMATS ${TUBFORGE_FORMATS}
    PRODUCT_NAME "TubeForge Gate"
    PLUGIN_NAME "TubeForge Gate"
    VST3_CATEGORIES "Fx" "Dynamics"
)
target_sources(TubeForgeGate PRIVATE Source/gate/GatePlugin.cpp Source/gate/SmartGatePanel.cpp)
target_include_directories(TubeForgeGate PRIVATE Source)
if(TUBFORGE_RELEASE)
    target_compile_definitions(TubeForgeGate PUBLIC TUBFORGE_PRESETS_FOLDER="TubeForge")
endif()
target_compile_definitions(TubeForgeGate PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_VST3_CAN_REPLACE_VST2=0 JUCE_DISPLAY_SPLASH_SCREEN=0)
target_link_libraries(TubeForgeGate
    PRIVATE juce::juce_audio_utils
    PUBLIC juce::juce_recommended_config_flags juce::juce_recommended_lto_flags juce::juce_recommended_warning_flags)

# JUCE's Windows resource rule omits Info.txt from its dependencies. Refresh
# Explorer's file and product versions on incremental version bumps too.
if(WIN32)
    foreach(component IN ITEMS TubForge TubeForgeGate TubForgeBench)
        if(TARGET ${component}_rc_lib)
            get_target_property(rc_dir ${component} JUCE_GENERATED_SOURCES_DIRECTORY)
            get_target_property(rc_info ${component} JUCE_INFO_FILE)
            add_custom_command(OUTPUT "${rc_dir}/${component}_resources.rc" APPEND DEPENDS "${rc_info}")
        endif()
    endforeach()
endif()
