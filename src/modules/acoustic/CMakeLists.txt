find_package(Threads REQUIRED)

add_library(dcp_acoustic_solver STATIC
    Solver/FastAcousticInput.cpp
    Solver/TlSolver.cpp
    Solver/TransmissionLoss.cpp
    Solver/Engine/Attenuation.cpp
    Solver/Engine/Boundary.cpp
    Solver/Engine/Influence.cpp
    Solver/Engine/Interpolation.cpp
    Solver/Engine/Pchip.cpp
    Solver/Engine/SoundSpeed.cpp
    Solver/Engine/Spline.cpp
    Solver/Engine/Step.cpp
    Solver/Engine/Trace.cpp
    Solver/Engine/VerticalArray.cpp
)
target_include_directories(dcp_acoustic_solver PUBLIC ${PROJECT_SOURCE_DIR}/src/modules)
target_link_libraries(dcp_acoustic_solver PUBLIC dcp_acoustic_types
    PRIVATE Eigen3::Eigen Threads::Threads dcp::warnings)
target_compile_definitions(dcp_acoustic_solver PRIVATE EIGEN_DONT_PARALLELIZE)
set_target_properties(dcp_acoustic_solver PROPERTIES POSITION_INDEPENDENT_CODE ON)
add_library(dcp_acoustic_contract STATIC Codec/SectionCodec.cpp)
target_include_directories(dcp_acoustic_contract PUBLIC ${PROJECT_SOURCE_DIR}/src/modules)
target_link_libraries(dcp_acoustic_contract PUBLIC dcp_acoustic_types PRIVATE dcp_protocol_acoustic_v1 dcp::warnings)
set_target_properties(dcp_acoustic_contract PROPERTIES POSITION_INDEPENDENT_CODE ON)

option(DCP_ACOUSTIC_SANITIZERS "声场求解器及消费者启用 ASan/UBSan 验证" OFF)
if(DCP_ACOUSTIC_SANITIZERS)
    if(NOT CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        message(FATAL_ERROR "DCP_ACOUSTIC_SANITIZERS 需要 GCC 或 Clang")
    endif()
    target_compile_options(dcp_acoustic_solver PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(dcp_acoustic_solver INTERFACE -fsanitize=address,undefined -fno-omit-frame-pointer)
endif()

add_library(dcp_acoustic_preparation STATIC Preparation/AcousticEnvironmentPreparer.cpp
    Preparation/SoundSpeedAssimilation.cpp)
target_include_directories(dcp_acoustic_preparation PUBLIC ${PROJECT_SOURCE_DIR}/src/modules)
target_link_libraries(dcp_acoustic_preparation PUBLIC dcp_acoustic_types dcp_environment PRIVATE dcp::warnings)
set_target_properties(dcp_acoustic_preparation PROPERTIES POSITION_INDEPENDENT_CODE ON)
