/**
 * @file PluginManifest.h
 * @brief 插件包 manifest（plugin.yaml）解析与发现
 *
 * @section plugin_manifest_discovery 发现与校验
 *
 * DiscoverPluginManifests 扫描插件根目录下子目录，对每个含 plugin.yaml 的包调用
 * LoadPluginManifest；同一 algorithm 不得在多个插件中重复声明（由调用方
 * PluginRuntimeManager::LoadFromDirectory 在去重失败时拒绝加载）。
 * entry / library 解析为绝对路径后供 PluginProcessLauncher / PluginRuntimeDylib 使用。
 */

#ifndef DCP_COMMON_PLUGIN_PLUGIN_MANIFEST_H
#define DCP_COMMON_PLUGIN_PLUGIN_MANIFEST_H

#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace dcp {

/**
 * @brief 算法入口函数调用约定
 *
 * 声明算法 .so 导出的入口函数签名类型。由 model_info.json 或 plugin.yaml 中的
 * calc_func_signature 字段指定，默认 kStringRef（向后兼容）。
 */
enum class CalcFuncSignature {
    kStringRef = 0,  ///< int (*)(const std::string& input, std::string& output)
    kCstr,           ///< int (*)(const char* input, char** output) — 算法 malloc 输出，调用方 free
};

/**
 * 内存中的插件清单，字段与 plugin.yaml 对应。
 * pluginBaseDir / entryPath 不由 YAML 填写，仅由 LoadPluginManifest 在成功解析后填充。
 */
struct PluginManifest {
    /** 与 Handshake 返回的 plugin_id 一致，用于运行时校验 */
    std::string pluginId;
    /** 与 Handshake 返回的 plugin_version 一致 */
    std::string pluginVersion;
    /** 与 Worker、插件双方约定的协议版本号 */
    int protocolVersion = 0;
    /** 展示用名称 */
    std::string displayName;
    /** 可执行文件相对插件包根的路径（YAML 中 entry） */
    std::string entry;
    /** 动态库文件相对插件包根的路径（YAML 中 library），新插件推荐使用 */
    std::string library;
    /** 该插件提供的算法名，用于调度与 Execute 路由；全局不可重复 */
    std::vector<std::string> algorithms;
    /** Execute 等 RPC 的默认超时（毫秒） */
    int defaultTimeoutMs = 30000;
    /** false 时 DiscoverPluginManifests 不加载该包 */
    bool enabled = true;
    /** 规范化后的插件包根目录绝对路径（plugin.yaml 所在目录） */
    std::string pluginBaseDir;
    /** entry 解析后的绝对路径，用于 posix_spawn */
    std::string entryPath;
    /** library 解析后的绝对路径，用于 dlopen */
    std::string libraryPath;
    /** library 字段是否有效（YAML 中存在且文件可访问） */
    bool hasLibrary = false;
    /** 环境导出脚本相对插件包根的路径（YAML 中 env_script，可选） */
    std::string envScript;
    /** env_script 解析后的绝对路径，用于 GenericDylibPlugin 在 dlopen 前 source 注入环境 */
    std::string envScriptPath;

    // 资源限制（可选）
    int maxMemoryMb = 0;   ///< 最大内存限制（MB），0 表示不限制
    int cpuShares = 0;     ///< CPU 份额（cgroup cpu.shares），0 表示默认
    int numThreads = 1;    ///< 默认计算线程数，入参未指定时使用
    int maxResultSizeMb = 32;  ///< 结果大小上限（MB），超过则拒绝返回
    /** 算法入口函数名（extern "C" 导出），GenericDylibPlugin 通过 dlsym 获取函数指针 */
    std::string calcFunctionName;
    /** 算法入口函数调用约定，默认 string_ref（const std::string& 签名） */
    CalcFuncSignature calcFuncSignature = CalcFuncSignature::kStringRef;
};

/**
 * 从 pluginBaseDir/plugin.yaml 加载清单并校验 entry 文件存在。
 * @param pluginBaseDir 插件包根目录（plugin.yaml 所在目录）
 * @param manifest 成功时写入解析结果（含 pluginBaseDir、entryPath）
 * @param error 失败时人类可读原因
 * @return manifest/error 非空指针且文件合法时返回 true
 */
bool LoadPluginManifest(const std::string& pluginBaseDir, PluginManifest* manifest, std::string* error);

/**
 * 从 model_info.json 构建 PluginManifest（无需 plugin.yaml）
 *
 * 读取 modelInfoDir/model_info.json，使用 DerivePluginId 和
 * DeriveAlgorithmFromFunction 派生所有字段。适用于外部 ZIP 插件
 * （仅有 model_info.json + .so，无 plugin.yaml）。
 *
 * @param modelInfoDir 包含 model_info.json 的目录
 * @param manifest 成功时写入构建的清单
 * @param error 失败时的人类可读原因
 * @return 成功时返回 true
 */
bool BuildManifestFromModelJson(const std::string& modelInfoDir,
                                PluginManifest* manifest,
                                std::string* error);

/**
 * 从已解析的 model_info.json JSON 对象填充 PluginManifest 字段
 *
 * 与文件路径版本功能等价，但接受已解析的 nlohmann::json 对象，
 * 避免调用方重复执行 JSON 解析和字段提取逻辑。
 *
 * 填充的字段：pluginId (via DerivePluginId), pluginVersion (去 V/v 前缀),
 * displayName, algorithms, protocolVersion, defaultTimeoutMs, enabled,
 * numThreads, maxResultSizeMb.
 *
 * @param j model_info.json 的 nlohmann::json 对象
 * @param[out] manifest 被填充的 manifest（调用前先清空 algorithms）
 * @param[out] error 失败时的错误信息
 * @return true 成功
 */
bool BuildManifestFromModelJson(const nlohmann::json& j,
                                PluginManifest* manifest,
                                std::string* error);

/**
 * 对算法名列表做规范化：去空、排序、去重。
 * LoadPluginManifest 在解析成功后自动调用此函数对 algorithms 做规范化，
 * 因此 manifest.algorithms 在加载后即为规范化状态，Handshake 对比时无需重复排序。
 */
std::vector<std::string> NormalizeAlgorithms(const std::vector<std::string>& algorithms);

/**
 * 在 pluginRootDir 下发现所有插件包并加载其 plugin.yaml。
 * 布局两种：根目录直接放 plugin.yaml；或根下每个子目录一个包且含 plugin.yaml。
 * enabled==false 的包不加入结果；解析失败的包可将错误追加到 errors（若非空）。
 */
std::vector<PluginManifest> DiscoverPluginManifests(const std::string& pluginRootDir,
                                                    std::vector<std::string>* errors);

}  // namespace dcp

#endif  // DCP_COMMON_PLUGIN_PLUGIN_MANIFEST_H
