# 合同与基础能力先装配，协议由所属模块各自注册一次。
include("${PROJECT_SOURCE_DIR}/cmake/DcpProto.cmake")
add_subdirectory(infra)
add_subdirectory(contracts)
add_subdirectory(transport)
add_subdirectory(modules)
add_subdirectory(plugins)
add_subdirectory(platform)
add_subdirectory(tools)
