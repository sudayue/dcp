add_library(dcp_environment STATIC
    src/DatasetSpec.cpp
    src/EnvironmentReader.cpp
    src/sampling/SectionSampling.cpp
    src/sampling/NativeSectionSampling.cpp
)
target_include_directories(dcp_environment PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)
target_link_libraries(dcp_environment PRIVATE netCDF::netcdf dcp::warnings)
set_target_properties(dcp_environment PROPERTIES POSITION_INDEPENDENT_CODE ON)
add_library(dcp::environment ALIAS dcp_environment)
