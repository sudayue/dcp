/**
 * @file BellhopAlgorithm.cpp
 * @brief Bellhop 算法静态注册
 *
 * 将 Bellhop 算法注册到 AlgorithmRegistry，供单机模式使用。
 * 此文件仅在构建 dcp_standalone 时链接。
 * 使用 google.protobuf.Any 体系：从 JsonPayload 解包 JSON，结果打包为 AlgorithmResult。
 */

#include "algorithm/AlgorithmRegistry.h"
#include "bhc_interface.h"
#include "ThreadPool.h"

#include <chrono>
#include <filesystem>
#include <memory>
#include <sstream>

#include <nlohmann/json.hpp>

namespace dcp {
namespace {

std::string GenerateRunId() {
    auto ns = std::chrono::steady_clock::now().time_since_epoch().count();
    std::ostringstream oss;
    oss << "bellhop-" << ns;
    return oss.str();
}

int ExecuteBellhop(const google::protobuf::Message* request,
                   google::protobuf::Message* response) {
    auto* pluginReq = static_cast<const dcp::plugin::v1::PluginExecuteRequest*>(request);
    auto* pluginResp = static_cast<dcp::plugin::v1::PluginExecuteResponse*>(response);

    // 从 payload(Any) 解包 JsonPayload 获取 JSON 字符串
    std::string payloadJson;
    if (pluginReq->payload().Is<dcp::plugin::v1::JsonPayload>()) {
        dcp::plugin::v1::JsonPayload jsonPayload;
        pluginReq->payload().UnpackTo(&jsonPayload);
        payloadJson = jsonPayload.json();
    }

    const std::string& outputDir = pluginReq->output_dir();

    std::string runId = GenerateRunId();

    // 创建输出目录
    std::error_code ec;
    std::filesystem::create_directories(outputDir, ec);
    if (ec) {
        return -2;  // 创建目录失败
    }

    // 解析输入参数
    bhc_interface iface;
    try {
        iface.from_json_string(payloadJson);
    } catch (...) {
        return -3;  // JSON 解析失败
    }

    // 设置线程池
    int numThreads = iface.getNumThreads();
    if (numThreads <= 0) numThreads = 1;

    std::unique_ptr<ThreadPool> pool;
    try {
        pool = std::make_unique<ThreadPool>(static_cast<size_t>(numThreads));
        iface.setThreadPool(*pool);
    } catch (...) {
        return -4;  // 线程池创建失败
    }

    // 执行计算
    bool runOk = false;
    try {
        iface.run();
        runOk = true;
    } catch (...) {
        // 计算失败
    }

    pool.reset();
    if (!runOk) {
        return -5;  // 计算失败
    }

    // 导出结果
    std::filesystem::path basePath = std::filesystem::path(outputDir) / runId;
    try {
        iface.export_result(basePath.string());
    } catch (...) {
        return -6;  // 导出失败
    }

    // 验证输出文件
    std::filesystem::path tlPath(basePath.string() + "_tlt.txt");
    if (!std::filesystem::is_regular_file(tlPath)) {
        return -9;  // 缺少期望的输出文件
    }

    // 构造 AlgorithmResult（FILE_REF 类型）并打包到 response.result(Any)
    dcp::plugin::v1::AlgorithmResult algoResult;
    algoResult.set_result_type(dcp::plugin::v1::AlgorithmResult::RESULT_TYPE_FILE_REF);
    algoResult.set_result_path(tlPath.string());
    algoResult.set_result_filename(tlPath.filename().string());
    pluginResp->mutable_result()->PackFrom(algoResult);

    pluginResp->set_code(0);
    pluginResp->set_message("ok");
    return 0;
}

AlgorithmInfo MakeBellhopInfo() {
    AlgorithmInfo info;
    info.name = "bellhop-tl";
    info.version = "2.0.0";
    info.execute = ExecuteBellhop;
    // 不设置 ParsePayload：Bellhop 原生处理 JsonPayload，
    // 分布式和单机模式使用相同的 JSON → bhc_interface 路径。
    return info;
}

// 静态注册：在 main 之前自动执行
static AlgorithmRegistrar g_bellhopRegistrar("bellhop-tl", MakeBellhopInfo());

}  // namespace
}  // namespace dcp
