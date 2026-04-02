add_executable(win-actuator main.cpp)

target_link_libraries(win-actuator PRIVATE
    winbot_common
    cppzmq
)

# SendInput / PostMessage — required for Task 3 input injection
if(WIN32)
    target_link_libraries(win-actuator PRIVATE
        user32
    )
endif()

set_target_properties(win-actuator PROPERTIES
    OUTPUT_NAME "win-actuator"
)
