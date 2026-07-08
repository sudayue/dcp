/**
 * @file ModelManagerService.h
 * @brief ModelManager 的 PluginRuntimeService 实现 — 通过 dlopen 调用 loader C ABI
 */

#ifndef DCP_PLUGINS_MODEL_MANAGER_SERVICE_H
#define DCP_PLUGINS_MODEL_MANAGER_SERVICE_H

#include <memory>
#include <string>
#include <vector>

#include "plugin_runtime.pb.h"

// loader C ABI 类型（与 ModelLoader.h 保持一致）
typedef struct {
    char* pluginId;
    char* pluginVersion;
    char* modelInfoJson;
    int   catalogId;
    char** algorithms;
    int   algorithmCount;
} LoaderModelInfo;

typedef void* (*ModelLoaderInitFn)(const char* modelDir, const char* catalogPath);
typedef int (*ModelLoaderExecuteFn)(void* handle, const char* inputJson, char** outputJson);
typedef int (*ModelLoaderGetInfoFn)(void* handle, LoaderModelInfo* info);
typedef void (*ModelLoaderDestroyFn)(void* handle);

namespace dcp {

class ModelManagerService : public dcp::plugin::v1::PluginRuntimeService {
public:
    ModelManagerService(void* loaderHandle,
                        const LoaderModelInfo& info,
                        ModelLoaderExecuteFn executeFn,
                        ModelLoaderDestroyFn destroyFn);
    ~ModelManagerService() override;

    void Handshake(google::protobuf::RpcController* controller,
                   const dcp::plugin::v1::PluginHandshakeRequest* request,
                   dcp::plugin::v1::PluginHandshakeResponse* response,
                   google::protobuf::Closure* done) override;

    void Execute(google::protobuf::RpcController* controller,
                 const dcp::plugin::v1::PluginExecuteRequest* request,
                 dcp::plugin::v1::PluginExecuteResponse* response,
                 google::protobuf::Closure* done) override;

    void HealthCheck(google::protobuf::RpcController* controller,
                     const dcp::plugin::v1::PluginHealthCheckRequest* request,
                     dcp::plugin::v1::PluginHealthCheckResponse* response,
                     google::protobuf::Closure* done) override;

private:
    void* m_loaderHandle;
    ModelLoaderExecuteFn m_executeFn;
    ModelLoaderDestroyFn m_destroyFn;

    std::string m_pluginId;
    std::string m_pluginVersion;
    std::string m_modelInfoJson;
    int m_catalogId;
    std::vector<std::string> m_algorithms;
};

}  // namespace dcp

#endif  // DCP_PLUGINS_MODEL_MANAGER_SERVICE_H
