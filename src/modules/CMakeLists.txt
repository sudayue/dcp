# 业务模块与平台、具体插件分别装配。
add_subdirectory(environment)
add_subdirectory(prepared_field)
include("${PROJECT_SOURCE_DIR}/cmake/DcpFastAfModel.cmake")
