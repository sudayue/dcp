/**
 * @file BellhopPluginService.cpp
 * @brief Bellhop 插件 RPC 服务实现
 *
 * Execute 阶段：校验算法名与必填参数 → 调用 RunBellhopCompute →
 * 构造 FILE_REF 类型的 AlgorithmResult 返回。
 */

#include "BellhopPluginService.h"
#include "BellhopCompute.h"

#include <brpc/closure_guard.h>

#include "plugin/PluginConstants.h"

namespace dcp {

BellhopPluginServiceImpl::BellhopPluginServiceImpl(const PluginManifest& manifest)
    : PluginServiceBase(manifest) {}

void BellhopPluginServiceImpl::Execute(
    google::protobuf::RpcController* controller,
    const dcp::plugin::v1::PluginExecuteRequest* request,
    dcp::plugin::v1::PluginExecuteResponse* response,
    google::protobuf::Closure* done) {
    (void)controller;
    brpc::ClosureGuard guard(done);

    // 校验算法名
    const auto& manifest = GetManifest();
    bool algoValid = false;
    for (const auto& algo : manifest.algorithms) {
        if (algo == request->algorithm()) {
            algoValid = true;
            break;
        }
    }
    if (!algoValid) {
        response->set_code(kPluginErrorUnknownAlgorithm);
        response->set_message("unknown algorithm: " + request->algorithm());
        return;
    }

    if (request->output_dir().empty()) {
        response->set_code(kPluginErrorMissingParam);
        response->set_message("output_dir is required");
        return;
    }
    if (request->payload_json().empty()) {
        response->set_code(kPluginErrorMissingParam);
        response->set_message("payload_json is required");
        return;
    }

    std::string resultPath;
    std::string resultFilename;
    const int rc = RunBellhopCompute(request->payload_json(),
                                     request->output_dir(),
                                     &resultPath,
                                     &resultFilename);
    if (rc != 0) {
        response->set_code(kPluginErrorBusinessError);
        response->set_message("bellhop compute failed with code " +
                              std::to_string(rc));
        return;
    }

    auto* result = response->mutable_result();
    result->set_result_type(
        dcp::plugin::v1::AlgorithmResult::RESULT_TYPE_FILE_REF);
    result->set_result_path(resultPath);
    result->set_result_filename(resultFilename);

    response->set_code(kPluginErrorOk);
    response->set_message("ok");
}

}  // namespace dcp
