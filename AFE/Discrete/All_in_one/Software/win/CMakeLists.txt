# AFE Test Bench - C++ core (SOFTWARE_PLAN.md S4).  Builds on Windows (Visual Studio 2022:
# "Open Folder" or cmake -G "Visual Studio 17 2022") and on Linux (CI, run_checks.sh).
#
#   cmake -S win -B build/win && cmake --build build/win -j && ctest --test-dir build/win
cmake_minimum_required(VERSION 3.20)
project(AfeBench LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()

option(AFE_WERROR "warnings are errors" ON)
option(AFE_SANITIZE "AddressSanitizer + UBSan (gcc / clang)" OFF)
if(MSVC)
  set(AFE_WARN /W4 /permissive- /utf-8)
  if(AFE_WERROR)
    list(APPEND AFE_WARN /WX)
  endif()
else()
  set(AFE_WARN -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wno-sign-conversion)
  if(AFE_WERROR)
    list(APPEND AFE_WARN -Werror)
  endif()
endif()

# repository data shared with the Python prototype
get_filename_component(AFE_SOFTWARE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)

include(CTest)   # before the subdirectories: afeui registers a test too

add_subdirectory(afecore)

# UI (S5): Dear ImGui + ImPlot.  Windows: Win32 + Direct3D 11 application (afebench.exe).
# Every platform: afeui_shots, a headless build that renders scripted scenes with a software
# rasterizer to PNG (skin review against shared reference shots, CI without a display).
option(AFE_BUILD_UI "build the UI (fetches Dear ImGui, ImPlot, FreeType, stb)" ON)
if(AFE_BUILD_UI)
  add_subdirectory(third_party)
  add_subdirectory(afeui)
endif()

if(BUILD_TESTING)
  add_subdirectory(tests)
endif()
