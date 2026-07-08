/**
 * @file ModelLoader.h
 * @brief 零框架依赖的模型加载器 — C ABI + C++ 实现
 */

#ifndef DCP_PLUGINS_MODEL_MANAGER_LOADER_MODEL_LOADER_H
#define DCP_PLUGINS_MODEL_MANAGER_LOADER_MODEL_LOADER_H

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char* pluginId;
    char* pluginVersion;
    char* modelInfoJson;
    int   catalogId;
    char** algorithms;
    int   algorithmCount;
} ModelInfo;

void* ModelLoaderInit(const char* modelDir, const char* catalogPath);
int ModelLoaderExecute(void* handle, const char* inputJson, char** outputJson);
int ModelLoaderGetInfo(void* handle, ModelInfo* info);
void ModelLoaderDestroy(void* handle);

#ifdef __cplusplus
}
#endif

namespace dcp {

class ModelLoader {
public:
    static std::unique_ptr<ModelLoader> Load(const std::string& modelDir,
                                              const std::string& catalogPath = "");
    ~ModelLoader();

    ModelLoader(const ModelLoader&) = delete;
    ModelLoader& operator=(const ModelLoader&) = delete;

    const std::string& GetPluginId() const     { return m_pluginId; }
    const std::string& GetVersion() const      { return m_pluginVersion; }
    const std::string& GetModelInfoJson() const { return m_modelInfoJson; }
    int GetCatalogId() const                   { return m_catalogId; }
    const std::vector<std::string>& GetAlgorithms() const { return m_algorithms; }

    int Execute(const std::string& inputJson, std::string& outputJson);

private:
    ModelLoader();

    std::string m_pluginId;
    std::string m_pluginVersion;
    std::string m_modelInfoJson;
    int m_catalogId = -1;
    std::vector<std::string> m_algorithms;

    void* m_dlHandle = nullptr;
    void* m_funcPtr = nullptr;
    bool m_isCstr = false;
};

}  // namespace dcp

#endif  // DCP_PLUGINS_MODEL_MANAGER_LOADER_MODEL_LOADER_H
