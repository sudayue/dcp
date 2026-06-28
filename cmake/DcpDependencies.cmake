# DCP 依赖配置：查找库并创建导入目标
# 在根 CMakeLists.txt 中 include 本文件（需已定义 DCP_TARGET_ARCH）。
#
# 支持两种后端：
#   DCP_USE_CONAN=ON         — 使用 Conan CMakeDeps 生成的 find_package(CONFIG)（当前默认）
#   DCP_USE_THIRD_PARTY=ON   — 使用 third_party/ 下的预编译库（过渡期回退）

cmake_minimum_required(VERSION 3.16)

# ========== 后端选择 ==========
option(DCP_USE_THIRD_PARTY "Use headers/libs under third_party for local builds (fallback)" OFF)
option(DCP_USE_CONAN "Resolve deps via Conan CMakeDeps/CMakeToolchain (default)" ON)

if(DCP_USE_THIRD_PARTY AND DCP_USE_CONAN)
    message(FATAL_ERROR "DCP_USE_THIRD_PARTY and DCP_USE_CONAN are mutually exclusive")
endif()

# ========== third_party 后端 ==========
if(DCP_USE_THIRD_PARTY)
    set(DCP_THIRD_PARTY_ROOT "${CMAKE_SOURCE_DIR}/third_party")
    set(DCP_THIRD_PARTY_LIBDIR "${DCP_THIRD_PARTY_ROOT}/libs/${DCP_TARGET_ARCH}")

    if(NOT EXISTS "${DCP_THIRD_PARTY_LIBDIR}")
        set(DCP_USE_THIRD_PARTY OFF CACHE BOOL
            "Use third_party tree (auto-off: third_party/libs/${DCP_TARGET_ARCH} missing)" FORCE)
        message(STATUS "DCP_USE_THIRD_PARTY=OFF (no ${DCP_THIRD_PARTY_LIBDIR})")
    endif()
endif()

if(DCP_USE_THIRD_PARTY)
    message(STATUS "DCP_USE_THIRD_PARTY=ON root=${DCP_THIRD_PARTY_ROOT} libdir=${DCP_THIRD_PARTY_LIBDIR}")
    list(PREPEND CMAKE_PREFIX_PATH "${DCP_THIRD_PARTY_ROOT}")

    set(_dcp_tp_subdirs gflags openssl protobuf zlib leveldb brpc yaml-cpp)
    foreach(_s IN LISTS _dcp_tp_subdirs)
        set(_p "${DCP_THIRD_PARTY_LIBDIR}/${_s}")
        if(EXISTS "${_p}")
            list(PREPEND CMAKE_PREFIX_PATH "${_p}")
            list(APPEND CMAKE_BUILD_RPATH "${_p}")
        endif()
    endforeach()

    # 宏：模板化第三方库查找
    macro(dcp_find_third_party _name _libdir) # ARGN: library names, then _include_hint
        set(_names "${ARGN}")
        list(POP_BACK _names _include_hint)
        if(EXISTS "${DCP_THIRD_PARTY_LIBDIR}/${_libdir}")
            if(NOT "${_include_hint}" STREQUAL "" AND EXISTS "${DCP_THIRD_PARTY_ROOT}/include/${_include_hint}")
                set(${_name}_INCLUDE_DIR "${DCP_THIRD_PARTY_ROOT}/include" CACHE PATH "${_name} include (third_party)" FORCE)
            endif()
            find_library(${_name}_LIBRARY NAMES ${_names} PATHS "${DCP_THIRD_PARTY_LIBDIR}/${_libdir}" NO_DEFAULT_PATH REQUIRED)
            set(${_name}_LIBRARIES "${${_name}_LIBRARY}" CACHE STRING "${_name} libraries (third_party)" FORCE)
            message(STATUS "${_name} found: ${${_name}_LIBRARY}")
        endif()
    endmacro()

    dcp_find_third_party(OpenSSL_SSL  openssl ssl libssl.so openssl)
    dcp_find_third_party(OpenSSL_Crypto openssl crypto libcrypto.so "")
    set(OPENSSL_LIBRARIES "${OpenSSL_SSL_LIBRARY}" "${OpenSSL_Crypto_LIBRARY}" CACHE STRING "OpenSSL libraries (third_party)" FORCE)

    dcp_find_third_party(Protobuf protobuf protobuf libprotobuf.so "google/protobuf")
    dcp_find_third_party(GFLAGS gflags gflags libgflags.so gflags)
    dcp_find_third_party(ZLIB zlib z libz.so zlib)
    dcp_find_third_party(LEVELDB leveldb leveldb libleveldb.so leveldb)

    # brpc: 特殊 include 路径
    if(EXISTS "${DCP_THIRD_PARTY_LIBDIR}/brpc")
        if(EXISTS "${DCP_THIRD_PARTY_ROOT}/include/brpc/brpc/server.h")
            set(BRPC_INCLUDE_DIR "${DCP_THIRD_PARTY_ROOT}/include/brpc" CACHE PATH "brpc headers (third_party)" FORCE)
        endif()
        find_library(BRPC_LIBRARY NAMES brpc libbrpc.so PATHS "${DCP_THIRD_PARTY_LIBDIR}/brpc" NO_DEFAULT_PATH REQUIRED)
        set(BRPC_LIBRARIES "${BRPC_LIBRARY}" CACHE STRING "brpc libraries (third_party)" FORCE)
        message(STATUS "brpc found: ${BRPC_LIBRARY}")
    endif()

    dcp_find_third_party(YAML_CPP yaml-cpp yaml-cpp libyaml-cpp.so yaml-cpp)

    # ========== protoc 托管（third_party 模式）==========
    set(DCP_PROTOC_EXECUTABLE "${CMAKE_SOURCE_DIR}/third_party/tools/${DCP_TARGET_ARCH}/protoc")
    if(NOT EXISTS "${DCP_PROTOC_EXECUTABLE}")
        message(FATAL_ERROR "protoc not found at ${DCP_PROTOC_EXECUTABLE}; copy protoc to third_party/tools/${DCP_TARGET_ARCH}/")
    endif()

    set(DCP_PROTOC_EXTRA_ARGS "")
    execute_process(
        COMMAND "${DCP_PROTOC_EXECUTABLE}" --version
        OUTPUT_VARIABLE _PROTOC_VERSION_OUTPUT
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
    )
    if(_PROTOC_VERSION_OUTPUT MATCHES "libprotoc ([0-9]+\\.[0-9]+)")
        set(_PROTOC_VERSION "${CMAKE_MATCH_1}")
        if(_PROTOC_VERSION VERSION_LESS "3.15.0")
            list(APPEND DCP_PROTOC_EXTRA_ARGS "--experimental_allow_proto3_optional")
        endif()
    endif()

    # ========== 创建导入目标（third_party 模式）==========
    if(NOT TARGET protobuf::libprotobuf)
        add_library(protobuf::libprotobuf SHARED IMPORTED GLOBAL)
        set_target_properties(protobuf::libprotobuf PROPERTIES
            IMPORTED_LOCATION "${Protobuf_LIBRARY}"
            INTERFACE_INCLUDE_DIRECTORIES "${Protobuf_INCLUDE_DIR}"
        )
    endif()

    if(NOT TARGET gflags)
        add_library(gflags SHARED IMPORTED GLOBAL)
        set_target_properties(gflags PROPERTIES
            IMPORTED_LOCATION "${GFLAGS_LIBRARY}"
            INTERFACE_INCLUDE_DIRECTORIES "${GFLAGS_INCLUDE_DIR}"
        )
    endif()

    if(NOT TARGET OpenSSL::SSL)
        add_library(OpenSSL::SSL SHARED IMPORTED GLOBAL)
        set_target_properties(OpenSSL::SSL PROPERTIES
            IMPORTED_LOCATION "${OpenSSL_SSL_LIBRARY}"
            INTERFACE_INCLUDE_DIRECTORIES "${OpenSSL_SSL_INCLUDE_DIR}"
        )
    endif()
    if(NOT TARGET OpenSSL::Crypto)
        add_library(OpenSSL::Crypto SHARED IMPORTED GLOBAL)
        set_target_properties(OpenSSL::Crypto PROPERTIES
            IMPORTED_LOCATION "${OpenSSL_Crypto_LIBRARY}"
            INTERFACE_INCLUDE_DIRECTORIES "${OpenSSL_SSL_INCLUDE_DIR}"
        )
    endif()

    find_path(DCP_YAML_CPP_INCLUDE_DIR NAMES yaml-cpp/yaml.h REQUIRED)
    if(NOT TARGET yaml-cpp)
        add_library(yaml-cpp SHARED IMPORTED GLOBAL)
        set_target_properties(yaml-cpp PROPERTIES
            IMPORTED_LOCATION "${YAML_CPP_LIBRARY}"
            INTERFACE_INCLUDE_DIRECTORIES "${YAML_CPP_INCLUDE_DIR}"
        )
    endif()

    if(NOT TARGET brpc::brpc)
        add_library(brpc::brpc SHARED IMPORTED GLOBAL)
        set_target_properties(brpc::brpc PROPERTIES
            IMPORTED_LOCATION "${BRPC_LIBRARY}"
            INTERFACE_INCLUDE_DIRECTORIES "${BRPC_INCLUDE_DIR}"
        )
    endif()

    # ========== dcp:: 别名（third_party 模式）==========
    add_library(dcp::gflags ALIAS gflags)
    add_library(dcp::brpc ALIAS brpc::brpc)
    add_library(dcp::yaml_cpp ALIAS yaml-cpp)

    add_library(dcp_external_includes INTERFACE)
    target_include_directories(dcp_external_includes SYSTEM INTERFACE
        ${Protobuf_INCLUDE_DIR}
        ${BRPC_INCLUDE_DIR}
        ${YAML_CPP_INCLUDE_DIR}
    )

# ========== Conan 后端 ==========
elseif(DCP_USE_CONAN)
    message(STATUS "DCP_USE_CONAN=ON")

    # Conan CMakeDeps 为每个依赖生成 *-config.cmake，目标名与 third_party 模式一致：
    #   protobuf::libprotobuf, OpenSSL::SSL, OpenSSL::Crypto, brpc::brpc
    # 区别仅在：gflags::gflags (vs gflags), yaml-cpp::yaml-cpp (vs yaml-cpp)
    find_package(protobuf CONFIG REQUIRED)
    find_package(gflags CONFIG REQUIRED)
    find_package(OpenSSL CONFIG REQUIRED)
    find_package(yaml-cpp CONFIG REQUIRED)
    find_package(leveldb CONFIG REQUIRED)
    find_package(ZLIB CONFIG REQUIRED)
    find_package(brpc CONFIG REQUIRED)
    find_package(nlohmann_json CONFIG REQUIRED)

    # protoc 由 Conan 的 protobuf::protoc 提供（CMakeDeps 生成器表达式）
    set(DCP_PROTOC_EXECUTABLE "$<TARGET_FILE:protobuf::protoc>")
    # protobuf 3.21.12 ≥ 3.15.0，无需 --experimental_allow_proto3_optional
    set(DCP_PROTOC_EXTRA_ARGS "")

    # ========== dcp:: 别名（Conan 模式）==========
    # CMakeDeps 生成的 target 名称：
    #   protobuf::libprotobuf  — 与 third_party 模式相同
    #   gflags::gflags          — 不同于 gflags（CMake ≥3.11 可别名 IMPORTED target）
    #   yaml-cpp::yaml-cpp      — 不同于 yaml-cpp
    #   OpenSSL::SSL/Crypto     — 与 third_party 模式相同
    #   brpc::brpc              — 与 third_party 模式相同
    add_library(dcp::gflags ALIAS gflags::gflags)
    add_library(dcp::brpc ALIAS brpc::brpc)
    add_library(dcp::yaml_cpp ALIAS yaml-cpp::yaml-cpp)

    add_library(dcp_external_includes INTERFACE)
    target_include_directories(dcp_external_includes SYSTEM INTERFACE
        $<TARGET_PROPERTY:protobuf::libprotobuf,INTERFACE_INCLUDE_DIRECTORIES>
        $<TARGET_PROPERTY:brpc::brpc,INTERFACE_INCLUDE_DIRECTORIES>
        $<TARGET_PROPERTY:yaml-cpp::yaml-cpp,INTERFACE_INCLUDE_DIRECTORIES>
        $<TARGET_PROPERTY:nlohmann_json::nlohmann_json,INTERFACE_INCLUDE_DIRECTORIES>
    )
endif()

# ========== RPATH 配置（两种模式共用）==========
set(CMAKE_SKIP_BUILD_RPATH FALSE)
set(CMAKE_INSTALL_RPATH "$ORIGIN/../lib:$ORIGIN/lib")
set(CMAKE_BUILD_WITH_INSTALL_RPATH FALSE)
set(CMAKE_INSTALL_RPATH_USE_LINK_PATH TRUE)

if(DCP_USE_CONAN)
    # 开发构建时，自动将 Conan 缓存中的 .so 目录加入 RPATH
    set(CMAKE_BUILD_RPATH_USE_LINK_PATH TRUE)
    # 强制使用 DT_RPATH（而非现代链接器默认的 DT_RUNPATH）：DT_RUNPATH 不传递给
    # 传递依赖，而 Conan 构建的 libbrpc.so 自身无 RUNPATH，其 NEEDED
    # （libgflags/libleveldb/libssl/libcrypto）需通过可执行文件的 RPATH 解析。
    # --disable-new-dtags 让链接器生成 DT_RPATH，使可执行文件的 RPATH 覆盖整棵依赖树。
    # 这也避免向 LD_LIBRARY_PATH 注入 Conan 的 openssl 3.0.14（低于系统 ctest/libcurl
    # 所需的 ≥3.2.0 符号，注入会打坏 ctest 自身加载）。
    add_link_options("-Wl,--disable-new-dtags")
endif()

message(STATUS "DCP_PROTOC_EXECUTABLE=${DCP_PROTOC_EXECUTABLE}")
