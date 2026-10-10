#include "support/PluginAdvertisementTestSupport.h"
/** @brief 可配置的真实 RPC 测试服务，验证客户端资源所有权和错误分类。 */
#ifndef DCP_TEST_SUPPORT_PLUGIN_TEST_SERVER_H
#define DCP_TEST_SUPPORT_PLUGIN_TEST_SERVER_H

#include <atomic>
#include <chrono>
#include <future>
#include <string>

#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/server.h>
#include <bthread/bthread.h>

#include "ExecutionFixture.h"
#include "contracts/PluginContract.h"
#include "plugin_runtime_v7.pb.h"
#include "support/ExecutionResultTestSupport.h"
#include "transport/ExecutionV7Codec.h"

namespace dcp::test {
class PluginTestServer final : public dcp::plugin::v7::PluginRuntimeService
{
public:
    void Probe(
        google::protobuf::RpcController*, const plugin::v7::ProbeRequest*, plugin::v7::ProbeResponse* response,
        google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        response->set_protocol_version(wrongVersion ? 99 : 7);
        response->set_instance_id(instanceId);
        response->set_instance_name("测试实例");
        protocol::v7::WriteAdvertisement(dcp::test::AdvertisePublication(descriptor), response->mutable_plugin());
    }
    void Execute(
        google::protobuf::RpcController* controller, const execution::v7::ExecuteRequest* request,
        execution::v7::ExecuteResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        ++calls;
        lastInput = request->input().inline_payload().data();
        lastOperation = request->target().operation();
        lastRequestId = request->request_id();
        if (release.valid()) {
            entered.set_value();
            release.wait();
        }
        if (delayMs > 0) {
            bthread_usleep(static_cast<long long>(delayMs) * 1000);
        }
        if (rpcError != 0) {
            static_cast<brpc::Controller*>(controller)->SetFailed(rpcError, "模拟 RPC 失败");
            return;
        }
        auto outcome =
            code == execution_contract::ExecutionCode::kSucceeded
                ? dcp::plugin::ExecutorOutcome::Succeeded(request->input().inline_payload().data(), "计算完成")
                : dcp::plugin::ExecutorOutcome::Failed(code, "模拟算法错误", diagnostics, externalCode, mayContinue);
        auto reply = dcp::test::CompleteExecutorResult(
            std::move(outcome), TestSelection(), descriptor.operations.front().output, instanceId
        );
        protocol::v7::WriteOutcome(
            request->request_id(), TestSelection(), descriptor.operations.front().output, instanceId, std::move(reply),
            response
        );
        if (wrongRequestId) {
            response->set_request_id("other-request");
        }
        if (wrongVersion) {
            response->set_protocol_version(99);
        }
    }
    bool Start()
    {
        return m_server.AddService(this, brpc::SERVER_DOESNT_OWN_SERVICE) == 0 &&
               m_server.Start("127.0.0.1:0", nullptr) == 0;
    }
    void Stop()
    {
        m_server.Stop(0);
        m_server.Join();
    }
    std::string Endpoint() const { return "127.0.0.1:" + std::to_string(m_server.listen_address().port); }

    PluginDefinition descriptor = TestDescriptor();
    std::string instanceId = kTestInstanceId;
    std::atomic<int> calls{0};
    int rpcError = 0;
    int delayMs = 0;
    execution_contract::ExecutionCode code = execution_contract::ExecutionCode::kSucceeded;
    std::string diagnostics;
    std::optional<int> externalCode;
    bool mayContinue = false;
    bool wrongRequestId = false;
    bool wrongVersion = false;
    std::shared_future<void> release;
    std::promise<void> entered;
    std::string lastInput;
    std::string lastOperation;
    std::string lastRequestId;

private:
    brpc::Server m_server;
};
}  // namespace dcp::test
#endif  // DCP_TEST_SUPPORT_PLUGIN_TEST_SERVER_H
