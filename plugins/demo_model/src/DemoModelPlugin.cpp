/**
 * @file DemoModelPlugin.cpp
 * @brief DemoModel IPlugin 实现 — 桥接 brpc Execute 到 SolveDemoModel 算法
 */

#include "DemoModelPlugin.h"

#include "demo_interface.h"

#include "plugins/PluginConstants.h"

namespace dcp {

int DemoModelPlugin::Execute(const ExecutionContext& ctx, ExecutionResult* result)
{
    if (!result) {
        return kPluginErrorMissingParam;
    }
    if (ctx.payloadJson.empty()) {
        result->code = kPluginErrorMissingParam;
        result->message = "payload_json is required";
        return kPluginErrorMissingParam;
    }

    std::string output;
    int rc = SolveDemoModel(ctx.payloadJson, output);
    if (rc != 0) {
        result->code = kPluginErrorAlgorithmRuntime;
        result->message = "algorithm returned error code " + std::to_string(rc);
        return kPluginErrorAlgorithmRuntime;
    }

    result->code = kPluginErrorOk;
    result->message = "ok";
    result->result = std::move(output);
    return kPluginErrorOk;
}

}  // namespace dcp

// C ABI 工厂：DCP_EXPORT_PLUGIN 展开 DCPCreatePlugin / DCPDestroyPlugin
DCP_EXPORT_PLUGIN(DemoModelPlugin)
