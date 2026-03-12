/**
 * @file WorkerRuntime.h
 * @brief Worker 运行时核心头文件
 *
 * WorkerRuntime 是 Worker 节点的运行时核心，负责与 Master 的通信协调，
 * 包括注册、心跳维持和注销等生命周期管理。
 *
 * @section design 设计概述
 *
 * WorkerRuntime 作为 Worker 与 Master 通信的桥梁，主要职责包括：
 * - 向 Master 注册 Worker 节点
 * - 定期发送心跳维持存活状态
 * - 优雅注销 Worker 节点
 *
 * @section lifecycle 生命周期
 *
 * 1. 构造：接收配置参数和调度器 API 接口
 * 2. 注册：调用 Register() 向 Master 注册
 * 3. 运行：定期调用 SendHeartbeat() 维持心跳
 * 4. 注销：调用 Unregister() 或析构时自动注销
 *
 * @see dcp::WorkerSchedulerApi
 * @see dcp::WorkerApp
 */

#ifndef DCP_WORKER_RUNTIME_WORKER_RUNTIME_H
#define DCP_WORKER_RUNTIME_WORKER_RUNTIME_H

#include <atomic>
#include <cstdint>
#include <string>

#include "adapter/BellhopAdapter.h"
#include "model/JobModel.h"
#include "service/SchedulerServiceModel.h"

namespace dcp {

/**
 * @class WorkerRuntime
 * @brief Worker 运行时核心类
 *
 * 管理 Worker 节点与 Master 的通信生命周期，提供注册、心跳、注销三大核心功能。
 * 该类不负责任务执行，仅处理节点级别的协调通信。
 */
class WorkerRuntime {
public:
    /**
     * @brief 构造 WorkerRuntime 实例
     *
     * @param endpoint Worker 的监听地址（如 "127.0.0.1:8720"）
     * @param version Worker 版本号（预留，用于版本兼容性检查）
     * @param schedulerApi 调度器 API 接口，非拥有指针，调用方需保证生命周期
     * @param bellhopAdapter Bellhop 适配器（预留，用于任务执行）
     */
    WorkerRuntime(const std::string& endpoint,
                  const std::string& version,
                  WorkerSchedulerApi* schedulerApi,
                  const BellhopAdapter& bellhopAdapter);

    /**
     * @brief 析构函数
     *
     * 析构时自动调用 Stop() 停止运行时。
     */
    ~WorkerRuntime();

    /**
     * @brief 向 Master 注册 Worker
     *
     * 发送注册请求到 Master，使 Worker 节点进入可调度状态。
     * 注册成功后，Master 将开始向该 Worker 分配任务。
     *
     * @return SimpleError 错误码和消息
     *         - code = 0 表示成功
     *         - code != 0 表示失败，message 包含错误详情
     */
    SimpleError Register();

    /**
     * @brief 发送心跳到 Master
     *
     * 向 Master 发送心跳请求，维持 Worker 的存活状态。
     * 心跳失败可能导致 Master 将 Worker 标记为不可用。
     *
     * @return SimpleError 错误码和消息
     *         - code = 0 表示成功
     *         - code = kNotFound (1002) 表示 Worker 在 Master 侧不存在，需重新注册
     *         - 其他错误码表示通信失败
     */
    SimpleError SendHeartbeat();

    /**
     * @brief 从 Master 注销 Worker
     *
     * 发送注销请求到 Master，使 Worker 节点退出调度池。
     * 注销后 Master 将不再向该 Worker 分配新任务。
     *
     * @return SimpleError 错误码和消息
     *         - code = 0 表示成功
     *         - code != 0 表示失败
     */
    SimpleError Unregister();

    /**
     * @brief 停止运行时
     *
     * 设置停止标志，用于通知其他线程运行时已停止。
     * 该方法线程安全，可多次调用。
     */
    void Stop();

private:
    std::string m_endpoint;              ///< Worker 监听地址（IP:Port 格式）
    WorkerSchedulerApi* m_schedulerApi;  ///< 调度器 API 接口，非拥有指针
    std::atomic<bool> m_stopped;         ///< 停止标志，原子变量保证线程安全
};

}  // namespace dcp

#endif  // DCP_WORKER_RUNTIME_WORKER_RUNTIME_H
