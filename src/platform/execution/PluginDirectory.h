/**
 * @file PluginDirectory.h
 * @brief Worker Plugin 唯一状态权威
 */

#ifndef DCP_PLATFORM_EXECUTION_PLUGIN_DIRECTORY_H
#define DCP_PLATFORM_EXECUTION_PLUGIN_DIRECTORY_H

#include <chrono>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <bthread/mutex.h>

#include "PluginCatalog.h"
#include "contracts/PluginRegistration.h"
#include "infra/memory/MemoryBudget.h"

namespace dcp {
class PluginDirectory;

/**
 * @brief 一次准确实例容量预留，移动交付所有权，析构自动归还。
 * @note 借用目录；持有者必须先排空全部预留再销毁目录。移动后的对象仅可析构或重新赋值。
 */
class PluginReservation
{
public:
    PluginReservation(PluginReservation&& other) noexcept;
    PluginReservation& operator=(PluginReservation&& other) noexcept;
    ~PluginReservation() noexcept;
    PluginReservation(const PluginReservation&) = delete;
    PluginReservation& operator=(const PluginReservation&) = delete;
    /** @brief 借用本次固定目标，引用不得越过预留对象生命周期。 */
    const node_execution::PluginTarget& Target() const noexcept;

private:
    friend class PluginDirectory;
    PluginReservation(
        PluginDirectory& directory, node_execution::PluginTarget target, std::shared_ptr<memory::MemoryLease> memory
    ) noexcept;
    void Release() noexcept;
    PluginDirectory* m_directory;
    std::shared_ptr<memory::MemoryLease> m_memory;
    node_execution::PluginTarget m_target;
};

struct PluginDirectoryOptions
{
    std::chrono::milliseconds heartbeatTimeout{15000};
    /// 纯时钟采样，不得重入目录或其他服务；为空时使用 steady_clock。
    std::function<node_execution::TimePoint()> clockNow;
    /// 本节点输入上限，单位字节。
    std::size_t maxInputSize = std::numeric_limits<std::size_t>::max();
    std::shared_ptr<memory::MemoryBudget> memoryBudget{};
};

/**
 * @brief Worker Plugin 实例状态表与索引
 */
class PluginDirectory
{
public:
    explicit PluginDirectory(PluginDirectoryOptions options = {});

    /** @brief 申请有期限的登记票据；相同尝试复用票据和内存预算。 */
    node_execution::BeginRegistrationResult BeginRegistration(node_execution::PluginRegistrationAttempt attempt);
    /** @brief 持有效票据提交完整声明；返回值和移除通知只携带准确会话身份。 */
    RegisterResult RegisterPlugin(std::string_view sessionId, PluginInstanceAdvertisement command);
    bool Touch(const node_execution::PluginRegistrationToken& expected);

    std::optional<node_execution::PluginRemoved> Remove(
        const node_execution::PluginRegistrationToken& expected, node_execution::PluginRemovalReason reason
    );

    bool CancelRegistration(const node_execution::PluginRegistrationToken& expected);
    /** @brief 在同一事务中取消待提交握手或关闭活动登记；事件由调用者在锁外交付。 */
    node_execution::RegistrationCloseResult CloseRegistration(const node_execution::PluginRegistrationToken& expected);

    /** @brief 原子预留首次派发容量；按在途数/运行容量选择，预留覆盖完成与发起尾部。 */
    std::optional<PluginReservation> Reserve(
        const PluginSelection& selection, std::size_t inputSize, std::string_view expectedInstanceId = {}
    );
    /** @brief 不复制描述地核对完整实例令牌及实时租约；不调用其他业务端口。
     * 活动授予允许按账本 -> 目录的单向锁序调用；目录持锁期间不得反向取得账本锁。
     */
    bool Contains(const node_execution::RuntimeToken& token) const;
    std::optional<node_execution::PluginInstance> Find(std::string_view instanceId) const;

    std::vector<node_execution::PluginRemoved> Expire();
    std::vector<node_execution::PluginRemoved> Expire(node_execution::TimePoint now);
    node_execution::PluginProjection Capture() const;
    /** @brief 复制前预留进程预算，返回拥有正文及预留的不可变共享快照。 */
    std::shared_ptr<const std::vector<PluginInstanceAdvertisement>> CaptureAdvertisements() const;
    std::vector<node_execution::PluginRemoved> Clear(node_execution::PluginRemovalReason reason);

    std::size_t Count() const;

private:
    friend class PluginReservation;
    void Release(const node_execution::PluginTarget& target) noexcept;
    node_execution::TimePoint Now() const;
    void ReleasePendingMemory();
    PluginDirectoryOptions m_options;
    mutable bthread::Mutex m_mutex;
    std::map<std::string, std::shared_ptr<memory::MemoryLease>> m_registrationMemory;
    std::map<std::string, memory::MemoryLease> m_pendingRegistrationMemory;
    PluginCatalog m_catalog;
};

}  // namespace dcp

#endif  // DCP_PLATFORM_EXECUTION_PLUGIN_DIRECTORY_H
