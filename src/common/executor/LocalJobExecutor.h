/**
 * @file LocalJobExecutor.h
 * @brief 本地作业执行器
 *
 * 单机模式下直接调用 PluginRuntime 执行作业，无 RPC 开销。
 */

#ifndef DCP_COMMON_EXECUTOR_LOCAL_JOB_EXECUTOR_H
#define DCP_COMMON_EXECUTOR_LOCAL_JOB_EXECUTOR_H

#include "JobExecutor.h"
#include "plugin/PluginRuntime.h"

#include <memory>

namespace dcp {

/**
 * @class LocalJobExecutor
 * @brief 本地作业执行器
 *
 * 直接调用 PluginRuntime 执行作业，适用于单机模式。
 */
class LocalJobExecutor : public JobExecutor {
public:
    /**
     * @brief 构造函数
     *
     * @param runtime 插件运行时，非拥有指针
     */
    explicit LocalJobExecutor(PluginRuntime* runtime);

    ~LocalJobExecutor() override = default;

    bool Execute(const std::string& jobId,
                 const std::string& algorithm,
                 const std::string& payloadJson,
                 const std::string& outputDir,
                 JobExecutionResult* result) override;

    bool HasAlgorithm(const std::string& algorithm) const override;

    std::vector<std::string> ListAlgorithms() const override;

private:
    PluginRuntime* m_runtime;
};

}  // namespace dcp

#endif  // DCP_COMMON_EXECUTOR_LOCAL_JOB_EXECUTOR_H
