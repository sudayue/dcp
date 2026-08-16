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
#include <string>

#include <brpc/closure_guard.h>
#include <brpc/server.h>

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
        if (dropCalculateV2Response.load(std::memory_order_acquire)) {
            controller->SetFailed("模拟 v2 Calculate 响应丢失");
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

    // 可配置响应
    bool calculateV2Success = true;
    std::string calculateV2Data = R"({"value":"calculated-v2"})";
    std::string calculateV2Message = "calculate-v2-result";
    std::atomic<bool> dropCalculateV2Response{false};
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
