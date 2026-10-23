# 公共和平台内部 RPC 的唯一版本来源；与 HTTP、Model ABI、数据库格式独立。
set(DCP_RPC_VERSION 14)
if(NOT DCP_RPC_VERSION MATCHES "^[1-9][0-9]*$")
    message(FATAL_ERROR "RPC 版本必须为正整数")
endif()
