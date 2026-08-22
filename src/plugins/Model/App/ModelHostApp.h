/**
 * @file ModelHostApp.h
 * @brief ModelHost 正式服务生命周期（模型包宿主）
 */

#ifndef DCP_PLUGINS_MODEL_APP_MODEL_HOST_APP_H
#define DCP_PLUGINS_MODEL_APP_MODEL_HOST_APP_H

#include "plugins/Core/PluginHostAppBase.h"
#include "plugins/Core/PluginProcessConfig.h"

namespace dcp {

struct ModelHostAppOptions
{
    PluginProcessConfig process;
};

/** @brief ZIP 模型包宿主：加载 model_info.json 与 lib 目录算法库，生命周期骨架见 PluginHostAppBase */
class ModelHostApp : public plugin::PluginHostAppBase
{
public:
    explicit ModelHostApp(ModelHostAppOptions options);
    ~ModelHostApp();

    ModelHostApp(const ModelHostApp&) = delete;
    ModelHostApp& operator=(const ModelHostApp&) = delete;

protected:
    bool LoadExecutorLocked(const PluginProcessConfig& config, LoadedExecutor* loaded) override;
    const char* HostDisplayName() const override;
};

}  // namespace dcp

#endif  // DCP_PLUGINS_MODEL_APP_MODEL_HOST_APP_H
