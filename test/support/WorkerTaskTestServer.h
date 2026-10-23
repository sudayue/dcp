/** @brief 可配置的真实 RPC 测试服务，验证客户端资源所有权和错误分类。 */
#ifndef DCP_TEST_SUPPORT_WORKER_TEST_SERVER_H
#define DCP_TEST_SUPPORT_WORKER_TEST_SERVER_H

#include <atomic>
#include <chrono>
#include <filesystem>
#include <future>
#include <memory>
#include <string>

#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/server.h>
#include <bthread/bthread.h>

#include "ExecutionFixture.h"
#include "ScopeExit.h"
#include "contracts/PluginRegistration.h"
#include "dcp/ProtocolVersion.h"
#include "infra/identity/Uuid.h"
#include "node_execution.pb.h"
#include "support/ExecutionResultTestSupport.h"
#include "task_lifecycle.pb.h"
#include "transport/ExecutionCodec.h"
#include "transport/TaskStream.h"

namespace dcp::test {
class WorkerTaskTestServer final : public dcp::node::NodeExecutionService
{
public:
    ~WorkerTaskTestServer() override { Stop(); }
    void WorkerProbe(
        google::protobuf::RpcController*, const dcp::node::WorkerProbeRequest*,
        dcp::node::WorkerProbeResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        response->set_protocol_version(protocol::kRpcVersion);
        response->set_instance_id(instanceId);
        response->set_capacity(4);
    }
    void PublishTask(
        google::protobuf::RpcController* raw, const dcp::task::TaskAssignment* request,
        dcp::task::BoundTaskResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        ++calls;
        auto* controller = static_cast<brpc::Controller*>(raw);
        std::string error;
        const auto metadata = protocol::ReadAssignment(*request, error);
        if (!metadata) {
            controller->SetFailed(error);
            return;
        }
        lastOperation = metadata->selection.operation;
        lastRequestId = metadata->requestId;
        if (release.valid()) {
            entered.set_value();
            if (release.wait_for(std::chrono::seconds(3)) != std::future_status::ready) {
                controller->SetFailed("测试发布门闩未在期限内放行");
                return;
            }
        }
        if (delay > 0) {
            bthread_usleep(static_cast<long long>(delay) * 1000);
        }
        if (rpcError != 0) {
            controller->SetFailed(rpcError, "模拟 RPC 失败");
            return;
        }
        TaskStreamContract contract;
        contract.request.requestId = wrongRequestId ? "other-request" : metadata->requestId;
        contract.selection = metadata->selection;
        contract.inputEncoding = advertisement.contract.operations.front().inputEncoding;
        contract.outputEncoding = advertisement.contract.operations.front().outputEncoding;
        contract.pluginInstanceId = instanceId;
        contract.request.inputSize =
            TaskStream::ReadInputSize(*controller, advertisement.publishedLimits.maxInputBytes, error);
        if (!contract.request.inputSize) {
            controller->SetFailed(error);
            return;
        }
        contract.request.maxInputSize = advertisement.publishedLimits.maxInputBytes;
        contract.request.maxResultSize = advertisement.publishedLimits.maxResultBytes;
        contract.request.deadline =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(request->remaining_timeout());
        const execution_contract::ExecutionReceipt receipt{
            metadata->selection.release, metadata->selection.operation, instanceId
        };
        TaskStreamExecutorCallbacks callbacks;
        callbacks.execute = [this, receipt](TaskRequest input, TaskDone complete) {
            auto bytes = std::move(input.input).TakeBytes(advertisement.publishedLimits.maxInputBytes);
            if (auto* failure = std::get_if<storage::FileFailure>(&bytes)) {
                complete(TaskOutcome::Failed(execution_contract::ExecutionCode::kInternal, failure->message));
                return;
            }
            lastInput = std::get<std::string>(std::move(bytes));
            if (code == execution_contract::ExecutionCode::kSucceeded) {
                complete(TaskOutcome::Succeeded(
                    advertisement.contract.operations.front().outputEncoding, payload::Payload(lastInput), "计算完成",
                    receipt
                ));
            } else {
                complete(
                    {execution_contract::ExecutionFailure{
                         code, diagnostics, externalCode,
                         mayContinue ? execution_contract::ExecutionFact::kMayContinue
                                     : execution_contract::ExecutionFact::kUnspecified
                     },
                     "模拟算法错误"}
                );
            }
        };
        const auto session = m_streams->Accept(*controller, std::move(contract), std::move(callbacks));

        if (session) {
            response->set_remaining_timeout(request->remaining_timeout());
        } else {
            response->mutable_error()->set_code(dcp::execution::ExecutionError::UNAVAILABLE);
        }
    }
    bool Start()
    {
        m_directory = std::filesystem::temp_directory_path() / ("dcp-worker-client-" + GenerateUuidV4());
        storage::FileStoreOptions options;
        options.directory = m_directory;
        options.minFreeSize = 0;
        m_files = std::make_shared<storage::FileStore>(options);
        m_streams = std::make_unique<TaskStream>(TaskStreamOptions{m_files});
        return m_server.AddService(this, brpc::SERVER_DOESNT_OWN_SERVICE) == 0 &&
               m_server.Start("127.0.0.1:0", nullptr) == 0;
    }
    void Stop()
    {
        if (m_streams) {
            m_streams->Close();
        }
        m_server.Stop(0);
        m_server.Join();
        if (m_streams) {
            RequireTestDrain(m_streams->WaitDrained(std::chrono::seconds(3)), "WorkerTaskTestServer 接收/完成尾部");
        }
        m_streams.reset();
        m_files.reset();
        std::filesystem::remove_all(m_directory);
    }
    std::string Endpoint() const { return "127.0.0.1:" + std::to_string(m_server.listen_address().port); }

    PluginAdvertisement advertisement = TestDescriptor();
    std::string instanceId = kTestInstanceId;
    std::atomic<int> calls{0};
    int rpcError = 0;
    int delay = 0;
    execution_contract::ExecutionCode code = execution_contract::ExecutionCode::kSucceeded;
    std::string diagnostics;
    std::optional<int> externalCode;
    bool mayContinue = false;
    bool wrongRequestId = false;
    std::shared_future<void> release;
    std::promise<void> entered;
    std::string lastInput;
    std::string lastOperation;
    std::string lastRequestId;

private:
    std::filesystem::path m_directory;
    std::shared_ptr<storage::FileStore> m_files;
    std::unique_ptr<TaskStream> m_streams;
    brpc::Server m_server;
};
}  // namespace dcp::test
#endif  // DCP_TEST_SUPPORT_WORKER_TEST_SERVER_H
