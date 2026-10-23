
#include "NodeControlRpc.h"

#include <exception>
#include <iterator>
#include <mutex>
#include <stdexcept>
#include <utility>
#include <vector>

#include <brpc/closure_guard.h>
#include <butil/memory/scope_guard.h>

#include "NodeReportLimits.h"
#include "NodeService.h"
#include "dcp/ProtocolVersion.h"
#include "infra/identity/Uuid.h"
#include "infra/net/Endpoint.h"
#include "transport/ExecutionCodec.h"

namespace dcp {
namespace {
bool ValidateSession(const std::string& endpoint, const std::string& instanceId, std::string& error)
{
    if (!IsValidUuid(instanceId)) {
        error = "Worker 控制协议版本或实例身份无效";
        return false;
    }
    try {
        net::RequireFixed("Worker endpoint", endpoint);
        return true;
    } catch (const std::exception& exception) {
        error = exception.what();
        return false;
    }
}
}  // namespace

NodeControlRpc::NodeControlRpc(
    NodeService& workerService, NodeProbeFunction probeWorker, std::string controlInstanceId, ReportClock reportClock,
    std::shared_ptr<memory::MemoryBudget> memoryBudget
)
    : m_nodeService(workerService)
    , m_registration(workerService, std::move(probeWorker))
    , m_controlInstanceId(controlInstanceId.empty() ? GenerateUuidV4() : std::move(controlInstanceId))
    , m_reportClock(std::move(reportClock))
    , m_memoryBudget(std::move(memoryBudget))
{
    if (!m_reportClock) {
        throw std::invalid_argument("节点报告缺少单调时钟");
    }
}

void NodeControlRpc::RegisterWorker(
    const dcp::node::RegisterWorkerRequest& request, dcp::node::RegisterWorkerResponse* response
)
{
    response->set_success(false);
    response->set_protocol_version(protocol::kRpcVersion);
    if (request.protocol_version() != protocol::kRpcVersion) {
        response->set_message("Worker RPC 协议版本不匹配");
        return;
    }
    response->set_control_instance_id(m_controlInstanceId);
    std::string error;
    if (!ValidateSession(request.endpoint(), request.instance_id(), error) || request.capacity() == 0) {
        response->set_message(error.empty() ? "Worker 计算容量必须大于零" : error);
        return;
    }
    try {
        const auto result = m_registration.Register({request.endpoint(), request.instance_id(), request.capacity()});
        response->set_success(result.accepted);
        response->set_message(result.message);
    } catch (const std::exception& exception) {
        response->set_message("Worker 登记异常：" + std::string(exception.what()));
    } catch (...) {
        response->set_message("Worker 登记发生未知异常");
    }
}

void NodeControlRpc::WorkerHeartbeat(
    const dcp::node::WorkerHeartbeatRequest& request, dcp::node::WorkerHeartbeatResponse* response
)
{
    ExpireReports(m_reportClock());
    response->set_registered(false);
    std::string error;
    if (!ValidateSession(request.endpoint(), request.instance_id(), error)) {
        return;
    }
    response->set_registered(m_nodeService.TouchNode({request.endpoint(), request.instance_id()}));
}

void NodeControlRpc::DiscardReport(const NodeSessionIdentity& session)
{
    std::lock_guard<bthread::Mutex> lock(m_reportMutex);
    const auto found = m_reports.find(session.endpoint);
    if (found != m_reports.end() && found->second.report.session == session &&
        found->second.phase == PendingReport::Phase::kReceiving) {
        m_reportBytes -= found->second.encodedBytes;
        m_reports.erase(found);
    }
}

void NodeControlRpc::ExpireReports(std::chrono::steady_clock::time_point now)
{
    std::lock_guard<bthread::Mutex> lock(m_reportMutex);
    for (auto entry = m_reports.begin(); entry != m_reports.end();) {
        if (entry->second.phase == PendingReport::Phase::kReceiving && entry->second.deadline <= now) {
            m_reportBytes -= entry->second.encodedBytes;
            entry = m_reports.erase(entry);
        } else {
            ++entry;
        }
    }
}

void NodeControlRpc::ReleaseCommittedReport(const NodeSessionIdentity& session, std::uint64_t reportSequence)
{
    std::lock_guard<bthread::Mutex> lock(m_reportMutex);
    const auto found = m_reports.find(session.endpoint);
    if (found != m_reports.end() && found->second.report.session == session &&
        found->second.report.reportSequence == reportSequence &&
        found->second.phase == PendingReport::Phase::kCommitting) {
        m_reportBytes -= found->second.encodedBytes;
        m_reports.erase(found);
    }
}

void NodeControlRpc::ReportPluginsChunk(
    const dcp::node::ReportPluginsChunkRequest& request, dcp::node::ReportPluginsChunkResponse* response
)
{
    response->set_success(false);
    response->set_committed(false);
    const auto receivedAt = m_reportClock();
    std::string error;
    const auto chunkSize = static_cast<std::size_t>(request.plugins_size());
    const auto encodedBytes = request.ByteSizeLong();
    if (!ValidateSession(request.endpoint(), request.instance_id(), error) ||
        request.total_plugins() > kMaxReportedPluginInstances || request.report_sequence() == 0 ||
        encodedBytes > kNodeReportChunkBytes || request.offset() > request.total_plugins() ||
        chunkSize > request.total_plugins() - request.offset() ||
        request.finish() != (request.offset() + chunkSize == request.total_plugins()) ||
        (!request.finish() && chunkSize == 0)) {
        response->set_message(error.empty() ? "插件报告块长度、总数、偏移、结束标记或源序号无效" : error);
        return;
    }
    const NodeSessionIdentity session{request.endpoint(), request.instance_id()};
    try {
        if (!m_nodeService.IsCurrent(session)) {
            response->set_message("插件报告不属于当前在线节点实例");
            return;
        }
        ExpireReports(receivedAt);
        memory::MemoryLease decodedMemory;
        if (m_memoryBudget) {
            // 覆盖解码对象、字符串容量、暂存vector增长及字段校验短时副本；框架原始正文仍归框架持有。
            const auto envelope = encodedBytes * 16 + chunkSize * sizeof(PluginInstanceAdvertisement) * 2;
            auto acquired = m_memoryBudget->TryAcquire(envelope);
            if (!acquired) {
                response->set_message("插件报告接收的进程内存预算不足");
                return;
            }
            decodedMemory = std::move(*acquired);
        }
        std::vector<PluginInstanceAdvertisement> decoded;
        decoded.reserve(chunkSize);
        for (const auto& source : request.plugins()) {
            auto instance = protocol::ReadInstanceAdvertisement(source, error);
            if (!instance) {
                response->set_message(error);
                return;
            }
            decoded.push_back(std::move(*instance));
        }
        NodePluginReport report;
        {
            std::lock_guard<bthread::Mutex> lock(m_reportMutex);
            // 复制块期间可能换代；失效通知也在此同步边界清理，不能在通知完成后重新暂存旧实例。
            if (!m_nodeService.IsCurrent(session)) {
                response->set_message("插件报告接收期间节点已失租或换代");
                return;
            }
            // 时钟必须在块复制及同步等待后重采样，不能用进入回调时的旧时间放行过期块。
            const auto now = m_reportClock();
            auto found = m_reports.find(session.endpoint);
            if (found != m_reports.end() && found->second.phase == PendingReport::Phase::kCommitting) {
                response->set_message("该节点的完整报告仍在提交");
                return;
            }
            if (request.offset() == 0) {
                if (found != m_reports.end() && found->second.report.session == session &&
                    request.report_sequence() <= found->second.report.reportSequence) {
                    response->set_message("插件报告首块重复或源序号已过期");
                    return;
                }
                if (found == m_reports.end() && m_reports.size() >= kMaxPendingNodeReports) {
                    response->set_message("未完成插件报告数量已满");
                    return;
                }
                const auto replacedBytes = found == m_reports.end() ? 0 : found->second.encodedBytes;
                if (encodedBytes > kMaxPendingNodeReportBytes - (m_reportBytes - replacedBytes)) {
                    response->set_message("未完成插件报告字节预算不足");
                    return;
                }
                PendingReport pending;
                pending.report.session = session;
                pending.report.reportSequence = request.report_sequence();
                pending.total = request.total_plugins();
                pending.deadline = receivedAt + kNodeReportReceiveTimeout;
                if (found == m_reports.end()) {
                    found = m_reports.emplace(session.endpoint, std::move(pending)).first;
                } else {
                    // 默认成员赋值先替换内存租约；先移出旧值，保证旧正文先于其租约销毁。
                    auto replaced = std::move(found->second);
                    found->second = std::move(pending);
                    m_reportBytes -= replaced.encodedBytes;
                }
            }
            if (found == m_reports.end() || found->second.report.session != session ||
                found->second.report.reportSequence != request.report_sequence() ||
                found->second.total != request.total_plugins() ||
                found->second.report.instances.size() != request.offset() || found->second.deadline <= now) {
                response->set_message("插件报告块缺失、错序、声明不一致或接收已超期");
                return;
            }
            auto& pending = found->second;
            if (encodedBytes > kMaxPendingNodeReportBytes - m_reportBytes) {
                response->set_message("未完成插件报告字节预算不足");
                return;
            }
            const auto previousSize = pending.report.instances.size();
            pending.report.instances.insert(
                pending.report.instances.end(), std::make_move_iterator(decoded.begin()),
                std::make_move_iterator(decoded.end())
            );
            // 失败分配仍由当前块的租约覆盖，不能把未接纳块的预留留在已有报告中。
            if (!pending.memory.Merge(std::move(decodedMemory))) {
                pending.report.instances.resize(previousSize);
                response->set_message("插件报告内存预留不能归入当前报告");
                return;
            }
            pending.encodedBytes += encodedBytes;
            m_reportBytes += encodedBytes;
            if (!request.finish()) {
                response->set_success(true);
                return;
            }
            report.session = pending.report.session;
            report.reportSequence = pending.report.reportSequence;
            report.instances = std::move(pending.report.instances);
            pending.phase = PendingReport::Phase::kCommitting;
        }
        // 完整报告移出暂存锁后才调用目录；目录校验和源序号 fencing 再决定是否一次提交。
        const auto result = [&] {
            // 先声明守卫，确保正常或异常退出时都先释放正文，再归还接收和提交共用的额度。
            auto release = butil::MakeScopeGuard([&] { ReleaseCommittedReport(session, request.report_sequence()); });
            auto committingReport = std::move(report);
            return m_nodeService.ApplyReleaseReport(committingReport);
        }();
        response->set_success(result.accepted);
        response->set_committed(result.accepted);
        response->set_message(result.message);
    } catch (const std::exception& exception) {
        response->set_message("插件报告异常：" + std::string(exception.what()));
    } catch (...) {
        response->set_message("插件报告发生未知异常");
    }
}

void NodeControlRpc::RegisterWorker(
    google::protobuf::RpcController*, const dcp::node::RegisterWorkerRequest* request,
    dcp::node::RegisterWorkerResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard doneGuard(done);
    RegisterWorker(*request, response);
}

void NodeControlRpc::WorkerHeartbeat(
    google::protobuf::RpcController*, const dcp::node::WorkerHeartbeatRequest* request,
    dcp::node::WorkerHeartbeatResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard doneGuard(done);
    WorkerHeartbeat(*request, response);
}

void NodeControlRpc::ReportPluginsChunk(
    google::protobuf::RpcController*, const dcp::node::ReportPluginsChunkRequest* request,
    dcp::node::ReportPluginsChunkResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard doneGuard(done);
    ReportPluginsChunk(*request, response);
}
}  // namespace dcp
