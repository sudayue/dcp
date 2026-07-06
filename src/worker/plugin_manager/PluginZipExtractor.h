/**
 * @file PluginZipExtractor.h
 * @brief 启动期 ZIP 插件包解压（幂等）
 *
 * 将 ./plugin_zips/ 下的 zip 包解压到 ./plugins/，定位 model_info.json 确认合法插件包。
 * 仅物理解压：不解析 model_info.json、不生成 plugin.yaml、不算 plugin_id/catalog
 * （ZIP 解析/注册机制归 plugins/model_loader/，本模块只负责把 zip 落盘成目录）。
 */

#ifndef DCP_WORKER_PLUGIN_MANAGER_PLUGIN_ZIP_EXTRACTOR_H
#define DCP_WORKER_PLUGIN_MANAGER_PLUGIN_ZIP_EXTRACTOR_H

#include <string>
#include <vector>

namespace dcp {

/// 插件 ZIP 解压结果
struct PluginZipExtractResult
{
    bool ok = false;
    std::string extractedDir;  ///< 成功时：解压后的插件目录绝对路径
    std::string error;         ///< 失败时：错误描述
};

/**
 * @brief 解压单个 zip 到 ./plugins
 *
 * 自动检测 zip 顶层目录结构，解压到对应目录，定位 model_info.json。
 * 不解析 model_info.json、不生成 plugin.yaml（ZIP 插件由 model_loader 在运行时
 * 读取 model_info.json 完成自注册）。
 */
PluginZipExtractResult ExtractOne(const std::string& zipPath);

/**
 * @brief 扫描 ./plugin_zips 下的 .zip 文件，解压到 ./plugins
 *
 * 对每个 .zip 文件：检测顶层目录结构，推断解压目标路径，若目标已存在则跳过（幂等），
 * 调用 ExtractOne 解压。
 *
 * @param errors 失败时写入错误描述（可空）
 * @return 成功解压的插件目录绝对路径列表
 */
std::vector<std::string> ExtractFromDirectory(std::vector<std::string>* errors);

/**
 * @brief 启动阶段扫描并解压插件 ZIP，同时统一输出错误和成功日志
 *
 * @param logPrefix 日志前缀，如 "Worker" 或 "Standalone"
 * @return 已就绪的插件目录绝对路径列表
 */
std::vector<std::string> ExtractForStartup(const std::string& logPrefix);

}  // namespace dcp

#endif  // DCP_WORKER_PLUGIN_MANAGER_PLUGIN_ZIP_EXTRACTOR_H
