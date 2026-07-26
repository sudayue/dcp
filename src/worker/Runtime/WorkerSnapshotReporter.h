/**
 * @file WorkerSnapshotReporter.h
 * @brief Worker 一致性快照后台上报器
 */

#ifndef DCP_WORKER_RUNTIME_WORKER_SNAPSHOT_REPORTER_H
#define DCP_WORKER_RUNTIME_WORKER_SNAPSHOT_REPORTER_H

#include <chrono>
#include <functional>
#include <optional>
#include <string>

#include <bthread/bthread.h>
#include <bthread/condition_variable.h>
#include <bthread/mutex.h>

#include "Runtime/WorkerRegistrationRecovery.h"
#include "worker_control.pb.h"

namespace dcp {

struct WorkerSnapshotReporterOptions
{
    std::chrono::milliseconds debounce{200};
    std::chrono::milliseconds heartbeatInterval{10000};
    std::chrono::milliseconds initialBackoff{1000};
    std::chrono::milliseconds maxBackoff{30000};
};

class WorkerSnapshotReporter
{
public:
    using CaptureFunction = std::function<dcp::v1::ReportWorkerSnapshotRequest()>;
    using PermanentFailureCallback = std::function<void(const std::string&)>;
    using MasterEpochCallback = std::function<void(const std::string&)>;

    /** @brief 创建快照上报器；所有回调均由后台 bthread 调用 */
    WorkerSnapshotReporter(std::string endpoint, std::string workerInstanceId, WorkerSnapshotReporterOptions options,
                           CaptureFunction capture, RegisterWorkerFunction registerWorker,
                           ReportWorkerSnapshotFunction reportSnapshot);
    /** @brief 停止并销毁快照上报器 */
    ~WorkerSnapshotReporter();

    /** @brief 禁止复制后台上报器 */
    WorkerSnapshotReporter(const WorkerSnapshotReporter&) = delete;
    /** @brief 禁止复制赋值后台上报器 */
    WorkerSnapshotReporter& operator=(const WorkerSnapshotReporter&) = delete;

    /** @brief 启动后台上报 bthread @return 启动成功或已启动 */
    bool Start();
    /** @brief 非阻塞通知快照内容可能变化 */
    void Notify();
    /** @brief 可中断停止并 join 后台 bthread */
    void Stop();
    /** @brief 设置永久拒绝回调 @param callback 在上报线程锁外调用 */
    void SetPermanentFailureCallback(PermanentFailureCallback callback);
    /** @brief 设置 Master epoch 更新回调 @param callback 在上报线程锁外调用 */
    void SetMasterEpochCallback(MasterEpochCallback callback);

private:
    /** @brief bthread 静态入口 */
    static void* ReporterRoutine(void* argument);
    /** @brief 执行快照捕获、重试和恢复注册状态机 */
    void Run();
    /** @brief 等待 duration 或被 Stop 唤醒 @return 是否已停止 */
    bool WaitInterruptibly(std::chrono::milliseconds duration);
    /** @brief 在锁外发布永久失败 */
    void PublishPermanentFailure(const std::string& message);
    /** @brief 在锁外发布 Master epoch 变化 */
    void PublishMasterEpoch(const std::string& masterEpoch);

    std::string m_endpoint;
    std::string m_workerInstanceId;
    WorkerSnapshotReporterOptions m_options;
    CaptureFunction m_capture;
    RegisterWorkerFunction m_registerWorker;
    ReportWorkerSnapshotFunction m_reportSnapshot;

    bthread::Mutex m_mutex;
    bthread::ConditionVariable m_condition;
    bool m_pending = false;
    bool m_stopping = false;
    bool m_started = false;
    bthread_t m_bthread{};
    PermanentFailureCallback m_permanentFailureCallback;
    MasterEpochCallback m_masterEpochCallback;
};

}  // namespace dcp

#endif  // DCP_WORKER_RUNTIME_WORKER_SNAPSHOT_REPORTER_H
