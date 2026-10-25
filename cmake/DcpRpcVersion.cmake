# 公共和平台内部 RPC 的唯一版本来源；与 HTTP、Model ABI、数据库格式独立。
set(DCP_RPC_VERSION 16)
if(NOT DCP_RPC_VERSION MATCHES "^[1-9][0-9]*$" OR DCP_RPC_VERSION GREATER 4294967295)
    message(FATAL_ERROR "RPC 版本必须为正整数，且不超过 uint32 上限")
endif()
