# 只安装运行和部署必需资产；全量包共用一份文件，组件清单维护共享归属。
include(GNUInstallDirs)
find_package(Python3 COMPONENTS Interpreter REQUIRED)
set(DCP_INSTALL_COMPONENTS platform acoustic model)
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
    # 初装和插件重装均导入权威目录；共享文件只有一份，各消费者保留归属。
    install(FILES "${PROJECT_SOURCE_DIR}/resources/db/plugin_schema.sql" DESTINATION share/dcp COMPONENT ${component})
endforeach()
install(PROGRAMS "${PROJECT_SOURCE_DIR}/scripts/deploy/install.sh" DESTINATION . COMPONENT platform)
install(FILES "${PROJECT_SOURCE_DIR}/scripts/deploy/component_manager.py"
    "${PROJECT_SOURCE_DIR}/scripts/deploy/plugin_registry.py"
    "${PROJECT_SOURCE_DIR}/scripts/deploy/deployment_state.py"
    "${PROJECT_SOURCE_DIR}/scripts/deploy/watchdog.py"
    "${PROJECT_SOURCE_DIR}/scripts/deploy/process_control.py"
    DESTINATION tools COMPONENT platform)
install(PROGRAMS "${PROJECT_SOURCE_DIR}/scripts/deploy/dcpctl" DESTINATION bin COMPONENT platform)
install(PROGRAMS "${DCP_SQLITE3_CLI}" DESTINATION bin COMPONENT platform)
install(CODE "include(\"${CMAKE_BINARY_DIR}/InstallSqliteCli.cmake\")" COMPONENT platform)
install(FILES "${PROJECT_SOURCE_DIR}/config/platform.yaml" DESTINATION conf COMPONENT platform)
install(FILES "${PROJECT_SOURCE_DIR}/scripts/deploy/systemd/dcp-watchdog.service"
    DESTINATION systemd COMPONENT platform)
foreach(component acoustic model)
    install(FILES "${PROJECT_SOURCE_DIR}/config/plugins/${component}/example.yaml"
        DESTINATION conf/plugins/${component} COMPONENT ${component})
endforeach()

# 与构建、安装导入共用 JSON 解析，不限制名单的换行方式，不扫描隐式来源。
set(DCP_CATALOG_MANIFEST "${PROJECT_SOURCE_DIR}/config/plugin_catalogs.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${DCP_CATALOG_MANIFEST}")
execute_process(COMMAND "${Python3_EXECUTABLE}" -B -c
    "import sys; sys.path.insert(0, sys.argv[1]); from plugin_registry import catalog_paths; print('\\n'.join(str(path) for path in catalog_paths(sys.argv[2])))"
    "${PROJECT_SOURCE_DIR}/scripts/deploy" "${DCP_CATALOG_MANIFEST}"
    RESULT_VARIABLE catalogResult OUTPUT_VARIABLE catalogOutput ERROR_VARIABLE catalogError
    OUTPUT_STRIP_TRAILING_WHITESPACE)
if(NOT catalogResult EQUAL 0)
    message(FATAL_ERROR "无法解析插件目录清单：${catalogError}")
endif()
string(REPLACE "\n" ";" DCP_CATALOG_FILES "${catalogOutput}")
foreach(component IN LISTS DCP_INSTALL_COMPONENTS)
    install(FILES "${DCP_CATALOG_MANIFEST}" ${DCP_CATALOG_FILES}
        DESTINATION share/dcp/catalog COMPONENT ${component})
endforeach()
