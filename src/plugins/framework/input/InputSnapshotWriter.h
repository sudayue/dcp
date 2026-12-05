#ifndef DCP_PLUGINS_FRAMEWORK_INPUT_INPUT_SNAPSHOT_WRITER_H
#define DCP_PLUGINS_FRAMEWORK_INPUT_INPUT_SNAPSHOT_WRITER_H

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <thread>

#include <dcp/plugin/Input.h>

namespace dcp::plugin {
/** @brief SDK 的快照策略；内部测试可缩短保留期或调整额度。 */
struct InputSnapshotOptions
{
    bool enabled = true;
    std::filesystem::path directory = "data/plugin_snapshots";
    std::size_t queueBytes = 64 * 1024 * 1024;
    std::size_t diskBytes = 1024 * 1024 * 1024;
    std::chrono::seconds retention{3600};
};

struct InputSnapshotAccess
{
    static InputSnapshotWriter Create(const InputSnapshotOptions& configuration);
    static bool Submit(
        InputSnapshotWriter& writer, const std::string& requestId, std::string_view data, PayloadEncoding encoding
    ) noexcept;
};

struct InputSnapshotWriter::Impl
{
    explicit Impl(const InputSnapshotOptions& configuration);
    ~Impl();
    bool TrySubmit(const std::string& requestId, std::string_view inputData, PayloadEncoding encoding) noexcept;
    bool Drain(std::chrono::steady_clock::time_point deadline);

private:
    struct Snapshot
    {
        std::string requestId;
        std::string inputData;
        execution_contract::PayloadEncoding encoding;
        std::size_t textBytes = 0;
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

#endif
