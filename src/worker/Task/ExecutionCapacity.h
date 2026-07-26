/**
 * @file ExecutionCapacity.h
 * @brief Worker 同步与异步执行共享容量
 */

#ifndef DCP_WORKER_TASK_EXECUTION_CAPACITY_H
#define DCP_WORKER_TASK_EXECUTION_CAPACITY_H

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>

#include <bthread/mutex.h>

namespace dcp {

struct LoadSnapshot
{
    std::size_t activeTasks = 0;
    std::size_t maxTasks = 0;
    std::uint64_t sourceGeneration = 0;
};

class ExecutionPermit;

class ExecutionCapacity
{
public:
    using LoadChangedCallback = std::function<void(const LoadSnapshot&)>;

    /** @brief 创建固定上限的共享执行容量 @param maxTasks 最大同时执行任务数 */
    explicit ExecutionCapacity(std::size_t maxTasks);
    /** @brief 销毁容量句柄；已发 Permit 通过共享控制块继续安全释放 */
    ~ExecutionCapacity() = default;

    /** @brief 禁止复制容量所有权 */
    ExecutionCapacity(const ExecutionCapacity&) = delete;
    /** @brief 禁止复制赋值容量所有权 */
    ExecutionCapacity& operator=(const ExecutionCapacity&) = delete;

    /** @brief 尝试获取一个执行 Permit @return 容量不足或关闭时返回空 */
    std::optional<ExecutionPermit> TryAcquire();
    /** @brief 捕获同一锁域内的负载与来源代次 @return 不可变负载快照 */
    LoadSnapshot Capture() const;
    /** @brief 设置容量变化回调 @param callback 在容量锁外调用的回调 */
    void SetChangedCallback(LoadChangedCallback callback);
    /** @brief 关闭准入；已有 Permit 仍可安全释放 */
    void Close();

private:
    struct ControlBlock
    {
        mutable bthread::Mutex mutex;
        std::size_t activeTasks = 0;
        std::size_t maxTasks = 0;
        std::uint64_t sourceGeneration = 0;
        bool closed = false;
        LoadChangedCallback changedCallback;
    };

    /** @brief 在调用方已持锁时构造负载快照 */
    static LoadSnapshot CaptureNoLock(const ControlBlock& control);

    std::shared_ptr<ControlBlock> m_control;

    friend class ExecutionPermit;
};

/**
 * @brief 一次执行准入的 move-only 所有权凭证
 */
class ExecutionPermit
{
public:
    /** @brief 创建空 Permit */
    ExecutionPermit() = default;
    /** @brief RAII 释放持有的执行容量 */
    ~ExecutionPermit();

    /** @brief Permit 为唯一所有权，禁止复制 */
    ExecutionPermit(const ExecutionPermit&) = delete;
    /** @brief Permit 为唯一所有权，禁止复制赋值 */
    ExecutionPermit& operator=(const ExecutionPermit&) = delete;
    /** @brief 移动构造并转移释放责任 */
    ExecutionPermit(ExecutionPermit&& other) noexcept;
    /** @brief 移动赋值并转移释放责任 */
    ExecutionPermit& operator=(ExecutionPermit&& other) noexcept;

    /** @brief 判断 Permit 是否持有容量 */
    explicit operator bool() const { return m_control != nullptr; }
    /** @brief 主动释放 Permit；重复调用为空操作 */
    void Release();

private:
    /** @brief 由 ExecutionCapacity 创建有效 Permit */
    explicit ExecutionPermit(std::shared_ptr<ExecutionCapacity::ControlBlock> control);

    std::shared_ptr<ExecutionCapacity::ControlBlock> m_control;

    friend class ExecutionCapacity;
};

}  // namespace dcp

#endif  // DCP_WORKER_TASK_EXECUTION_CAPACITY_H
