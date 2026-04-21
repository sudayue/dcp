/**
 * @file BellhopPluginService.cpp
 * @brief Bellhop brpc 插件服务实现
 *
 * DoCompute 负返回码：-2 创建目录失败，-3 JSON 解析，-4 线程池，-5 run()，
 * -6 导出结果，-9 缺少期望的 tlt 输出文件；非零时 Execute 映射为 kBellhopBusinessError。
 */

#include <brpc/closure_guard.h>

#include <chrono>
#include <filesystem>
#include <memory>
#include <sstream>
#include <string>

#include "BellhopPluginService.h"
#include "bhc_interface.h"

namespace dcp {
namespace {

// 业务错误码（插件内部逻辑）
constexpr int kBellhopBusinessError = 2001;

std::string GenerateRunId() {
    auto ns = std::chrono::steady_clock::now().time_since_epoch().count();
    std::ostringstream oss;
    oss << "bellhop-" << ns;
    return oss.str();
}

/**
 * 解析 payload、运行 bellhop、导出 *_tlt.txt；成功返回 0 并填充输出路径。
 */
int DoCompute(const std::string& inputJson,
              const std::string& outputDir,
              std::string* outputPath,
              std::string* outputFilename) {
    std::string runId = GenerateRunId();

    std::error_code ec;
    std::filesystem::create_directories(outputDir, ec);
    if (ec) {
        return -2;
    }

    bhc_interface iface;
    try {
        iface.from_json_string(inputJson);
    } catch (...) {
        return -3;
    }

    int numThreads = iface.getNumThreads();
    if (numThreads <= 0) numThreads = 1;

    std::unique_ptr<ThreadPool> pool;
    try {
        pool = std::make_unique<ThreadPool>(static_cast<size_t>(numThreads));
        iface.setThreadPool(*pool);
    } catch (...) {
        return -4;
    }

    bool runOk = false;
    try {
        iface.run();
        runOk = true;
    } catch (...) {
    }

    pool.reset();
    if (!runOk) return -5;

    std::filesystem::path basePath = std::filesystem::path(outputDir) / runId;
    try {
        iface.export_result(basePath.string());
    } catch (...) {
        return -6;
    }

    std::filesystem::path tlPath(basePath.string() + "_tlt.txt");
    if (!std::filesystem::is_regular_file(tlPath)) {
        return -9;
    }
    *outputPath = tlPath.string();
    *outputFilename = tlPath.filename().string();
    return 0;
}

}  // namespace

BellhopPluginServiceImpl::BellhopPluginServiceImpl(const std::string& pluginId,
                                                       const std::string& pluginVersion,
                                                       int protocolVersion,
                                                       const std::vector<std::string>& algorithms)
    : m_pluginId(pluginId)
    , m_pluginVersion(pluginVersion)
    , m_protocolVersion(protocolVersion)
    , m_algorithms(algorithms) {}

void BellhopPluginServiceImpl::Handshake(google::protobuf::RpcController* controller,
                                         const dcp::plugin::v1::PluginHandshakeRequest* request,
                                         dcp::plugin::v1::PluginHandshakeResponse* response,
                                         google::protobuf::Closure* done) {
    (void)controller;
    brpc::ClosureGuard guard(done);
    if (request->protocol_version() != m_protocolVersion) {
        response->set_code(4001);
        response->set_message("protocol version mismatch");
        response->set_protocol_version(m_protocolVersion);
        return;
    }

    response->set_code(0);
    response->set_message("ok");
    response->set_protocol_version(m_protocolVersion);
    response->set_plugin_id(m_pluginId);
    response->set_plugin_version(m_pluginVersion);
    for (const auto& algo : m_algorithms) {
        response->add_algorithms(algo);
    }
}

void BellhopPluginServiceImpl::Execute(google::protobuf::RpcController* controller,
                                       const dcp::plugin::v1::PluginExecuteRequest* request,
                                       dcp::plugin::v1::PluginExecuteResponse* response,
                                       google::protobuf::Closure* done) {
    (void)controller;
    brpc::ClosureGuard guard(done);

    if (request->algorithm() != "bellhop-tl") {
        response->set_code(4004);
        response->set_message("unknown algorithm");
        return;
    }

    if (request->output_dir().empty()) {
        response->set_code(4005);
        response->set_message("output_dir is required");
        return;
    }

    // 从 payload(Any) 解包 JsonPayload 获取 JSON 字符串
    std::string inputJson;
    if (request->payload().Is<dcp::plugin::v1::JsonPayload>()) {
        dcp::plugin::v1::JsonPayload jsonPayload;
        request->payload().UnpackTo(&jsonPayload);
        inputJson = jsonPayload.json();
    } else {
        response->set_code(4005);
        response->set_message("payload is not JsonPayload");
        return;
    }

    std::string resultPath;
    std::string resultFilename;
    const int rc = DoCompute(inputJson,
                             request->output_dir(),
                             &resultPath,
                             &resultFilename);
    if (rc != 0) {
        response->set_code(kBellhopBusinessError);
        response->set_message("bellhop compute failed with code " + std::to_string(rc));
        return;
    }

    // 构造 AlgorithmResult（FILE_REF 类型）并打包到 response.result(Any)
    dcp::plugin::v1::AlgorithmResult algoResult;
    algoResult.set_result_type(dcp::plugin::v1::AlgorithmResult::RESULT_TYPE_FILE_REF);
    algoResult.set_result_path(resultPath);
    algoResult.set_result_filename(resultFilename);
    response->mutable_result()->PackFrom(algoResult);

    response->set_code(0);
    response->set_message("ok");
}

void BellhopPluginServiceImpl::HealthCheck(google::protobuf::RpcController* controller,
                                           const dcp::plugin::v1::PluginHealthCheckRequest* request,
                                           dcp::plugin::v1::PluginHealthCheckResponse* response,
                                           google::protobuf::Closure* done) {
    (void)controller;
    (void)request;
    brpc::ClosureGuard guard(done);
    response->set_code(0);
    response->set_message("ok");
}

}  // namespace dcp
