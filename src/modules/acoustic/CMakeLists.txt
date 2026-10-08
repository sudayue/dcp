find_package(Threads REQUIRED)

add_library(dcp_acoustic_solver
    STATIC
    Internal/SectionSolve.cpp
    Internal/SectionSolveBudget.cpp
    Internal/SectionSolveInput.cpp
    Internal/SectionSolvePostprocess.cpp
    Internal/Engine/Attenuation.cpp
    Internal/Engine/Boundary.cpp
    Internal/Engine/Influence.cpp
    Internal/Engine/Interpolation.cpp
    Internal/Engine/Pchip.cpp
    Internal/Engine/SoundSpeed.cpp
    Internal/Engine/Spline.cpp
    Internal/Engine/Step.cpp
    Internal/Engine/Trace.cpp
    Internal/Engine/VerticalArray.cpp
    TlSolver.cpp
)
target_include_directories(dcp_acoustic_solver
    PUBLIC
    ${PROJECT_SOURCE_DIR}/src/modules
)
target_link_libraries(dcp_acoustic_solver
    PUBLIC
    dcp_acoustic_contract
    PRIVATE
    Eigen3::Eigen
    Threads::Threads
    dcp::warnings
)
target_compile_definitions(dcp_acoustic_solver
    PRIVATE
    EIGEN_DONT_PARALLELIZE
)
set_target_properties(dcp_acoustic_solver PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(dcp_acoustic_contract
    STATIC
    InputContract.cpp
    CalculationPlan.cpp
    FieldComposition.cpp
    Contract/ResultAssembler.cpp
)
target_include_directories(dcp_acoustic_contract
    PUBLIC
    ${PROJECT_SOURCE_DIR}/src/modules
)
target_link_libraries(dcp_acoustic_contract
    PUBLIC
    dcp_acoustic_types
    PRIVATE
    dcp::warnings
)
set_target_properties(dcp_acoustic_contract PROPERTIES POSITION_INDEPENDENT_CODE ON)

option(DCP_ACOUSTIC_SANITIZERS "声场求解器及消费者启用 ASan/UBSan 验证" OFF)
if(DCP_ACOUSTIC_SANITIZERS)
    if(NOT CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        message(FATAL_ERROR "DCP_ACOUSTIC_SANITIZERS 需要 GCC 或 Clang")
    endif()
    target_compile_options(dcp_acoustic_solver PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(dcp_acoustic_solver INTERFACE -fsanitize=address,undefined -fno-omit-frame-pointer)
endif()

set_target_properties(dcp_acoustic_contract dcp_acoustic_solver PROPERTIES
    POSITION_INDEPENDENT_CODE ON CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)

add_library(dcp_acoustic_preparation
    STATIC
    Preparation/AcousticEnvironmentPreparer.cpp
    Preparation/SoundSpeedAssimilation.cpp
    Preparation/AcousticDataCatalog.cpp
)
target_include_directories(dcp_acoustic_preparation
    PUBLIC
    ${PROJECT_SOURCE_DIR}/src/modules
)
target_link_libraries(dcp_acoustic_preparation
    PUBLIC
    dcp_acoustic_contract
    dcp_environment
    PRIVATE
    dcp::warnings
)
set_target_properties(dcp_acoustic_preparation PROPERTIES POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
