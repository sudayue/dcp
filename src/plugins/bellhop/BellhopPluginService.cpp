/**
 * @file BellhopPluginService.cpp
 * @brief Bellhop brpc 插件服务实现
 */

#include <brpc/closure_guard.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>

#include "BellhopPluginService.h"
#include "bhc_interface.h"

namespace dcp {
namespace {

constexpr int kPluginProtocolVersion = 1;
constexpr int kBellhopBusinessError = 2001;

std::string ReadFileContent(const std::filesystem::path& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f.is_open()) return {};
    return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

std::string GenerateRunId() {
    auto ns = std::chrono::steady_clock::now().time_since_epoch().count();
    std::ostringstream oss;
    oss << "bellhop-" << ns;
    return oss.str();
}

int DoCompute(const std::string& inputJson, std::string* output) {
    std::string runId = GenerateRunId();
    std::string outputDir = "/tmp/bellhop_output";

    std::error_code ec;
    std::filesystem::create_directories(outputDir, ec);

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
    *output = ReadFileContent(tlPath);
    return output->empty() ? -9 : 0;
}

}  // namespace

void BellhopPluginServiceImpl::Handshake(google::protobuf::RpcController* controller,
                                         const dcp::plugin::v1::PluginHandshakeRequest* request,
                                         dcp::plugin::v1::PluginHandshakeResponse* response,
                                         google::protobuf::Closure* done) {
    (void)controller;
    brpc::ClosureGuard guard(done);
    if (request->protocol_version() != kPluginProtocolVersion) {
        response->set_code(4001);
        response->set_message("protocol version mismatch");
        response->set_protocol_version(kPluginProtocolVersion);
        return;
    }

    response->set_code(0);
    response->set_message("ok");
    response->set_protocol_version(kPluginProtocolVersion);
    response->set_plugin_id("bellhop");
    response->set_plugin_version("2.0.0");
    response->add_algorithms("bellhop-tl");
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

    std::string resultText;
    const int rc = DoCompute(request->payload_json(), &resultText);
    if (rc != 0) {
        response->set_code(kBellhopBusinessError);
        response->set_message("bellhop compute failed with code " + std::to_string(rc));
        return;
    }

    response->set_code(0);
    response->set_message("ok");
    response->set_result_type(dcp::plugin::v1::PLUGIN_RESULT_TYPE_TEXT);
    response->set_result_data(resultText);
    response->set_result_extension("_tlt.txt");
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
