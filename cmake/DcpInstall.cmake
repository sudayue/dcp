# 只安装运行和部署必需资产；全量包共用一份文件，组件清单维护共享归属。
include(GNUInstallDirs)
set(DCP_INSTALL_COMPONENTS platform acoustic model)
# 元数据与 Proto/命名空间别名共用唯一版本定义。
include("${PROJECT_SOURCE_DIR}/cmake/DcpRpcVersion.cmake")
configure_file("${PROJECT_SOURCE_DIR}/cmake/DcpBuildMetadata.json.in"
    "${CMAKE_BINARY_DIR}/dcp-build-metadata.json" @ONLY)
configure_file("${PROJECT_SOURCE_DIR}/cmake/InstallComponentRuntime.cmake.in"
    "${CMAKE_BINARY_DIR}/InstallComponentRuntime.cmake" @ONLY)
configure_file("${PROJECT_SOURCE_DIR}/cmake/InstallSqliteCli.cmake.in"
    "${CMAKE_BINARY_DIR}/InstallSqliteCli.cmake" @ONLY)

function(dcp_install_program target component binary_dir)
    set_target_properties(${target} PROPERTIES INSTALL_RPATH_USE_LINK_PATH FALSE)
    if(binary_dir STREQUAL "bin")
        set_target_properties(${target} PROPERTIES INSTALL_RPATH "$ORIGIN/../lib")
    else()
        set_target_properties(${target} PROPERTIES INSTALL_RPATH "$ORIGIN/../../../lib")
    endif()
    if(UNIX AND NOT APPLE)
        target_link_options(${target} PRIVATE "LINKER:--disable-new-dtags")
    endif()
    install(TARGETS ${target} RUNTIME DESTINATION ${binary_dir} COMPONENT ${component})
    install(CODE "set(DCP_RUNTIME_INPUT \"$<TARGET_FILE:${target}>\")\ninclude(\"${CMAKE_BINARY_DIR}/InstallComponentRuntime.cmake\")"
        COMPONENT ${component})
endfunction()

dcp_install_program(dcp_platform platform bin)
dcp_install_program(dcp_fast_acoustic_plugin acoustic plugins/acoustic/bin)
dcp_install_program(dcp_model model plugins/model/bin)

foreach(component IN LISTS DCP_INSTALL_COMPONENTS)
    # 各组件初装或重装均可创建共用登记库；Schema 只有一份，各消费者保留归属。
    install(FILES "${PROJECT_SOURCE_DIR}/resources/db/plugin_schema.sql"
        "${PROJECT_SOURCE_DIR}/resources/db/plugin_catalog.sql"
        DESTINATION share/dcp COMPONENT ${component})
    install(FILES "${PROJECT_SOURCE_DIR}/scripts/deploy/resource_control.py"
        DESTINATION tools COMPONENT ${component})
endforeach()
install(PROGRAMS "${PROJECT_SOURCE_DIR}/scripts/deploy/install.sh" DESTINATION . COMPONENT platform)
install(FILES "${PROJECT_SOURCE_DIR}/scripts/deploy/component_manager.py"
    "${PROJECT_SOURCE_DIR}/scripts/deploy/plugin_registry.py"
    "${PROJECT_SOURCE_DIR}/scripts/deploy/deployment_state.py"
    "${PROJECT_SOURCE_DIR}/scripts/deploy/watchdog.py"
    "${PROJECT_SOURCE_DIR}/scripts/deploy/process_control.py"
    DESTINATION tools COMPONENT platform)
install(PROGRAMS "${PROJECT_SOURCE_DIR}/scripts/deploy/dcpctl" DESTINATION bin COMPONENT platform)
install(PROGRAMS "${DCP_SQLITE3_CLI}" DESTINATION tools COMPONENT platform)
install(CODE "include(\"${CMAKE_BINARY_DIR}/InstallSqliteCli.cmake\")" COMPONENT platform)
install(FILES "${PROJECT_SOURCE_DIR}/config/platform.yaml" DESTINATION conf COMPONENT platform)
install(FILES "${PROJECT_SOURCE_DIR}/scripts/deploy/systemd/dcp-watchdog.service"
    DESTINATION systemd COMPONENT platform)
install(FILES "${PROJECT_SOURCE_DIR}/config/plugins/acoustic/example.yaml"
    DESTINATION plugins/acoustic/conf COMPONENT acoustic)
