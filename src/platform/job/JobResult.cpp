#include "JobResult.h"

#include <algorithm>
#include <chrono>
#include <list>
#include <mutex>
#include <stdexcept>
#include <utility>

#include <bthread/condition_variable.h>
#include <bthread/mutex.h>

namespace dcp {
using execution_contract::ExecutionCode;
struct JobResultResources::State
{
    mutable bthread::Mutex mutex;
    bthread::ConditionVariable changed;
    std::shared_ptr<storage::FileStore> files;
    std::size_t maxHotEntries;
    std::size_t maxHotBytes;
    std::size_t hotEntries = 0;
    std::size_t hotBytes = 0;
    std::list<const JobResultReservation*> waiters;
    bool closed = false;
};
JobResultResources::JobResultResources(
    std::shared_ptr<storage::FileStore> files, std::size_t hotEntries, std::size_t hotBytes
)
    : m_state(std::make_shared<State>())
{
    m_state->files = std::move(files);
    m_state->maxHotEntries = hotEntries;
    m_state->maxHotBytes = hotBytes;
}
std::shared_ptr<JobResultReservation> JobResultResources::CreateReservation()
{
    auto reservation = std::shared_ptr<JobResultReservation>(new JobResultReservation(m_state));
    std::lock_guard<bthread::Mutex> lock(m_state->mutex);
    if (m_state->closed) {
        reservation->m_cancelled = ExecutionCode::kStopping;
    }
    return reservation;
}
JobResultResourceSnapshot JobResultResources::Snapshot() const
{
    JobResultResourceSnapshot snapshot;
    {
        std::lock_guard<bthread::Mutex> lock(m_state->mutex);
        snapshot.hotBytes = m_state->hotBytes;
        snapshot.hotEntries = m_state->hotEntries;
        snapshot.waitingForStorage = m_state->waiters.size();
    }
    if (m_state->files) {
        snapshot.cold = m_state->files->Snapshot();
    }
    return snapshot;
}
void JobResultResources::Open()
{
    std::lock_guard<bthread::Mutex> lock(m_state->mutex);
    m_state->closed = false;
}
void JobResultResources::Close()
{
    std::lock_guard<bthread::Mutex> lock(m_state->mutex);
    m_state->closed = true;
    m_state->changed.notify_all();
}
JobResultReservation::JobResultReservation(std::shared_ptr<JobResultResources::State> state)
    : m_state(std::move(state))
{
}
JobResultReservation::~JobResultReservation()
{
    ReleaseHot();
}
void JobResultReservation::ReleaseHot()
{
    std::lock_guard<bthread::Mutex> lock(m_state->mutex);
    if (m_hotBytes != 0) {
        m_state->hotBytes -= m_hotBytes;
        --m_state->hotEntries;
        m_hotBytes = 0;
        m_state->changed.notify_all();
    }
}
void JobResultReservation::Cancel(ExecutionCode reason)
{
    std::lock_guard<bthread::Mutex> lock(m_state->mutex);
    if (!m_cancelled) {
        m_cancelled = reason;
    }
    m_state->changed.notify_all();
}
bool JobResultReservation::Received(std::size_t bytes) const
{
    std::lock_guard<bthread::Mutex> lock(m_state->mutex);
    return m_receivedBytes == bytes;
}
std::shared_ptr<storage::FileStore> JobResultReservation::Files() const
{
    return m_state->files;
}
JobResultReceive JobResultReservation::Receive(
    std::size_t bytes, std::size_t maxBytes, std::chrono::steady_clock::time_point deadline
)
{
    bool hot = false;
    {
        std::lock_guard<bthread::Mutex> lock(m_state->mutex);
        if (m_cancelled) {
            return JobResultReceiveFailure{*m_cancelled, "根结果接收已取消或停止"};
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            return JobResultReceiveFailure{ExecutionCode::kTimeout, "根结果接收前调用期限已到"};
        }
        if (m_receivedBytes) {
            return JobResultReceiveFailure{ExecutionCode::kInternal, "根结果接收责任已经领取"};
        }
        if (bytes > maxBytes) {
            return JobResultReceiveFailure{ExecutionCode::kInternal, "根结果超过冻结上限"};
        }
        m_receivedBytes = bytes;
        hot = bytes == 0 ||
              (m_state->hotEntries < m_state->maxHotEntries && bytes <= m_state->maxHotBytes - m_state->hotBytes);
        if (hot && bytes != 0) {
            m_hotBytes = bytes;
            m_state->hotBytes += bytes;
            ++m_state->hotEntries;
        }
    }
    if (hot) {
        auto received = payload::PayloadReceiver::BeginMemory(bytes, maxBytes);
        if (auto* receiver = std::get_if<payload::PayloadReceiver>(&received)) {
            return std::move(*receiver);
        }
        // 尚未收到正文，内存分配失败可安全改冷；失败分支没有仍借用热缓冲的接收者。
        ReleaseHot();
    }
    if (!m_state->files) {
        return JobResultReceiveFailure{ExecutionCode::kUnavailable, "根结果热工作集已满且未装配冷缓存"};
    }
    std::unique_lock<bthread::Mutex> lock(m_state->mutex);
    m_state->waiters.push_back(this);
    const auto removeWaiter = [&] {
        m_state->waiters.remove(this);
        m_state->changed.notify_all();
    };
    bool hasWaited = false;
    try {
        for (;;) {
            // 关闭不撤销既有接纳责任的即时交付，但必须打断已经进入容量等待的调用。
            if (m_cancelled || (m_state->closed && hasWaited)) {
                const auto reason = m_cancelled.value_or(ExecutionCode::kStopping);
                removeWaiter();
                return JobResultReceiveFailure{reason, "根结果冷容量等待已取消或停止"};
            }
            const auto remaining = deadline - std::chrono::steady_clock::now();
            if (remaining <= std::chrono::steady_clock::duration::zero()) {
                removeWaiter();
                return JobResultReceiveFailure{ExecutionCode::kTimeout, "等待根结果冷容量超过调用期限"};
            }
            if (m_state->waiters.front() == this) {
                lock.unlock();
                auto received =
                    payload::PayloadReceiver::Begin(bytes, maxBytes, *m_state->files, payload::PayloadResidence::kCold);
                lock.lock();
                if (auto* receiver = std::get_if<payload::PayloadReceiver>(&received)) {
                    auto cancelled = m_cancelled;
                    if (!cancelled && m_state->closed && hasWaited) {
                        cancelled = ExecutionCode::kStopping;
                    }
                    removeWaiter();
                    lock.unlock();
                    if (cancelled) {
                        return JobResultReceiveFailure{*cancelled, "根结果接收已停止"};
                    }
                    if (std::chrono::steady_clock::now() >= deadline) {
                        return JobResultReceiveFailure{ExecutionCode::kTimeout, "根结果冷接纳超过调用期限"};
                    }
                    return std::move(*receiver);
                }
                const auto& failure = std::get<storage::FileFailure>(received);
                if (failure.code != storage::FileCode::kCapacity) {
                    removeWaiter();
                    return JobResultReceiveFailure{ExecutionCode::kExecutionFailed, failure.message};
                }
            }
            if (m_state->closed) {
                removeWaiter();
                return JobResultReceiveFailure{ExecutionCode::kStopping, "根结果冷容量等待已停止"};
            }
            const auto untilDeadline = deadline - std::chrono::steady_clock::now();
            if (untilDeadline <= std::chrono::steady_clock::duration::zero()) {
                removeWaiter();
                return JobResultReceiveFailure{ExecutionCode::kTimeout, "等待根结果冷容量超过调用期限"};
            }
            hasWaited = true;
            const auto wait = std::min(
                std::chrono::duration_cast<std::chrono::microseconds>(untilDeadline), std::chrono::microseconds(100000)
            );
            m_state->changed.wait_for(lock, static_cast<long>(wait.count()));
        }
    } catch (...) {
        if (!lock.owns_lock()) {
            lock.lock();
        }
        removeWaiter();
        throw;
    }
}
JobResult::JobResult(payload::Payload value)
    : body(std::move(value))
{
}
JobResult::JobResult(std::shared_ptr<JobResultReservation> owner, payload::Payload value)
    : reservation(std::move(owner))
    , body(std::move(value))
{
}
JobResult& JobResult::operator=(JobResult&& other) noexcept
{
    if (this != &other) {
        body.Release();
        reservation.reset();
        reservation = std::move(other.reservation);
        body = std::move(other.body);
    }
    return *this;
}
void JobResult::Release()
{
    body.Release();
    if (reservation) {
        reservation->ReleaseHot();
        reservation.reset();
    }
}
std::optional<storage::FileFailure> JobResult::Cool()
{
    if (!body.IsMemory() || body.ByteSize() == 0) {
        return std::nullopt;
    }
    const auto files = reservation ? reservation->Files() : nullptr;
    if (!files) {
        return storage::FileFailure{storage::FileCode::kNotReady, "未装配结果冷缓存"};
    }
    if (auto failure = body.Spill(*files)) {
        return failure;
    }
    reservation->ReleaseHot();
    return std::nullopt;
}
}  // namespace dcp
