# 固定源码闭包与补丁只在构建树装配；不依赖 Global 原路径。
find_package(Python3 COMPONENTS Interpreter REQUIRED)
find_package(Threads REQUIRED)

set(DCP_FASTAF_RESOURCE_DIR "${PROJECT_SOURCE_DIR}/resources/fastaf")
set(DCP_FASTAF_SOURCE_DIR "${PROJECT_BINARY_DIR}/external/fastaf/source")
file(GLOB_RECURSE DCP_FASTAF_RESOURCE_FILES CONFIGURE_DEPENDS
    "${DCP_FASTAF_RESOURCE_DIR}/snapshot/*"
    "${DCP_FASTAF_RESOURCE_DIR}/patches/*.patch")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    ${DCP_FASTAF_RESOURCE_FILES}
    "${DCP_FASTAF_RESOURCE_DIR}/SourceManifest.json"
    "${PROJECT_SOURCE_DIR}/scripts/build/prepare_fastaf_source.py")

execute_process(
    COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/scripts/build/prepare_fastaf_source.py"
        --manifest "${DCP_FASTAF_RESOURCE_DIR}/SourceManifest.json"
        --output "${DCP_FASTAF_SOURCE_DIR}"
    RESULT_VARIABLE DCP_FASTAF_PREPARE_RESULT
    OUTPUT_VARIABLE DCP_FASTAF_PREPARE_OUTPUT
    ERROR_VARIABLE DCP_FASTAF_PREPARE_ERROR)
if(NOT DCP_FASTAF_PREPARE_RESULT EQUAL 0)
    message(FATAL_ERROR "fastAfModel 源码准备失败：${DCP_FASTAF_PREPARE_ERROR}")
endif()
message(STATUS "${DCP_FASTAF_PREPARE_OUTPUT}")

file(GLOB_RECURSE DCP_FASTAF_CORE_SOURCES CONFIGURE_DEPENDS "${DCP_FASTAF_SOURCE_DIR}/src/*.cpp")
add_library(dcp_fastaf_bellhop_core STATIC
    ${DCP_FASTAF_CORE_SOURCES}
    "${DCP_FASTAF_SOURCE_DIR}/FastAcoustic.cpp")
target_compile_features(dcp_fastaf_bellhop_core PUBLIC cxx_std_17)
target_compile_definitions(dcp_fastaf_bellhop_core PUBLIC DCP_FASTAF_BELLHOP_ONLY=1)
set_target_properties(dcp_fastaf_bellhop_core PROPERTIES POSITION_INDEPENDENT_CODE ON)
# 外部原核头的告警豁免仅作用于其 include 根；自有消费者仍链接 dcp::warnings。
target_include_directories(dcp_fastaf_bellhop_core SYSTEM PUBLIC
    "$<BUILD_INTERFACE:${DCP_FASTAF_SOURCE_DIR}>"
    "$<BUILD_INTERFACE:${DCP_FASTAF_SOURCE_DIR}/include>")
target_include_directories(dcp_fastaf_bellhop_core PRIVATE
    "${DCP_FASTAF_SOURCE_DIR}/src/algorithm"
    "${DCP_FASTAF_SOURCE_DIR}/src/module"
    "${DCP_FASTAF_SOURCE_DIR}/src/util")
target_link_libraries(dcp_fastaf_bellhop_core PUBLIC
    Eigen3::Eigen nlohmann_json::nlohmann_json Threads::Threads)
