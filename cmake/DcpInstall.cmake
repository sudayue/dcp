# 只安装运行和部署必需资产；全量包共用一份文件，组件清单维护共享归属。
include(GNUInstallDirs)
set(DCP_INSTALL_COMPONENTS)
# 元数据与接入版本常量共用唯一版本定义。
include("${PROJECT_SOURCE_DIR}/cmake/DcpRpcVersion.cmake")
configure_file("${PROJECT_SOURCE_DIR}/cmake/DcpBuildMetadata.json.in"
    "${CMAKE_BINARY_DIR}/dcp-build-metadata.json" @ONLY)
# 同机安装多个 GCC 时，运行库必须取自本次构建编译器，而不是 ldconfig 的系统默认版本。
set(DCP_COMPILER_RUNTIME_LIBRARIES)
foreach(runtime_name IN ITEMS libstdc++.so.6 libgcc_s.so.1)
    execute_process(COMMAND "${CMAKE_CXX_COMPILER}" "-print-file-name=${runtime_name}"
        RESULT_VARIABLE runtime_result OUTPUT_VARIABLE runtime_path ERROR_VARIABLE runtime_error
        OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(NOT runtime_result EQUAL 0 OR NOT IS_ABSOLUTE "${runtime_path}" OR NOT EXISTS "${runtime_path}")
        message(FATAL_ERROR "无法定位构建编译器运行库 ${runtime_name}：${CMAKE_CXX_COMPILER}；${runtime_error}")
    endif()
    list(APPEND DCP_COMPILER_RUNTIME_LIBRARIES "${runtime_path}")
endforeach()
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
    get_property(runtime_link_configured TARGET ${target} PROPERTY DCP_RUNTIME_LINK_CONFIGURED)
    if(UNIX AND NOT APPLE AND NOT runtime_link_configured)
        set_property(TARGET ${target} PROPERTY DCP_RUNTIME_LINK_CONFIGURED TRUE)
        # brpc 的 pthread hook 通过 RTLD_NEXT 查找真实函数，必须先于 libpthread 加载。
        # Conan 的接口目标在传递依赖展开后才产生库文件；通过链接选项提前保留 brpc，
        # 搜索目录仍由 dcp::brpc 传播。局部关闭 as-needed，避免此时尚无未解析引用而被丢弃。
        target_link_options(${target} PRIVATE "LINKER:--push-state,--no-as-needed,-lbrpc,--pop-state")
    endif()
    install(TARGETS ${target} RUNTIME DESTINATION ${binary_dir} COMPONENT ${component})
    install(CODE "set(DCP_RUNTIME_INPUT \"$<TARGET_FILE:${target}>\")\ninclude(\"${CMAKE_BINARY_DIR}/InstallComponentRuntime.cmake\")"
        COMPONENT ${component})
endfunction()

if(TARGET dcp_platform)
    dcp_install_program(dcp_platform platform bin)
    list(APPEND DCP_INSTALL_COMPONENTS platform)
endif()
if(TARGET dcp_process_signal)
    dcp_install_program(dcp_process_signal platform tools)
    list(APPEND DCP_INSTALL_COMPONENTS platform)
endif()
if(TARGET dcp_acoustic_abi)
    dcp_install_program(dcp_plugin_host acoustic bin)
    list(APPEND DCP_INSTALL_COMPONENTS acoustic)
endif()
if(TARGET dcp_model_abi)
    dcp_install_program(dcp_plugin_host model bin)
    list(APPEND DCP_INSTALL_COMPONENTS model)
endif()

list(REMOVE_DUPLICATES DCP_INSTALL_COMPONENTS)
foreach(component IN LISTS DCP_INSTALL_COMPONENTS)
    # 各组件初装或重装均可创建共用登记库；Schema 只有一份，各消费者保留归属。
    install(FILES "${PROJECT_SOURCE_DIR}/resources/db/plugin_schema.sql"
        "${PROJECT_SOURCE_DIR}/resources/db/plugin_catalog.sql"
        DESTINATION share/dcp COMPONENT ${component})
    install(PROGRAMS "${PROJECT_SOURCE_DIR}/scripts/deploy/process_groups.py"
        DESTINATION tools COMPONENT ${component})
endforeach()
if(TARGET dcp_platform)
install(PROGRAMS "${PROJECT_SOURCE_DIR}/scripts/deploy/install.sh" DESTINATION . COMPONENT platform)
install(PROGRAMS "${PROJECT_SOURCE_DIR}/scripts/deploy/component_manager.py"
    "${PROJECT_SOURCE_DIR}/scripts/deploy/model_import.py"
    "${PROJECT_SOURCE_DIR}/scripts/deploy/plugin_transfer.py"
    "${PROJECT_SOURCE_DIR}/scripts/deploy/managed_process.py"
    "${PROJECT_SOURCE_DIR}/scripts/deploy/maintenance.py"
    "${PROJECT_SOURCE_DIR}/scripts/deploy/plugin_registry.py"
    "${PROJECT_SOURCE_DIR}/scripts/deploy/deployment_state.py"
    "${PROJECT_SOURCE_DIR}/scripts/deploy/python_compat.py"
    "${PROJECT_SOURCE_DIR}/scripts/deploy/watchdog.py"
    "${PROJECT_SOURCE_DIR}/scripts/deploy/console_log.py"
    "${PROJECT_SOURCE_DIR}/scripts/deploy/cli_render.py"
    "${PROJECT_SOURCE_DIR}/scripts/deploy/process_control.py"
    DESTINATION tools COMPONENT platform)
install(PROGRAMS "${PROJECT_SOURCE_DIR}/scripts/deploy/dcpctl" DESTINATION bin COMPONENT platform)
install(PROGRAMS "${DCP_SQLITE3_CLI}" DESTINATION tools COMPONENT platform)
install(CODE "include(\"${CMAKE_BINARY_DIR}/InstallSqliteCli.cmake\")" COMPONENT platform)
# 源码只维护三角色示例；第一段 combined 同时提供可直接启动的默认安装配置。
set(DCP_PLATFORM_EXAMPLE "${PROJECT_SOURCE_DIR}/config/platform/example.platform.yaml")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${DCP_PLATFORM_EXAMPLE}")
file(READ "${DCP_PLATFORM_EXAMPLE}" DCP_PLATFORM_EXAMPLE_CONTENT)
string(REPLACE "\r\n" "\n" DCP_PLATFORM_EXAMPLE_CONTENT "${DCP_PLATFORM_EXAMPLE_CONTENT}")
string(FIND "${DCP_PLATFORM_EXAMPLE_CONTENT}" "\n---\n" DCP_PLATFORM_EXAMPLE_SEPARATOR)
if(DCP_PLATFORM_EXAMPLE_SEPARATOR LESS 0)
    message(FATAL_ERROR "Platform 示例必须以 --- 分隔三个角色配置")
endif()
string(SUBSTRING "${DCP_PLATFORM_EXAMPLE_CONTENT}" 0 ${DCP_PLATFORM_EXAMPLE_SEPARATOR} DCP_PLATFORM_DEFAULT_CONFIG)
if(NOT DCP_PLATFORM_DEFAULT_CONFIG MATCHES "\n  role: combined\n")
    message(FATAL_ERROR "Platform 示例第一段必须为 combined 默认配置")
endif()
string(FIND "${DCP_PLATFORM_DEFAULT_CONFIG}" "\nplatform:\n" DCP_PLATFORM_CONFIG_START)
math(EXPR DCP_PLATFORM_CONFIG_START "${DCP_PLATFORM_CONFIG_START} + 1")
string(SUBSTRING "${DCP_PLATFORM_DEFAULT_CONFIG}" ${DCP_PLATFORM_CONFIG_START} -1 DCP_PLATFORM_DEFAULT_CONFIG)
file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/generated/config/platform.yaml" CONTENT "${DCP_PLATFORM_DEFAULT_CONFIG}\n")
install(FILES "${CMAKE_BINARY_DIR}/generated/config/platform.yaml"
    "${DCP_PLATFORM_EXAMPLE}" DESTINATION conf COMPONENT platform)
install(FILES "${PROJECT_SOURCE_DIR}/scripts/deploy/systemd/dcp-watchdog.service"
    DESTINATION systemd COMPONENT platform)
endif()
if(TARGET dcp_acoustic_abi)
install(FILES "${PROJECT_SOURCE_DIR}/plugins/acoustic/config/example.yaml"
    DESTINATION plugins/acoustic/conf COMPONENT acoustic)
endif()
