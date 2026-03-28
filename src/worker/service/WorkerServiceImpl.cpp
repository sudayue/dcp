/**
 * @file WorkerServiceImpl.cpp
 * @brief Worker 端 RPC 服务实现文件
 *
 * 实现 WorkerService 接口，处理 Master 下发的作业执行请求。
 */

#include "WorkerServiceImpl.h"

#include <brpc/closure_guard.h>
#include "utils/log.h"

namespace dcp {

/**
 * @brief 构造函数实现
 *
 * 初始化成员变量，记录创建日志。
 */
WorkerServiceImpl::WorkerServiceImpl(PluginRuntime* pluginRuntime, const std::string& outputDir)
    : m_pluginRuntime(pluginRuntime), m_outputDir(outputDir) {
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
 * 2. 检查 AlgorithmRegistry 是否已初始化
 * 3. 按 algorithm 查找适配器，未找到返回 404
 * 4. 组装 TaskContext，调用 adapter->Execute
 * 5. 将执行结果填充到响应中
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
        response->set_code(500);
        response->set_message("plugin runtime not initialized");
        response->set_success(false);
        return;
    }

    const std::string& algorithm = request->algorithm();
    if (!m_pluginRuntime->HasAlgorithm(algorithm)) {
        ERRLOG("Unknown algorithm: %s", algorithm.c_str());
        response->set_code(404);
        response->set_message("unknown algorithm: " + algorithm);
        response->set_success(false);
        return;
    }

    PluginExecutionResult result;
    if (!m_pluginRuntime->Execute(algorithm, request->job_id(), request->payload_json(), &result)) {
        ERRLOG("Plugin transport failed: algorithm=%s, msg=%s",
               algorithm.c_str(), result.message.c_str());
        response->set_code(result.code == 0 ? 500 : result.code);
        response->set_message(result.message.empty() ? "plugin runtime unavailable" : result.message);
        response->set_success(false);
        return;
    }

    if (result.code != 0) {
        ERRLOG("Plugin returned business error: algorithm=%s, code=%d, msg=%s",
               algorithm.c_str(), result.code, result.message.c_str());
        response->set_code(result.code);
        response->set_message(result.message);
        response->set_success(false);
        return;
    }

    if (result.resultType != dcp::plugin::v1::PLUGIN_RESULT_TYPE_JSON &&
        result.resultType != dcp::plugin::v1::PLUGIN_RESULT_TYPE_TEXT &&
        result.resultType != dcp::plugin::v1::PLUGIN_RESULT_TYPE_FILE_REF) {
        response->set_code(500);
        response->set_message("unsupported plugin result_type");
        response->set_success(false);
        return;
    }

    response->set_code(0);
    response->set_message(result.message.empty() ? "ok" : result.message);
    response->set_success(true);
    response->set_result_data(result.resultData);
    if (!result.resultExtension.empty()) {
        response->set_result_filename("result" + result.resultExtension);
    }
}

}  // namespace dcp
