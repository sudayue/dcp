/**
 * @file WorkerClient.cpp
 * @brief 控制到执行节点的 v4 异步执行客户端实现
 */

#include "WorkerClient.h"

#include <algorithm>
#include <cerrno>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>

#include <brpc/channel.h>
#include <brpc/controller.h>
#include <brpc/errno.pb.h>
#include <bthread/mutex.h>

#include "Identity/Uuid.h"
#include "Log/Log.h"
#include "common/Protocol/ExecutionV4Codec.h"
#include "node_execution_v4.pb.h"

namespace dcp {
struct WorkerClient::Impl
{
    explicit Impl(WorkerClientOptions options)
        : m_options(std::move(options))
    {
    }
    WorkerClientOptions m_options;
    mutable bthread::Mutex m_mutex;
    std::map<ChannelKey, std::shared_ptr<ChannelEntry>> m_channels;
};
WorkerClient::ChannelEntry::ChannelEntry()
    : channel(std::make_unique<brpc::Channel>())
{
}
WorkerClient::ChannelEntry::~ChannelEntry() = default;
WorkerClient::~WorkerClient() = default;

namespace {

using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;

}  // namespace

WorkerClient::WorkerClient(WorkerClientOptions options)
    : m_impl(std::make_shared<Impl>(options))
{
    if (options.connectTimeoutMs <= 0 || options.timeoutMs <= 0) {
        throw std::invalid_argument("WorkerClient 连接与执行超时必须大于零");
    }
}

std::shared_ptr<WorkerClient::ChannelEntry> WorkerClient::GetChannel(const WorkerDispatchTarget& target)
{
    if (target.endpoint.empty()) {
        return nullptr;
    }
    const ChannelKey key{target.endpoint, target.workerInstanceId};
    {
        std::lock_guard<bthread::Mutex> lock(m_impl->m_mutex);
        const auto existingChannel = m_impl->m_channels.find(key);
        if (existingChannel != m_impl->m_channels.end()) {
            return existingChannel->second;
        }
    }

    auto entry = std::make_shared<ChannelEntry>();
    brpc::ChannelOptions options;
    options.connection_type = brpc::CONNECTION_TYPE_POOLED;
    options.connect_timeout_ms = m_impl->m_options.connectTimeoutMs;
    options.timeout_ms = m_impl->m_options.timeoutMs;
    options.max_retry = 0;
    if (entry->channel->Init(target.endpoint.c_str(), &options) != 0) {
        ERRLOG("无法初始化节点 v4 Channel: endpoint=%s", target.endpoint.c_str());
        return nullptr;
    }

    std::lock_guard<bthread::Mutex> lock(m_impl->m_mutex);
    return m_impl->m_channels.emplace(key, std::move(entry)).first->second;
}

void WorkerClient::ExecuteAsync(
    WorkerDispatchTarget target, execution_contract::ExecutionInvocation invocation,
    std::chrono::steady_clock::time_point deadline, execution_contract::ExecutionDone done
)
{
    if (!done) {
        throw std::invalid_argument("计算完成函数不得为空");
    }
    const auto deliver = [&done](ExecutionOutcome outcome) {
        auto completion = std::move(done);
        if (completion) {
            try {
                completion(std::move(outcome));
            } catch (...) {
                ERRLOG("Worker完成通知发生异常");
            }
        }
    };
    struct Call
    {
        std::shared_ptr<Impl> impl;
        std::shared_ptr<ChannelEntry> channel;
        WorkerDispatchTarget target;
        execution::v4::ExecuteRequest request;
        execution::v4::ExecuteResponse response;
        brpc::Controller controller;
        PluginSelection selection;
        PayloadSchema outputSchema;
        std::size_t maxResultBytes = 0;
        execution_contract::ExecutionDone done;

        void RemoveChannel()
        {
            std::lock_guard<bthread::Mutex> lock(impl->m_mutex);
            const auto found = impl->m_channels.find({target.endpoint, target.workerInstanceId});
            if (found != impl->m_channels.end() && found->second == channel) {
                impl->m_channels.erase(found);
            }
        }

        ExecutionOutcome Result()
        {
            if (controller.Failed()) {
                if (controller.ErrorCode() == static_cast<int>(brpc::ERPCTIMEDOUT)) {
                    return ExecutionOutcome::Failed(
                        ExecutionCode::kTimeout, "Worker RPC 超时：" + controller.ErrorText(), {}, std::nullopt, true
                    );
                }
                if (controller.ErrorCode() == brpc::EINTERNAL) {
                    return ExecutionOutcome::Failed(
                        ExecutionCode::kInternal, "RPC 服务内部错误", {}, std::nullopt, true
                    );
                }
                if (controller.ErrorCode() == brpc::EREQUEST) {
                    return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "RPC 服务拒绝请求");
                }
                if (controller.ErrorCode() == brpc::ELIMIT || controller.ErrorCode() == brpc::EOVERCROWDED) {
                    return ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "Worker RPC 容量已满");
                }
                RemoveChannel();
                return ExecutionOutcome::Failed(
                    ExecutionCode::kTransportFailure, controller.ErrorText(), {}, std::nullopt, true
                );
            }
            auto outcome = protocol::v4::ReadOutcome(
                std::move(response), request.request_id(), selection, outputSchema, maxResultBytes
            );
            const auto& receipt = outcome.Receipt();
            if (outcome.IsSucceeded() && (!receipt || receipt->pluginInstanceId != target.pluginInstanceId)) {
                return ExecutionOutcome::Failed(
                    ExecutionCode::kInstanceMismatch, "节点返回的插件实例与固定目的实例不一致", {}, std::nullopt, true
                );
            }
            if (outcome.Code() == ExecutionCode::kInstanceMismatch) {
                RemoveChannel();
            }
            return outcome;
        }

        void Complete()
        {
            auto outcome =
                ExecutionOutcome::Failed(ExecutionCode::kInternal, "无法处理Worker响应", {}, std::nullopt, true);
            try {
                outcome = Result();
            } catch (const std::exception& error) {
                ERRLOG("Worker响应转换异常：%s", error.what());
            } catch (...) {
                ERRLOG("Worker响应转换发生未知异常");
            }
            auto completion = std::move(done);
            try {
                completion(std::move(outcome));
            } catch (...) {
                ERRLOG("Worker完成通知发生异常");
            }
        }
    };
    struct Completion final : google::protobuf::Closure
    {
        explicit Completion(std::shared_ptr<Call> owner)
            : call(std::move(owner))
        {
        }
        void Run() override
        {
            const std::unique_ptr<Completion> self(this);
            call->Complete();
        }
        std::shared_ptr<Call> call;
    };

    std::shared_ptr<Call> call;
    std::unique_ptr<Completion> completion;
    try {
        const auto selection = execution_contract::MakePluginSelection(invocation);
        const auto* operation = FindPluginOperation(target.descriptor, invocation.request.operation);
        if (!MatchesPlugin(target.descriptor, selection) || !operation) {
            deliver(ExecutionOutcome::Rejected(ExecutionCode::kNotFound, "目标Worker不支持本次精确发布与操作合同"));
            return;
        }
        if (!IsValidUuid(target.workerInstanceId) || !IsValidUuid(target.pluginInstanceId) ||
            invocation.request.input.data.size() > target.descriptor.limits.maxInputBytes ||
            invocation.maxResultBytes == 0 || invocation.maxResultBytes > target.descriptor.limits.maxResultBytes) {
            deliver(ExecutionOutcome::Rejected(ExecutionCode::kInvalidArgument, "Worker请求实例、关联或字节预算无效"));
            return;
        }
        call = std::make_shared<Call>();
        call->impl = m_impl;
        call->channel = GetChannel(target);
        if (!call->channel) {
            deliver(ExecutionOutcome::Rejected(ExecutionCode::kTransportFailure, "无法初始化Worker通道"));
            return;
        }
        const auto remaining =
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
        if (remaining.count() <= 0) {
            deliver(ExecutionOutcome::Rejected(ExecutionCode::kTimeout, "请求期限已到，尚未向Worker发送"));
            return;
        }
        const auto budgetMs = std::min(remaining.count(), static_cast<std::int64_t>(m_impl->m_options.timeoutMs));
        invocation.remainingTimeoutMs = static_cast<std::uint64_t>(budgetMs);
        invocation.expectedPluginInstanceId = target.pluginInstanceId;
        call->selection = selection;
        call->outputSchema = operation->output;
        call->target = std::move(target);
        call->maxResultBytes = invocation.maxResultBytes;
        protocol::v4::WriteInvocation(std::move(invocation), call->target.workerInstanceId, &call->request);
        call->controller.set_timeout_ms(static_cast<int>(budgetMs));
        call->controller.set_max_retry(0);
        completion = std::make_unique<Completion>(call);
        call->done = std::move(done);
    } catch (const std::exception& error) {
        deliver(ExecutionOutcome::Rejected(ExecutionCode::kInternal, "无法发起Worker计算：" + std::string(error.what()))
        );
        return;
    }
    // 发起者与完成通知共享 Call，覆盖同步回调已经执行、CallMethod 尚未返回的尾部。
    node::v4::NodeExecutionService_Stub stub(call->channel->channel.get());
    stub.Execute(&call->controller, &call->request, &call->response, completion.release());
}

void WorkerClient::RemoveChannel(
    const std::shared_ptr<Impl>& impl, const WorkerDispatchTarget& target, const std::shared_ptr<ChannelEntry>& entry
)
{
    std::lock_guard<bthread::Mutex> lock(impl->m_mutex);
    const auto existingChannel = impl->m_channels.find({target.endpoint, target.workerInstanceId});
    if (existingChannel != impl->m_channels.end() && existingChannel->second == entry) {
        impl->m_channels.erase(existingChannel);
    }
}

bool WorkerClient::RemoveChannel(const WorkerDispatchTarget& target)
{
    std::lock_guard<bthread::Mutex> lock(m_impl->m_mutex);
    return m_impl->m_channels.erase({target.endpoint, target.workerInstanceId}) != 0;
}

std::size_t WorkerClient::ChannelCount() const
{
    std::lock_guard<bthread::Mutex> lock(m_impl->m_mutex);
    return m_impl->m_channels.size();
}

}  // namespace dcp
