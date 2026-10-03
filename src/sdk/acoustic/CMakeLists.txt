add_library(dcp_acoustic_preparation STATIC Preparation/AcousticEnvironmentPreparer.cpp
    Preparation/EnvironmentSelection.cpp Preparation/SoundSpeedAssimilation.cpp)
target_include_directories(dcp_acoustic_preparation PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}
    ${PROJECT_SOURCE_DIR}/src/platform/common)
target_link_libraries(dcp_acoustic_preparation PUBLIC dcp_acoustic_contract dcp_environment PRIVATE dcp::warnings)
set_target_properties(dcp_acoustic_preparation PROPERTIES POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)

find_package(Threads REQUIRED)

add_library(dcp_acoustic_sdk_internal STATIC TaskPlanner.cpp ResultAssembler.cpp DcpJobClient.cpp)
target_include_directories(dcp_acoustic_sdk_internal PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(dcp_acoustic_sdk_internal PUBLIC dcp_acoustic_codec PRIVATE dcp_identity httplib::httplib
    nlohmann_json::nlohmann_json dcp::warnings)
set_target_properties(dcp_acoustic_sdk_internal PROPERTIES POSITION_INDEPENDENT_CODE ON CXX_VISIBILITY_PRESET hidden)

add_library(dcp_acoustic_sdk SHARED AcousticClient.cpp)
add_library(dcp::acoustic ALIAS dcp_acoustic_sdk)
target_include_directories(dcp_acoustic_sdk PUBLIC $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>)
target_link_libraries(dcp_acoustic_sdk PRIVATE dcp_acoustic_sdk_internal dcp_acoustic_preparation dcp_identity
    httplib::httplib Threads::Threads dcp::warnings)
target_compile_features(dcp_acoustic_sdk PUBLIC cxx_std_17)
target_compile_definitions(dcp_acoustic_sdk PRIVATE DCP_ACOUSTIC_BUILD PUBLIC _GLIBCXX_USE_CXX11_ABI=1)
set_target_properties(dcp_acoustic_sdk PROPERTIES OUTPUT_NAME dcp_acoustic VERSION ${PROJECT_VERSION}
    SOVERSION ${PROJECT_VERSION_MAJOR} EXPORT_NAME acoustic CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
if(UNIX AND NOT APPLE)
    target_link_options(dcp_acoustic_sdk PRIVATE "LINKER:--disable-new-dtags"
        "LINKER:--version-script=${CMAKE_CURRENT_SOURCE_DIR}/AcousticExports.map")
    set_property(TARGET dcp_acoustic_sdk APPEND PROPERTY LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/AcousticExports.map")
endif()
set_target_properties(dcp_acoustic_sdk PROPERTIES INSTALL_RPATH "$ORIGIN/private")
install(TARGETS dcp_acoustic_sdk EXPORT DcpAcousticTargets
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR} COMPONENT acoustic_sdk
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT acoustic_sdk)
install(DIRECTORY ${PROJECT_SOURCE_DIR}/include/dcp/acoustic DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/dcp
    COMPONENT acoustic_sdk FILES_MATCHING PATTERN "*.h")
configure_package_config_file(${PROJECT_SOURCE_DIR}/cmake/DcpAcousticConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/DcpAcousticConfig.cmake INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/DcpAcoustic)
write_basic_package_version_file(${CMAKE_CURRENT_BINARY_DIR}/DcpAcousticConfigVersion.cmake
    VERSION ${PROJECT_VERSION} COMPATIBILITY SameMajorVersion)
install(EXPORT DcpAcousticTargets NAMESPACE dcp:: DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/DcpAcoustic
    COMPONENT acoustic_sdk)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/DcpAcousticConfig.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/DcpAcousticConfigVersion.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/DcpAcoustic COMPONENT acoustic_sdk)
configure_file(${PROJECT_SOURCE_DIR}/cmake/InstallAcousticRuntime.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/InstallAcousticRuntime.cmake @ONLY)
install(CODE "set(DCP_ACOUSTIC_RUNTIME_INPUT \"$<TARGET_FILE:dcp_acoustic_sdk>\")\ninclude(\"${CMAKE_CURRENT_BINARY_DIR}/InstallAcousticRuntime.cmake\")"
    COMPONENT acoustic_sdk)
install(DIRECTORY ${PROJECT_SOURCE_DIR}/examples/acoustic/ DESTINATION examples COMPONENT acoustic_sdk)

add_executable(dcp_acoustic_example EXCLUDE_FROM_ALL ${PROJECT_SOURCE_DIR}/examples/acoustic/AcousticExample.cpp)
target_link_libraries(dcp_acoustic_example PRIVATE dcp_acoustic_sdk dcp::warnings)
