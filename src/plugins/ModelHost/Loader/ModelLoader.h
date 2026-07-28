/**
 * @file ModelLoader.h
 * @brief 零框架依赖的模型加载器（C++ 类，直接编入宿主二进制）
 *
 * 直接编译进 dcp_model_host（与单元测试），不再单独成 .so、不经 dlopen 加载。
 * 唯一保留的 dlopen 是 Load() 内部加载第三方预编译算法 .so（RTLD_NOW | RTLD_LOCAL），
 * 用于隔离算法 .so 与宿主框架符号。
 *
 * 身份与算法名契约：
 *   - plugin_id 由 ModelRegistry 查询插件权威数据库（data/plugin.db）得到，ModelLoader
 *     本身不承担任何身份匹配职责，也不暴露插件 ID 接口。
 *   - route_key = "model/" + pluginId（plugin.db 主键），系统生成的路由身份，全局唯一，
 *     由 ModelHost 在注册时写入 RegisterPluginRequest.route_key；Master/Worker 路由均按 route_key。
 *   - modelName = model_info.json 的 name 字段规范化（小写、非字母数字转 _、折叠并裁剪
 *     首尾下划线），稳定可读的展示名，不参与路由与身份匹配，版本/描述等字段变化不影响。
 *   - metadataDigest = SHA256(规范化 model_info.json) 前 16 字节（32 hex）。规范化即
 *     nlohmann::json::dump()，对原始文件空白/排版不敏感；用于区分同一 route_key 的不同元数据
 *     版本，与 modelName 是两个独立概念，不得互相赋值。
 *   - algorithms = model_info.json 的 function[] 原样条目；function[] 缺失/空时
 *     回退为 [name]。算法名仅作插件侧"是否在册"校验，不参与 Master/Worker 路由
 *     （路由按 route_key），故无需构造可读/带命名空间的名称。
 *
 * 身份字段：Load() 解析 model_info.json 时同步暴露未规范化的原始 6 字段
 * （ModelPackageInfo：name/identityVersion/function_type/theory/institution/operating_system），
 * 供 ModelRegistry 统一规范化后查询 plugin.db；GetModelName() 返回的展示名不得用于匹配。
 *
 * 生命周期：
 *   Load() 返回 std::unique_ptr<ModelLoader>，作用域结束自动析构，析构时 dlclose
 *   已 dlopen 的算法 .so。
 */

#ifndef DCP_PLUGINS_MODEL_HOST_LOADER_MODEL_LOADER_H
#define DCP_PLUGINS_MODEL_HOST_LOADER_MODEL_LOADER_H

#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "plugins/ModelHost/ModelPackageInfo.h"
#include "plugins/sdk/DcpModelApi.h"

namespace dcp {

class ModelLoader
{
public:
    /**
     * @brief 加载并校验模型包
     * @param modelDir 模型包根目录
     * @return 成功时返回加载器，失败时返回空指针
     */
    static std::unique_ptr<ModelLoader> Load(const std::string& modelDir);
    ~ModelLoader();

    ModelLoader(const ModelLoader&) = delete;
    ModelLoader& operator=(const ModelLoader&) = delete;

    /** @brief 获取规范化展示名。 */
    const std::string& GetModelName() const { return m_modelName; }
    /** @brief 获取模型元数据摘要。 */
    const std::string& GetMetadataDigest() const { return m_metadataDigest; }
    /** @brief 获取模型运行时版本。 */
    const std::string& GetRuntimeVersion() const { return m_runtimeVersion; }
    /** @brief 获取规范化后的模型元数据 JSON。 */
    const std::string& GetModelInfoJson() const { return m_modelInfoJson; }
    /** @brief 获取用于权威数据库匹配的模型包身份。 */
    const ModelPackageInfo& GetPackageInfo() const { return m_packageInfo; }
    /** @brief 获取模型声明的算法集合。 */
    const std::vector<std::string>& GetAlgorithms() const { return m_algorithms; }
    /** @brief 获取单次请求载荷上限。 */
    size_t GetMaxPayloadBytes() const { return m_maxPayloadBytes; }
    /** @brief 获取单次执行结果上限。 */
    size_t GetMaxResultBytes() const { return m_maxResultBytes; }
    /** @brief 获取最大并发执行数。 */
    size_t GetMaxConcurrency() const { return m_maxConcurrency; }
    /** @brief 获取最大等待队列深度。 */
    size_t GetMaxQueueDepth() const { return m_maxQueueDepth; }

    /**
     * @brief 执行一次模型计算
     * @param inputJson 输入 JSON
     * @param outputJson 输出 JSON
     * @return 模型返回码，0 表示成功
     */
    int Execute(const std::string& inputJson, std::string& outputJson);
    /** @brief 检查模型运行时健康状态。 */
    bool IsHealthy() const;

private:
    ModelLoader();

    std::string m_modelName;
    std::string m_metadataDigest;
    std::string m_runtimeVersion;
    std::string m_modelInfoJson;
    ModelPackageInfo m_packageInfo;
    std::vector<std::string> m_algorithms;

    void* m_dlHandle = nullptr;
    void* m_funcPtr = nullptr;
    enum class AbiKind
    {
        kStringRef,
        kCstr,
        kModelApiV1
    };
    AbiKind m_abiKind = AbiKind::kStringRef;
    const DcpModelApiV1* m_modelApi = nullptr;
    size_t m_maxPayloadBytes = 16 * 1024 * 1024;
    size_t m_maxResultBytes = 32 * 1024 * 1024;
    size_t m_maxConcurrency = 1;
    size_t m_maxQueueDepth = 64;
    std::mutex m_executionMutex;
    std::condition_variable m_executionCondition;
    size_t m_activeExecutions = 0;
    size_t m_waitingExecutions = 0;
};

}  // namespace dcp

#endif  // DCP_PLUGINS_MODEL_HOST_LOADER_MODEL_LOADER_H
