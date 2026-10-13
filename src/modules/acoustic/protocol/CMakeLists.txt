# 声场业务消息在公共协议入口生成，平台转发目标不链接此业务目标。
dcp_compile_proto(acoustic_section_v1 "${CMAKE_CURRENT_SOURCE_DIR}/acoustic_section_v1.proto")
dcp_compile_proto(acoustic_calculation_v1 "${CMAKE_CURRENT_SOURCE_DIR}/acoustic_calculation_v1.proto"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/acoustic_section_v1.proto")
add_library(dcp_protocol_acoustic_v1 SHARED ${DCP_acoustic_section_v1_PROTO_SRCS} ${DCP_acoustic_calculation_v1_PROTO_SRCS})
target_include_directories(dcp_protocol_acoustic_v1 PUBLIC ${CMAKE_CURRENT_BINARY_DIR})
target_link_libraries(dcp_protocol_acoustic_v1 PUBLIC protobuf::libprotobuf)
set_target_properties(dcp_protocol_acoustic_v1 PROPERTIES CXX_CLANG_TIDY "" POSITION_INDEPENDENT_CODE ON
    VERSION 1.0.0 SOVERSION 1 INSTALL_RPATH "$ORIGIN")
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    set_source_files_properties(${DCP_acoustic_section_v1_PROTO_SRCS} ${DCP_acoustic_calculation_v1_PROTO_SRCS}
        PROPERTIES COMPILE_OPTIONS "-Wno-error")
endif()

# 业务值和独立字节适配；不链接物理实现、环境读取或插件宿主。
add_library(dcp_acoustic_codec STATIC src/SectionCodec.cpp src/CalculationCodec.cpp)
target_include_directories(dcp_acoustic_codec PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(dcp_acoustic_codec PUBLIC dcp_acoustic_types
    PRIVATE dcp_protocol_acoustic_v1 dcp::warnings)
set_target_properties(dcp_acoustic_codec PROPERTIES POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
