add_subdirectory(protocol)

find_package(Threads REQUIRED)

add_library(dcp_acoustic_core
    STATIC
    src/preparation/SectionPreparation.cpp
    src/preparation/SoundSpeedAssimilation.cpp
    src/solver/SectionSolve.cpp
    src/solver/SectionSolveBudget.cpp
    src/solver/SectionSolveInput.cpp
    src/solver/SectionSolvePostprocess.cpp
    src/solver/engine/Attenuation.cpp
    src/solver/engine/Boundary.cpp
    src/solver/engine/Influence.cpp
    src/solver/engine/Interpolation.cpp
    src/solver/engine/Pchip.cpp
    src/solver/engine/SoundSpeed.cpp
    src/solver/engine/Spline.cpp
    src/solver/engine/Step.cpp
    src/solver/engine/Trace.cpp
    src/solver/engine/VerticalArray.cpp
    src/solver/TlSolver.cpp
    src/field/FieldOperations.cpp
)
target_include_directories(dcp_acoustic_core
    PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/solver
    ${PROJECT_SOURCE_DIR}/src/modules/environment/include
)
target_link_libraries(dcp_acoustic_core
    PUBLIC
    dcp_acoustic_types
    PRIVATE
    Eigen3::Eigen
    Threads::Threads
    dcp::warnings
)
target_compile_definitions(dcp_acoustic_core
    PRIVATE
    EIGEN_DONT_PARALLELIZE
)

option(DCP_ACOUSTIC_SANITIZERS "声场求解器及消费者启用 ASan/UBSan 验证" OFF)
if(DCP_ACOUSTIC_SANITIZERS)
    if(NOT CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        message(FATAL_ERROR "DCP_ACOUSTIC_SANITIZERS 需要 GCC 或 Clang")
    endif()
    target_compile_options(dcp_acoustic_core PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(dcp_acoustic_core INTERFACE -fsanitize=address,undefined -fno-omit-frame-pointer)
endif()

set_target_properties(dcp_acoustic_core PROPERTIES
    POSITION_INDEPENDENT_CODE ON CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
