/**
 * @file ModelExecutionRuntime.h
 * @brief 模型 ABI 调用、结果边界与并发容量控制接口
 */

#ifndef DCP_PLUGINS_MODEL_HOST_LOADER_MODEL_EXECUTION_RUNTIME_H
#define DCP_PLUGINS_MODEL_HOST_LOADER_MODEL_EXECUTION_RUNTIME_H

#include <condition_variable>
#include <cstddef>
#include <memory>
#include <mutex>
#include <string>

#include "plugins/Model/Package/SharedLibraryHandle.h"

struct DcpModelApiV1;

namespace dcp {

struct ModelExecutionCreateResult;

/**
 * @struct ModelExecutionCreateRequest
 * @brief 创建模型执行运行时所需的聚合参数
 */
struct ModelExecutionCreateRequest
{
    std::unique_ptr<SharedLibraryHandle> sharedLibrary;
    std::string functionSignature;
    size_t maxPayloadBytes = 16 * 1024 * 1024;
    size_t maxResultBytes = 32 * 1024 * 1024;
    size_t maxConcurrency = 1;
    size_t maxQueueDepth = 64;
};

/**
 * @class ModelExecutionRuntime
 * @brief 封装模型入口调用及其并发和大小限制
 */
class ModelExecutionRuntime
{
public:
    ~ModelExecutionRuntime();

    ModelExecutionRuntime(const ModelExecutionRuntime&) = delete;
    ModelExecutionRuntime& operator=(const ModelExecutionRuntime&) = delete;
    ModelExecutionRuntime(ModelExecutionRuntime&&) = delete;
    ModelExecutionRuntime& operator=(ModelExecutionRuntime&&) = delete;

    /**
     * @brief 创建并校验模型执行运行时
     * @param request 聚合后的创建参数，调用后转移动态库所有权
     * @return 包含运行时或中文错误的创建结果
     */
    static ModelExecutionCreateResult Create(ModelExecutionCreateRequest request);

    /**
     * @brief 执行一次模型计算
     * @param inputJson 输入 JSON
     * @param outputJson 输出 JSON
     * @return 模型返回码或宿主边界错误码
     */
    int Execute(const std::string& inputJson, std::string& outputJson);

    /** @brief 检查模型运行时健康状态。 */
    bool IsHealthy() const;
    /** @brief 获取单次请求载荷上限。 */
    size_t GetMaxPayloadBytes() const { return m_maxPayloadBytes; }
    /** @brief 获取单次执行结果上限。 */
    size_t GetMaxResultBytes() const { return m_maxResultBytes; }
    /** @brief 获取最大并发执行数。 */
    size_t GetMaxConcurrency() const { return m_maxConcurrency; }
    /** @brief 获取最大等待队列深度。 */
    size_t GetMaxQueueDepth() const { return m_maxQueueDepth; }

private:
    enum class AbiKind
    {
        kStringRef,
        kCstr,
        kModelApiV1
    };

    /**
     * @brief 接管已加载动态库并初始化执行容量
     * @param request 已通过公共创建入口校验的参数
     */
    explicit ModelExecutionRuntime(ModelExecutionCreateRequest request);

    std::unique_ptr<SharedLibraryHandle> m_sharedLibrary;
    void* m_function = nullptr;
    AbiKind m_abiKind = AbiKind::kStringRef;
    const ::DcpModelApiV1* m_modelApi = nullptr;
    size_t m_maxPayloadBytes = 16 * 1024 * 1024;
    size_t m_maxResultBytes = 32 * 1024 * 1024;
    size_t m_maxConcurrency = 1;
    size_t m_maxQueueDepth = 64;
    std::mutex m_executionMutex;
    std::condition_variable m_executionCondition;
    size_t m_activeExecutions = 0;
    size_t m_waitingExecutions = 0;
};

/**
 * @struct ModelExecutionCreateResult
 * @brief 执行运行时创建结果，统一承载所有权或中文错误信息
 */
struct ModelExecutionCreateResult
{
    std::unique_ptr<ModelExecutionRuntime> runtime;
    std::string error;

    /** @brief 判断创建是否成功。 */
    bool IsSuccess() const { return runtime != nullptr; }
};

}  // namespace dcp

#endif  // DCP_PLUGINS_MODEL_HOST_LOADER_MODEL_EXECUTION_RUNTIME_H
