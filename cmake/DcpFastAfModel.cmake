# 直接编译外部 fastAfModel 的维护副本；无配置期复制、补丁或生成源码。
find_package(Threads REQUIRED)
set(DCP_FASTAF_SOURCE_DIR "${PROJECT_SOURCE_DIR}/resources/fastaf")

# 算法结果格式只依赖标准库，供原核输出和独立消费者解码共同使用。
add_library(dcp_fast_acoustic_format STATIC
    "${DCP_FASTAF_SOURCE_DIR}/AcousticResultFormat.cpp")
target_compile_features(dcp_fast_acoustic_format PUBLIC cxx_std_17)
set_target_properties(dcp_fast_acoustic_format PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED YES
    CXX_EXTENSIONS NO)
target_include_directories(dcp_fast_acoustic_format PUBLIC
    "$<BUILD_INTERFACE:${DCP_FASTAF_SOURCE_DIR}>")
target_link_libraries(dcp_fast_acoustic_format PRIVATE dcp::warnings)

add_library(dcp_fast_acoustic_core STATIC
    "${DCP_FASTAF_SOURCE_DIR}/FastAcoustic.cpp"
    "${DCP_FASTAF_SOURCE_DIR}/FastAcousticOutput.cpp"
    "${DCP_FASTAF_SOURCE_DIR}/src/algorithm/AttenMod.cpp"
    "${DCP_FASTAF_SOURCE_DIR}/src/algorithm/arr.cpp"
    "${DCP_FASTAF_SOURCE_DIR}/src/algorithm/bisection_arrivals.cpp"
    "${DCP_FASTAF_SOURCE_DIR}/src/algorithm/boundry.cpp"
    "${DCP_FASTAF_SOURCE_DIR}/src/algorithm/fast_ray_preview.cpp"
    "${DCP_FASTAF_SOURCE_DIR}/src/algorithm/influence.cpp"
    "${DCP_FASTAF_SOURCE_DIR}/src/algorithm/pchipMod.cpp"
    "${DCP_FASTAF_SOURCE_DIR}/src/algorithm/run.cpp"
    "${DCP_FASTAF_SOURCE_DIR}/src/algorithm/splinec.cpp"
    "${DCP_FASTAF_SOURCE_DIR}/src/algorithm/sspMod.cpp"
    "${DCP_FASTAF_SOURCE_DIR}/src/algorithm/step.cpp"
    "${DCP_FASTAF_SOURCE_DIR}/src/algorithm/trace.cpp"
    "${DCP_FASTAF_SOURCE_DIR}/src/algorithm/tx_vertical_array.cpp"
    "${DCP_FASTAF_SOURCE_DIR}/src/convergence/ray_region_analyzer.cpp"
    "${DCP_FASTAF_SOURCE_DIR}/src/module/bhc_interface.cpp"
    "${DCP_FASTAF_SOURCE_DIR}/src/module/fast_ray_preview_interface.cpp"
    "${DCP_FASTAF_SOURCE_DIR}/src/module/json_in_out.cpp"
    "${DCP_FASTAF_SOURCE_DIR}/src/util/util.cpp"
)
target_compile_features(dcp_fast_acoustic_core PUBLIC cxx_std_17)
set_target_properties(dcp_fast_acoustic_core PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED YES
    CXX_EXTENSIONS NO)
# 外部模型头只向其消费者传播；平台和公共框架不得依赖原核。
target_include_directories(dcp_fast_acoustic_core SYSTEM PUBLIC
    "$<BUILD_INTERFACE:${DCP_FASTAF_SOURCE_DIR}>"
    "$<BUILD_INTERFACE:${DCP_FASTAF_SOURCE_DIR}/include>")
target_include_directories(dcp_fast_acoustic_core PRIVATE
    "${DCP_FASTAF_SOURCE_DIR}/src/algorithm"
    "${DCP_FASTAF_SOURCE_DIR}/src/module"
    "${DCP_FASTAF_SOURCE_DIR}/src/util")
target_link_libraries(dcp_fast_acoustic_core PUBLIC
    dcp_fast_acoustic_format Eigen3::Eigen nlohmann_json::nlohmann_json Threads::Threads)
