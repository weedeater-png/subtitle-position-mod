cmake_minimum_required(VERSION 3.21)
project(SubtitlePosition CXX)

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "ViceHook plugins are x64 only")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

set(VICEHOOK_INC "F:/vicehook-main/sdk/inc" CACHE PATH "ViceHook SDK include folder")
set(VICEHOOK_LIB "F:/vicehook-main/build/Release/ViceHook.lib" CACHE FILEPATH "ViceHook.lib import library")

add_library(SubtitlePosition SHARED src/plugin.cpp)
set_target_properties(SubtitlePosition PROPERTIES SUFFIX ".asi")
target_include_directories(SubtitlePosition PRIVATE "${VICEHOOK_INC}")
target_link_libraries(SubtitlePosition PRIVATE "${VICEHOOK_LIB}")
target_compile_definitions(SubtitlePosition PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(SubtitlePosition PRIVATE /W4 /WX /utf-8)
