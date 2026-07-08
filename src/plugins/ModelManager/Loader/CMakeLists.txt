# libdcp_model_loader.so — 零框架依赖的模型加载器
#
# 仅依赖 spdlog + nlohmann_json + OpenSSL::Crypto + dl + pthread，
# 不链接 brpc/protobuf/yaml-cpp/dcp_common/dcp::plugin_sdk。
# 由 dcp_model_manager 通过 dlopen + dlsym 加载调用，
# 保证算法 .so 的符号空间完全隔离于 manager 的框架符号。
#
# 暴露 C ABI：ModelLoaderInit / ModelLoaderExecute / ModelLoaderGetInfo / ModelLoaderDestroy

add_library(dcp_model_loader SHARED
    ModelLoader.cpp
    DylibLoader.cpp
)

target_include_directories(dcp_model_loader
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${PROJECT_SOURCE_DIR}/src/common   # for Log/Log.h
)

target_link_libraries(dcp_model_loader
    PRIVATE
        spdlog::spdlog
        nlohmann_json::nlohmann_json
        OpenSSL::Crypto
        pthread
        dl
)

set_target_properties(dcp_model_loader PROPERTIES
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
)
