# Third-party libraries of the UI (SOFTWARE_PLAN.md 6.1), fetched at configure time and
# pinned.  None of them is compiled with the project's warning flags.
#   Dear ImGui 1.91.9 (MIT), ImPlot (MIT), FreeType 2.13.3 (FTL / GPLv2, used under the
#   FreeType License), stb_image_write (public domain / MIT)
include(FetchContent)
set(FETCHCONTENT_QUIET ON)
if(POLICY CMP0135)
  cmake_policy(SET CMP0135 NEW)   # extracted files get the extraction time
endif()

FetchContent_Declare(imgui
  URL https://github.com/ocornut/imgui/archive/refs/tags/v1.91.9.tar.gz
  URL_HASH SHA256=3872a5f90df78fced023c1945f4466b654fd74573370b77b17742149763a7a7c)
FetchContent_Declare(implot
  URL https://github.com/epezent/implot/archive/72de27832d1e6299bcc930ce01073d899d420392.tar.gz
  URL_HASH SHA256=ab006ec1446f02140c271bce9615023aeb2b7b72efe6c83d8f15d774310af26c)
FetchContent_Declare(freetype
  URL https://github.com/freetype/freetype/archive/refs/tags/VER-2-13-3.tar.gz
  URL_HASH SHA256=bc5c898e4756d373e0d991bab053036c5eb2aa7c0d5c67e8662ddc6da40c4103)
FetchContent_Declare(stb
  URL https://raw.githubusercontent.com/nothings/stb/6b5799bae8a1fe3792691ef4b72ae26434c3e799/stb_image_write.h
  URL_HASH SHA256=5d89edc8bffd848f3e138b2a1dbec67aadbed591894bde16ade7c83dc233af9b
  DOWNLOAD_NO_EXTRACT TRUE)

# FreeType: no optional dependencies (the fonts are plain TrueType)
set(FT_DISABLE_ZLIB ON CACHE BOOL "" FORCE)
set(FT_DISABLE_BZIP2 ON CACHE BOOL "" FORCE)
set(FT_DISABLE_PNG ON CACHE BOOL "" FORCE)
set(FT_DISABLE_HARFBUZZ ON CACHE BOOL "" FORCE)
set(FT_DISABLE_BROTLI ON CACHE BOOL "" FORCE)
set(SKIP_INSTALL_ALL ON CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(imgui implot freetype stb)

add_library(imgui STATIC
  ${imgui_SOURCE_DIR}/imgui.cpp ${imgui_SOURCE_DIR}/imgui_draw.cpp ${imgui_SOURCE_DIR}/imgui_tables.cpp
  ${imgui_SOURCE_DIR}/imgui_widgets.cpp ${imgui_SOURCE_DIR}/imgui_demo.cpp
  ${imgui_SOURCE_DIR}/misc/freetype/imgui_freetype.cpp ${imgui_SOURCE_DIR}/misc/cpp/imgui_stdlib.cpp
  ${implot_SOURCE_DIR}/implot.cpp ${implot_SOURCE_DIR}/implot_items.cpp)
target_include_directories(imgui SYSTEM PUBLIC ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends
                           ${imgui_SOURCE_DIR}/misc/cpp ${implot_SOURCE_DIR} ${stb_SOURCE_DIR})
target_compile_definitions(imgui PUBLIC IMGUI_ENABLE_FREETYPE IMGUI_DISABLE_OBSOLETE_FUNCTIONS
                           IMGUI_USE_WCHAR32)
target_link_libraries(imgui PUBLIC freetype)
set(AFE_IMGUI_SOURCE_DIR ${imgui_SOURCE_DIR} PARENT_SCOPE)
if(WIN32)
  add_library(imgui_win32 STATIC ${imgui_SOURCE_DIR}/backends/imgui_impl_win32.cpp
                                 ${imgui_SOURCE_DIR}/backends/imgui_impl_dx11.cpp)
  target_link_libraries(imgui_win32 PUBLIC imgui d3d11 d3dcompiler dxgi dwmapi)
endif()
