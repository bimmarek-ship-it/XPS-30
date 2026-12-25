cmake_minimum_required(VERSION 3.22)
project(XS30Sampler VERSION 0.2.0 LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

if(DEFINED JUCE_DIR_LOCAL)
  add_subdirectory(${JUCE_DIR_LOCAL} JUCE)
else()
  include(FetchContent)
  FetchContent_Declare(JUCE GIT_REPOSITORY https://github.com/juce-framework/JUCE.git GIT_TAG 8.0.4 GIT_SHALLOW TRUE)
  FetchContent_MakeAvailable(JUCE)
endif()

juce_add_plugin(XS30 PRODUCT_NAME "XS-30 Sampler" COMPANY_NAME "MeuEstudio"
  IS_SYNTH TRUE NEEDS_MIDI_INPUT TRUE
  PLUGIN_MANUFACTURER_CODE Meue PLUGIN_CODE Xs30
  FORMATS VST3 Standalone VST3_CATEGORIES Instrument Sampler)

target_sources(XS30 PRIVATE Source/Plugin.cpp)

# ASIO (ASIO4ALL e placas de audio) no standalone para Windows
if(WIN32 AND DEFINED ASIOSDK_DIR)
  get_filename_component(ASIO_ABS "${ASIOSDK_DIR}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
  if(NOT EXISTS "${ASIO_ABS}/common/iasiodrv.h")
    message(FATAL_ERROR "SDK ASIO nao encontrado em ${ASIO_ABS}")
  endif()
  target_include_directories(XS30 PRIVATE "${ASIO_ABS}/common")
  target_compile_definitions(XS30 PUBLIC JUCE_ASIO=1)
  message(STATUS "ASIO ativado")
endif()
target_compile_definitions(XS30 PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_VST3_CAN_REPLACE_VST2=0 JUCE_USE_MP3AUDIOFORMAT=1)
target_link_libraries(XS30 PRIVATE juce::juce_audio_utils juce::juce_dsp
  PUBLIC juce::juce_recommended_config_flags)

option(XS30_TESTS "Teste de audio" OFF)
if(XS30_TESTS)
  juce_add_console_app(xs30_test)
  target_sources(xs30_test PRIVATE test/render.cpp)
  target_compile_definitions(xs30_test PRIVATE JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JucePlugin_Name="XS30")
  target_link_libraries(xs30_test PRIVATE juce::juce_audio_utils juce::juce_dsp)
endif()
