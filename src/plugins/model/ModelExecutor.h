/**
 * @file ModelExecutor.h
 * @brief 模型插件执行器：外部 Model 与插件执行合同的适配
 */

#ifndef DCP_PLUGINS_MODEL_MODEL_EXECUTOR_H
#define DCP_PLUGINS_MODEL_MODEL_EXECUTOR_H

#include <memory>
#include <string>

#include "ModelPackage.h"
#include "plugins/framework/PluginExecutor.h"

namespace dcp::plugin {

/**
 * @brief 模型插件执行器
 *
 * ModelPackage 负责既定包格式，ModelLibrary 负责算法 ABI 和动态库所有权。
 * 本类仅负责业务输入和 ABI 结果的执行适配，不访问身份目录或注册会话。
 */
class ModelExecutor final : public PluginExecutor
{
public:
    ~ModelExecutor() override;

    ModelExecutor(const ModelExecutor&) = delete;
    ModelExecutor& operator=(const ModelExecutor&) = delete;

    /**
     * @brief 接收已校验包并加载动态库；身份登记由具体 Main 的装配层负责。
     * @param package 由 ModelPackage::Read 建立的包及实际摘要，只在本次加载期间借用。
     * @param error 加载失败时填写中文原因，成功时为空。
     * @return 独立拥有动态库及容量上限的执行器，不保留 package 引用；失败返回空。
     */
    static std::unique_ptr<ModelExecutor> Load(const ModelPackage& package, std::string& error);

    execution_contract::ExecutionOutcome Execute(const ExecutionRequest& request, const PluginExecutionContext& context)
        override;

private:
    struct Impl;
    explicit ModelExecutor(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> m_impl;
};

}  // namespace dcp::plugin

#endif  // DCP_PLUGINS_MODEL_MODEL_EXECUTOR_H
