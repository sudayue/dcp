/**
 * @file DcpPluginApi.h
 * @brief DCP 算法插件 C ABI 接口定义
 *
 * 第三方算法以动态库（.so）形式实现以下接口，由 PluginLoader 在进程启动时加载。
 * 使用纯 C ABI 避免 C++ ABI 兼容性问题。
 *
 * 必须实现：dcp_plugin_api_version, dcp_plugin_name, dcp_plugin_compute, dcp_plugin_free
 * 可选实现：dcp_plugin_merge, dcp_plugin_description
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
 * @param ptr 由 dcp_plugin_compute 或 dcp_plugin_merge 分配的指针
 */
DCP_PLUGIN_EXPORT void dcp_plugin_free(char* ptr);

/**
 * @brief （可选）合并多个分片结果
 * @param shardResults 各分片结果 JSON 字符串数组
 * @param shardCount   分片数量
 * @param mergedJson   [out] 合并后的 JSON 字符串
 * @param mergedJsonLen [out] 合并后长度
 * @return 0 成功，非 0 失败
 */
DCP_PLUGIN_EXPORT int dcp_plugin_merge(
    const char** shardResults, int shardCount,
    char** mergedJson, int* mergedJsonLen);

/**
 * @brief （可选）返回算法描述信息
 * @return 静态字符串，用于日志和管理界面展示
 */
DCP_PLUGIN_EXPORT const char* dcp_plugin_description();

/**
 * @brief （可选）返回算法的分片聚合策略
 *
 * Worker 启动时读取，随 RegisterWorkerRequest 上报给 Master。
 * Master 据此在 AggregateResults 时选择正确的聚合策略，无需加载插件。
 *
 * @return "CONCAT" / "JSON_ARRAY" / "JSON_MERGE" / "NONE"，未实现时框架默认 "JSON_ARRAY"
 */
DCP_PLUGIN_EXPORT const char* dcp_plugin_merge_policy();

/**
 * @brief （可选）返回算法结果文件扩展名
 *
 * Worker 启动时读取，随 RegisterWorkerRequest 上报给 Master。
 * Master 据此为聚合结果文件命名，无需硬编码算法名称判断。
 *
 * @return 文件扩展名字符串，如 "_tlt.txt" 或 ".json"，未实现时框架默认 ".json"
 */
DCP_PLUGIN_EXPORT const char* dcp_plugin_result_extension();

#ifdef __cplusplus
}
#endif

#endif  // DCP_PLUGIN_API_H
