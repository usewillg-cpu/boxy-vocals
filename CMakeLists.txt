cmake_minimum_required(VERSION 3.22)
project(VocalUnbox VERSION 1.0.0)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
include(FetchContent)
FetchContent_Declare(JUCE GIT_REPOSITORY https://github.com/juce-framework/JUCE.git GIT_TAG 8.0.4 GIT_SHALLOW ON)
FetchContent_MakeAvailable(JUCE)
juce_add_plugin(VocalUnbox
  COMPANY_NAME "John Francis Ramos"
  PLUGIN_MANUFACTURER_CODE Jfrm
  PLUGIN_CODE Vubx
  FORMATS VST3
  VST3_CATEGORIES Fx EQ
  PRODUCT_NAME "Vocal Unbox")
target_sources(VocalUnbox PRIVATE Plugin.cpp)
target_compile_definitions(VocalUnbox PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_VST3_CAN_REPLACE_VST2=0)
target_link_libraries(VocalUnbox PRIVATE juce::juce_audio_utils juce::juce_dsp
  PUBLIC juce::juce_recommended_config_flags juce::juce_recommended_lto_flags)
