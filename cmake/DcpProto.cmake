# 各合同所有者使用同一生成规则，每个 Proto 仅注册一次。
macro(dcp_compile_proto _name _proto_file)
    set(_srcs "${CMAKE_CURRENT_BINARY_DIR}/${_name}.pb.cc")
    set(_hdrs "${CMAKE_CURRENT_BINARY_DIR}/${_name}.pb.h")
    set(DCP_${_name}_PROTO_SRCS "${_srcs}")
    set(DCP_${_name}_PROTO_HDRS "${_hdrs}")
    get_filename_component(_proto_dir "${_proto_file}" DIRECTORY)
    set(_common_include)
    if(IS_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/Common")
        set(_common_include -I"${CMAKE_CURRENT_SOURCE_DIR}/Common")
    endif()
    add_custom_command(
        OUTPUT "${_srcs}" "${_hdrs}"
        COMMAND "${DCP_PROTOC_EXECUTABLE}" ${DCP_PROTOC_EXTRA_ARGS}
                --cpp_out "${CMAKE_CURRENT_BINARY_DIR}"
                -I"${_proto_dir}"
                -I"${CMAKE_CURRENT_SOURCE_DIR}"
                ${_common_include}
                "${_proto_file}"
        DEPENDS "${_proto_file}" ${ARGN}
        COMMENT "Generating ${_name}.pb from ${_name}.proto"
    )
endmacro()
