/**
 * @file ModelLoader.h
 * @brief 零框架依赖的模型加载器 — C ABI
 *
 * libdcp_model_loader.so 仅依赖 spdlog + nlohmann_json + OpenSSL::Crypto + dl + pthread，
 * 不链接 brpc/protobuf/yaml-cpp/dcp_common。由 dcp_model_manager 通过 dlopen + dlsym
 * 加载调用，保证算法 .so 的符号空间完全隔离于 manager 的框架符号。
 */

#ifndef DCP_PLUGINS_MODEL_MANAGER_LOADER_MODEL_LOADER_H
#define DCP_PLUGINS_MODEL_MANAGER_LOADER_MODEL_LOADER_H

#include <cstddef>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 模型元信息（由 ModelLoaderGetInfo 填充）
 *
 * 字符串指针指向 loader 内部分配的内存，调用方仅可读取，
 * 在 ModelLoaderDestroy 后失效。
 */
typedef struct {
    char* pluginId;        ///< SHA256(model_info.json)[:12]
    char* pluginVersion;   ///< 版本号
    char* modelInfoJson;   ///< model_info.json 归一化 JSON 原文
    int   catalogId;       ///< 匹配到的 catalog id，-1 表示无匹配
    char** algorithms;     ///< 算法名列表，algorithmCount 个元素
    int   algorithmCount;
} ModelInfo;

/**
 * @brief 全自动初始化
 *
 * 扫描 modelDir 目录，完成以下步骤：
 *   1. 解析 model_info.json
 *   2. SHA256 → pluginId（前 12 hex 位）
 *   3. 解析 catalogPath JSON（非 NULL 时），动态字段匹配 → catalogId
 *   4. 构建 .so 绝对路径、source env_script 注入环境变量
 *   5. dlopen 算法 .so（SafeDlopen + 前置诊断 + 崩溃捕获）
 *   6. dlsym calc_function_name → 函数指针
 *
 * @param modelDir    算法包目录（包含 model_info.json）
 * @param catalogPath catalog JSON 文件路径，NULL 则跳过匹配（catalogId=-1）
 * @return 不透明句柄，失败返回 NULL
 */
void* ModelLoaderInit(const char* modelDir, const char* catalogPath);

/**
 * @brief 执行算法计算
 *
 * @param handle    ModelLoaderInit 返回的句柄
 * @param inputJson 输入 JSON 字符串
 * @param[out] outputJson 算法输出，由 loader 内部分配（malloc），调用方负责 free
 * @return 0 成功，非零失败
 */
int ModelLoaderExecute(void* handle, const char* inputJson, char** outputJson);

/**
 * @brief 获取模型元信息
 *
 * @param handle ModelLoaderInit 返回的句柄
 * @param[out] info 元信息，指针指向 loader 内部内存，destroy 后失效
 * @return 0 成功，非零失败
 */
int ModelLoaderGetInfo(void* handle, ModelInfo* info);

/**
 * @brief 销毁句柄，释放所有资源（dlclose 算法 .so + 释放内部内存）
 */
void ModelLoaderDestroy(void* handle);

#ifdef __cplusplus
}
#endif

#endif  // DCP_PLUGINS_MODEL_MANAGER_LOADER_MODEL_LOADER_H
