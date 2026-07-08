# src 目录是项目业务代码入口：
# common 先构建静态库（proto + 共享类型/接口），plugins 沉淀插件 SDK 头 + 运行时实现 + 宿主进程，
# master/worker/standalone 再依赖 common 进行链接。

# 设置 protobuf import 搜索路径，让 proto 文件可以跨目录 import
set(PROTOBUF_IMPORT_DIRS "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/common/Proto")

add_subdirectory(common)
add_subdirectory(plugins)
add_subdirectory(master)
add_subdirectory(worker)
add_subdirectory(standalone)
