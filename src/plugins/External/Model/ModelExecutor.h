/**
 * @file ModelExecutor.h
 * @brief 模型插件执行器：外部 Model 与插件执行合同的适配
 */

#ifndef DCP_MODEL_MODEL_EXECUTOR_H
#define DCP_MODEL_MODEL_EXECUTOR_H

#include <filesystem>
#include <memory>
#include <string>
#include <string_view>

#include "ModelPackage.h"
#include "plugin/PluginExecutor.h"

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
     * @param package 由 ModelPackage::Read 建立的包及实际摘要，按值移交所有权。
     * @param error 加载失败时填写中文原因，成功时为空。
     * @return 拥有实际动态库的执行器；失败返回空。
     */
    static std::unique_ptr<ModelExecutor> Load(ModelPackage package, std::string& error);

    execution_contract::ExecutionOutcome Execute(const ExecutionRequest& request,
                                                 const PluginExecutionContext& context) override;

    /** @brief 获取模型运行时版本（model_info.json 的 version 字段，去 V 前缀） */
    const std::string& RuntimeVersion() const noexcept;
    /** @brief 获取规范化模型展示名 */
    const std::string& ModelName() const noexcept;
    /** @brief 获取单次请求载荷上限 */
    std::size_t MaxPayloadBytes() const noexcept;
    /** @brief 获取包声明的结果上限，装配 Runtime 时使用相同预算。 */
    std::size_t MaxResultBytes() const noexcept;
    /** @brief 获取最大并发执行数 */
    std::size_t MaxConcurrency() const noexcept;
    /** @brief 获取最大等待队列深度 */
    std::size_t MaxQueueDepth() const noexcept;

private:
    struct Impl;
    explicit ModelExecutor(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> m_impl;
};

}  // namespace dcp::plugin

#endif  // DCP_MODEL_MODEL_EXECUTOR_H
