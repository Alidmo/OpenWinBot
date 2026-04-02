# winbot_common — header-only INTERFACE library
#
# Carries Protocol.hpp and its nlohmann_json dependency to every target that
# links against it. Being INTERFACE means no compilation unit of its own;
# consumers just get the include path and transitive link requirements.

add_library(winbot_common INTERFACE)

target_include_directories(winbot_common INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}   # #include "Protocol.hpp"
)

target_link_libraries(winbot_common INTERFACE
    nlohmann_json::nlohmann_json
)
