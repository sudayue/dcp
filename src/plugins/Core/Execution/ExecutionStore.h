/**
 * @file ExecutionStore.h
 * @brief Plugin 进程内异步执行状态存储
 */

#ifndef DCP_PLUGINS_EXECUTION_EXECUTION_STORE_H
#define DCP_PLUGINS_EXECUTION_EXECUTION_STORE_H

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include <google/protobuf/struct.pb.h>

namespace dcp {

enum class ExecutionState
{
    kPending,
    kRunning,
    kSucceeded,
    kFailed,
};

enum class ExecutionStartStatus
{
    kStarted,
    kExisting,
    kConflict,
    kQueueFull,
    kInvalid,
};

struct ExecutionStartResult
{
    ExecutionStartStatus status = ExecutionStartStatus::kInvalid;
    std::string message;
};

struct ExecutionOutcome
{
    bool success = false;
    google::protobuf::Struct result;
    std::string errorMessage;
};

struct ExecutionSnapshot
{
    std::string jobId;
    ExecutionState state = ExecutionState::kPending;
    std::uint32_t progressPercent = 0;
    google::protobuf::Struct result;
    std::string errorMessage;
};

struct ExecutionStoreOptions
{
    std::size_t maxConcurrency = 1;
    std::size_t maxQueueDepth = 64;
    std::size_t maxPayloadBytes = 16 * 1024 * 1024;
    std::size_t maxTerminalRecords = 1024;
    std::chrono::milliseconds terminalTtl{std::chrono::minutes(10)};
};

using ExecutionFunction = std::function<ExecutionOutcome(const std::string& jobId, const std::string& payloadJson)>;

/**
 * @class ExecutionStore
 * @brief 以 job_id 为主键提供幂等启动、后台执行和终态清理
 */
class ExecutionStore
{
public:
    ExecutionStore(ExecutionStoreOptions options, ExecutionFunction executionFunction);
    ~ExecutionStore();

    ExecutionStore(const ExecutionStore&) = delete;
    ExecutionStore& operator=(const ExecutionStore&) = delete;

    /** @brief 幂等启动异步执行 */
    ExecutionStartResult Start(const std::string& jobId, const std::string& payloadJson);

    /** @brief 查询执行快照 */
    std::optional<ExecutionSnapshot> Get(const std::string& jobId);

    /** @brief 清理超过 TTL 或数量限制的终态记录 */
    void CleanupTerminalRecords();

    /** @brief 主动关闭：停止接收新任务并等待在途任务结束，可重复调用 */
    void Shutdown();

private:
    struct ExecutionRecord
    {
        std::string jobId;
        std::string payloadDigest;
        ExecutionState state = ExecutionState::kPending;
        std::uint32_t progressPercent = 0;
        google::protobuf::Struct result;
        std::string errorMessage;
        std::chrono::steady_clock::time_point completedAt;
    };

    struct PendingExecution
    {
        std::string jobId;
        std::string payloadJson;
    };

    void WorkerLoop();
    void CleanupTerminalRecordsLocked(std::chrono::steady_clock::time_point now);
    static bool IsTerminal(ExecutionState state);

    ExecutionStoreOptions m_options;
    ExecutionFunction m_executionFunction;
    mutable std::mutex m_mutex;
    std::condition_variable m_condition;
    bool m_stopping = false;
    std::size_t m_activeExecutions = 0;
    std::deque<PendingExecution> m_pendingExecutions;
    std::unordered_map<std::string, ExecutionRecord> m_records;
    std::vector<std::thread> m_workers;
};

}  // namespace dcp

#endif  // DCP_PLUGINS_EXECUTION_EXECUTION_STORE_H
