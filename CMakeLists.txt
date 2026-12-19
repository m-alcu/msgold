cmake_minimum_required(VERSION 3.16)
project(msgold C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# SDL3's exported CMake config is unreliable on some installs, so locate it
# through pkg-config instead.
find_package(PkgConfig REQUIRED)
pkg_check_modules(SDL3 REQUIRED IMPORTED_TARGET sdl3)
add_library(SDL3::SDL3 ALIAS PkgConfig::SDL3)
find_package(Threads REQUIRED)

# vendored SQLite amalgamation (same as fondos-openbank): all data lives in
# one msgold.db file
add_library(sqlite3 STATIC src/vendor/sqlite/sqlite3.c)
target_include_directories(sqlite3 PUBLIC src/vendor/sqlite)
target_compile_definitions(sqlite3 PRIVATE SQLITE_THREADSAFE=1 SQLITE_DQS=0
    SQLITE_OMIT_LOAD_EXTENSION)
target_link_libraries(sqlite3 PUBLIC Threads::Threads ${CMAKE_DL_LIBS})
if(UNIX)
    target_link_libraries(sqlite3 PUBLIC m)
endif()
# optimised even in Debug builds: nobody steps through sqlite3.c
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(sqlite3 PRIVATE -O2)
endif()

set(IMGUI_DIR src/vendor/imgui)
add_executable(msgold
    src/main.cpp
    src/gold.cpp
    src/store.cpp
    src/ui.cpp
    src/chart.cpp
    ${IMGUI_DIR}/imgui.cpp
    ${IMGUI_DIR}/imgui_draw.cpp
    ${IMGUI_DIR}/imgui_tables.cpp
    ${IMGUI_DIR}/imgui_widgets.cpp
    ${IMGUI_DIR}/imgui_impl_sdl3.cpp
    ${IMGUI_DIR}/imgui_impl_sdlrenderer3.cpp
)
target_include_directories(msgold PRIVATE ${IMGUI_DIR})
target_link_libraries(msgold PRIVATE SDL3::SDL3 Threads::Threads sqlite3)

# unit tests for the pure domain layer and the SQLite store; no SDL or ImGui
enable_testing()
add_executable(gold_tests tests/gold_tests.cpp src/gold.cpp src/store.cpp)
target_include_directories(gold_tests PRIVATE src)
target_link_libraries(gold_tests PRIVATE sqlite3)
add_test(NAME gold_tests COMMAND gold_tests)
