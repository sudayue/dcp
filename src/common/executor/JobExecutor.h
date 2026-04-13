/**
 * @file JobExecutor.h
 * @brief 作业执行器抽象接口
 *
 * 定义作业执行的抽象接口，支持不同的执行模式：
 * - RpcJobExecutor：通过 brpc 调用远程 Worker（分布式模式）
 * - LocalJobExecutor：直接调用本地算法库（单机模式）
 *
 * @see MasterServiceImpl
 * @see PluginRuntime
 */

#ifndef DCP_COMMON_EXECUTOR_JOB_EXECUTOR_H
#define DCP_COMMON_EXECUTOR_JOB_EXECUTOR_H

#include <string>
#include <vector>

namespace dcp {

/**
 * @struct JobExecutionResult
 * @brief 作业执行结果
 */
struct JobExecutionResult {
    int code = 0;               ///< 错误码，0 成功
    std::string message;        ///< 错误消息或状态描述
    bool success = false;       ///< 是否成功
    std::string resultData;     ///< 结果数据（不落盘时）
    std::string resultFilename; ///< 结果文件名（落盘时）
    bool hasFilename = false;   ///< 是否有文件名（需要落盘）
};

/**
 * @class JobExecutor
 * @brief 作业执行器抽象接口
 *
 * 定义作业执行的统一接口，由具体实现决定执行方式：
 * - RPC 调用远程 Worker
 * - 本地直接调用算法库
 * - 其他方式（如容器、进程池等）
 */
class JobExecutor {
public:
    virtual ~JobExecutor() = default;

    /**
     * @brief 执行作业
     *
     * @param jobId 作业 ID
     * @param algorithm 算法名称
     * @param payloadJson 输入参数 JSON
     * @param outputDir 输出目录
     * @param result [out] 执行结果
     * @return true 执行完成（需检查 result.code），false 执行失败
     */
    virtual bool Execute(const std::string& jobId,
                         const std::string& algorithm,
                         const std::string& payloadJson,
                         const std::string& outputDir,
                         JobExecutionResult* result) = 0;

    /**
     * @brief 检查算法是否可用
     *
     * @param algorithm 算法名称
     * @return true 算法可用
     */
    virtual bool HasAlgorithm(const std::string& algorithm) const = 0;

    /**
     * @brief 获取支持的算法列表
     *
     * @return 算法名称列表
     */
    virtual std::vector<std::string> ListAlgorithms() const = 0;
};

}  // namespace dcp

#endif  // DCP_COMMON_EXECUTOR_JOB_EXECUTOR_H
