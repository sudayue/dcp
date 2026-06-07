/**
 * @file WorkerServiceImpl.cpp
 * @brief Worker 端 RPC 服务实现文件
 *
 * 实现 WorkerService 接口，处理 Master 下发的作业执行请求。
 * ExecuteJob 将 ExecuteJobRequest.payload(Any) 透传到 PluginExecuteRequest.payload(Any)，
 * 调用 PluginRuntime::Execute 后将 PluginExecuteResponse.result(Any) 中的 AlgorithmResult
 * 转换并打包到 ExecuteJobResponse.result(Any)。
 */

#include "WorkerServiceImpl.h"

#include <brpc/closure_guard.h>
#include "plugin/PluginConstants.h"
#include "utils/log.h"

namespace dcp {

/**
 * @brief 构造函数实现
 *
 * 初始化成员变量，记录创建日志。
 */
WorkerServiceImpl::WorkerServiceImpl(PluginRuntime* pluginRuntime)
    : m_pluginRuntime(pluginRuntime) {
    INFOLOG("WorkerServiceImpl created");
}

/**
 * @brief 析构函数实现
 *
 * 使用默认析构，成员变量均为非拥有指针，无需手动释放。
 */
WorkerServiceImpl::~WorkerServiceImpl() = default;

/**
 * @brief 执行作业
 *
 * 作业执行流程：
 * 1. 使用 ClosureGuard 确保 done 回调在方法返回时被调用
 * 2. 检查 PluginRuntime 是否已初始化
 * 3. 按 algorithm 查找插件，未找到返回 404
 * 4. 将 ExecuteJobRequest.payload 透传到 PluginExecuteRequest
 * 5. 调用 PluginRuntime::Execute 获取 PluginExecuteResponse
 * 6. 将 AlgorithmResult 透传到 ExecuteJobResponse
 *
 * @param controller RPC 控制器（未使用）
 * @param request 作业执行请求
 * @param response 作业执行响应
 * @param done 异步回调
 *
 * @note ClosureGuard 在析构时自动调用 done，确保 RPC 完成
 */
void WorkerServiceImpl::ExecuteJob(google::protobuf::RpcController* controller,
                                   const dcp::v1::ExecuteJobRequest* request,
                                   dcp::v1::ExecuteJobResponse* response,
                                   google::protobuf::Closure* done) {
    (void)controller;
    brpc::ClosureGuard guard(done);

    if (m_pluginRuntime == nullptr) {
        ERRLOG("PluginRuntime not initialized");
        response->set_code(kPluginErrorInternal);
        response->set_message("plugin runtime not initialized");
        return;
    }

    const std::string& algorithm = request->algorithm();

    // 构造 PluginExecuteRequest：透传 payload_json 和上下文参数
    dcp::plugin::v1::PluginExecuteRequest execRequest;
    execRequest.set_request_id(request->job_id());
    execRequest.set_algorithm(algorithm);
    execRequest.set_payload_json(request->payload_json());
    execRequest.set_plugin_id(request->plugin_id());

    INFOLOG("WorkerServiceImpl::ExecuteJob: job=%s plugin_id=%s algorithm=%s",
            request->job_id().c_str(), request->plugin_id().c_str(), algorithm.c_str());

    dcp::plugin::v1::PluginExecuteResponse execResponse;
    if (!m_pluginRuntime->Execute(&execRequest, &execResponse)) {
        ERRLOG("Plugin transport failed: algorithm=%s, msg=%s",
               algorithm.c_str(), execResponse.message().c_str());
        response->set_code(execResponse.code() == 0 ? 500 : execResponse.code());
        response->set_message(execResponse.message().empty() ? "plugin runtime unavailable" : execResponse.message());
        return;
    }

    if (execResponse.code() != 0) {
        ERRLOG("Plugin returned business error: algorithm=%s, code=%d, msg=%s",
               algorithm.c_str(), execResponse.code(), execResponse.message().c_str());
        response->set_code(execResponse.code());
        response->set_message(execResponse.message());
        return;
    }

    // 结果直接透传
    response->mutable_result()->CopyFrom(execResponse.result());

    response->set_code(0);
    response->set_message(execResponse.message().empty() ? "ok" : execResponse.message());
}

// ========== 插件管理 ==========

void WorkerServiceImpl::LoadPlugin(
    google::protobuf::RpcController* /*controller*/,
    const dcp::v1::LoadPluginRequest* request,
    dcp::v1::LoadPluginResponse* response,
    google::protobuf::Closure* done) {

    brpc::ClosureGuard guard(done);

    if (!m_pluginRuntime) {
        response->set_code(kPluginErrorInternal);
        response->set_message("plugin runtime not initialized");
        return;
    }

    // Master 已完成 zip 解压和 plugin.yaml 生成，Worker 只需从目录加载
    PluginInfo loadedInfo;
    if (!m_pluginRuntime->LoadPlugin(request->plugin_zip_path(), &loadedInfo)) {
        response->set_code(kPluginErrorRegistrationFailure);
        response->set_message("failed to load plugin (already loaded or incompatible)");
        return;
    }

    // 通知 WorkerApp 重注册
    if (m_onPluginsChanged) {
        m_onPluginsChanged();
    }

    response->set_code(0);
    response->set_message("ok");
    response->set_plugin_id(loadedInfo.pluginId);
    for (const auto& algo : loadedInfo.algorithms) {
        response->add_algorithms(algo);
    }
}

void WorkerServiceImpl::UnloadPlugin(
    google::protobuf::RpcController* /*controller*/,
    const dcp::v1::UnloadPluginRequest* request,
    dcp::v1::UnloadPluginResponse* response,
    google::protobuf::Closure* done) {

    brpc::ClosureGuard guard(done);

    if (!m_pluginRuntime) {
        response->set_code(kPluginErrorInternal);
        response->set_message("plugin runtime not initialized");
        return;
    }

    if (!m_pluginRuntime->UnloadPlugin(request->plugin_id())) {
        response->set_code(kPluginErrorPluginNotFound);
        response->set_message("plugin not found: " + request->plugin_id());
        return;
    }

    // 通知 WorkerApp 重注册
    if (m_onPluginsChanged) {
        m_onPluginsChanged();
    }

    response->set_code(0);
    response->set_message("ok");
}

void WorkerServiceImpl::ListPlugins(
    google::protobuf::RpcController* /*controller*/,
    const dcp::v1::ListPluginsRequest* /*request*/,
    dcp::v1::ListPluginsResponse* response,
    google::protobuf::Closure* done) {

    brpc::ClosureGuard guard(done);

    response->set_code(0);
    response->set_message("ok");

    if (m_pluginRuntime) {
        auto pluginInfos = m_pluginRuntime->ListLoadedPlugins();
        for (const auto& info : pluginInfos) {
            auto* pbInfo = response->add_plugins();
            pbInfo->set_plugin_id(info.pluginId);
            pbInfo->set_plugin_version(info.pluginVersion);
            pbInfo->set_display_name(info.displayName);
            for (const auto& algo : info.algorithms) {
                pbInfo->add_algorithms(algo);
            }
        }
    }
}

}  // namespace dcp
