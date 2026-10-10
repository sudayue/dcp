/** @brief 宿主单元测试的登记/授权替身；正式拓扑另由 PlatformApp 集成测试覆盖。 */
#ifndef DCP_TEST_SUPPORT_PLUGIN_AUTHORIZATION_TEST_NODE_H
#define DCP_TEST_SUPPORT_PLUGIN_AUTHORIZATION_TEST_NODE_H

#include <string>

#include <brpc/closure_guard.h>
#include <brpc/server.h>

#include "plugin_registration_v6.pb.h"
#include "task_v6.pb.h"

namespace dcp::test {
inline const std::string kAuthorizationNodeId = "11111111-1111-4111-8111-111111111111";
class PluginAuthorizationTestNode final : public node::v6::PluginRegistrationService,
                                          public task::v6::TaskInvocationService
{
public:
    PluginAuthorizationTestNode()
    {
        if (m_server.AddService(
                static_cast<node::v6::PluginRegistrationService*>(this), brpc::SERVER_DOESNT_OWN_SERVICE
            ) != 0 ||
            m_server.AddService(static_cast<task::v6::TaskInvocationService*>(this), brpc::SERVER_DOESNT_OWN_SERVICE) !=
                0 ||
            m_server.Start("127.0.0.1:0", nullptr) != 0) {
            throw std::runtime_error("测试授权节点启动失败");
        }
    }
    ~PluginAuthorizationTestNode()
    {
        m_server.Stop(0);
        m_server.Join();
    }
    std::string Endpoint() const { return "127.0.0.1:" + std::to_string(m_server.listen_address().port); }
    void RegisterPlugin(
        google::protobuf::RpcController*, const node::v6::RegisterPluginRequest*,
        node::v6::RegisterPluginResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        response->set_protocol_version(6);
        response->set_success(true);
    }
    void PluginHeartbeat(
        google::protobuf::RpcController*, const node::v6::PluginHeartbeatRequest*,
        node::v6::PluginHeartbeatResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        response->set_protocol_version(6);
        response->set_registered(true);
    }
    void AuthorizeExecution(
        google::protobuf::RpcController*, const task::v6::AuthorizeExecutionRequest* request,
        task::v6::AuthorizeExecutionResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        response->set_protocol_version(6);
        response->set_authorized(
            request->protocol_version() == 6 && request->binding().node_instance_id() == kAuthorizationNodeId &&
            request->binding().plugin_instance_id() == request->requester_instance_id()
        );
        response->set_remaining_timeout_ms(request->remaining_timeout_ms());
    }
    void ReportExecutionState(
        google::protobuf::RpcController*, const execution::v6::ExecutionStateReport*,
        execution::v6::ExecutionControlResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        response->set_protocol_version(6);
        response->set_accepted(true);
    }
    void CancelChild(
        google::protobuf::RpcController*, const task::v6::CancelChildRequest*,
        execution::v6::ExecutionControlResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        response->set_protocol_version(6);
        response->set_accepted(true);
    }
    void InvokeChild(
        google::protobuf::RpcController*, const task::v6::InvokeChildRequest*, task::v6::InvokeChildResponse* response,
        google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        auto* execution = response->mutable_execution();
        execution->set_protocol_version(6);
        execution->mutable_error()->set_code(execution::v6::ExecutionError::INVALID_ARGUMENT);
    }

private:
    brpc::Server m_server;
};
}  // namespace dcp::test
#endif
