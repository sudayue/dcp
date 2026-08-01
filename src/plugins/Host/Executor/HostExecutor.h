/**
 * @file HostExecutor.h
 * @brief Host 插件执行器：统一承担 plugin.yaml 解析、身份解析、动态库加载与 capability 调用
 */

#ifndef DCP_PLUGINS_HOST_EXECUTOR_HOST_EXECUTOR_H
#define DCP_PLUGINS_HOST_EXECUTOR_HOST_EXECUTOR_H

#include <filesystem>
#include <memory>
#include <string>
#include <string_view>

#include "plugins/Core/PluginExecutor.h"
#include "plugins/Identity/PluginIdentityResolver.h"

namespace dcp::plugin {

/**
 * @brief Host 插件执行器
 *
 * 统一承担：plugin.yaml 解析、Host 包校验、身份解析、动态库加载、
 * IPlugin ABI 校验、IPlugin 对象生命周期、capability 调用。
 * 动态库句柄、符号和实现细节放 .cpp 私有 Impl 中。
 */
class HostExecutor final : public PluginExecutor
{
public:
    ~HostExecutor() override;

    HostExecutor(const HostExecutor&) = delete;
    HostExecutor& operator=(const HostExecutor&) = delete;

    /**
     * @brief 加载 Host 插件包并解析身份
     * @param packageDir 插件包根目录（含 plugin.yaml）
     * @param identities 插件身份解析器；为 nullptr 时跳过身份解析
     * @param error 失败时写入中文错误信息
     * @return 成功时返回执行器，失败时返回空指针
     */
    static std::unique_ptr<HostExecutor> Load(const std::filesystem::path& packageDir,
                                              PluginIdentityResolver* identities, std::string& error);

    const PluginDescriptor& Descriptor() const noexcept override;
    PluginExecuteResult Execute(std::string_view payloadJson) override;
    bool Healthy(std::string& errorMessage) const override;

    /** @brief 获取协议版本 */
    int ProtocolVersion() const noexcept;
    /** @brief 获取插件版本 */
    const std::string& PluginVersion() const noexcept;
    /** @brief 获取最大并发执行数 */
    int MaxConcurrency() const noexcept;
    /** @brief 获取最大等待队列深度 */
    int MaxQueueDepth() const noexcept;
    /** @brief 获取单次请求载荷上限 */
    std::size_t MaxPayloadBytes() const noexcept;
    /** @brief 获取单次执行结果上限（MB） */
    int MaxResultSizeMb() const noexcept;
    /** @brief 获取默认超时（毫秒） */
    int DefaultTimeoutMs() const noexcept;

private:
    struct Impl;
    explicit HostExecutor(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> m_impl;
};

}  // namespace dcp::plugin

#endif  // DCP_PLUGINS_HOST_EXECUTOR_HOST_EXECUTOR_H
