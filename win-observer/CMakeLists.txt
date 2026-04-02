add_executable(win-observer main.cpp)

target_link_libraries(win-observer PRIVATE
    winbot_common
    cppzmq
)

# COM is sufficient for client-side IUIAutomation access —
# uiautomationcore.lib is only needed for provider-side (server) code.
if(WIN32)
    target_link_libraries(win-observer PRIVATE
        ole32      # CoInitializeEx, CoCreateInstance, CoUninitialize
        oleaut32   # BSTR / SysFreeString
    )
endif()

set_target_properties(win-observer PROPERTIES
    OUTPUT_NAME "win-observer"
)
