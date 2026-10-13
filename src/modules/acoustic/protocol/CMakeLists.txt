# 唯一正式声学 v2 正文；v1 只由测试参考目录独立生成。
dcp_compile_proto(acoustic_v2 "${CMAKE_CURRENT_SOURCE_DIR}/acoustic_v2.proto")
add_library(dcp_protocol_acoustic_v2 SHARED ${DCP_acoustic_v2_PROTO_SRCS})
target_include_directories(dcp_protocol_acoustic_v2 PUBLIC ${CMAKE_CURRENT_BINARY_DIR})
target_link_libraries(dcp_protocol_acoustic_v2 PUBLIC protobuf::libprotobuf)
set_target_properties(dcp_protocol_acoustic_v2 PROPERTIES
    CXX_CLANG_TIDY "" POSITION_INDEPENDENT_CODE ON
    VERSION 2.0.0 SOVERSION 2 INSTALL_RPATH "$ORIGIN")
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    set_source_files_properties(${DCP_acoustic_v2_PROTO_SRCS} PROPERTIES COMPILE_OPTIONS "-Wno-error")
endif()

# codec 仅依赖拥有型公共值及私有生成协议，不链接数值 core、环境读取或框架。
add_library(dcp_acoustic_codec STATIC
    src/SectionCodec.cpp
    src/CalculationCodec.cpp
    src/CodecValues.cpp
    src/WirePreflight.cpp
)
target_include_directories(dcp_acoustic_codec PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(dcp_acoustic_codec PUBLIC dcp_acoustic_types
    PRIVATE dcp_protocol_acoustic_v2 dcp::warnings)
set_target_properties(dcp_acoustic_codec PROPERTIES POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
