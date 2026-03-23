/**
 * @file DcpPluginApi.h
 * @brief DCP 算法插件 C ABI 接口定义
 *
 * 第三方算法以动态库（.so）形式实现以下接口，由 PluginLoader 在进程启动时加载。
 * 使用纯 C ABI 避免 C++ ABI 兼容性问题。
 *
 * 必须实现：dcp_plugin_api_version, dcp_plugin_name, dcp_plugin_compute, dcp_plugin_free
 * 可选实现：dcp_plugin_description, dcp_plugin_result_extension
 */

#ifndef DCP_PLUGIN_API_H
#define DCP_PLUGIN_API_H

#ifdef __cplusplus
extern "C" {
#endif

#define DCP_PLUGIN_API_VERSION 1

#ifdef __cplusplus
#define DCP_PLUGIN_EXPORT extern "C" __attribute__((visibility("default")))
#else
#define DCP_PLUGIN_EXPORT __attribute__((visibility("default")))
#endif

/**
 * @brief 返回插件实现的 API 版本号
 * @return 必须返回 DCP_PLUGIN_API_VERSION，版本不匹配时框架拒绝加载
 */
DCP_PLUGIN_EXPORT int dcp_plugin_api_version();

/**
 * @brief 返回算法名称（如 "bellhop-tl"）
 * @return 静态字符串，生命周期覆盖整个进程，作为 PluginLoader 注册 key
 */
DCP_PLUGIN_EXPORT const char* dcp_plugin_name();

/**
 * @brief 执行计算
 * @param inputJson    输入 JSON 字符串
 * @param inputJsonLen 输入长度
 * @param outputJson   [out] 插件 malloc 的输出 JSON 字符串
 * @param outputJsonLen [out] 输出长度
 * @return 0 成功，非 0 失败
 */
DCP_PLUGIN_EXPORT int dcp_plugin_compute(
    const char* inputJson, int inputJsonLen,
    char** outputJson, int* outputJsonLen);

/**
 * @brief 释放插件内部 malloc 的内存
 * @param ptr 由 dcp_plugin_compute 分配的指针
 */
DCP_PLUGIN_EXPORT void dcp_plugin_free(char* ptr);

/**
 * @brief （可选）返回算法描述信息
 * @return 静态字符串，用于日志和管理界面展示
 */
DCP_PLUGIN_EXPORT const char* dcp_plugin_description();

/**
 * @brief （可选）返回算法结果文件扩展名
 *
 * Worker 在 ExecuteJob 时读取，通过 result_filename 字段返回给 Master。
 * - 返回非空字符串（如 "_tlt.txt"）：结果落盘，文件名为 result + 扩展名
 * - 返回 NULL 或空字符串：结果不落盘，直接返回原始数据
 *
 * @return 文件扩展名字符串，未实现时框架默认返回空（不落盘）
 */
DCP_PLUGIN_EXPORT const char* dcp_plugin_result_extension();

#ifdef __cplusplus
}
#endif

#endif  // DCP_PLUGIN_API_H
