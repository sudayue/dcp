add_library(dcp_plugin_registration STATIC
    RegistrationSession.cpp
)

target_include_directories(dcp_plugin_registration
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(dcp_plugin_registration
    PUBLIC
        dcp::protocol
    PRIVATE
        dcp::brpc
        dcp::log
        dcp::plugin_sdk
        dcp::runtime_support
)
