/**
 * @file PluginUtils.h
 * @brief 插件运行时工具 — zip 解压、plugin.yaml 自动生成
 *
 * 供 MasterServiceImpl 在收到 LoadPlugin 请求时调用的辅助函数。
 */

#ifndef DCP_COMMON_PLUGIN_PLUGIN_UTILS_H
#define DCP_COMMON_PLUGIN_PLUGIN_UTILS_H

#include <algorithm>
#include <cctype>
#include <regex>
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
 * @brief 解压插件 zip 到 ./plugins，生成 plugin.yaml + plugin_info.txt
 *
 * 1. 从 zip 中读取 model_info.json，提取全部字段
 * 2. 解压到 ./plugins 下（自动检测 zip 顶层目录结构）
 * 3. 生成 plugin.yaml（library 指向 ./lib/libdcp_generic_plugin.so）
 * 4. 生成 plugin_info.txt（供 GenericDylibPlugin 初始化）
 *
 * 输出目录和 wrapper .so 路径由安装结构固定。
 */
PluginExtractResult ExtractAndPreparePlugin(const std::string& zipPath);

/**
 * @brief 从 model_info.json 的 name 字段推导 pluginId（CamelCase → snake_case）
 *
 * 仅在无 plugin_info.txt 时作为 fallback 使用（外部 ZIP 插件场景）。
 * CMake 构建的插件已在 plugin_info.txt 中写入 plugin_id，不会走此路径。
 *
 * @note inline 实现，避免 GenericDylibPlugin（共享库）产生对 dcp_common 静态库的符号依赖
 */
inline std::string DerivePluginId(const std::string& name)
{
    if (name.empty()) return name;

    std::string r = name;

    // CamelCase → snake_case（与 CMake 端 dcp_name_to_plugin_id 等价）
    r = std::regex_replace(r, std::regex("([a-z])([A-Z])"), "$1_$2");
    r = std::regex_replace(r, std::regex("([A-Z]+)([A-Z][a-z])"), "$1_$2");

    // 小写
    std::transform(r.begin(), r.end(), r.begin(), [](unsigned char c) { return std::tolower(c); });

    // 非字母数字 → _，合并连续 _，修剪首尾 _
    r = std::regex_replace(r, std::regex("[^a-z0-9]+"), "_");
    r = std::regex_replace(r, std::regex("^_|_$"), "");

    return r.empty() ? name : r;
}

/**
 * @brief 从 function 名推导算法名（pluginId + "-" + suffix）
 *
 * 取 function 最后一个 _ 后的后缀并转小写，与 pluginId 拼接。
 * 例：func="DemoModel_TL", pluginId="demo_model" → "demo_model-tl"
 *
 * @param func function 名（来自 model_info.json 的 function 数组）
 * @param pluginId 插件 ID
 * @return 算法名
 *
 * @note inline 实现，避免 GenericDylibPlugin（共享库）产生对 dcp_common 静态库的符号依赖
 */
inline std::string DeriveAlgorithmFromFunction(const std::string& func, const std::string& pluginId)
{
    auto pos = func.rfind('_');
    std::string suffix = (pos != std::string::npos) ? func.substr(pos + 1) : func;
    for (auto& c : suffix) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return pluginId + "-" + suffix;
}

/**
 * @brief 扫描 ./plugin_zips 下的 .zip 文件，解压到 ./plugins
 *
 * 对每个 .zip 文件：
 * 1. 读取 model_info.json 推导 pluginId、检测顶层目录结构
 * 2. 推断解压目标路径，若已有 plugin.yaml 则跳过（幂等）
 * 3. 调用 ExtractAndPreparePlugin 解压并生成 plugin.yaml
 *
 * 输入目录、输出目录、wrapper .so 路径均由安装结构固定。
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

#endif  // DCP_COMMON_PLUGIN_PLUGIN_UTILS_H
