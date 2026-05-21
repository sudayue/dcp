/**
 * @file BellhopAlgorithm.cpp
 * @brief Bellhop 算法静态注册（供单机模式）
 *
 * 将 Bellhop 算法注册到 AlgorithmRegistry，ExecuteBellhop 通过
 * RunBellhopCompute 执行计算，与分布式模式共享同一实现。
 */

#include "algorithm/AlgorithmRegistry.h"
#include "BellhopCompute.h"

#include <google/protobuf/message.h>

#include "plugin/PluginConstants.h"
#include "plugin_runtime.pb.h"

namespace dcp {
namespace {

int ExecuteBellhop(const google::protobuf::Message* request,
                   google::protobuf::Message* response) {
    auto* pluginReq =
        static_cast<const dcp::plugin::v1::PluginExecuteRequest*>(request);
    auto* pluginResp =
        static_cast<dcp::plugin::v1::PluginExecuteResponse*>(response);

    std::string resultPath;
    std::string resultFilename;
    const int rc = RunBellhopCompute(pluginReq->payload_json(),
                                     pluginReq->output_dir(),
                                     &resultPath,
                                     &resultFilename);
    if (rc != 0) {
        return rc;
    }

    dcp::plugin::v1::AlgorithmResult algoResult;
    algoResult.set_result_type(
        dcp::plugin::v1::AlgorithmResult::RESULT_TYPE_FILE_REF);
    algoResult.set_result_path(resultPath);
    algoResult.set_result_filename(resultFilename);
    pluginResp->mutable_result()->CopyFrom(algoResult);

    pluginResp->set_code(kPluginErrorOk);
    pluginResp->set_message("ok");
    return 0;
}

AlgorithmInfo MakeBellhopInfo() {
    AlgorithmInfo info;
    info.name = "bellhop-tl";
    info.version = "2.0.0";
    info.execute = ExecuteBellhop;
    return info;
}

static AlgorithmRegistrar g_bellhopRegistrar("bellhop-tl", MakeBellhopInfo());

}  // namespace
}  // namespace dcp
