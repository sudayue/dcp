# 冻结的v1协议只编译于测试，生产与安装不链接此目标。
dcp_compile_proto(acoustic_section_v1 "${CMAKE_CURRENT_SOURCE_DIR}/acoustic_section_v1.proto")
dcp_compile_proto(acoustic_calculation_v1 "${CMAKE_CURRENT_SOURCE_DIR}/acoustic_calculation_v1.proto"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/acoustic_section_v1.proto")
add_library(dcp_test_protocol_acoustic_v1 STATIC
    ${DCP_acoustic_section_v1_PROTO_SRCS} ${DCP_acoustic_calculation_v1_PROTO_SRCS})
target_include_directories(dcp_test_protocol_acoustic_v1 PUBLIC ${CMAKE_CURRENT_BINARY_DIR})
target_link_libraries(dcp_test_protocol_acoustic_v1 PUBLIC protobuf::libprotobuf)
set_target_properties(dcp_test_protocol_acoustic_v1 PROPERTIES CXX_CLANG_TIDY "" POSITION_INDEPENDENT_CODE ON)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    set_source_files_properties(${DCP_acoustic_section_v1_PROTO_SRCS} ${DCP_acoustic_calculation_v1_PROTO_SRCS}
        PROPERTIES COMPILE_OPTIONS "-Wno-error")
endif()

add_library(dcp_acoustic_v1_reference_codec STATIC SectionCodec.cpp CalculationCodec.cpp)
target_include_directories(dcp_acoustic_v1_reference_codec PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(dcp_acoustic_v1_reference_codec PRIVATE dcp_test_protocol_acoustic_v1 dcp::warnings)

dcp_add_gtest(dcp_acoustic_v1_section_reference_test
    MODULE acoustic LAYER unit
    SOURCES SectionCodecTest.cpp ${PROJECT_SOURCE_DIR}/test/support/acoustic/AllocationTracker.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/test
    LIBS dcp_acoustic_v1_reference_codec dcp_test_protocol_acoustic_v1)
target_compile_definitions(dcp_acoustic_v1_section_reference_test PRIVATE
    DCP_ACOUSTIC_FIXTURE_DIRECTORY="${PROJECT_SOURCE_DIR}/test/modules/acoustic/fixtures")
dcp_add_gtest(dcp_acoustic_v1_calculation_reference_test
    MODULE acoustic LAYER unit
    SOURCES CalculationCodecTest.cpp ${PROJECT_SOURCE_DIR}/test/support/acoustic/AllocationTracker.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/test
    LIBS dcp_acoustic_v1_reference_codec dcp_test_protocol_acoustic_v1)
foreach(target dcp_acoustic_v1_section_reference_test dcp_acoustic_v1_calculation_reference_test)
    target_link_options(${target} PRIVATE
        -Wl,--wrap=malloc -Wl,--wrap=free -Wl,--wrap=calloc -Wl,--wrap=realloc
        -Wl,--wrap=posix_memalign -Wl,--wrap=aligned_alloc)
endforeach()
