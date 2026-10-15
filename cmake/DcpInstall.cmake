# 明确组件边界；共享运维文件的多个所有者由安装清单处理。
include(GNUInstallDirs)
set(DCP_INSTALL_COMPONENTS platform acoustic model)
configure_file("${PROJECT_SOURCE_DIR}/cmake/DcpBuildMetadata.json.in"
    "${CMAKE_BINARY_DIR}/dcp-build-metadata.json" @ONLY)
configure_file("${PROJECT_SOURCE_DIR}/cmake/InstallComponentRuntime.cmake.in"
    "${CMAKE_BINARY_DIR}/InstallComponentRuntime.cmake" @ONLY)

function(dcp_install_program target component binary_dir library_dir)
    set_target_properties(${target} PROPERTIES INSTALL_RPATH "$ORIGIN/../${library_dir}")
    # bin/ 的平台程序需要从平台根定位依赖；插件程序的 lib 与 bin 同级。
    if(binary_dir STREQUAL "bin")
        set_target_properties(${target} PROPERTIES INSTALL_RPATH "$ORIGIN/../${library_dir}")
    else()
        set_target_properties(${target} PROPERTIES INSTALL_RPATH "$ORIGIN/../lib")
    endif()
    if(UNIX AND NOT APPLE)
        target_link_options(${target} PRIVATE "LINKER:--disable-new-dtags")
    endif()
    install(TARGETS ${target} RUNTIME DESTINATION ${binary_dir} COMPONENT ${component})
    install(CODE "set(DCP_RUNTIME_INPUT \"$<TARGET_FILE:${target}>\")\nset(DCP_RUNTIME_LIBDIR \"${library_dir}\")\ninclude(\"${CMAKE_BINARY_DIR}/InstallComponentRuntime.cmake\")"
        COMPONENT ${component})
endfunction()

dcp_install_program(dcp_platform platform bin lib/platform)
dcp_install_program(dcp_fast_acoustic_plugin acoustic plugins/acoustic/bin plugins/acoustic/lib)
dcp_install_program(dcp_model model plugins/model/bin plugins/model/lib)

# Abseil 静态对象随 protobuf 消费者交付，运行依赖扫描不会包含其许可。
set(DCP_ABSEIL_PACKAGE_DIR "${abseil_PACKAGE_FOLDER_${DCP_BUILD_TYPE_UPPER}}")
if(NOT IS_DIRECTORY "${DCP_ABSEIL_PACKAGE_DIR}/licenses")
    message(FATAL_ERROR "无法定位 protobuf 静态依赖 Abseil 的许可目录")
endif()

foreach(component IN LISTS DCP_INSTALL_COMPONENTS)
    install(DIRECTORY "${DCP_ABSEIL_PACKAGE_DIR}/licenses/"
        DESTINATION share/licenses/abseil COMPONENT ${component})
    install(FILES "${CMAKE_BINARY_DIR}/dcp-build-metadata.json"
        DESTINATION share/dcp/build/${component} COMPONENT ${component})
    install(PROGRAMS "${PROJECT_SOURCE_DIR}/scripts/deploy/install.sh"
        "${PROJECT_SOURCE_DIR}/scripts/deploy/uninstall.sh" DESTINATION . COMPONENT ${component})
    install(FILES "${PROJECT_SOURCE_DIR}/scripts/deploy/component_manager.py"
        "${PROJECT_SOURCE_DIR}/scripts/deploy/plugin_registry.py"
        "${PROJECT_SOURCE_DIR}/scripts/deploy/legacy_registry_v7.py"
        "${PROJECT_SOURCE_DIR}/scripts/deploy/migrate-plugin-db.py"
        "${PROJECT_SOURCE_DIR}/scripts/deploy/process_record.py"
        "${PROJECT_SOURCE_DIR}/scripts/deploy/installation_state.py"
        "${PROJECT_SOURCE_DIR}/scripts/deploy/watchdog.py"
        "${PROJECT_SOURCE_DIR}/scripts/deploy/deployment_control.py"
        "${PROJECT_SOURCE_DIR}/scripts/deploy/register-plugin.py"
        DESTINATION tools COMPONENT ${component})
    install(FILES "${PROJECT_SOURCE_DIR}/docs/architecture.md" "${PROJECT_SOURCE_DIR}/docs/reference.md"
        "${PROJECT_SOURCE_DIR}/docs/verification.md"
        DESTINATION docs COMPONENT ${component})
    install(PROGRAMS "${PROJECT_SOURCE_DIR}/scripts/deploy/dcpctl"
            "${PROJECT_SOURCE_DIR}/scripts/deploy/start.sh" "${PROJECT_SOURCE_DIR}/scripts/deploy/stop.sh"
            DESTINATION bin COMPONENT ${component})
    install(FILES "${PROJECT_SOURCE_DIR}/scripts/deploy/process_control.py" DESTINATION tools COMPONENT ${component})
    install(FILES "${PROJECT_SOURCE_DIR}/resources/db/plugin_schema.sql" DESTINATION share/dcp COMPONENT ${component})
endforeach()
install(FILES "${PROJECT_SOURCE_DIR}/config/platform.yaml" DESTINATION conf COMPONENT platform)
install(FILES "${PROJECT_SOURCE_DIR}/config/platform.yaml"
    DESTINATION conf/examples/platform RENAME combined.yaml COMPONENT platform)
install(FILES "${PROJECT_SOURCE_DIR}/config/platform/control.yaml"
    "${PROJECT_SOURCE_DIR}/config/platform/execution.yaml"
    DESTINATION conf/examples/platform COMPONENT platform)
install(PROGRAMS "${PROJECT_SOURCE_DIR}/scripts/deploy/dcp-watchdog"
    DESTINATION bin COMPONENT platform)
install(FILES "${PROJECT_SOURCE_DIR}/scripts/deploy/systemd/dcp-watchdog.service"
    DESTINATION systemd COMPONENT platform)
foreach(component acoustic model)
    install(FILES "${PROJECT_SOURCE_DIR}/config/plugins/${component}/example.yaml"
        DESTINATION conf/plugins/${component} COMPONENT ${component})
endforeach()

# Eigen 是仅求解器使用的头库，运行依赖扫描不会包含其许可。
get_filename_component(DCP_EIGEN_PACKAGE_DIR "${Eigen3_INCLUDE_DIR}" DIRECTORY)
if(NOT IS_DIRECTORY "${DCP_EIGEN_PACKAGE_DIR}/licenses")
    message(FATAL_ERROR "无法定位求解器 Eigen 的许可目录")
endif()
install(DIRECTORY "${DCP_EIGEN_PACKAGE_DIR}/licenses/" DESTINATION share/licenses/eigen COMPONENT acoustic)
install(FILES "${PROJECT_SOURCE_DIR}/docs/prepared-field-protocol.md"
    DESTINATION share/dcp/protocol COMPONENT acoustic)
install(DIRECTORY "${PROJECT_SOURCE_DIR}/resources/fastaf/"
    DESTINATION share/dcp/fastaf COMPONENT acoustic)
install(DIRECTORY "${PROJECT_SOURCE_DIR}/examples/FastAcoustic/"
    DESTINATION examples/FastAcoustic COMPONENT acoustic)

# 显式目录清单随每个组件交付；function_type 始终来自 JSON 正文。
file(STRINGS "${PROJECT_SOURCE_DIR}/config/plugin_catalogs.json" DCP_CATALOG_ENTRIES
    REGEX "^[ ]*\"[A-Za-z0-9_.-]+[.]json\"[,]?[ ]*$")
foreach(component IN LISTS DCP_INSTALL_COMPONENTS)
    install(FILES "${PROJECT_SOURCE_DIR}/config/plugin_catalogs.json"
        DESTINATION share/dcp/catalog COMPONENT ${component})
    foreach(entry IN LISTS DCP_CATALOG_ENTRIES)
        string(REGEX MATCH "[A-Za-z0-9_.-]+[.]json" catalog "${entry}")
        install(FILES "${PROJECT_SOURCE_DIR}/config/${catalog}"
            DESTINATION share/dcp/catalog COMPONENT ${component})
    endforeach()
    install(DIRECTORY "${PROJECT_SOURCE_DIR}/resources/db/migrations/"
        DESTINATION share/dcp/migrations COMPONENT ${component})
endforeach()
