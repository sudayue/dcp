/**
 * @file PluginUtils.h
 * @brief 插件运行时工具 — ZIP 解压
 *
 * 框架侧仅负责解压 ZIP 插件包到 ./plugins（幂等），不解析 model_info.json、
 * 不生成 plugin.yaml、不计算 plugin_id/catalog（这些 ZIP 机制归 model_manager）。
 */

#ifndef DCP_PLUGIN_COMMON_PLUGIN_UTILS_H
#define DCP_PLUGIN_COMMON_PLUGIN_UTILS_H

#include <string>
#include <vector>

namespace dcp {

/// 插件提取结果
struct PluginExtractResult
{
    bool ok = false;
    std::string extractedDir;  ///< 成功时：解压后的插件目录绝对路径
    std::string error;         ///< 失败时：错误描述
};

/**
 * @brief 解压插件 zip 到 ./plugins
 *
 * 仅解压：自动检测 zip 顶层目录结构，解压到对应目录，定位 model_info.json。
 * 不解析 model_info.json、不生成 plugin.yaml（ZIP 插件由 model_manager 在运行时
 * 读取 model_info.json 完成自注册）。
 */
PluginExtractResult ExtractAndPreparePlugin(const std::string& zipPath);

/**
 * @brief 扫描 ./plugin_zips 下的 .zip 文件，解压到 ./plugins
 *
 * 对每个 .zip 文件：检测顶层目录结构，推断解压目标路径，若目标已存在则跳过（幂等），
 * 调用 ExtractAndPreparePlugin 解压。
 *
 * @param errors 失败时写入错误描述（可空）
 * @return 成功解压的插件目录绝对路径列表
 */
std::vector<std::string> ExtractPluginZipsFromDirectory(std::vector<std::string>* errors);

/**
 * @brief 启动阶段扫描并解压插件 ZIP，同时统一输出错误和成功日志
 *
 * @param logPrefix 日志前缀，如 "Worker" 或 "Standalone"
 * @return 已就绪的插件目录绝对路径列表
 */
std::vector<std::string> ExtractPluginZipsForStartup(const std::string& logPrefix);

}  // namespace dcp

#endif  // DCP_PLUGIN_COMMON_PLUGIN_UTILS_H
