# 业务模块与平台、具体插件、公开 SDK 分别装配。
add_library(dcp_acoustic_types INTERFACE)
add_library(dcp::acoustic_types ALIAS dcp_acoustic_types)
target_include_directories(dcp_acoustic_types INTERFACE ${PROJECT_SOURCE_DIR}/src/modules)
add_library(dcp_environment_types INTERFACE)
target_include_directories(dcp_environment_types INTERFACE ${PROJECT_SOURCE_DIR}/src/modules)
add_subdirectory(environment)
add_subdirectory(acoustic)
