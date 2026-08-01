/**
 * @file ModelExecutor.h
 * @brief 模型插件执行器：统一承担模型包解析、身份解析、动态库加载与计算调用
 */

#ifndef DCP_PLUGINS_MODEL_EXECUTOR_MODEL_EXECUTOR_H
#define DCP_PLUGINS_MODEL_EXECUTOR_MODEL_EXECUTOR_H

#include <filesystem>
#include <memory>
#include <string>
#include <string_view>

#include "plugins/Core/PluginExecutor.h"
#include "plugins/Identity/PluginIdentityResolver.h"

namespace dcp::plugin {

/**
 * @brief 模型插件执行器
 *
 * 统一承担：model_info.json 解析、模型包校验、身份解析、动态库加载、
 * ABI 校验、模型对象生命周期、计算调用。
 * 动态库句柄、符号和实现细节放 .cpp 私有 Impl 中。
 */
class ModelExecutor final : public PluginExecutor
{
public:
    ~ModelExecutor() override;

    ModelExecutor(const ModelExecutor&) = delete;
    ModelExecutor& operator=(const ModelExecutor&) = delete;

    /**
     * @brief 加载模型包并解析身份
     * @param packageDir 模型包根目录（含 model_info.json）
     * @param identities 插件身份解析器；为 nullptr 时跳过身份解析（独立执行模式）
     * @param error 失败时写入中文错误信息
     * @return 成功时返回执行器，失败时返回空指针
     */
    static std::unique_ptr<ModelExecutor> Load(const std::filesystem::path& packageDir,
                                               PluginIdentityResolver* identities, std::string& error);

    const PluginDescriptor& Descriptor() const noexcept override;
    PluginExecuteResult Execute(std::string_view payloadJson) override;
    bool Healthy(std::string& errorMessage) const override;

    /** @brief 获取模型运行时版本（model_info.json 的 version 字段，去 V 前缀） */
    const std::string& RuntimeVersion() const noexcept;
    /** @brief 获取规范化模型展示名 */
    const std::string& ModelName() const noexcept;
    /** @brief 获取单次请求载荷上限 */
    std::size_t MaxPayloadBytes() const noexcept;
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

#endif  // DCP_PLUGINS_MODEL_EXECUTOR_MODEL_EXECUTOR_H
