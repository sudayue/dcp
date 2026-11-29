# 各合同所有者显式声明 import 与依赖，每个 Proto 在全仓只生成一次。
include("${CMAKE_CURRENT_LIST_DIR}/DcpRpcVersion.cmake")
configure_file("${CMAKE_CURRENT_LIST_DIR}/ProtocolVersion.h.in"
    "${PROJECT_BINARY_DIR}/generated/include/dcp/ProtocolVersion.h" @ONLY)

macro(dcp_compile_proto _name _proto_file)
    cmake_parse_arguments(DCP_PROTO "" "" "IMPORT_DIRS;DEPENDS" ${ARGN})
    if(DCP_PROTO_UNPARSED_ARGUMENTS)
        message(FATAL_ERROR "Proto 依赖必须使用 DEPENDS 显式声明：${_name}")
    endif()
    get_filename_component(_proto_real "${_proto_file}" REALPATH)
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
    get_filename_component(_proto_dir "${_proto_file}" DIRECTORY)
    set(_import_args "-I${_proto_dir}")
    foreach(_import_dir IN LISTS DCP_PROTO_IMPORT_DIRS)
        list(APPEND _import_args "-I${_import_dir}")
    endforeach()
    list(REMOVE_DUPLICATES _import_args)
    add_custom_command(
        OUTPUT "${_srcs}" "${_hdrs}"
        COMMAND "${DCP_PROTOC_EXECUTABLE}" ${DCP_PROTOC_EXTRA_ARGS}
                --cpp_out "${CMAKE_CURRENT_BINARY_DIR}" ${_import_args} "${_proto_file}"
        DEPENDS "${_proto_file}" ${DCP_PROTO_DEPENDS}
        COMMENT "生成 ${_name}.pb"
        VERBATIM
    )
endmacro()

# 通用静态生成目标的 include、依赖与告警规则；手写目标不使用生成代码豁免。
function(dcp_add_protocol_library target)
    cmake_parse_arguments(DCP_PROTOCOL "" "" "SOURCES;DEPENDENCIES" ${ARGN})
    add_library(${target} STATIC ${DCP_PROTOCOL_SOURCES})
    target_include_directories(${target} PUBLIC
        "$<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}>"
        "$<BUILD_INTERFACE:${PROJECT_BINARY_DIR}/generated/include>"
        "$<INSTALL_INTERFACE:include/dcp/protocol>"
        "$<INSTALL_INTERFACE:include>")
    target_link_libraries(${target} PUBLIC protobuf::libprotobuf ${DCP_PROTOCOL_DEPENDENCIES})
    set_target_properties(${target} PROPERTIES CXX_CLANG_TIDY "")
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        set_source_files_properties(${DCP_PROTOCOL_SOURCES} PROPERTIES COMPILE_OPTIONS "-Wno-error")
    endif()
endfunction()
