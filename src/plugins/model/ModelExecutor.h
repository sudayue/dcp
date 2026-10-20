/**
 * @file ModelExecutor.h
 * @brief 模型插件执行器：外部 Model 与插件执行合同的适配
 */

#ifndef DCP_PLUGINS_MODEL_MODEL_EXECUTOR_H
#define DCP_PLUGINS_MODEL_MODEL_EXECUTOR_H

#include <cstddef>
#include <memory>
#include <string>

#include "ModelPackage.h"
#include "contracts/ExecutionCall.h"
#include "plugins/framework/api/PluginExecutor.h"

namespace dcp::plugin {

class ModelLibrary;

/**
 * @brief 模型插件执行器
 *
 * ModelPackage 负责既定包格式，ModelLibrary 负责算法 ABI 和动态库所有权。
 * 本类仅负责业务输入和 ABI 结果的执行适配，不访问身份目录或注册会话。
 * Execute 前，正式入口已经校对发布选择及实例固定输入预算；本类保留 JSON 与实际 ABI 输出检查。
 */
class ModelExecutor final : public PluginExecutor
{
public:
    ~ModelExecutor() override;

    ModelExecutor(const ModelExecutor&) = delete;
    ModelExecutor& operator=(const ModelExecutor&) = delete;

    /**
     * @brief 接收已校验包并加载动态库；身份登记由具体 Main 的装配层负责。
     * @param package 由 ModelPackage::Read 建立的包，只在本次加载期间借用。
     * @param error 加载失败时填写中文原因，成功时为空。
     * @return 独立拥有动态库及 ABI 结果上限的执行器，不保留 package 引用；失败返回空。
     */
    static std::unique_ptr<ModelExecutor> Load(const ModelPackage& package, std::string& error);

    ExecutorOutcome Execute(const ExecutionRequest& request, const PluginExecutionContext& context) override;

private:
    ModelExecutor(const ModelPackage& package, std::unique_ptr<ModelLibrary> library);

    const std::size_t m_maxResultSize;
    std::unique_ptr<ModelLibrary> m_library;
};

}  // namespace dcp::plugin

#endif  // DCP_PLUGINS_MODEL_MODEL_EXECUTOR_H
