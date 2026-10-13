add_library(dcp_prepared_field STATIC src/FieldWireFormat.cpp)
target_include_directories(dcp_prepared_field PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(dcp_prepared_field PRIVATE dcp::warnings)
set_target_properties(dcp_prepared_field PROPERTIES
    POSITION_INDEPENDENT_CODE ON CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
