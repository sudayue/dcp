/**
 * @file PluginUtils.h
 * @brief 插件运行时工具 — zip 解压、plugin.yaml 自动生成
 *
 * 供 MasterServiceImpl 在收到 LoadPlugin 请求时调用的辅助函数。
 */

#ifndef DCP_PLUGIN_RUNTIME_PLUGIN_UTILS_H
#define DCP_PLUGIN_RUNTIME_PLUGIN_UTILS_H

#include <algorithm>
#include <cctype>
#include <regex>
#include <string>
#include <vector>

namespace dcp {

/// 插件 ZIP 元数据（从 plugin_zips 扫描获取）
struct PluginZipMeta
{
    std::string zipFile;       ///< ZIP 文件名
    std::string pluginId;      ///< SHA256(model_info.json)[:12]
    std::string modelInfoJson; ///< model_info.json 原文
    std::string pluginIdName;  ///< 推导的 snake_case 插件名称（DerivePluginId(name)）
    int id = -1;               ///< catalog JSON 匹配出的 id（无匹配或未提供 catalog 时 -1）
};

/// 插件提取结果
struct PluginExtractResult
{
    bool ok = false;
    std::string extractedDir;  ///< 成功时：解压后的插件目录绝对路径
    std::string error;         ///< 失败时：错误描述
};

/**
 * @brief 解压插件 zip 到 ./plugins，生成 plugin.yaml
 *
 * 1. 从 zip 中读取 model_info.json，提取全部字段
 * 2. 解压到 ./plugins 下（自动检测 zip 顶层目录结构）
 * 3. 生成 plugin.yaml（library 指向算法 .so，即 model_info.json 的 dynamic_link_lib_name；
 *    该 .so 不导出 DCPCreatePlugin，由 dcp_plugin_host 以 libdcp_generic_plugin.so 作为
 *    IPlugin 工厂加载，GenericDylibPlugin 内部再 dlopen 此算法 .so）
 *
 * 输出目录由安装结构固定；wrapper .so 路径由调用方（dcp_plugin_host）传入或固定使用。
 */
PluginExtractResult ExtractAndPreparePlugin(const std::string& zipPath);

/**
 * @brief 从 model_info.json 的 name 字段推导 pluginId（CamelCase → snake_case）
 *
 * 仅在无 plugin.yaml 时作为 fallback 使用（外部 ZIP 插件场景）。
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

/**
 * @brief 计算 model_info.json 的 model_id（SHA256[:12]）
 *
 * model_id 用于区分算法，由 model_info.json 的完整内容计算 SHA256，
 * 取前 12 个 hex 字符（即前 6 字节）。
 *
 * @param jsonStr model_info.json 的原始 JSON 字符串
 * @return 12 字符 hex 字符串
 *
 * @note 需要链接 OpenSSL（项目已有依赖）
 */
std::string ComputeModelId(const std::string& jsonStr);

/**
 * @brief 扫描 ./plugin_zips 目录下的 .zip 文件，提取 model_info.json 元数据
 *
 * 对每个 .zip 文件，通过 unzip -p 读取 model_info.json，
 * 计算 model_id = SHA256(json)[:12]，推导 pluginId。
 * 不解压文件，仅读取元数据。
 *
 * 若提供 catalogPath，则启动时一次性解析 catalog JSON 并对每个 ZIP 的 model_info.json
 * 做 MatchSingleModel 匹配，写入 PluginZipMeta.id；这样预注册即可携带真实 catalog id，
 * 避免 -1 中间态（PluginHost 运行时上报的 id 与之一致，PluginMetaStore 无需覆盖）。
 *
 * @param results 成功时写入 PluginZipMeta 列表（不清空，追加）
 * @param catalogPath catalog JSON 绝对路径，空表示不匹配 catalog（id 留 -1）
 * @return true 扫描完成（即使部分 zip 失败也返回 true，失败的跳过）
 */
bool ScanPluginZipsMetadata(std::vector<PluginZipMeta>* results,
                            const std::string& catalogPath = "");

}  // namespace dcp

#endif  // DCP_PLUGIN_RUNTIME_PLUGIN_UTILS_H
