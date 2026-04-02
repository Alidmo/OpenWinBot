include(FetchContent)

# ── libzmq ───────────────────────────────────────────────────────────────────
# Core ZeroMQ C library. We build it statically so executables are self-
# contained (no libzmq.dll to ship alongside .exe).
set(ZMQ_BUILD_TESTS    OFF CACHE BOOL "" FORCE)
set(WITH_PERF_TOOL     OFF CACHE BOOL "" FORCE)
set(WITH_DOCS          OFF CACHE BOOL "" FORCE)
set(ENABLE_CPACK       OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS  OFF CACHE BOOL "" FORCE)   # force static

FetchContent_Declare(
    libzmq
    GIT_REPOSITORY https://github.com/zeromq/libzmq.git
    GIT_TAG        v4.3.5
    GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(libzmq)

# ── cppzmq ───────────────────────────────────────────────────────────────────
# Header-only modern C++ wrapper around libzmq.
# We bypass cppzmq's own CMakeLists (which runs find_package(ZeroMQ)) and
# create the INTERFACE target ourselves — simpler and avoids config-file
# lookup issues when everything is built in the same FetchContent session.
FetchContent_Declare(
    cppzmq
    GIT_REPOSITORY https://github.com/zeromq/cppzmq.git
    GIT_TAG        v4.10.0
    GIT_SHALLOW    TRUE
)
FetchContent_GetProperties(cppzmq)
if(NOT cppzmq_POPULATED)
    FetchContent_Populate(cppzmq)
    add_library(cppzmq INTERFACE)
    target_include_directories(cppzmq INTERFACE ${cppzmq_SOURCE_DIR})
    # Link against the static libzmq target produced above.
    # ZMQ_STATIC tells zmq.hpp to skip __declspec(dllimport).
    target_link_libraries(cppzmq INTERFACE libzmq-static)
    target_compile_definitions(cppzmq INTERFACE ZMQ_STATIC)
    if(WIN32)
        # libzmq static needs these on Windows
        target_link_libraries(cppzmq INTERFACE ws2_32 iphlpapi)
    endif()
endif()

# ── nlohmann/json ────────────────────────────────────────────────────────────
FetchContent_Declare(
    nlohmann_json
    GIT_REPOSITORY https://github.com/nlohmann/json.git
    GIT_TAG        v3.11.3
    GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(nlohmann_json)
