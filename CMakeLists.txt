cmake_minimum_required(VERSION 3.21)
project(OpenWinBot VERSION 1.0.0 LANGUAGES CXX)

# ── Language standard ────────────────────────────────────────────────────────
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# ── Windows compile-time flags ───────────────────────────────────────────────
if(WIN32)
    add_compile_definitions(
        UNICODE
        _UNICODE
        WIN32_LEAN_AND_MEAN
        NOMINMAX
        _WIN32_WINNT=0x0A00   # Target Windows 10+
    )
endif()

# ── Output directories ───────────────────────────────────────────────────────
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)

# ── Fetch third-party dependencies ───────────────────────────────────────────
include(cmake/FetchDeps.cmake)

# ── Project targets ──────────────────────────────────────────────────────────
add_subdirectory(common)
add_subdirectory(win-observer)
add_subdirectory(win-actuator)
