# afeui - the application (SOFTWARE_PLAN.md 6): windows, skins, plots, the board workers.
# afeui_lib holds everything but main(), so the Win32 program and the headless screenshot
# program share it.
file(GLOB AFEUI_SOURCES CONFIGURE_DEPENDS
     ${CMAKE_CURRENT_SOURCE_DIR}/src/app/*.cpp ${CMAKE_CURRENT_SOURCE_DIR}/src/ui/*.cpp
     ${CMAKE_CURRENT_SOURCE_DIR}/src/skin/*.cpp)
add_library(afeui_lib STATIC ${AFEUI_SOURCES} ${CMAKE_CURRENT_SOURCE_DIR}/src/platform/softraster.cpp)
target_include_directories(afeui_lib PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(afeui_lib PUBLIC afecore imgui)
find_package(Threads REQUIRED)
target_link_libraries(afeui_lib PUBLIC Threads::Threads)
target_compile_options(afeui_lib PRIVATE ${AFE_WARN})

add_executable(afeui_shots ${CMAKE_CURRENT_SOURCE_DIR}/src/platform/main_shots.cpp)
target_link_libraries(afeui_shots PRIVATE afeui_lib)
target_compile_options(afeui_shots PRIVATE ${AFE_WARN})

if(WIN32)
  enable_language(RC)
  add_executable(afebench WIN32 ${CMAKE_CURRENT_SOURCE_DIR}/src/platform/main_win32.cpp
                 ${CMAKE_CURRENT_SOURCE_DIR}/res/afebench.rc)   # program icon
  set_source_files_properties(${CMAKE_CURRENT_SOURCE_DIR}/res/afebench.rc PROPERTIES
                              OBJECT_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/res/afebench.ico)
  target_include_directories(afebench PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/res)
  target_link_libraries(afebench PRIVATE afeui_lib imgui_win32 comdlg32 shell32 ole32 dbghelp)
  target_compile_definitions(afebench PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
  target_compile_options(afebench PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:${AFE_WARN}>")
  # installed copy: afebench.exe with shared\ (fonts, JSON, languages and help) beside it
  add_custom_command(TARGET afebench POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${AFE_SOFTWARE_DIR}/shared/fonts $<TARGET_FILE_DIR:afebench>/shared/fonts
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${AFE_SOFTWARE_DIR}/shared/json $<TARGET_FILE_DIR:afebench>/shared/json
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${AFE_SOFTWARE_DIR}/shared/lang $<TARGET_FILE_DIR:afebench>/shared/lang
    COMMAND ${CMAKE_COMMAND} -E copy ${AFE_SOFTWARE_DIR}/win/third_party/LICENSES.md $<TARGET_FILE_DIR:afebench>/LICENSES.md)
endif()

if(BUILD_TESTING)
  # GoogleTest comes from win/tests (added after this directory: find it the same way)
  find_package(GTest QUIET)
  if(NOT GTest_FOUND)
    include(FetchContent)
    FetchContent_Declare(googletest URL https://github.com/google/googletest/archive/refs/tags/v1.14.0.zip)
    set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(googletest)
  endif()
  add_executable(afeui_tests ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_worker.cpp ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_app.cpp)
  target_link_libraries(afeui_tests PRIVATE afeui_lib GTest::gtest GTest::gtest_main)
  target_compile_options(afeui_tests PRIVATE ${AFE_WARN})
  include(GoogleTest)
  gtest_discover_tests(afeui_tests DISCOVERY_TIMEOUT 60)
  add_test(NAME afeui_shots_vs_reference
           COMMAND afeui_shots --out ${CMAKE_BINARY_DIR}/shots --compare ${AFE_SOFTWARE_DIR}/win/afeui/shots)
endif()
