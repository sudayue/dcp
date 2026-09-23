/**
 * @file ModelHostApp.cpp
 * @brief ModelHost 正式服务生命周期实现（仅模型包特有的执行器加载）
 */

#include "plugins/Model/App/ModelHostApp.h"

#include <string>
#include <utility>

#include "Log/Log.h"
#include "plugins/Model/Executor/ModelExecutor.h"

namespace dcp {

ModelHostApp::ModelHostApp(ModelHostAppOptions options) : plugin::PluginHostAppBase(std::move(options.process)) {}

ModelHostApp::~ModelHostApp()
{
    Stop();
}

bool ModelHostApp::LoadExecutorLocked(const PluginProcessConfig& config,
                                      plugin::PluginHostAppBase::LoadedExecutor* loaded)
{
    std::string loadError;
    auto executor = plugin::ModelExecutor::Load(config.packageDir, m_components.resolver.get(), loadError);
    if (!executor) {
        ERRLOG("模型加载或 plugin_id 解析失败: dir=%s error=%s", config.packageDir.c_str(), loadError.c_str());
        return false;
    }
    loaded->version = executor->RuntimeVersion();
    loaded->maxRunning = executor->MaxConcurrency();
    loaded->maxQueued = executor->MaxQueueDepth();
    loaded->maxPayloadBytes = executor->MaxPayloadBytes();
    loaded->maxResultBytes = 256 * 1024 * 1024;
    loaded->executor = std::move(executor);
    return true;
}

const char* ModelHostApp::HostDisplayName() const
{
    return "ModelHost";
}

}  // namespace dcp
