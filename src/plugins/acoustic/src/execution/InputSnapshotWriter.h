#ifndef DCP_PLUGINS_ACOUSTIC_INPUT_SNAPSHOT_WRITER_H
#define DCP_PLUGINS_ACOUSTIC_INPUT_SNAPSHOT_WRITER_H

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>

#include "application/AcousticConfiguration.h"

namespace dcp::plugin {
/** @brief 独立 IO 线程保存原始正文；失败只告警，队列和正在写入的快照共同占用额度。 */
class InputSnapshotWriter final
{
public:
    explicit InputSnapshotWriter(const AcousticConfiguration& configuration);
    ~InputSnapshotWriter();
    InputSnapshotWriter(const InputSnapshotWriter&) = delete;
    InputSnapshotWriter& operator=(const InputSnapshotWriter&) = delete;

    /** @brief 有界复制原始 JSON；关闭、额度不足或分配失败时跳过并返回 false。 */
    bool TrySubmit(const std::string& requestId, const std::string& inputJson) noexcept;
    /** @brief 关闭接纳、丢弃未开始项并等待当前 IO；超时保留线程及对象，允许再次等待。 */
    bool Drain(std::chrono::steady_clock::time_point deadline);

private:
    struct Snapshot
    {
        std::string requestId;
        std::string inputJson;
        std::size_t reservedBytes = 0;
        std::uint64_t sequence = 0;
    };

    void Run() noexcept;
    void Write(const Snapshot& snapshot);
    void PrepareDirectory(std::size_t incomingBytes);

    AcousticConfiguration m_configuration;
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
#endif  // DCP_PLUGINS_ACOUSTIC_INPUT_SNAPSHOT_WRITER_H