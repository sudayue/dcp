#ifndef DCP_PLUGINS_FRAMEWORK_INPUT_INPUT_SNAPSHOT_WRITER_H
#define DCP_PLUGINS_FRAMEWORK_INPUT_INPUT_SNAPSHOT_WRITER_H

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>

#include "contracts/PluginContract.h"
#include "infra/memory/MemoryBudget.h"

namespace dcp::plugin {
/** @brief 作者在代码中选择的诊断策略；部署配置只提供实例独占目录。 */
struct InputSnapshotOptions
{
    bool enabled = true;
    std::filesystem::path directory = "data/plugin_snapshots";
    std::size_t queueBytes = 64 * 1024 * 1024;
    std::size_t diskBytes = 1024 * 1024 * 1024;
    std::chrono::seconds retention{3600};
    std::shared_ptr<memory::MemoryBudget> memoryBudget;
};

/** @brief 独立 IO 线程保存原始正文；失败只告警，队列和正在写入的快照共同占用额度。 */
class InputSnapshotWriter final
{
public:
    explicit InputSnapshotWriter(const InputSnapshotOptions& configuration);
    ~InputSnapshotWriter();
    InputSnapshotWriter(const InputSnapshotWriter&) = delete;
    InputSnapshotWriter& operator=(const InputSnapshotWriter&) = delete;

    /** @brief 有界复制原始正文，按编码生成扩展名；关闭、无效编码、额度或分配失败时返回 false。
     * 不解析、不重新序列化正文；调用返回后不再借用输入。
     */
    bool TrySubmit(
        const std::string& requestId, const std::string& inputData, execution_contract::PayloadEncoding encoding
    ) noexcept;
    /** @brief 关闭接纳、丢弃未开始项并等待当前 IO；超时保留线程及对象，允许再次等待。 */
    bool Drain(std::chrono::steady_clock::time_point deadline);

private:
    struct Snapshot
    {
        memory::MemoryLease memory;
        std::string requestId;
        std::string inputData;
        execution_contract::PayloadEncoding encoding;
        std::size_t reservedBytes = 0;
        std::uint64_t sequence = 0;
    };

    void Run() noexcept;
    void Write(const Snapshot& snapshot);
    void PrepareDirectory(std::size_t incomingBytes);

    InputSnapshotOptions m_configuration;
    std::mutex m_mutex;
    std::mutex m_drainMutex;
    std::condition_variable m_changed;
    std::deque<Snapshot> m_pending;
    std::size_t m_retainedBytes = 0;
    std::uint64_t m_sequence = 0;
    bool m_closing = false;
    bool m_exited = false;
    std::thread m_worker;
};
}  // namespace dcp::plugin
#endif  // DCP_PLUGINS_FRAMEWORK_INPUT_INPUT_SNAPSHOT_WRITER_H
