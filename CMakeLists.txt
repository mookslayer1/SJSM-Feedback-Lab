cmake_minimum_required(VERSION 3.22)

# These two must be set BEFORE project(), or CMake ignores them.
set(CMAKE_OSX_DEPLOYMENT_TARGET "11.0" CACHE STRING "Minimum macOS version")
set(CMAKE_OSX_ARCHITECTURES "arm64;x86_64" CACHE STRING "Build for Apple Silicon and Intel")

project(SJAMFeedbackLab VERSION 4.5.0)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# ---- Engine test (plain C++, no JUCE): simulated feedback loops ----
add_executable(EngineTest tests/sim_test.cpp)
target_include_directories(EngineTest PRIVATE Source)

# ---- The Mac app ----
include(FetchContent)
FetchContent_Declare(
    JUCE
    GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
    GIT_TAG 8.0.4
    GIT_SHALLOW TRUE)
FetchContent_MakeAvailable(JUCE)

juce_add_gui_app(FeedbackLab
    COMPANY_NAME "SJAM Audio"
    BUNDLE_ID com.sjamaudio.feedbacklab
    PRODUCT_NAME "SJAM Feedback Lab v4.5"
    VERSION 4.5.0
    ICON_BIG "${CMAKE_CURRENT_SOURCE_DIR}/Assets/AppIcon.png"
    MICROPHONE_PERMISSION_ENABLED TRUE
    MICROPHONE_PERMISSION_TEXT "SJAM Feedback Lab listens to your microphone to record and learn feedback events.")

target_sources(FeedbackLab PRIVATE
    Source/Main.cpp
    Source/MainComponent.cpp
    Source/Engine.cpp
    Source/TrainJob.cpp)

target_include_directories(FeedbackLab PRIVATE Source)

target_compile_definitions(FeedbackLab PRIVATE
    JUCE_PLUGINHOST_VST3=1
    JUCE_PLUGINHOST_AU=0
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_APPLICATION_NAME_STRING="$<TARGET_PROPERTY:FeedbackLab,JUCE_PRODUCT_NAME>"
    JUCE_APPLICATION_VERSION_STRING="$<TARGET_PROPERTY:FeedbackLab,JUCE_VERSION>")

target_link_libraries(FeedbackLab
    PRIVATE
        juce::juce_audio_utils
        juce::juce_audio_processors
        juce::juce_gui_extra
    PUBLIC
        juce::juce_recommended_config_flags)
