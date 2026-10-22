/**
 * @file PluginRegistration.h
 * @brief 发布部署上限、完整启用操作及一次实例的只读注册投影。
 */
#ifndef DCP_CONTRACTS_PLUGIN_REGISTRATION_H
#define DCP_CONTRACTS_PLUGIN_REGISTRATION_H

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "PluginContract.h"

namespace dcp {
/** @brief 发布或模型包允许部署达到的上限；不表示实际配置或实时占用。 */
struct PluginPublishedLimits
{
    std::size_t maxActiveExecutions = 0;
    std::size_t maxQueuedTasks = 0;
    std::size_t maxQueuedInputBytes = 0;
    std::size_t maxInputBytes = 0;
    std::size_t maxResultBytes = 0;
    /** @brief 活动数、输入及结果上限为正；允许排队时字节预算为正。 */
    std::optional<std::string> Validate() const;
};
/** @brief 本实例已启用的完整操作合同及实际单次字节上限。 */
struct EnabledOperation
{
    PluginOperation operation;
    std::size_t maxInputBytes = 0;
    std::size_t maxResultBytes = 0;
};
enum class PluginCapabilityFailure
{
    kContractNotFound,
    kOperationDisabled,
    kInputTooLarge
};
using PluginCapabilityMatch = std::variant<const EnabledOperation*, PluginCapabilityFailure>;
/** @brief 一次实例注册的冻结事实；实际运行配置和运行负载分别由各自所有者维护。 */
struct PluginAdvertisement
{
    PluginContract contract;
    std::string displayName;
    PluginPublishedLimits publishedLimits;
    std::vector<EnabledOperation> enabledOperations;
    std::size_t maxLiveSessions = 0;
    std::size_t maxActiveExecutions = 0;
    /** @brief 验证完整合同、部署上限及启用子集；启用项须与发布中的完整操作相等。 */
    std::optional<std::string> Validate() const;
    /** @brief 借用完整启用项，借用不越过当前注册投影生命周期。 */
    const EnabledOperation* FindOperation(std::string_view name) const noexcept;
    /** @brief 消费已通过 Validate 的广告，核对冻结发布、启用状态及实际输入预算；不判断租约和负载。 */
    PluginCapabilityMatch CheckCapabilities(const PluginSelection& selection, std::size_t inputSize) const noexcept;
    bool Supports(const PluginSelection& selection, std::size_t inputSize) const noexcept;
    /** @brief 已核对发布后，只判断实际启用项与输入预算。 */
    bool AllowsOperation(std::string_view name, std::size_t inputSize) const noexcept;
};
struct PluginInstanceAdvertisement
{
    std::string instanceId;
    std::string rpcEndpoint;
    std::string instanceName;
    PluginAdvertisement advertisement;
    /// 本机 PID 命名空间内的运维身份；两项均为 0 表示旧发送方未报告，不作为就绪凭据。
    std::uint32_t processId = 0;
    std::uint64_t processStartTicks = 0;
};
bool operator==(const PluginPublishedLimits& left, const PluginPublishedLimits& right) noexcept;
bool operator==(const EnabledOperation& left, const EnabledOperation& right) noexcept;
bool operator==(const PluginAdvertisement& left, const PluginAdvertisement& right) noexcept;
bool operator!=(const PluginAdvertisement& left, const PluginAdvertisement& right) noexcept;
bool operator==(const PluginInstanceAdvertisement& left, const PluginInstanceAdvertisement& right) noexcept;
bool operator!=(const PluginInstanceAdvertisement& left, const PluginInstanceAdvertisement& right) noexcept;
}  // namespace dcp
#endif  // DCP_CONTRACTS_PLUGIN_REGISTRATION_H
