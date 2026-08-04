/**
 * @file ModelHostApp.h
 * @brief ModelHost 正式服务生命周期
 */

#ifndef DCP_PLUGINS_MODEL_APP_MODEL_HOST_APP_H
#define DCP_PLUGINS_MODEL_APP_MODEL_HOST_APP_H

#include <memory>

#include "plugins/Core/PluginProcessConfig.h"

namespace dcp {

struct ModelHostAppOptions
{
    PluginProcessConfig process;
};

class ModelHostApp
{
public:
    explicit ModelHostApp(ModelHostAppOptions options);
    ~ModelHostApp();

    ModelHostApp(const ModelHostApp&) = delete;
    ModelHostApp& operator=(const ModelHostApp&) = delete;

    bool Start();
    void RunUntilAskedToQuit();
    void Stop();

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

}  // namespace dcp

#endif  // DCP_PLUGINS_MODEL_APP_MODEL_HOST_APP_H
