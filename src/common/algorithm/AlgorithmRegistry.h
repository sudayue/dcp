/**
 * @file AlgorithmRegistry.h
 * @brief 算法注册表，用于单机模式下静态注册算法
 *
 * 提供编译时算法注册机制，避免 dlopen 的复杂性。
 * 算法实现通过静态初始化自动注册到全局注册表。
 */

#ifndef DCP_COMMON_ALGORITHM_ALGORITHM_REGISTRY_H
#define DCP_COMMON_ALGORITHM_ALGORITHM_REGISTRY_H

#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include <google/protobuf/message.h>

#include "plugin_runtime.pb.h"

namespace dcp {

/**
 * @brief 算法执行函数签名
 *
 * 统一使用 protobuf Message 指针作为入参和出参。所有上下文参数（如 outputDir、
 * jobId）内化到 PluginExecuteRequest，所有结果（如 result_path、result_filename）
 * 内化到 PluginExecuteResponse。实现内通过 downcast 读写具体字段。
 * 若算法注册了自定义 CreateRequest/CreateResponse 工厂，可使用算法特定的 Message 子类。
 *
 * @param request 算法执行请求（实际类型由 CreateRequest 工厂决定，默认 PluginExecuteRequest）
 * @param response 算法执行响应（实际类型由 CreateResponse 工厂决定，默认 PluginExecuteResponse）
 * @return 0 成功，非零失败
 */
using AlgorithmExecuteFunc = std::function<int(
    const google::protobuf::Message* request,
    google::protobuf::Message* response
)>;

/**
 * @brief 算法元信息
 */
struct AlgorithmInfo {
    std::string name;           ///< 算法名称，如 "bellhop-tl"
    std::string version;        ///< 算法版本
    AlgorithmExecuteFunc execute; ///< 执行函数

    /**
     * @brief 请求 Message 工厂，默认创建 PluginExecuteRequest
     *
     * 算法可注册自定义工厂以使用特定的 Message 子类，
     * 如携带额外字段的自定义请求类型。
     */
    std::function<std::unique_ptr<google::protobuf::Message>()> CreateRequest;

    /**
     * @brief 响应 Message 工厂，默认创建 PluginExecuteResponse
     *
     * 算法可注册自定义工厂以使用特定的 Message 子类，
     * 如携带额外字段的自定义响应类型。
     */
    std::function<std::unique_ptr<google::protobuf::Message>()> CreateResponse;

    /**
     * @brief JSON → Any 转换（供 Standalone 模式使用）
     *
     * 将 HTTP 传入的 JSON 字符串解析为算法特定 Request（如 BellhopRequest），
     * 打包到 Any 中。Standalone 模式下 LocalJobExecutor 在检测到 JsonPayload 时调用此函数；
     * 分布式模式下 Master 不拥有算法 proto，JsonPayload 直接透传到 Plugin Process 解析。
     *
     * @param json 原始 JSON 字符串
     * @param any 输出 Any 对象，内含算法特定 Request
     * @return true 转换成功，false JSON 格式错误或解析失败
     */
    std::function<bool(const std::string& json, google::protobuf::Any* any)> ParsePayload;
};

/**
 * @brief 算法注册表（单例）
 *
 * 管理所有已注册算法的元信息和执行函数。
 * 单机模式下，PluginRuntimeInProcess 通过此注册表查找算法。
 *
 * @section usage 使用方式
 *
 * @code
 * // 方式1：通过 AlgorithmRegistrar 静态注册（名称含特殊字符时使用）
 * static AlgorithmRegistrar g_myRegistrar("my-algo", info);
 *
 * // 方式2：通过宏静态注册（名称不含特殊字符时更简洁）
 * DCP_REGISTER_ALGORITHM(my_algo, info);  // 展开为 AlgorithmRegistrar("my_algo", info)
 *
 * // 方式3：手动注册（仅用于测试）
 * AlgorithmRegistry::Instance().Register("my-algo", info);
 *
 * // 查询算法
 * auto* info = AlgorithmRegistry::Instance().GetAlgorithm("my-algo");
 * @endcode
 */
class AlgorithmRegistry {
public:
    /**
     * @brief 获取单例实例
     */
    static AlgorithmRegistry& Instance();

    /**
     * @brief 注册算法
     *
     * @param name 算法名称
     * @param info 算法信息
     */
    void Register(const std::string& name, const AlgorithmInfo& info);

    /**
     * @brief 检查算法是否存在
     */
    bool HasAlgorithm(const std::string& name) const;

    /**
     * @brief 获取算法信息
     *
     * @return 算法信息指针，不存在返回 nullptr
     */
    const AlgorithmInfo* GetAlgorithm(const std::string& name) const;

    /**
     * @brief 列出所有已注册算法
     */
    std::vector<std::string> ListAlgorithms() const;

    /**
     * @brief 清空所有注册（仅用于测试）
     */
    void Clear();

private:
    AlgorithmRegistry() = default;
    ~AlgorithmRegistry() = default;
    AlgorithmRegistry(const AlgorithmRegistry&) = delete;
    AlgorithmRegistry& operator=(const AlgorithmRegistry&) = delete;

    std::unordered_map<std::string, AlgorithmInfo> m_algorithms;
    mutable std::mutex m_mutex;
};

/**
 * @brief 算法注册辅助类
 *
 * 在静态初始化阶段自动注册算法。
 * 通常不直接使用，而是通过 DCP_REGISTER_ALGORITHM 宏。
 */
class AlgorithmRegistrar {
public:
    explicit AlgorithmRegistrar(const std::string& name, const AlgorithmInfo& info) {
        AlgorithmRegistry::Instance().Register(name, info);
    }
};

/**
 * @brief 算法注册宏
 *
 * @param name 算法名称（必须为合法标识符）
 * @param info AlgorithmInfo 对象
 *
 * @code
 * static const dcp::AlgorithmInfo kBellhopInfo = {...};
 * DCP_REGISTER_ALGORITHM(bellhop_tl, kBellhopInfo);
 * @endcode
 */
#define DCP_REGISTER_ALGORITHM(name, info) \
    static ::dcp::AlgorithmRegistrar _dcp_algorithm_registrar_##name(#name, info)

}  // namespace dcp

#endif  // DCP_COMMON_ALGORITHM_ALGORITHM_REGISTRY_H
