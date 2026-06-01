# Generic plugin wrapper — built once, reused by all runtime-loaded plugins.
# Uses GenericDylibPlugin to read model_info.json → dlopen algorithm .so → dlsym calc function.
add_library(dcp_generic_plugin SHARED
    ${CMAKE_CURRENT_LIST_DIR}/GenericDylibPlugin.cpp
)
target_include_directories(dcp_generic_plugin PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}
    ${PROJECT_SOURCE_DIR}/third_party/include
)
target_link_libraries(dcp_generic_plugin PRIVATE
    dcp::plugin_sdk
    ${CMAKE_DL_LIBS}
)
target_compile_options(dcp_generic_plugin PRIVATE -Wno-error)
set_target_properties(dcp_generic_plugin PROPERTIES
    LIBRARY_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/lib"
)
message(STATUS "Generic plugin wrapper: libdcp_generic_plugin.so")
