# 明确组件边界；共享运维文件的多个所有者由安装清单处理。
include(GNUInstallDirs)
set(DCP_INSTALL_COMPONENTS distributed standalone acoustic_tl model acoustic_sdk)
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

dcp_install_program(dcp_master distributed bin lib/distributed)
dcp_install_program(dcp_worker distributed bin lib/distributed)
dcp_install_program(dcp_standalone standalone bin lib/standalone)
dcp_install_program(dcp_acoustic_tl acoustic_tl plugins/acoustic_tl/bin plugins/acoustic_tl/lib)
dcp_install_program(dcp_model model plugins/model/bin plugins/model/lib)

foreach(component distributed standalone acoustic_tl model)
    dcp_install_program(dcp_plugin_probe ${component} bin lib/tools)
endforeach()

foreach(component IN LISTS DCP_INSTALL_COMPONENTS)
    install(FILES "${CMAKE_BINARY_DIR}/dcp-build-metadata.json"
        DESTINATION share/dcp/build/${component} COMPONENT ${component})
    install(PROGRAMS "${PROJECT_SOURCE_DIR}/scripts/deploy/install.sh"
        "${PROJECT_SOURCE_DIR}/scripts/deploy/uninstall.sh" DESTINATION . COMPONENT ${component})
    install(FILES "${PROJECT_SOURCE_DIR}/scripts/deploy/component_manager.py"
        "${PROJECT_SOURCE_DIR}/scripts/deploy/plugin_registry.py"
        "${PROJECT_SOURCE_DIR}/scripts/deploy/process_record.py"
        "${PROJECT_SOURCE_DIR}/scripts/deploy/register-plugin.py"
        DESTINATION tools COMPONENT ${component})
    install(FILES "${PROJECT_SOURCE_DIR}/docs/acoustic-integration-plan.md"
        "${PROJECT_SOURCE_DIR}/docs/architecture.md" "${PROJECT_SOURCE_DIR}/docs/reference.md"
        "${PROJECT_SOURCE_DIR}/docs/acoustic-sdk.md" "${PROJECT_SOURCE_DIR}/docs/verification.md"
        DESTINATION docs COMPONENT ${component})
    if(NOT component STREQUAL "acoustic_sdk")
        install(PROGRAMS "${PROJECT_SOURCE_DIR}/scripts/deploy/dcpctl"
            "${PROJECT_SOURCE_DIR}/scripts/deploy/start.sh" "${PROJECT_SOURCE_DIR}/scripts/deploy/stop.sh"
            DESTINATION bin COMPONENT ${component})
        install(FILES "${PROJECT_SOURCE_DIR}/scripts/deploy/process_control.py"
            DESTINATION tools COMPONENT ${component})
        install(FILES "${PROJECT_SOURCE_DIR}/resources/db/plugin_schema.sql"
            DESTINATION share/dcp COMPONENT ${component})
    endif()
endforeach()
foreach(component distributed standalone)
    install(FILES "${PROJECT_SOURCE_DIR}/config/dcp.yaml" DESTINATION conf COMPONENT ${component})
    if(component STREQUAL "distributed")
        install(FILES "${PROJECT_SOURCE_DIR}/scripts/deploy/systemd/dcp-master.service"
            "${PROJECT_SOURCE_DIR}/scripts/deploy/systemd/dcp-worker.service"
            DESTINATION systemd COMPONENT ${component})
    else()
        install(FILES "${PROJECT_SOURCE_DIR}/scripts/deploy/systemd/dcp-standalone.service"
            DESTINATION systemd COMPONENT ${component})
    endif()
endforeach()
foreach(component acoustic_tl model)
    install(FILES "${PROJECT_SOURCE_DIR}/config/plugins/${component}/example.yaml"
        DESTINATION conf/plugins/${component} COMPONENT ${component})
    install(FILES "${PROJECT_SOURCE_DIR}/scripts/deploy/systemd/dcp-plugin@.service"
        DESTINATION systemd COMPONENT ${component})
endforeach()

# Eigen 是仅求解器使用的头库，运行依赖扫描不会包含其许可。
get_filename_component(DCP_EIGEN_PACKAGE_DIR "${Eigen3_INCLUDE_DIR}" DIRECTORY)
if(NOT IS_DIRECTORY "${DCP_EIGEN_PACKAGE_DIR}/licenses")
    message(FATAL_ERROR "无法定位求解器 Eigen 的许可目录")
endif()
install(DIRECTORY "${DCP_EIGEN_PACKAGE_DIR}/licenses/" DESTINATION share/licenses/eigen COMPONENT acoustic_tl)
