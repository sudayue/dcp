
#include "PluginDirectory.h"

#include <algorithm>
#include <chrono>
#include <mutex>
#include <stdexcept>
#include <utility>

#include "contracts/PluginMemory.h"
#include "infra/log/Log.h"

namespace dcp {
PluginReservation::PluginReservation(
    PluginDirectory& directory, node_execution::PluginTarget target, std::shared_ptr<memory::MemoryLease> memory
) noexcept
    : m_directory(&directory)
    , m_memory(std::move(memory))
    , m_target(std::move(target))
{
}
PluginReservation::PluginReservation(PluginReservation&& other) noexcept
    : m_directory(std::exchange(other.m_directory, nullptr))
    , m_memory(std::move(other.m_memory))
    , m_target(std::move(other.m_target))
{
}
PluginReservation& PluginReservation::operator=(PluginReservation&& other) noexcept
{
    if (this != &other) {
        Release();
        m_directory = std::exchange(other.m_directory, nullptr);
        m_target = std::move(other.m_target);
        m_memory = std::move(other.m_memory);
    }
    return *this;
}
PluginReservation::~PluginReservation() noexcept
{
    Release();
}
void PluginReservation::Release() noexcept
{
    if (auto* directory = std::exchange(m_directory, nullptr)) {
        directory->Release(m_target);
    }
}
const node_execution::PluginTarget& PluginReservation::Target() const noexcept
{
    return m_target;
}

PluginDirectory::PluginDirectory(PluginDirectoryOptions options)
    : m_options(std::move(options))
    , m_catalog(PluginCatalogOptions{m_options.heartbeatTimeout, m_options.maxInputSize})
{
    if (!m_options.clockNow) {
        m_options.clockNow = [] { return std::chrono::steady_clock::now(); };
    }
}

node_execution::TimePoint PluginDirectory::Now() const
{
    return m_options.clockNow();
}

RegisterResult PluginDirectory::RegisterPlugin(PluginInstanceAdvertisement command)
{
    const auto release = command.advertisement.contract.release;
    std::shared_ptr<memory::MemoryLease> held;
    std::size_t residentBytes = 0;
    if (m_options.memoryBudget) {
        residentBytes = PluginInstanceMemoryBytes(command);
        if (residentBytes > std::numeric_limits<std::size_t>::max() / 3 - 1024) {
            return {RegisterStatus::kInvalid, "插件登记内存包络溢出", {}};
        }
        residentBytes += 1024;
        // 覆盖输入广告、准备中的冻结记录及容器临时空间；返回值和移除通知仅携带准确身份。
        auto acquired = m_options.memoryBudget->TryAcquire(residentBytes * 3);
        if (!acquired) {
            return {RegisterStatus::kConflict, "插件登记的进程内存预算不足", {}};
        }
        held = std::make_shared<memory::MemoryLease>(std::move(*acquired));
    }
    decltype(m_registrationMemory) preparedMemory;
    if (held) {
        preparedMemory.emplace(command.rpcEndpoint, held);
    }
    RegisterResult result;
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        result = m_catalog.RegisterPlugin(std::move(command), Now());
        if (result.IsChanged() && held) {
            const auto old = m_registrationMemory.find(result.instance.rpcEndpoint);
            if (old != m_registrationMemory.end()) {
                m_registrationMemory.erase(old);
            }
            held->Resize(residentBytes);
            m_registrationMemory.insert(preparedMemory.extract(preparedMemory.begin()));
        }
    }
    if (result.IsChanged()) {
        INFOLOG(
            "插件实例已注册：plugin_id=%s version=%s instance_id=%s endpoint=%s", release.pluginId.c_str(),
            release.version.c_str(), result.instance.instanceId.c_str(), result.instance.rpcEndpoint.c_str()
        );
    }
    return result;
}

std::vector<node_execution::PluginRemoved> PluginDirectory::Expire()
{
    return Expire(Now());
}

bool PluginDirectory::Touch(const node_execution::RuntimeToken& expected)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_catalog.Touch(expected, Now());
}

std::optional<node_execution::PluginRemoved> PluginDirectory::Remove(
    const node_execution::RuntimeToken& expected, node_execution::PluginRemovalReason reason
)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_catalog.Remove(expected, reason);
}

std::optional<PluginReservation> PluginDirectory::Reserve(
    const PluginSelection& selection, std::size_t inputSize, std::string_view expectedInstanceId
)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    auto target = m_catalog.Reserve(selection, inputSize, Now(), expectedInstanceId);
    if (!target) {
        return std::nullopt;
    }
    const auto held = m_registrationMemory.find(target->rpcEndpoint);
    return PluginReservation(*this, std::move(*target), held == m_registrationMemory.end() ? nullptr : held->second);
}
void PluginDirectory::Release(const node_execution::PluginTarget& target) noexcept
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    m_catalog.Release(target);
}

bool PluginDirectory::Contains(const node_execution::RuntimeToken& token) const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_catalog.Contains(token, Now());
}

std::optional<std::size_t> PluginDirectory::ActivityLimit(const node_execution::RuntimeToken& token) const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_catalog.ActivityLimit(token, Now());
}

std::optional<node_execution::PluginInstance> PluginDirectory::Find(std::string_view instanceId) const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_catalog.Find(instanceId, Now());
}

std::vector<node_execution::PluginRemoved> PluginDirectory::Expire(node_execution::TimePoint now)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_catalog.Expire(now);
}

node_execution::PluginProjection PluginDirectory::Capture() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_catalog.Capture(Now());
}

std::shared_ptr<const std::vector<PluginInstanceAdvertisement>> PluginDirectory::CaptureAdvertisements() const
{
    struct OwnedAdvertisements
    {
        memory::MemoryLease memory;
        std::vector<PluginInstanceAdvertisement> instances;
    };
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    const auto now = Now();
    memory::MemoryLease held;
    if (m_options.memoryBudget) {
        const auto snapshotBytes = m_catalog.AdvertisementSnapshotBytes(now);
        if (snapshotBytes > (std::numeric_limits<std::size_t>::max() - sizeof(OwnedAdvertisements)) / 2) {
            throw std::runtime_error("插件目录快照内存包络溢出");
        }
        auto acquired = m_options.memoryBudget->TryAcquire(snapshotBytes * 2 + sizeof(OwnedAdvertisements));
        if (!acquired) {
            throw std::runtime_error("插件目录快照的进程内存预算不足");
        }
        held = std::move(*acquired);
    }
    auto owned =
        std::make_shared<OwnedAdvertisements>(OwnedAdvertisements{std::move(held), m_catalog.CaptureAdvertisements(now)}
        );
    return std::shared_ptr<const std::vector<PluginInstanceAdvertisement>>(owned, &owned->instances);
}

std::vector<node_execution::PluginRemoved> PluginDirectory::Clear(node_execution::PluginRemovalReason reason)
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_catalog.Clear(reason);
}

std::size_t PluginDirectory::Count() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_catalog.Count(Now());
}
}  // namespace dcp
