/** @brief 可配置的真实v9只读探针服务，验证版本、实例、停止及RPC错误。 */
#ifndef DCP_TEST_SUPPORT_PLUGIN_TEST_SERVER_H
#define DCP_TEST_SUPPORT_PLUGIN_TEST_SERVER_H

#include <atomic>
#include <string>

#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/server.h>
#include <bthread/bthread.h>

#include "ExecutionFixture.h"
#include "PluginAdvertisementTestSupport.h"
#include "plugin_runtime_v9.pb.h"
#include "transport/ExecutionCodec.h"

namespace dcp::test {
class PluginTestServer final : public plugin::v9::PluginRuntimeService
{
public:
    void Probe(
        google::protobuf::RpcController* controller, const plugin::v9::ProbeRequest* request,
        plugin::v9::ProbeResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        ++calls;
        EXPECT_EQ(request->protocol_version(), 9U);
        if (delayMs > 0) {
            bthread_usleep(static_cast<long long>(delayMs) * 1000);
        }
        if (rpcError != 0) {
            static_cast<brpc::Controller*>(controller)->SetFailed(rpcError, "模拟探针RPC失败");
            return;
        }
        response->set_protocol_version(wrongVersion ? 8 : 9);
        response->set_instance_id(instanceId);
        response->set_instance_name(instanceName);
        response->set_stopping(stopping);
        protocol::v9::WriteAdvertisement(AdvertisePublication(descriptor), response->mutable_plugin());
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
    std::string instanceName = "测试实例";
    std::atomic<int> calls{0};
    int rpcError = 0;
    int delayMs = 0;
    bool wrongVersion = false;
    bool stopping = false;

private:
    brpc::Server m_server;
};
}  // namespace dcp::test
#endif  // DCP_TEST_SUPPORT_PLUGIN_TEST_SERVER_H
