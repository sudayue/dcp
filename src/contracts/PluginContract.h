/** @file PluginContract.h
 * @brief 稳定插件实现、操作合同及可接纳容量的值描述。
 */
#ifndef DCP_CONTRACTS_PLUGIN_CONTRACT_H
#define DCP_CONTRACTS_PLUGIN_CONTRACT_H

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "PayloadSchema.h"

namespace dcp {

/** @brief 插件实现来源，不参与操作或执行方式的分派。 */
enum class PluginSource
{
    kBuiltin,
    kExternal,
};

/** @brief 可被路由的业务操作及其输入输出合同。 */
enum class PluginOperationKind
{
    kCompute,
    kWorkflow,
};

enum class PluginOperationVisibility
{
    kPublic,
    kInternal,
};

struct PluginOperation
{
    std::string name;
    PayloadSchema input;
    PayloadSchema output;
    PluginOperationKind kind = PluginOperationKind::kCompute;
    PluginOperationVisibility visibility = PluginOperationVisibility::kPublic;
};

/** @brief 单个进程实例声明的容量；运行时同时约束数量和字节。 */
struct PluginCapacity
{
    std::size_t maxRunning = 1;
    std::size_t maxQueued = 64;
    std::size_t maxQueuedBytes = 64 * 1024 * 1024;
    std::size_t maxInputBytes = 16 * 1024 * 1024;
    std::size_t maxResultBytes = 64 * 1024 * 1024;
};

/** @brief 精确发布身份，不包含展示、实例配置或运行负载。 */
struct PluginRelease
{
    std::string pluginId;
    std::string version;
    std::string packageDigest;
};
/** @brief 展示与来源声明，不参与执行选择。 */
struct PluginMetadata
{
    std::string displayName;
    PluginSource source = PluginSource::kBuiltin;
    std::string adapter;
};

/** @brief 已启用操作的实际输入输出上限；不能超出发布允许的实例上限。 */
struct PluginOperationCapability
{
    std::string operation;
    std::size_t maxInputBytes = 16 * 1024 * 1024;
    std::size_t maxResultBytes = 64 * 1024 * 1024;
};

/** @brief 一次实例实际启用的操作和逻辑会话容量；默认策略由宿主明确建立。 */
struct PluginCapabilities
{
    std::vector<PluginOperationCapability> enabledOperations;
    std::size_t maxLiveSessions = 64;
};

/** @brief 一次调用冻结的实现与输入合同；不根据来源替换实现。 */
struct PluginSelection
{
    PluginRelease release;
    std::string operation;
    PayloadSchema input;
};

bool operator==(const PluginRelease& left, const PluginRelease& right) noexcept;
bool operator!=(const PluginRelease& left, const PluginRelease& right) noexcept;
bool operator==(const PluginMetadata& left, const PluginMetadata& right) noexcept;
bool operator==(const PluginOperation& left, const PluginOperation& right) noexcept;
bool operator==(const PluginCapacity& left, const PluginCapacity& right) noexcept;
bool operator==(const PluginOperationCapability& left, const PluginOperationCapability& right) noexcept;
bool operator==(const PluginCapabilities& left, const PluginCapabilities& right) noexcept;
bool operator==(const PluginSelection& left, const PluginSelection& right) noexcept;
bool operator!=(const PluginSelection& left, const PluginSelection& right) noexcept;
bool IsValidPluginId(std::string_view value) noexcept;
bool IsValidPluginVersion(std::string_view value) noexcept;
bool IsValidPackageDigest(std::string_view value) noexcept;
std::string_view PluginSourceName(PluginSource source) noexcept;
/** @brief 基础发布字段校验；不检查目录冲突、实例配置或路由。 */
std::optional<std::string> ValidatePluginRelease(const PluginRelease& release);
/** @brief 单个操作的基础合同；操作集合和实例启用关系由所属模块维护。 */
std::optional<std::string> ValidatePluginOperation(const PluginOperation& operation);
/** @brief 从已校验操作集合借用操作，借用不越过集合生命周期。 */
const PluginOperation* FindPluginOperation(
    const std::vector<PluginOperation>& operations, std::string_view name
) noexcept;
}  // namespace dcp
#endif  // DCP_CONTRACTS_PLUGIN_CONTRACT_H
