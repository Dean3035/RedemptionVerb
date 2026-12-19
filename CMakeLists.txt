cmake_minimum_required(VERSION 3.22)

project(RedemptionVerb VERSION 0.3.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Keep JUCE 8 pinned and cached locally outside build/ so incremental builds and clean rebuilds stay fast
include(FetchContent)
set(FETCHCONTENT_BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/.deps" CACHE PATH "Local cache for FetchContent dependencies")
if(EXISTS "${FETCHCONTENT_BASE_DIR}/juce-src/CMakeLists.txt")
    set(FETCHCONTENT_UPDATES_DISCONNECTED ON)
endif()

set(REDEMPTION_JUCE_TAG "8.0.18-security" CACHE STRING "Pinned JUCE 8 release tag")

FetchContent_Declare(
    JUCE
    GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
    GIT_TAG        ${REDEMPTION_JUCE_TAG}
    GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(JUCE)

# ------------------------------------------------------------------------------
# Main VST3 Plugin Target
# CRITICAL GUARDRAIL: COPY_PLUGIN_AFTER_BUILD MUST BE FALSE
# Daily builds never touch system/user VST3 folders (zero UAC, zero DAW DLL lock).
# Deployment happens ONLY via explicit `tools/build_and_test.ps1 -Deploy`.
# ------------------------------------------------------------------------------
juce_add_plugin(RedemptionVerb
    COMPANY_NAME                "RedemptionAudio"
    PRODUCT_NAME                "RedemptionVerb"
    PLUGIN_MANUFACTURER_CODE    Rdmp
    PLUGIN_CODE                 Rdvb
    FORMATS                     VST3
    IS_SYNTH                    FALSE
    NEEDS_MIDI_INPUT            FALSE
    NEEDS_MIDI_OUTPUT           FALSE
    IS_MIDI_EFFECT              FALSE
    EDITOR_WANTS_KEYBOARD_FOCUS FALSE
    COPY_PLUGIN_AFTER_BUILD     FALSE
    VST3_CATEGORIES             "Fx" "Reverb"
)

target_sources(RedemptionVerb
    PRIVATE
        Source/PluginProcessor.h
        Source/PluginProcessor.cpp
        Source/DSP/AudioGuardrails.h
        Source/DSP/IReverbEngine.h
        Source/DSP/PreDelay.h
        Source/DSP/InputFilterSVF.h
        Source/DSP/EngineSwitcher.h
        Source/DSP/DattorroPlateEngine.h
        Source/DSP/ModernFDNEngine.h
        Source/DSP/ShimmerEngine.h
        Source/DSP/NonlinEngine.h
        Source/DSP/ColorProcessor.h
        Source/DSP/StereoWidthAndPhase.h
        Source/DSP/SmartDucker.h
        Source/DSP/SpectrumFifo.h
        Source/Presets/PresetSchema.h
        Source/Presets/PresetManager.h
        Source/UI/Theme.h
        Source/UI/UiSettings.h
        Source/UI/CyberLookAndFeel.h
        Source/UI/SpectrumAnalyzer.h
        Source/UI/PluginEditor.h
        Source/UI/PluginEditor.cpp
)

target_include_directories(RedemptionVerb
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/Source"
)

target_compile_definitions(RedemptionVerb
    PUBLIC
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        JUCE_VST3_CAN_REPLACE_VST2=0
        JUCE_DISPLAY_SPLASH_SCREEN=0
        REDEMPTION_VERB_VERSION_STRING="${PROJECT_VERSION}"
        REDEMPTION_VERB_STAGE_LABEL="v0.3"
)

if(MSVC)
    target_compile_options(RedemptionVerb PRIVATE /utf-8 /W4)
endif()

target_link_libraries(RedemptionVerb
    PUBLIC
        juce::juce_audio_utils
        juce::juce_recommended_config_flags
        juce::juce_recommended_warning_flags
)

# ------------------------------------------------------------------------------
# Offline QA & DSP Unit Test Target (RedemptionVerbTests.exe)
# Links directly against the RedemptionVerb shared-code static library target.
# ------------------------------------------------------------------------------
juce_add_console_app(RedemptionVerbTests
    PRODUCT_NAME "RedemptionVerbTests"
)

target_sources(RedemptionVerbTests
    PRIVATE
        Tests/Main.cpp
)

target_compile_definitions(RedemptionVerbTests
    PRIVATE
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
)

if(MSVC)
    target_compile_options(RedemptionVerbTests PRIVATE /utf-8 /W4)
endif()

target_link_libraries(RedemptionVerbTests
    PRIVATE
        RedemptionVerb
        juce::juce_recommended_config_flags
        juce::juce_recommended_warning_flags
)
