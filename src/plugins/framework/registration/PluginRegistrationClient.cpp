/** @file PluginRegistrationClient.cpp
 * @brief 两阶段登记、续租和准确会话注销的线上适配。
 */

#include "PluginRegistrationClient.h"

#include <memory>
#include <mutex>
#include <utility>

#include <brpc/channel.h>
#include <brpc/controller.h>

#include "contracts/PluginContract.h"
#include "dcp/ProtocolVersion.h"
#include "infra/identity/Uuid.h"
#include "plugin_registration_service.pb.h"
#include "transport/ExecutionCodec.h"

namespace dcp {
namespace {

bool InitChannel(const PluginRegistrationClientOptions& options, brpc::Channel& channel)
{
    brpc::ChannelOptions settings;
    settings.protocol = "baidu_std";
    settings.connect_timeout_ms = options.timeout;
    settings.timeout_ms = options.timeout;
    settings.max_retry = 0;
    return channel.Init(options.platformEndpoint.c_str(), &settings) == 0;
}

class RegistrationClient final
{
public:
    RegistrationClient(PluginRegistrationClientOptions options, const PluginInstanceAdvertisement& instance)
        : m_options(std::move(options))
    {
        m_registration.set_protocol_version(protocol::kRpcVersion);
        protocol::WriteInstanceAdvertisement(instance, m_registration.mutable_instance());
    }

    RegistrationAttempt Register()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        brpc::Channel channel;
        if (!InitChannel(m_options, channel)) {
            return {false, false, "初始化 Platform 登记 Channel 失败"};
        }
        if (m_registration.session_id().empty()) {
            const auto begun = Begin(channel);
            if (!begun.accepted) {
                return begun;
            }
        }
        dcp::common::RegisterPluginResponse response;
        brpc::Controller controller;
        dcp::node::PluginRegistrationService_Stub stub(&channel);
        stub.RegisterPlugin(&controller, &m_registration, &response, nullptr);
        if (controller.Failed()) {
            return {false, false, controller.ErrorText()};
        }
        if (response.protocol_version() != protocol::kRpcVersion) {
            Reset();
            return {true, false, "Platform RPC 协议版本不匹配"};
        }
        if (!response.success()) {
            Reset();
        }
        return {true, response.success(), response.message().substr(0, protocol::kMaxMessageBytes)};
    }

    RegistrationAttempt Heartbeat()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_registration.session_id().empty()) {
            return {true, false, "当前没有可续租的登记会话"};
        }
        brpc::Channel channel;
        if (!InitChannel(m_options, channel)) {
            return {false, false, "初始化 Platform 续租 Channel 失败"};
        }
        dcp::common::PluginHeartbeatRequest request;
        request.set_endpoint(m_registration.instance().endpoint());
        request.set_instance_id(m_registration.instance().instance_id());
        request.set_session_id(m_registration.session_id());
        dcp::common::PluginHeartbeatResponse response;
        brpc::Controller controller;
        dcp::node::PluginRegistrationService_Stub stub(&channel);
        stub.PluginHeartbeat(&controller, &request, &response, nullptr);
        if (controller.Failed()) {
            return {false, false, controller.ErrorText()};
        }
        if (!response.registered()) {
            Reset();
        }
        return {true, response.registered(), {}};
    }

    RegistrationAttempt Close()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_registration.session_id().empty()) {
            Reset();
            return {true, true, {}};
        }
        dcp::common::ClosePluginRegistrationRequest request;
        request.set_endpoint(m_registration.instance().endpoint());
        request.set_instance_id(m_registration.instance().instance_id());
        request.set_session_id(m_registration.session_id());
        // 停止不重试网络失败；本地先结束票据所有权，远端不可达时由租约回收。
        Reset();
        brpc::Channel channel;
        if (!InitChannel(m_options, channel)) {
            return {false, false, "初始化 Platform 注销 Channel 失败"};
        }
        dcp::common::ClosePluginRegistrationResponse response;
        brpc::Controller controller;
        dcp::node::PluginRegistrationService_Stub stub(&channel);
        stub.ClosePluginRegistration(&controller, &request, &response, nullptr);
        if (controller.Failed()) {
            return {false, false, controller.ErrorText()};
        }
        return {true, response.closed(), {}};
    }

private:
    RegistrationAttempt Begin(brpc::Channel& channel)
    {
        if (m_attemptId.empty()) {
            m_attemptId = GenerateUuidV4();
        }
        dcp::common::BeginPluginRegistrationRequest request;
        request.set_protocol_version(protocol::kRpcVersion);
        request.set_endpoint(m_registration.instance().endpoint());
        request.set_instance_id(m_registration.instance().instance_id());
        request.set_attempt_id(m_attemptId);
        dcp::common::BeginPluginRegistrationResponse response;
        brpc::Controller controller;
        dcp::node::PluginRegistrationService_Stub stub(&channel);
        stub.BeginPluginRegistration(&controller, &request, &response, nullptr);
        if (controller.Failed()) {
            return {false, false, controller.ErrorText()};
        }
        if (response.protocol_version() != protocol::kRpcVersion) {
            Reset();
            return {true, false, "Platform RPC 协议版本不匹配"};
        }
        if (!response.success() || !IsValidUuid(response.session_id())) {
            Reset();
            return {
                true, false, "Platform 未签发有效登记票据：" + response.message().substr(0, protocol::kMaxMessageBytes)
            };
        }
        m_registration.set_session_id(response.session_id());
        return {true, true, {}};
    }

    void Reset()
    {
        m_attemptId.clear();
        m_registration.clear_session_id();
    }

    PluginRegistrationClientOptions m_options;
    dcp::common::RegisterPluginRequest m_registration;
    std::string m_attemptId;
    std::mutex m_mutex;
};

}  // namespace

RegistrationTransport PreparePluginRegistration(
    PluginRegistrationClientOptions options, PluginInstanceAdvertisement instance
)
{
    const auto client = std::make_shared<RegistrationClient>(std::move(options), instance);
    RegistrationTransport transport;
    transport.registerPlugin = [client] { return client->Register(); };
    transport.heartbeat = [client] { return client->Heartbeat(); };
    transport.closeRegistration = [client] { return client->Close(); };
    return transport;
}
}  // namespace dcp
