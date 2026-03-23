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
WorkerServiceImpl::WorkerServiceImpl(PluginLoader* pluginLoader, const std::string& outputDir)
    : m_pluginLoader(pluginLoader), m_outputDir(outputDir) {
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

    if (m_pluginLoader == nullptr) {
        ERRLOG("PluginLoader not initialized");
        response->set_code(500);
        response->set_message("plugin loader not initialized");
        response->set_success(false);
        return;
    }

    const std::string& algorithm = request->algorithm();
    if (!m_pluginLoader->HasPlugin(algorithm)) {
        ERRLOG("Unknown algorithm: %s", algorithm.c_str());
        response->set_code(404);
        response->set_message("unknown algorithm: " + algorithm);
        response->set_success(false);
        return;
    }

    std::string outputJson;
    int rc = m_pluginLoader->Compute(algorithm, request->payload_json(), outputJson);

    if (rc == 0) {
        response->set_code(0);
        response->set_message("ok");
        response->set_success(true);
        response->set_result_data(std::move(outputJson));
        
        // 根据算法决定是否落盘
        std::string ext = m_pluginLoader->GetResultExtension(algorithm);
        if (!ext.empty()) {
            // 构造文件名：result + 扩展名
            response->set_result_filename("result" + ext);
        }
    } else {
        ERRLOG("Plugin compute failed: algorithm=%s, rc=%d", algorithm.c_str(), rc);
        response->set_code(1);
        response->set_message("plugin compute failed with code " + std::to_string(rc));
        response->set_success(false);
    }
}

}  // namespace dcp
