/**
 * @file WorkerComponent.cpp
 * @brief Worker 组件实现
 */

#include "WorkerComponent.h"
#include <optional>

#include <memory>
#include <brpc/controller.h>
#include <bthread/bthread.h>

#include "PluginManager/PluginRegService.h"
#include "Config/AppConfig.h"
#include "plugins/PluginConstants.h"
#include "Log/Log.h"

#include <nlohmann/json.hpp>

namespace dcp {

namespace {
/// 健康探测周期（层 3）
constexpr int64_t kHealthProbeIntervalUs = 30 * 1000 * 1000LL;  // 30s
/// 健康探测 RPC 超时
constexpr int kHealthCheckRpcTimeoutMs = 1000;
}  // namespace

WorkerComponent::WorkerComponent()
    : m_registry(std::make_unique<PluginRegistry>())
    , m_regService(std::make_unique<PluginRegService>(m_registry.get()))
{
}

WorkerComponent::~WorkerComponent()
{
    // 兜底：确保健康探测 bthread 在成员析构前退出，避免 UAF
    StopHealthProbe();
    if (m_db) {
        sqlite3_close(m_db);
        m_db = nullptr;
    }
}

// ========== 查询 ==========

bool WorkerComponent::HasPlugin(const std::string& pluginId) const
{
    return m_registry->FindPort(pluginId).has_value();
}

std::vector<std::string> WorkerComponent::ListPlugins() const
{
    std::vector<std::string> result;
    for (const auto& route : m_registry->ListAll()) {
        result.push_back(route.pluginId);
    }
    return result;
}

std::vector<PluginMeta> WorkerComponent::ListPluginMetas() const
{
    // TODO(Phase 4): 从 SQLite 查询聚合返回
    return {};
}

size_t WorkerComponent::GetPluginCount() const
{
    return m_registry->Count();
}

std::optional<std::string> WorkerComponent::FindPluginByFunction(const std::string& function) const
{
    return m_registry->FindPluginByFunction(function);
}

std::optional<std::string> WorkerComponent::FindPluginIdById(int id) const
{
    // TODO(Phase 4): 从 PluginRegistry 的 id 索引或 SQLite 查询
    (void)id;
    return std::nullopt;
}

// ========== PluginRuntime 接口 ==========

bool WorkerComponent::Execute(const dcp::plugin::v1::PluginExecuteRequest* request,
                               dcp::plugin::v1::PluginExecuteResponse* response)
{
    if (!request) {
        ERRLOG("WorkerComponent::Execute: null request");
        return false;
    }
    if (!response) {
        ERRLOG("WorkerComponent::Execute: null response");
        return false;
    }

    // 路由优先级：id ≥ 0 > plugin_id 非空 > 参数缺失错误
    std::string pluginId;
    if (request->id() >= 0) {
        auto found = FindPluginIdById(request->id());
        if (!found.has_value()) {
            response->set_code(kPluginErrorUnknownAlgorithm);
            response->set_message("no plugin found for id: " + std::to_string(request->id()));
            return false;
        }
        pluginId = *found;
    } else if (!request->plugin_id().empty()) {
        if (!HasPlugin(request->plugin_id())) {
            response->set_code(kPluginErrorUnknownAlgorithm);
            response->set_message("no plugin found for plugin_id: " + request->plugin_id());
            return false;
        }
        pluginId = request->plugin_id();
    } else {
        response->set_code(kPluginErrorMissingParam);
        response->set_message("id/plugin_id required");
        return false;
    }

    return ExecuteByPluginId(pluginId, *request, response);
}

std::vector<std::string> WorkerComponent::ListAlgorithms() const
{
    std::vector<std::string> result;
    for (const auto& route : m_registry->ListAll()) {
        result.insert(result.end(), route.functions.begin(), route.functions.end());
    }
    return result;
}

void WorkerComponent::StopAll()
{
    StopHealthProbe();
    m_registry->Clear();
    std::lock_guard<bthread::Mutex> lock(m_channelMutex);
    m_channels.clear();
}

// ========== 失效插件驱逐（层 2 / 层 3 共用） ==========

bool WorkerComponent::EvictPlugin(const std::string& pluginId, const char* reason)
{
    // 先取 port 用于清理 Channel；Unregister 返回 false 表示路由本就不存在（并发已被清）
    auto port = m_registry->FindPort(pluginId);
    bool removed = m_registry->Unregister(pluginId);
    if (removed) {
        DeletePlugin(pluginId);
        if (port.has_value()) {
            RemoveChannel(*port);
        }
        WARNLOG("WorkerComponent: plugin evicted — plugin_id=%s reason=%s",
                pluginId.c_str(), reason);
        // 通知 WorkerApp 算法列表变更，上报 Master 从 ListAlgorithms 移除
        if (m_regService) {
            m_regService->NotifyAlgorithmsChanged();
        }
    }
    return removed;
}

void WorkerComponent::RemoveChannel(int port)
{
    std::lock_guard<bthread::Mutex> lock(m_channelMutex);
    m_channels.erase(port);
}

// ========== 健康探测（层 3） ==========

void WorkerComponent::StartHealthProbe()
{
    bool expected = false;
    if (!m_healthProbeRunning.compare_exchange_strong(expected, true)) {
        return;  // 已启动
    }
    if (bthread_start_background(&m_healthProbeBthread, nullptr,
                                 &WorkerComponent::HealthProbeRoutine, this) != 0) {
        m_healthProbeRunning.store(false);
        ERRLOG("WorkerComponent: failed to start health probe bthread");
    } else {
        m_healthProbeStarted = true;
    }
}

void WorkerComponent::StopHealthProbe()
{
    m_healthProbeRunning.store(false);
    if (m_healthProbeStarted) {
        bthread_join(m_healthProbeBthread, nullptr);
        m_healthProbeStarted = false;
    }
}

void* WorkerComponent::HealthProbeRoutine(void* arg)
{
    auto* self = static_cast<WorkerComponent*>(arg);
    while (self->m_healthProbeRunning.load(std::memory_order_acquire)) {
        // 每轮先快照所有路由（ListAll 内部加锁拷贝），避免持锁发 RPC
        auto routes = self->m_registry->ListAll();
        for (const auto& route : routes) {
            if (!self->m_healthProbeRunning.load(std::memory_order_acquire)) {
                break;
            }
            // 复用 GetOrCreateChannel 拿到该 port 的 stub（若无则建临时 Channel）
            auto entry = self->GetOrCreateChannel(route.port);
            if (!entry || !entry->stub) {
                self->EvictPlugin(route.pluginId, "health probe: no channel");
                continue;
            }
            dcp::plugin::v1::PluginHealthCheckRequest hcReq;
            dcp::plugin::v1::PluginHealthCheckResponse hcResp;
            brpc::Controller cntl;
            cntl.set_timeout_ms(kHealthCheckRpcTimeoutMs);
            entry->stub->HealthCheck(&cntl, &hcReq, &hcResp, nullptr);
            if (cntl.Failed() || hcResp.code() != 0) {
                self->EvictPlugin(route.pluginId,
                                  cntl.Failed() ? "health probe: rpc failed"
                                                : "health probe: unhealthy");
            }
        }
        // 分段 sleep 以便及时响应停止标志
        for (int i = 0; i < 30 && self->m_healthProbeRunning.load(std::memory_order_acquire); ++i) {
            bthread_usleep(kHealthProbeIntervalUs / 30);
        }
    }
    return nullptr;
}

// ========== 内部执行 ==========

bool WorkerComponent::ExecuteByPluginId(const std::string& pluginId,
                                         const dcp::plugin::v1::PluginExecuteRequest& request,
                                         dcp::plugin::v1::PluginExecuteResponse* response)
{
    // ① 查找路由
    auto port = m_registry->FindPort(pluginId);
    if (!port.has_value()) {
        response->set_code(kPluginErrorUnknownAlgorithm);
        response->set_message("plugin not registered: " + pluginId);
        ERRLOG("WorkerComponent::Execute: plugin_id '%s' not found", pluginId.c_str());
        return false;
    }

    // ② 获取或创建 Channel
    auto entry = GetOrCreateChannel(*port);
    if (!entry || !entry->stub) {
        response->set_code(kPluginErrorTransportError);
        response->set_message("failed to create channel to port " + std::to_string(*port));
        return false;
    }

    // ③ 构造请求，保留原始 request_id 与超时
    dcp::plugin::v1::PluginExecuteRequest execRequest;
    execRequest.set_algorithm(request.algorithm());
    execRequest.set_payload_json(request.payload_json());
    execRequest.set_plugin_id(pluginId);
    execRequest.set_request_id(request.request_id());
    execRequest.set_timeout_ms(request.timeout_ms() > 0 ? request.timeout_ms()
                                                        : static_cast<int32_t>(kDefaultPluginTimeoutMs));

    INFOLOG("WorkerComponent::Execute: plugin_id=%s function=%s payload_len=%zu",
            pluginId.c_str(), request.algorithm().c_str(), request.payload_json().size());

    // ④ 执行 RPC
    brpc::Controller cntl;
    cntl.set_timeout_ms(execRequest.timeout_ms());
    entry->stub->Execute(&cntl, &execRequest, response, nullptr);

    if (cntl.Failed()) {
        WARNLOG("WorkerComponent: RPC failed — plugin=%s function=%s port=%d error=%s",
                pluginId.c_str(), request.algorithm().c_str(), *port, cntl.ErrorText().c_str());
        // 层 2：传输失败大概率是插件进程已死（崩溃且未重注册）。
        // 惰性清除死路由，避免后续调度持续命中死 port；清后触发算法变更上报 Master。
        EvictPlugin(pluginId, "execute transport failure");
        response->set_code(kPluginErrorTransportError);
        response->set_message(std::string("RPC failed: ") + cntl.ErrorText());
        return false;
    }

    return true;
}

// ========== 插件管理服务访问 ==========

PluginRegService* WorkerComponent::GetRegService()
{
    return m_regService.get();
}

// ========== SQLite 插件元数据 ==========

bool WorkerComponent::InitDatabase()
{
    int rc = sqlite3_open("plugins.db", &m_db);
    if (rc != SQLITE_OK) {
        ERRLOG("WorkerComponent: failed to open plugins.db: %s", sqlite3_errmsg(m_db));
        sqlite3_close(m_db);
        m_db = nullptr;
        return false;
    }

    const char* sql = "CREATE TABLE IF NOT EXISTS plugins ("
                      "plugin_id TEXT PRIMARY KEY,"
                      "port INTEGER NOT NULL,"
                      "plugin_version TEXT NOT NULL DEFAULT '1.0',"
                      "catalog_id INTEGER NOT NULL DEFAULT -1,"
                      "model_info_json TEXT NOT NULL DEFAULT '',"
                      "algorithms TEXT NOT NULL DEFAULT '[]',"
                      "updated_at TEXT NOT NULL DEFAULT (datetime('now')))";

    char* errMsg = nullptr;
    rc = sqlite3_exec(m_db, sql, nullptr, nullptr, &errMsg);
    if (rc != SQLITE_OK) {
        ERRLOG("WorkerComponent: failed to create plugins table: %s", errMsg);
        sqlite3_free(errMsg);
        return false;
    }

    INFOLOG("WorkerComponent: SQLite plugins.db initialized");
    return true;
}

void WorkerComponent::SavePlugin(const std::string& pluginId, int port,
                                  const std::string& version, int catalogId,
                                  const std::string& modelInfoJson,
                                  const std::vector<std::string>& algorithms)
{
    if (!m_db) return;

    // algorithms → JSON array string
    std::string algoJson = "[";
    for (size_t i = 0; i < algorithms.size(); ++i) {
        if (i > 0) algoJson += ",";
        algoJson += "\"" + algorithms[i] + "\"";
    }
    algoJson += "]";

    const char* sql = "INSERT OR REPLACE INTO plugins "
                      "(plugin_id, port, plugin_version, catalog_id, model_info_json, algorithms, updated_at) "
                      "VALUES (?, ?, ?, ?, ?, ?, datetime('now'))";

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, sql, -1, &stmt, nullptr) != SQLITE_OK) {
        ERRLOG("WorkerComponent: SavePlugin prepare failed: %s", sqlite3_errmsg(m_db));
        return;
    }
    sqlite3_bind_text(stmt, 1, pluginId.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(stmt, 2, port);
    sqlite3_bind_text(stmt, 3, version.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(stmt, 4, catalogId);
    sqlite3_bind_text(stmt, 5, modelInfoJson.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 6, algoJson.c_str(), -1, SQLITE_TRANSIENT);

    if (sqlite3_step(stmt) != SQLITE_DONE) {
        ERRLOG("WorkerComponent: SavePlugin failed: %s", sqlite3_errmsg(m_db));
    } else {
        INFOLOG("WorkerComponent: plugin saved to SQLite: plugin_id=%s", pluginId.c_str());
    }
    sqlite3_finalize(stmt);
}

void WorkerComponent::DeletePlugin(const std::string& pluginId)
{
    if (!m_db) return;

    const char* sql = "DELETE FROM plugins WHERE plugin_id = ?";
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, sql, -1, &stmt, nullptr) != SQLITE_OK) {
        ERRLOG("WorkerComponent: DeletePlugin prepare failed: %s", sqlite3_errmsg(m_db));
        return;
    }
    sqlite3_bind_text(stmt, 1, pluginId.c_str(), -1, SQLITE_TRANSIENT);

    if (sqlite3_step(stmt) != SQLITE_DONE) {
        ERRLOG("WorkerComponent: DeletePlugin failed: %s", sqlite3_errmsg(m_db));
    }
    sqlite3_finalize(stmt);
}

std::vector<dcp::v1::PluginInfo> WorkerComponent::GetPluginsInfo() const
{
    std::vector<dcp::v1::PluginInfo> result;
    if (!m_db) return result;

    const char* sql = "SELECT plugin_id, port, plugin_version, catalog_id, model_info_json, algorithms "
                      "FROM plugins";

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, sql, -1, &stmt, nullptr) != SQLITE_OK) {
        ERRLOG("WorkerComponent: GetPluginsInfo prepare failed: %s", sqlite3_errmsg(m_db));
        return result;
    }

    while (sqlite3_step(stmt) == SQLITE_ROW) {
        dcp::v1::PluginInfo pluginInfo;
        pluginInfo.set_plugin_id(reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0)));
        pluginInfo.set_port(sqlite3_column_int(stmt, 1));
        pluginInfo.set_plugin_version(reinterpret_cast<const char*>(sqlite3_column_text(stmt, 2)));
        pluginInfo.set_catalog_id(sqlite3_column_int(stmt, 3));
        pluginInfo.set_model_info(reinterpret_cast<const char*>(sqlite3_column_text(stmt, 4)));

        std::string algoJson(reinterpret_cast<const char*>(sqlite3_column_text(stmt, 5)));
        nlohmann::json algoList = nlohmann::json::parse(algoJson);
        if (algoList.is_array()) {
            for (const auto& algo : algoList) {
                pluginInfo.add_algorithms(algo.get<std::string>());
            }
        }

        result.push_back(std::move(pluginInfo));
    }
    sqlite3_finalize(stmt);
    return result;
}

// ========== Channel 池 ==========

std::shared_ptr<WorkerComponent::ChannelEntry> WorkerComponent::GetOrCreateChannel(int port)
{
    std::lock_guard<bthread::Mutex> lock(m_channelMutex);

    auto it = m_channels.find(port);
    if (it != m_channels.end()) {
        return it->second;
    }

    // 新建 Channel
    auto entry = std::make_shared<ChannelEntry>();

    std::string endpoint = "127.0.0.1:" + std::to_string(port);

    brpc::ChannelOptions options;
    options.protocol = kBrpcProtocol;
    options.connect_timeout_ms = 3000;
    options.timeout_ms = kDefaultPluginTimeoutMs;
    options.max_retry = 0;

    if (entry->channel.Init(endpoint.c_str(), &options) != 0) {
        ERRLOG("WorkerComponent: failed to init channel to %s", endpoint.c_str());
        return nullptr;
    }

    entry->stub = std::make_unique<dcp::plugin::v1::PluginRuntimeService_Stub>(&entry->channel);
    m_channels[port] = entry;

    INFOLOG("WorkerComponent: channel created to 127.0.0.1:%d", port);
    return entry;
}

}  // namespace dcp
