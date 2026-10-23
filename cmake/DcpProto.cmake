# 各合同所有者显式声明 import 与依赖，每个 Proto 在全仓只生成一次。
include("${CMAKE_CURRENT_LIST_DIR}/DcpRpcVersion.cmake")
set_property(GLOBAL PROPERTY DCP_CURRENT_RPC_VERSION "${DCP_RPC_VERSION}")
set(DCP_RPC_PROTO_DIR "${PROJECT_BINARY_DIR}/generated/protocol")
set(DCP_RPC_INCLUDE_DIR "${PROJECT_BINARY_DIR}/generated/include")
configure_file("${CMAKE_CURRENT_LIST_DIR}/ProtocolNamespaces.h.in"
    "${DCP_RPC_INCLUDE_DIR}/dcp/ProtocolNamespaces.h" @ONLY)

macro(dcp_compile_proto _name _proto_file)
    # 宏也由 test/ 等兄弟目录调用，不能依赖 src/ 目录作用域中的变量。
    get_property(DCP_RPC_VERSION GLOBAL PROPERTY DCP_CURRENT_RPC_VERSION)
    set(DCP_RPC_PROTO_DIR "${PROJECT_BINARY_DIR}/generated/protocol")
    cmake_parse_arguments(DCP_PROTO "" "" "IMPORT_DIRS;DEPENDS" ${ARGN})
    if(DCP_PROTO_UNPARSED_ARGUMENTS)
        message(FATAL_ERROR "Proto 依赖必须使用 DEPENDS 显式声明：${_name}")
    endif()
    # 版本占位符只在构建目录展开，源码合同和生成 C++ 均不接受独立版本覆盖。
    set(_proto_input "${_proto_file}")
    set(_proto_origin "${_proto_file}")
    if(EXISTS "${_proto_file}.in")
        set(_proto_origin "${_proto_file}.in")
        configure_file("${_proto_file}.in" "${DCP_RPC_PROTO_DIR}/${_name}.proto" @ONLY)
        set(_proto_input "${DCP_RPC_PROTO_DIR}/${_name}.proto")
    endif()
    get_filename_component(_proto_real "${_proto_origin}" REALPATH)
    get_property(_registered_files GLOBAL PROPERTY DCP_REGISTERED_PROTO_FILES)
    get_property(_registered_names GLOBAL PROPERTY DCP_REGISTERED_PROTO_NAMES)
    if(_proto_real IN_LIST _registered_files OR "${_name}" IN_LIST _registered_names)
        message(FATAL_ERROR "Proto 重复生成：${_name} (${_proto_real})")
    endif()
    set_property(GLOBAL APPEND PROPERTY DCP_REGISTERED_PROTO_FILES "${_proto_real}")
    set_property(GLOBAL APPEND PROPERTY DCP_REGISTERED_PROTO_NAMES "${_name}")
    set(_srcs "${CMAKE_CURRENT_BINARY_DIR}/${_name}.pb.cc")
    set(_hdrs "${CMAKE_CURRENT_BINARY_DIR}/${_name}.pb.h")
    set(DCP_${_name}_PROTO_SRCS "${_srcs}")
    set(DCP_${_name}_PROTO_HDRS "${_hdrs}")
    get_filename_component(_proto_dir "${_proto_input}" DIRECTORY)
    set(_import_args "-I${_proto_dir}")
    foreach(_import_dir IN LISTS DCP_PROTO_IMPORT_DIRS)
        list(APPEND _import_args "-I${_import_dir}")
    endforeach()
    list(APPEND _import_args "-I${DCP_RPC_PROTO_DIR}")
    list(REMOVE_DUPLICATES _import_args)
    set(_proto_dependencies)
    foreach(_dependency IN LISTS DCP_PROTO_DEPENDS)
        if(EXISTS "${_dependency}.in")
            get_filename_component(_dependency_name "${_dependency}" NAME)
            list(APPEND _proto_dependencies "${DCP_RPC_PROTO_DIR}/${_dependency_name}")
        else()
            list(APPEND _proto_dependencies "${_dependency}")
        endif()
    endforeach()
    add_custom_command(
        OUTPUT "${_srcs}" "${_hdrs}"
        COMMAND "${DCP_PROTOC_EXECUTABLE}" ${DCP_PROTOC_EXTRA_ARGS}
                --cpp_out "${CMAKE_CURRENT_BINARY_DIR}" ${_import_args} "${_proto_input}"
        DEPENDS "${_proto_input}" ${_proto_dependencies}
        COMMENT "生成 ${_name}.pb"
        VERBATIM
    )
endmacro()

# 通用静态生成目标的 include、依赖与告警规则；手写目标不使用生成代码豁免。
function(dcp_add_protocol_library target)
    cmake_parse_arguments(DCP_PROTOCOL "" "" "SOURCES;DEPENDENCIES" ${ARGN})
    add_library(${target} STATIC ${DCP_PROTOCOL_SOURCES})
    target_include_directories(${target} PUBLIC ${CMAKE_CURRENT_BINARY_DIR} "${PROJECT_BINARY_DIR}/generated/include")
    target_link_libraries(${target} PUBLIC protobuf::libprotobuf ${DCP_PROTOCOL_DEPENDENCIES})
    set_target_properties(${target} PROPERTIES CXX_CLANG_TIDY "")
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        set_source_files_properties(${DCP_PROTOCOL_SOURCES} PROPERTIES COMPILE_OPTIONS "-Wno-error")
    endif()
endfunction()
