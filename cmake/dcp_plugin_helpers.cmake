# dcp_plugin_helpers.cmake
#
# 插件构建辅助 — 从 plugin.yaml 读取元数据，配置构建目标。
# model_info.json 仅复制到构建树（C++ 运行时使用），CMake 不做解析。
#
# 用法（顶层自动发现，推荐）：
#   include(${PROJECT_SOURCE_DIR}/cmake/dcp_plugin_helpers.cmake)
#   dcp_configure_plugin(ROOT "${path}" [MOCK])
#
# 用法（传统 per-plugin CMakeLists.txt）：
#   include(${PROJECT_SOURCE_DIR}/cmake/dcp_plugin_helpers.cmake)
#   dcp_configure_plugin()           # ROOT 自动推导为 CMAKE_CURRENT_SOURCE_DIR/..
#   dcp_configure_plugin(MOCK)
#
# 算法目录结构：
#   <name>/
#     plugin.yaml             ← 插件元数据（plugin_id / algorithms / calc_function_name）
#     model_info.json         ← 自描述（C++ 运行时解析，CMake 仅复制）
#     lib/<algo>.so           ← 算法预编译库（真实模式）
#     src/<algo>.cpp          ← 算法源码（mock 模式）
#     include/<algo>.h        ← 算法头文件

# ============================================================
# 从 plugin.yaml 读取元数据（CMake 3.16 兼容，纯字符串/正则）
# ============================================================
function(dcp_read_plugin_yaml YAML_PATH OUT_ID OUT_VERSION OUT_DISPLAY OUT_ALGOS OUT_CALC)
    set(${OUT_ID} "" PARENT_SCOPE)
    set(${OUT_VERSION} "1.0" PARENT_SCOPE)
    set(${OUT_DISPLAY} "" PARENT_SCOPE)
    set(${OUT_ALGOS} "" PARENT_SCOPE)
    set(${OUT_CALC} "" PARENT_SCOPE)

    if(NOT EXISTS "${YAML_PATH}")
        return()
    endif()

    file(READ "${YAML_PATH}" YAML)

    # plugin_id
    if(YAML MATCHES "plugin_id:[ \t]*([^\r\n]+)")
        string(STRIP "${CMAKE_MATCH_1}" id)
        set(${OUT_ID} "${id}" PARENT_SCOPE)
    endif()

    # plugin_version（去除引号）
    if(YAML MATCHES "plugin_version:[ \t]*\"?([^\"\r\n]+)\"?")
        string(STRIP "${CMAKE_MATCH_1}" ver)
        string(REGEX REPLACE "\"" "" ver "${ver}")
        set(${OUT_VERSION} "${ver}" PARENT_SCOPE)
    endif()

    # display_name
    if(YAML MATCHES "display_name:[ \t]*([^\r\n]+)")
        string(STRIP "${CMAKE_MATCH_1}" dn)
        set(${OUT_DISPLAY} "${dn}" PARENT_SCOPE)
    endif()

    # calc_function_name（可选）
    if(YAML MATCHES "calc_function_name:[ \t]*([^\r\n]+)")
        string(STRIP "${CMAKE_MATCH_1}" cf)
        set(${OUT_CALC} "${cf}" PARENT_SCOPE)
    endif()

    # algorithms 列表（缩进的 - xxx 条目）
    string(REGEX MATCHALL "\n  - ([^\r\n]+)" _ALGO_MATCHES "${YAML}")
    set(algo_list "")
    foreach(match IN LISTS _ALGO_MATCHES)
        string(REGEX REPLACE "\n  - " "" algo "${match}")
        string(STRIP "${algo}" algo)
        if(algo)
            list(APPEND algo_list "${algo}")
        endif()
    endforeach()
    set(${OUT_ALGOS} "${algo_list}" PARENT_SCOPE)
endfunction()

# ============================================================
# 主函数：配置单个插件
# ============================================================
function(dcp_configure_plugin)
    set(OPT_USE_MOCK OFF)
    set(OPT_ROOT "")

    # 解析命名参数 ROOT 和标志 MOCK
    set(args "${ARGN}")
    while(args)
        list(GET args 0 head)
        list(REMOVE_AT args 0)
        if(head STREQUAL "MOCK")
            set(OPT_USE_MOCK ON)
        elseif(head STREQUAL "ROOT")
            list(GET args 0 OPT_ROOT)
            list(REMOVE_AT args 0)
            if(OPT_ROOT STREQUAL "MOCK")
                message(FATAL_ERROR "dcp_configure_plugin: ROOT requires a path argument, "
                                    "got 'MOCK'. Did you mean: dcp_configure_plugin(MOCK)?")
            endif()
        else()
            message(WARNING "dcp_configure_plugin: ignoring unknown argument '${head}'")
        endif()
    endwhile()

    # ROOT 未指定时，兼容传统 per-plugin CMakeLists.txt 模式
    if(OPT_ROOT STREQUAL "")
        get_filename_component(OPT_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
    endif()

    set(PLUGIN_ROOT "${OPT_ROOT}")
    set(YAML_PATH "${PLUGIN_ROOT}/plugin.yaml")
    set(MODEL_JSON "${PLUGIN_ROOT}/model_info.json")

    # --- 从 plugin.yaml 读取元数据 ---
    dcp_read_plugin_yaml("${YAML_PATH}" PLUGIN_ID PLUGIN_VERSION DISPLAY_NAME ALGORITHMS CALC_FUNC)

    # 若没有 plugin.yaml，从目录名推导 plugin_id
    if(PLUGIN_ID STREQUAL "")
        get_filename_component(DIR_NAME "${PLUGIN_ROOT}" NAME)
        dcp_name_to_plugin_id("${DIR_NAME}" PLUGIN_ID)
        message(STATUS "Plugin ${PLUGIN_ID}: no plugin.yaml found, using directory name as plugin_id")
    endif()

    # 若 algorithms 为空，用 plugin_id 兜底
    if(NOT ALGORITHMS)
        set(ALGORITHMS "${PLUGIN_ID}")
    endif()

    # --- 发现算法库 ---
    # 在 lib/ 中查找算法 .so（排除 GenericDylibPlugin 包装器模式的文件名）
    file(GLOB ALGO_CANDIDATES "${PLUGIN_ROOT}/lib/*.so")
    set(ALGO_LIB_PATH "")
    foreach(cand IN LISTS ALGO_CANDIDATES)
        get_filename_component(cand_name "${cand}" NAME)
        # 跳过已知的框架 wrapper
        if(cand_name MATCHES "^libdcp_generic_plugin\\.so")
            continue()
        endif()
        if(cand_name MATCHES "^libdcp_model_loader\\.so")
            continue()
        endif()
        if(cand_name MATCHES "^libdcp_.*_plugin\\.so")
            continue()
        endif()
        # 取第一个匹配的算法 .so
        if(ALGO_LIB_PATH STREQUAL "")
            set(ALGO_LIB_PATH "${cand}")
        endif()
    endforeach()

    # --- 确定构建模式 ---
    set(BUILD_MODE "REAL")
    if(OPT_USE_MOCK)
        set(BUILD_MODE "MOCK")
        message(STATUS "Plugin ${PLUGIN_ID}: forcing MOCK mode")
    elseif(ALGO_LIB_PATH STREQUAL "")
        set(BUILD_MODE "MOCK")
        message(STATUS "Plugin ${PLUGIN_ID}: no prebuilt algorithm .so found, auto-fallback to MOCK mode")
    else()
        message(STATUS "Plugin ${PLUGIN_ID}: using prebuilt ${ALGO_LIB_PATH}")
    endif()

    # --- 复制 plugin.yaml 到构建树 ---
    if(EXISTS "${YAML_PATH}")
        file(MAKE_DIRECTORY "${PROJECT_BINARY_DIR}/plugins/${PLUGIN_ID}")
        configure_file(
            "${YAML_PATH}"
            "${PROJECT_BINARY_DIR}/plugins/${PLUGIN_ID}/plugin.yaml"
            COPYONLY
        )
    endif()

    # --- 算法库目标 ---
    set(ALGO_TARGET "${PLUGIN_ID}_core")

    if(BUILD_MODE STREQUAL "MOCK")
        # Mock 模式：从 src/*_algo.cpp 编译算法库
        file(GLOB MOCK_CANDIDATES "${PLUGIN_ROOT}/src/*_algo.cpp")
        list(LENGTH MOCK_CANDIDATES MOCK_COUNT)
        if(MOCK_COUNT EQUAL 0)
            message(FATAL_ERROR "Mock source not found in ${PLUGIN_ROOT}/src/. "
                                "Expected a file matching *_algo.cpp")
        endif()
        list(GET MOCK_CANDIDATES 0 MOCK_SRC)
        if(MOCK_COUNT GREATER 1)
            message(WARNING "Multiple mock sources found in ${PLUGIN_ROOT}/src/, "
                            "using ${MOCK_SRC}")
        endif()

        add_library(${ALGO_TARGET} SHARED ${MOCK_SRC})
        target_include_directories(${ALGO_TARGET} PRIVATE ${PLUGIN_ROOT}/include)

        # 从 plugin.yaml 的 library 字段推导输出文件名
        # library: lib/libdcp_${PLUGIN_ID}_plugin.so → 算法输出名为 libdemo_algo.so 等
        # 通过 model_info.json 的 dynamic_link_lib_name 获知算法 .so 名（仅做文件命名）
        if(EXISTS "${MODEL_JSON}")
            file(READ "${MODEL_JSON}" MJ)
            if(MJ MATCHES "\"dynamic_link_lib_name\"[ \t]*:[ \t]*\"([^\"]+)\"")
                set(OUTPUT_BASE "${CMAKE_MATCH_1}")
                string(REGEX REPLACE "^lib" "" OUTPUT_BASE "${OUTPUT_BASE}")
                string(REGEX REPLACE "\\.so$" "" OUTPUT_BASE "${OUTPUT_BASE}")
            endif()
        endif()
        if(NOT DEFINED OUTPUT_BASE OR OUTPUT_BASE STREQUAL "")
            set(OUTPUT_BASE "${PLUGIN_ID}_algo")
        endif()

        set_target_properties(${ALGO_TARGET} PROPERTIES
            LIBRARY_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/plugins/${PLUGIN_ID}/lib"
            OUTPUT_NAME "${OUTPUT_BASE}"
        )

        add_library(dcp_${PLUGIN_ID}_plugin SHARED
            ${PROJECT_SOURCE_DIR}/src/plugin/runtime/generic/GenericDylibPlugin.cpp
            ${PROJECT_SOURCE_DIR}/src/plugin/runtime/generic/DylibLoader.cpp
        )
        target_include_directories(dcp_${PLUGIN_ID}_plugin PRIVATE
            ${PROJECT_SOURCE_DIR}/src/common
            ${PLUGIN_ROOT}/include
        )
        target_link_libraries(dcp_${PLUGIN_ID}_plugin PRIVATE
            dcp::plugin_sdk
            dcp::brpc
            nlohmann_json::nlohmann_json
            ${ALGO_TARGET}
        )
        target_compile_options(dcp_${PLUGIN_ID}_plugin PRIVATE -Wno-error)
        set_target_properties(dcp_${PLUGIN_ID}_plugin PROPERTIES
            LIBRARY_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/plugins/${PLUGIN_ID}/lib"
            BUILD_RPATH "${PROJECT_BINARY_DIR}/plugins/${PLUGIN_ID}/lib"
            INSTALL_RPATH "$ORIGIN/../lib"
        )
        message(STATUS "Plugin configured: ${PLUGIN_ID} (algorithms: ${ALGORITHMS}) [MOCK]")
    else()
        # 真实模式：IMPORTED 预编译 .so
        if(NOT EXISTS "${ALGO_LIB_PATH}")
            message(FATAL_ERROR "Algorithm library not found: ${ALGO_LIB_PATH}")
        endif()

        add_library(${ALGO_TARGET} SHARED IMPORTED GLOBAL)
        set_target_properties(${ALGO_TARGET} PROPERTIES
            IMPORTED_LOCATION "${ALGO_LIB_PATH}"
            INTERFACE_INCLUDE_DIRECTORIES "${PLUGIN_ROOT}/include"
        )

        add_library(dcp_${PLUGIN_ID}_plugin SHARED
            ${PROJECT_SOURCE_DIR}/src/plugin/runtime/generic/GenericDylibPlugin.cpp
            ${PROJECT_SOURCE_DIR}/src/plugin/runtime/generic/DylibLoader.cpp
        )
        target_include_directories(dcp_${PLUGIN_ID}_plugin PRIVATE
            ${PROJECT_SOURCE_DIR}/src/common
            ${PLUGIN_ROOT}/include
        )
        target_link_libraries(dcp_${PLUGIN_ID}_plugin PRIVATE
            dcp::plugin_sdk
            dcp::brpc
            nlohmann_json::nlohmann_json
            ${ALGO_TARGET}
        )
        target_compile_options(dcp_${PLUGIN_ID}_plugin PRIVATE -Wno-error)
        set_target_properties(dcp_${PLUGIN_ID}_plugin PROPERTIES
            LIBRARY_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/plugins/${PLUGIN_ID}/lib"
            BUILD_RPATH "${PLUGIN_ROOT}/lib"
            INSTALL_RPATH "$ORIGIN/../lib"
        )
        message(STATUS "Plugin configured: ${PLUGIN_ID} (algorithms: ${ALGORITHMS})")
    endif()

    # 复制 model_info.json 到构建树（C++ 运行时使用，CMake 不做解析）
    if(EXISTS "${MODEL_JSON}")
        configure_file(
            "${MODEL_JSON}"
            "${PROJECT_BINARY_DIR}/plugins/${PLUGIN_ID}/model_info.json"
            COPYONLY
        )
    endif()
endfunction()

# ============================================================
# 辅助函数
# ============================================================

function(dcp_name_to_plugin_id NAME OUT_VAR)
    set(result "${NAME}")
    string(REGEX REPLACE "([a-z])([A-Z])" "\\1_\\2" result "${result}")
    string(REGEX REPLACE "([A-Z]+)([A-Z][a-z])" "\\1_\\2" result "${result}")
    string(TOLOWER "${result}" result)
    string(REGEX REPLACE "[^a-z0-9]+" "_" result "${result}")
    string(REGEX REPLACE "_$" "" result "${result}")
    string(REGEX REPLACE "^_" "" result "${result}")
    set(${OUT_VAR} "${result}" PARENT_SCOPE)
endfunction()

function(dcp_function_to_algorithm FUNC OUT_VAR)
    string(REGEX REPLACE "^.*_" "" suffix "${FUNC}")
    string(TOLOWER "${suffix}" result)
    set(${OUT_VAR} "${result}" PARENT_SCOPE)
endfunction()
