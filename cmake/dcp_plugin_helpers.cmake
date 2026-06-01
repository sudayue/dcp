# dcp_plugin_helpers.cmake
#
# 根据 model_info.json 自动生成 plugin.yaml + plugin_info.txt + 构建目标。
#
# 用法（顶层自动发现，推荐）：
#   include(${PROJECT_SOURCE_DIR}/plugins/common/dcp_plugin_helpers.cmake)
#   dcp_configure_plugin(ROOT "${path}" [MOCK])
#
# 用法（传统 per-plugin CMakeLists.txt）：
#   include(${PROJECT_SOURCE_DIR}/plugins/common/dcp_plugin_helpers.cmake)
#   dcp_configure_plugin()           # ROOT 自动推导为 CMAKE_CURRENT_SOURCE_DIR/..
#   dcp_configure_plugin(MOCK)
#
# 算法目录结构（无需任何 DCP 文件）：
#   <name>/
#     model_info.json         ← 自描述（算法作者提供）
#     lib/<algo>.so           ← 算法预编译库（真实模式）
#     src/<algo>.cpp          ← 算法源码（mock 模式）
#     include/<algo>.h        ← 算法头文件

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
    set(MODEL_JSON "${PLUGIN_ROOT}/model_info.json")

    if(NOT EXISTS "${MODEL_JSON}")
        message(FATAL_ERROR "model_info.json not found at ${MODEL_JSON}")
    endif()

    file(READ "${MODEL_JSON}" MODEL_JSON_CONTENT)

    # --- 从 model_info.json 提取字段 ---
    string(JSON PLUGIN_NAME GET "${MODEL_JSON_CONTENT}" "name")
    dcp_name_to_plugin_id("${PLUGIN_NAME}" PLUGIN_ID)

    string(JSON RAW_VERSION GET "${MODEL_JSON_CONTENT}" "version")
    string(REGEX REPLACE "^[Vv]" "" PLUGIN_VERSION "${RAW_VERSION}")

    string(JSON FUNC_COUNT LENGTH "${MODEL_JSON_CONTENT}" "function")
    set(ALGORITHMS "")
    math(EXPR FUNC_LAST "${FUNC_COUNT} - 1")
    if(FUNC_LAST GREATER_EQUAL 0)
        foreach(IDX RANGE ${FUNC_LAST})
            string(JSON FUNC GET "${MODEL_JSON_CONTENT}" "function" ${IDX})
            dcp_function_to_algorithm("${FUNC}" ALGO_SUFFIX)
            list(APPEND ALGORITHMS "${PLUGIN_ID}-${ALGO_SUFFIX}")
        endforeach()
    endif()
    if(NOT ALGORITHMS)
        list(APPEND ALGORITHMS "${PLUGIN_ID}")
    endif()

    # display_name
    string(JSON INSTITUTION GET "${MODEL_JSON_CONTENT}" "institution")
    set(DISPLAY_NAME "${INSTITUTION}")

    # 算法库信息
    string(JSON LIB_NAME GET "${MODEL_JSON_CONTENT}" "dynamic_link_lib_name")
    set(ALGO_LIB_PATH "${PLUGIN_ROOT}/lib/${LIB_NAME}")

    # --- 确定构建模式 ---
    # DCP_PLUGIN_USE_MOCK 强制 mock；否则自动检测：有预编译库→真实模式，无→mock
    set(BUILD_MODE "REAL")
    if(OPT_USE_MOCK)
        set(BUILD_MODE "MOCK")
        message(STATUS "Plugin ${PLUGIN_ID}: forcing MOCK mode (DCP_PLUGIN_USE_MOCK=ON)")
    elseif(NOT EXISTS "${ALGO_LIB_PATH}")
        set(BUILD_MODE "MOCK")
        message(STATUS "Plugin ${PLUGIN_ID}: prebuilt lib not found at ${ALGO_LIB_PATH}, "
                       "auto-fallback to MOCK mode")
    endif()

    # --- 生成 plugin_info.txt（GenericDylibPlugin 运行时读取） ---
    string(JOIN "," ALGORITHMS_STR ${ALGORITHMS})
    set(INFO_CONTENT
"plugin_id=${PLUGIN_ID}
algorithms=${ALGORITHMS_STR}
")
    file(MAKE_DIRECTORY "${PROJECT_BINARY_DIR}/plugins/${PLUGIN_ID}")
    file(WRITE "${PROJECT_BINARY_DIR}/plugins/${PLUGIN_ID}/plugin_info.txt" "${INFO_CONTENT}")

    # --- 生成 plugin.yaml ---
    set(YAML_CONTENT
"# Auto-generated from model_info.json by dcp_configure_plugin().
plugin_id: ${PLUGIN_ID}
plugin_version: \"${PLUGIN_VERSION}\"
protocol_version: 2  # 与 PluginConstants.h::kPluginProtocolVersion 保持同步
display_name: ${DISPLAY_NAME}
library: lib/libdcp_${PLUGIN_ID}_plugin.so
algorithms:
")
    foreach(ALGO IN LISTS ALGORITHMS)
        string(APPEND YAML_CONTENT "  - ${ALGO}\n")
    endforeach()
    string(APPEND YAML_CONTENT
"default_timeout_ms: 120000
num_threads: 4
max_result_size_mb: 0
enabled: true
")
    file(WRITE "${PROJECT_BINARY_DIR}/plugins/${PLUGIN_ID}/plugin.yaml" "${YAML_CONTENT}")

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
        # 去除 lib 前缀和 .so 后缀，使 mock 输出文件名匹配 dynamic_link_lib_name
        string(REGEX REPLACE "^lib" "" OUTPUT_BASE "${LIB_NAME}")
        string(REGEX REPLACE "\\.so$" "" OUTPUT_BASE "${OUTPUT_BASE}")
        set_target_properties(${ALGO_TARGET} PROPERTIES
            LIBRARY_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/plugins/${PLUGIN_ID}/lib"
            OUTPUT_NAME "${OUTPUT_BASE}"
        )

        add_library(dcp_${PLUGIN_ID}_plugin SHARED
            ${PROJECT_SOURCE_DIR}/src/common/plugin/GenericDylibPlugin.cpp
        )
        target_include_directories(dcp_${PLUGIN_ID}_plugin PRIVATE
            ${PROJECT_SOURCE_DIR}/plugins/common
            ${PROJECT_SOURCE_DIR}/third_party/include
            ${PLUGIN_ROOT}/include
        )
        target_link_libraries(dcp_${PLUGIN_ID}_plugin PRIVATE
            dcp::plugin_sdk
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
            ${PROJECT_SOURCE_DIR}/src/common/plugin/GenericDylibPlugin.cpp
        )
        target_include_directories(dcp_${PLUGIN_ID}_plugin PRIVATE
            ${PROJECT_SOURCE_DIR}/plugins/common
            ${PROJECT_SOURCE_DIR}/third_party/include
            ${PLUGIN_ROOT}/include
        )
        target_link_libraries(dcp_${PLUGIN_ID}_plugin PRIVATE
            dcp::plugin_sdk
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

    # 复制 model_info.json 到构建树
    configure_file(
        "${MODEL_JSON}"
        "${PROJECT_BINARY_DIR}/plugins/${PLUGIN_ID}/model_info.json"
        COPYONLY
    )
endfunction()

# --- 辅助函数 ---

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
