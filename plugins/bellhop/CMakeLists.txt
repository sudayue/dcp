# Bellhop DCP plugin - compiles to libbellhop_plugin.so
# Links against bellhop_core for bhc_interface

add_library(bellhop_plugin SHARED
    BellhopPlugin.cpp
)

target_include_directories(bellhop_plugin
    PRIVATE
        ${PROJECT_SOURCE_DIR}/src/common
        ${DCP_THIRD_PARTY_INCLUDE}
)

target_link_libraries(bellhop_plugin PRIVATE bellhop_core)

# Ensure C ABI symbols are exported
set_target_properties(bellhop_plugin PROPERTIES
    CXX_VISIBILITY_PRESET hidden
    C_VISIBILITY_PRESET hidden
)

target_compile_options(bellhop_plugin PRIVATE -Wno-error)
