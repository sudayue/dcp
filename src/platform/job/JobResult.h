/** @brief 根结果的热工作集、冷接收和移动交付；不改变通用 Payload 合同。 */
#ifndef DCP_PLATFORM_JOB_JOB_RESULT_H
#define DCP_PLATFORM_JOB_JOB_RESULT_H

#include <chrono>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

#include "contracts/ExecutionOutcome.h"
#include "infra/payload/Payload.h"

namespace dcp {
struct JobResultReceiveFailure
{
    execution_contract::ExecutionCode code;
    std::string message;
};
using JobResultReceive = std::variant<payload::PayloadReceiver, JobResultReceiveFailure>;
struct JobResultResourceSnapshot
{
    std::size_t hotBytes = 0;
    std::size_t hotEntries = 0;
    std::size_t waitingForStorage = 0;
    storage::FileStoreSnapshot cold;
};
class JobResultReservation;
/** @brief 共同维护根结果热席位/字节和冷容量等待；状态由真实接收及发送尾部共享保活。 */
class JobResultResources final
{
public:
    JobResultResources(std::shared_ptr<storage::FileStore> files, std::size_t hotEntries, std::size_t hotBytes);
    std::shared_ptr<JobResultReservation> CreateReservation();
    JobResultResourceSnapshot Snapshot() const;
    void Open();
    /** @brief 停止新接收责任并唤醒冷容量等待；此前已接纳且可即时交付的接收继续。 */
    void Close();

private:
    friend class JobResultReservation;
    struct State;
    std::shared_ptr<State> m_state;
};
/** @brief 本代一次结果接收的热信用及取消信号；接收工厂必须捕获至接收器真实尾部。 */
class JobResultReservation final
{
public:
    ~JobResultReservation();
    JobResultReservation(const JobResultReservation&) = delete;
    JobResultReservation& operator=(const JobResultReservation&) = delete;
    JobResultReceive Receive(std::size_t bytes, std::size_t maxBytes, std::chrono::steady_clock::time_point deadline);
    void Cancel(execution_contract::ExecutionCode reason);
    /** @brief 只在原热正文已经销毁后归还；重复调用无副作用。 */
    void ReleaseHot();
    bool Received(std::size_t bytes) const;
    std::shared_ptr<storage::FileStore> Files() const;

private:
    friend class JobResultResources;
    explicit JobResultReservation(std::shared_ptr<JobResultResources::State> state);
    std::shared_ptr<JobResultResources::State> m_state;
    std::size_t m_hotBytes = 0;
    std::optional<execution_contract::ExecutionCode> m_cancelled;
    std::optional<std::size_t> m_receivedBytes;
};
/** @brief 完整结果与其真实资源一起移动；成员顺序保证正文先于热信用析构。 */
struct JobResult
{
    std::shared_ptr<JobResultReservation> reservation;
    payload::Payload body;

    JobResult() = default;
    explicit JobResult(payload::Payload value);
    JobResult(std::shared_ptr<JobResultReservation> owner, payload::Payload value) noexcept;
    JobResult(JobResult&&) noexcept = default;
    JobResult& operator=(JobResult&& other) noexcept;
    JobResult(const JobResult&) = delete;
    JobResult& operator=(const JobResult&) = delete;
    std::size_t ByteSize() const noexcept { return body.ByteSize(); }
    bool IsMemory() const noexcept { return body.IsMemory(); }
    std::string_view MemoryBytes() const { return body.MemoryBytes(); }
    /** @brief 消费者已不再借用正文时主动释放全部结果资源。 */
    void Release();
    /** @brief 无发送块借用原正文时降冷；失败保持原正文及热信用。 */
    std::optional<storage::FileFailure> Cool();
};
}  // namespace dcp
#endif  // DCP_PLATFORM_JOB_JOB_RESULT_H
