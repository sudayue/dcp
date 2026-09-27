/**
 * @file WorkerTaskTestServer.h
 * @brief 测试用 fake Worker RPC 服务器
 *
 * 提供可配置响应的 WorkerExecutionV2Service 实现，用于 WorkerClient 单元测试。
 */

#ifndef DCP_TEST_MASTER_SUPPORT_WORKER_TASK_TEST_SERVER_H
#define DCP_TEST_MASTER_SUPPORT_WORKER_TASK_TEST_SERVER_H

#include <atomic>
#include <cstdint>
#include <future>
#include <string>

#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/errno.pb.h>
#include <brpc/server.h>
#include <bthread/bthread.h>

#include "worker_execution_v2.pb.h"

namespace dcp {
namespace test {

/** @brief 可配置响应的 fake WorkerExecutionService */
class WorkerTaskTestServer final : public dcp::worker::v2::WorkerExecutionV2Service
{
public:
    void WorkerProbe(google::protobuf::RpcController*, const dcp::worker::v2::WorkerProbeRequest*,
                     dcp::worker::v2::WorkerProbeResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        response->set_instance_id("instance-a");
        response->set_capacity(4);
    }

    void Calculate(google::protobuf::RpcController* controller, const dcp::worker::v2::WorkerCalculateRequest* request,
                   dcp::worker::v2::WorkerCalculateResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        calculateV2CallCount.fetch_add(1, std::memory_order_relaxed);
        lastRouteKey = request->route_key();
        lastPayloadJson = request->data();
        response->set_success(calculateV2Success);
        response->set_data(calculateV2Data);
        response->set_message(calculateV2Message);
        response->set_error_code(calculateV2ErrorCode);
        if (releaseCalculate.valid()) {
            enteredCalculate.set_value();
            releaseCalculate.wait();
        }
        // 延迟回包制造真实超时；用 bthread 让出执行线程，避免拖垮服务器其余请求
        const int delayMs = calculateDelayMs.load(std::memory_order_acquire);
        if (delayMs > 0) {
            bthread_usleep(static_cast<long long>(delayMs) * 1000);
        }
        if (errorCode != 0) {
            static_cast<brpc::Controller*>(controller)->SetFailed(errorCode, "注入 RPC 错误");
        }
        if (dropCalculateV2Response.load(std::memory_order_acquire)) {
            static_cast<brpc::Controller*>(controller)->SetFailed(brpc::EEOF, "模拟连接断开");
        }
    }

    /** @brief 启动服务器并返回是否成功 */
    bool Start()
    {
        if (m_server.AddService(this, brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
            return false;
        }
        brpc::ServerOptions serverOptions;
        serverOptions.idle_timeout_sec = -1;
        return m_server.Start("127.0.0.1:0", &serverOptions) == 0;
    }

    void Stop()
    {
        m_server.Stop(0);
        m_server.Join();
    }

    /** @brief 返回服务器监听地址 */
    std::string Endpoint() const { return "127.0.0.1:" + std::to_string(m_server.listen_address().port); }

    std::promise<void> enteredCalculate;
    std::shared_future<void> releaseCalculate;

    // 可配置响应
    int errorCode = 0;
    bool calculateV2Success = true;
    dcp::worker::v2::WorkerCalculateResponse::ErrorCode calculateV2ErrorCode =
        dcp::worker::v2::WorkerCalculateResponse::UNSPECIFIED;
    std::string calculateV2Data = R"({"value":"calculated-v2"})";
    std::string calculateV2Message = "calculate-v2-result";
    std::atomic<bool> dropCalculateV2Response{false};
    /// 大于 0 时回包前先延迟该毫秒数（配合客户端短超时制造 ETIMEDOUT）
    std::atomic<int> calculateDelayMs{0};
    std::atomic<std::uint32_t> calculateV2CallCount{0};

    // 最后收到的请求字段
    std::string lastRouteKey;
    std::string lastPayloadJson;

private:
    brpc::Server m_server;
};

}  // namespace test
}  // namespace dcp

#endif  // DCP_TEST_MASTER_SUPPORT_WORKER_TASK_TEST_SERVER_H
