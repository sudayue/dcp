/**
 * @file PluginClient.cpp
 * @brief Worker 到 Plugin v2 进程的 RPC Client 实现
 */

#include "PluginClient.h"

#include <algorithm>
#include <cerrno>
#include <exception>
#include <map>
#include <stdexcept>
#include <utility>

#include <brpc/channel.h>
#include <brpc/controller.h>
#include <brpc/errno.pb.h>
#include <bthread/mutex.h>

#include "Log/Log.h"
#include "plugin_runtime_v2.pb.h"

namespace dcp {
struct PluginClient::Impl
{
    explicit Impl(PluginClientOptions options) : m_options(std::move(options)) {}
    PluginClientOptions m_options;
    mutable bthread::Mutex m_mutex;
    std::map<std::pair<std::string, std::string>, std::shared_ptr<ChannelEntry>> m_channels;
};

namespace {

constexpr char kBrpcProtocol[] = "baidu_std";

using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;

ExecutionOutcome FromResponse(const dcp::plugin::v2::PluginCalculateResponse& response)
{
    using ProtoResponse = dcp::plugin::v2::PluginCalculateResponse;
    if (response.success() && response.error_code() != ProtoResponse::UNSPECIFIED) {
        return ExecutionOutcome::Failed(ExecutionCode::kInternal, "Plugin Calculate 响应字段冲突");
    }
    if (response.error_code() == ProtoResponse::UNSPECIFIED) {
        return response.success() ? ExecutionOutcome::Succeeded(response.data(), response.message())
                                  : ExecutionOutcome::Failed(ExecutionCode::kExecutionFailed, response.message());
    }

    ExecutionCode code = ExecutionCode::kInternal;
    switch (response.error_code()) {
        case ProtoResponse::INSTANCE_MISMATCH:
            code = ExecutionCode::kInstanceMismatch;
            break;
        case ProtoResponse::INVALID_ARGUMENT:
            code = ExecutionCode::kInvalidArgument;
            break;
        case ProtoResponse::NOT_FOUND:
            code = ExecutionCode::kNotFound;
            break;
        case ProtoResponse::UNAVAILABLE:
            code = ExecutionCode::kUnavailable;
            break;
        case ProtoResponse::EXECUTION_FAILED:
            code = ExecutionCode::kExecutionFailed;
            break;
        case ProtoResponse::TIMEOUT:
            code = ExecutionCode::kTimeout;
            break;
        case ProtoResponse::INTERNAL_ERROR:
        case ProtoResponse::UNSPECIFIED:
            code = ExecutionCode::kInternal;
            break;
        default:
            code = ExecutionCode::kInternal;
            break;
    }
    // 仅模型计算失败（EXECUTION_FAILED）可能携带失败结果/诊断，其余结构化错误只带 message
    if (code == ExecutionCode::kExecutionFailed) {
        return ExecutionOutcome::Failed(code, response.message(), response.data());
    }
    return ExecutionOutcome::Failed(code, response.message());
}

}  // namespace

struct PluginClient::ChannelEntry
{
    brpc::Channel channel;
    std::unique_ptr<dcp::plugin::v2::PluginRuntimeV2Service_Stub> stub;
};

PluginClient::PluginClient(PluginClientOptions options) : m_impl(std::make_shared<Impl>(std::move(options)))
{
    m_impl->m_options.connectTimeoutMs = std::max(1, m_impl->m_options.connectTimeoutMs);
    m_impl->m_options.rpcTimeoutMs = std::max(1, m_impl->m_options.rpcTimeoutMs);
    m_impl->m_options.probeTimeout = std::max(std::chrono::milliseconds(1), m_impl->m_options.probeTimeout);
}

PluginClient::~PluginClient() = default;

PluginProbeResult PluginClient::Probe(const std::string& endpoint)
{
    brpc::Channel channel;
    brpc::ChannelOptions options;
    options.protocol = kBrpcProtocol;
    options.connect_timeout_ms = static_cast<int>(m_impl->m_options.probeTimeout.count());
    options.timeout_ms = static_cast<int>(m_impl->m_options.probeTimeout.count());
    options.max_retry = 0;
    if (channel.Init(endpoint.c_str(), &options) != 0) {
        return {false, {}, {}, "无法连接到插件端点: " + endpoint};
    }

    dcp::plugin::v2::PluginRuntimeV2Service_Stub stub(&channel);
    dcp::plugin::v2::ProbeRequest request;
    dcp::plugin::v2::ProbeResponse response;
    brpc::Controller controller;
    controller.set_max_retry(0);
    controller.set_timeout_ms(static_cast<int>(m_impl->m_options.probeTimeout.count()));
    stub.Probe(&controller, &request, &response, nullptr);
    if (controller.Failed()) {
        return {false, {}, {}, "Probe RPC 失败: " + controller.ErrorText()};
    }

    PluginProbeResult result;
    result.transportSucceeded = true;
    result.plugin.key.id = response.plugin().id();
    result.plugin.key.subtype = response.plugin().subtype();
    result.plugin.name = response.plugin().name();
    if (response.plugin().type() == dcp::common::v2::Plugin::MODEL) {
        result.plugin.key.type = PluginType::kModel;
    } else if (response.plugin().type() == dcp::common::v2::Plugin::HOST) {
        result.plugin.key.type = PluginType::kHost;
    } else {
        result.message = "Probe 返回的 Plugin type 无效";
        return result;
    }
    result.instanceId = response.instance_id();
    if (!IsValidPluginKey(result.plugin.key) || result.plugin.name.empty() || result.instanceId.empty()) {
        result.message = "Probe 返回的 Plugin 身份字段非法";
    }
    return result;
}

void PluginClient::CalculateAsync(worker::PluginTarget target, std::string payloadJson,
                                  execution_contract::ExecutionDone done)
{
    if (!done) {
        throw std::invalid_argument("计算完成函数不得为空");
    }
    struct RpcCall final : google::protobuf::Closure
    {
        std::shared_ptr<Impl> impl;
        std::shared_ptr<ChannelEntry> channel;
        worker::PluginTarget target;
        brpc::Controller controller;
        dcp::plugin::v2::PluginCalculateResponse response;
        execution_contract::ExecutionDone done;

        void RemoveChannel()
        {
            std::lock_guard<bthread::Mutex> lock(impl->m_mutex);
            const auto entry = impl->m_channels.find({target.rpcEndpoint, target.instanceId});
            if (entry != impl->m_channels.end() && entry->second == channel) {
                impl->m_channels.erase(entry);
            }
        }

        ExecutionOutcome Result()
        {
            if (controller.Failed()) {
                // 超时与连接级失败分流：超时可能是插件慢负载而非实例死亡，摘除决策交给调用方
                if (controller.ErrorCode() == static_cast<int>(brpc::ERPCTIMEDOUT)) {
                    return ExecutionOutcome::Failed(ExecutionCode::kTimeout,
                                                    "Plugin Calculate 超时（" +
                                                        std::to_string(impl->m_options.rpcTimeoutMs) +
                                                        "ms）: endpoint=" + target.rpcEndpoint);
                }
                switch (controller.ErrorCode()) {
                    case brpc::ELIMIT:
                    case brpc::EOVERCROWDED:
                        return ExecutionOutcome::Failed(ExecutionCode::kUnavailable,
                                                        "远端暂时不可用：" + controller.ErrorText());
                    case ECONNREFUSED:
                    case ECONNRESET:
                    case ECONNABORTED:
                    case ENOTCONN:
                    case EPIPE:
                    case brpc::EFAILEDSOCKET:
                    case brpc::EEOF:
                    case brpc::ECLOSE:
                        break;
                    default:
                        return ExecutionOutcome::Failed(ExecutionCode::kUnavailable,
                                                        "RPC 请求失败：" + controller.ErrorText());
                }
                RemoveChannel();
                return ExecutionOutcome::Failed(ExecutionCode::kTransportFailure, controller.ErrorText());
            }
            ExecutionOutcome outcome = FromResponse(response);
            if (outcome.Code() == ExecutionCode::kInstanceMismatch) {
                RemoveChannel();
            }
            return outcome;
        }

        void Run() override
        {
            const std::unique_ptr<RpcCall> self(this);
            auto outcome = ExecutionOutcome::Failed(ExecutionCode::kInternal, "无法读取 Plugin 响应");
            try {
                outcome = Result();
            } catch (const std::exception& error) {
                ERRLOG("Plugin 响应转换异常：%s", error.what());
            }
            auto completion = std::move(done);
            try {
                completion(std::move(outcome));
            } catch (...) {
                ERRLOG("Plugin 完成通知发生异常");
            }
        }
    };

    std::unique_ptr<RpcCall> call;
    dcp::plugin::v2::PluginCalculateRequest request;
    try {
        const auto channel = GetOrCreateChannel(target);
        if (!channel) {
            done(ExecutionOutcome::Failed(ExecutionCode::kTransportFailure,
                                          "无法连接到插件端点: " + target.rpcEndpoint));
            return;
        }
        call = std::make_unique<RpcCall>();
        call->impl = m_impl;
        call->channel = channel;
        call->target = std::move(target);
        request.set_data(std::move(payloadJson));
        request.set_expected_instance_id(call->target.instanceId);
        call->controller.set_timeout_ms(call->impl->m_options.rpcTimeoutMs);
        call->controller.set_max_retry(0);
    } catch (const std::exception& error) {
        if (done) {
            done(ExecutionOutcome::Failed(ExecutionCode::kInternal,
                                          "无法发起 Plugin 计算：" + std::string(error.what())));
        }
        return;
    }
    // 保持 Channel 至 CallMethod 返回；完成回调可能先于发起尾部释放 RpcCall。
    const auto channel = call->channel;
    call->done = std::move(done);
    auto* rpc = call.release();
    channel->stub->Calculate(&rpc->controller, &request, &rpc->response, rpc);
}

bool PluginClient::RemoveChannel(const worker::PluginTarget& target)
{
    std::lock_guard<bthread::Mutex> lock(m_impl->m_mutex);
    return m_impl->m_channels.erase({target.rpcEndpoint, target.instanceId}) != 0;
}

void PluginClient::ClearChannels()
{
    std::lock_guard<bthread::Mutex> lock(m_impl->m_mutex);
    m_impl->m_channels.clear();
}

std::size_t PluginClient::ChannelCount() const
{
    std::lock_guard<bthread::Mutex> lock(m_impl->m_mutex);
    return m_impl->m_channels.size();
}

std::shared_ptr<PluginClient::ChannelEntry> PluginClient::GetOrCreateChannel(const worker::PluginTarget& target)
{
    const auto key = std::make_pair(target.rpcEndpoint, target.instanceId);
    {
        std::lock_guard<bthread::Mutex> lock(m_impl->m_mutex);
        const auto existing = m_impl->m_channels.find(key);
        if (existing != m_impl->m_channels.end()) {
            return existing->second;
        }
    }
    auto entry = std::make_shared<ChannelEntry>();
    brpc::ChannelOptions options;
    options.protocol = kBrpcProtocol;
    options.connect_timeout_ms = m_impl->m_options.connectTimeoutMs;
    options.timeout_ms = m_impl->m_options.rpcTimeoutMs;
    options.max_retry = 0;
    if (entry->channel.Init(target.rpcEndpoint.c_str(), &options) != 0) {
        ERRLOG("PluginClient 无法初始化 Channel: endpoint=%s", target.rpcEndpoint.c_str());
        return nullptr;
    }
    entry->stub = std::make_unique<dcp::plugin::v2::PluginRuntimeV2Service_Stub>(&entry->channel);
    std::lock_guard<bthread::Mutex> lock(m_impl->m_mutex);
    return m_impl->m_channels.emplace(key, entry).first->second;
}

}  // namespace dcp
