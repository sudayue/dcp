/**
 * @file AlgorithmAdapter.h
 * @brief 算法适配器抽象接口头文件
 *
 * 定义框架级的通用类型 TaskContext、AlgorithmRunResult 和抽象基类 AlgorithmAdapter。
 * 算法适配层与框架解耦，Worker 通过 AlgorithmRegistry 动态选择适配器执行任务。
 *
 * @see dcp::AlgorithmRegistry
 * @see dcp::BellhopAdapter
 */

#ifndef DCP_WORKER_ADAPTER_ALGORITHM_ADAPTER_H
#define DCP_WORKER_ADAPTER_ALGORITHM_ADAPTER_H

#include <string>

namespace dcp {

/**
 * @struct TaskContext
 * @brief 任务执行上下文
 *
 * 封装框架级字段（taskId/jobId/outputDir）和算法级字段（payloadJson），
 * 由框架统一构建并传递给算法适配器。
 */
struct TaskContext {
    std::string taskId;       ///< 任务唯一标识
    std::string jobId;       ///< 所属作业 ID
    std::string algorithm;   ///< 算法名称
    std::string payloadJson; ///< 算法参数，JSON 格式字符串
    std::string outputDir;   ///< 框架分配的输出目录，由框架统一管控
};

/**
 * @struct AlgorithmRunResult
 * @brief 算法执行结果
 *
 * 通用执行结果结构，与具体算法无关。
 */
struct AlgorithmRunResult {
    bool success = false;     ///< 是否成功
    int errorCode = 0;        ///< 错误码（0 表示无错误）
    std::string message;      ///< 错误消息或状态描述
    std::string resultRef;   ///< 结果文件引用路径
};

/**
 * @class AlgorithmAdapter
 * @brief 算法适配器抽象接口
 *
 * 所有算法适配器必须实现此接口，通过 AlgorithmRegistry 注册后，
 * Worker 可根据任务类型动态选择适配器执行。
 */
class AlgorithmAdapter {
public:
    virtual ~AlgorithmAdapter() = default;

    /**
     * @brief 执行任务
     * @param ctx 任务上下文，由框架构建
     * @return 执行结果
     */
    virtual AlgorithmRunResult Execute(const TaskContext& ctx) = 0;

    /**
     * @brief 返回算法名称，用于注册表识别和分发
     * @return 算法名称，如 "bellhop-tl"
     */
    virtual std::string GetAlgorithmName() const = 0;
};

}  // namespace dcp

#endif  // DCP_WORKER_ADAPTER_ALGORITHM_ADAPTER_H
