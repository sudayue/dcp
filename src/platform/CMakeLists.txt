# 平台只提供通用执行链，不包含声学和环境业务。
set(PROTOBUF_IMPORT_DIRS "${CMAKE_CURRENT_SOURCE_DIR}/common/Protocol")
add_subdirectory(common)
add_subdirectory(plugin)
add_subdirectory(master)
add_subdirectory(worker)
add_subdirectory(standalone)
add_subdirectory(node)
