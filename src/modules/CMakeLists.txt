# 业务模块与平台、具体插件分别装配。
add_library(dcp_acoustic_types INTERFACE)
add_library(dcp::acoustic_types ALIAS dcp_acoustic_types)
target_link_libraries(dcp_acoustic_types INTERFACE dcp::warnings)
target_include_directories(dcp_acoustic_types INTERFACE ${PROJECT_SOURCE_DIR}/src/modules/acoustic/include)
add_subdirectory(environment)
add_subdirectory(acoustic)
add_subdirectory(prepared_field)
include("${PROJECT_SOURCE_DIR}/cmake/DcpFastAfModel.cmake")
