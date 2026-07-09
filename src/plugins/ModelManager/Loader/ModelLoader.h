/**
 * @file ModelLoader.h
 * @brief 零框架依赖的模型加载器（C++ 类，直接编入宿主二进制）
 *
 * 直接编译进 dcp_model_manager（与单元测试），不再单独成 .so、不经 dlopen 加载。
 * 唯一保留的 dlopen 是 Load() 内部加载第三方预编译算法 .so（RTLD_NOW | RTLD_LOCAL），
 * 用于隔离算法 .so 与宿主框架符号。
 *
 * 身份与算法名契约：
 *   - pluginId = SHA256(规范化 model_info.json) 前 16 字节（32 hex）。规范化即
 *     nlohmann::json::dump()，对原始文件空白/排版不敏感。
 *   - algorithms = model_info.json 的 function[] 原样条目；function[] 缺失/空时
 *     回退为 [name]。算法名仅作插件侧"是否在册"校验，不参与 Master/Worker 路由
 *     （路由按 plugin_id），故无需构造可读/带命名空间的名称。
 *
 * 生命周期：
 *   Load() 返回 std::unique_ptr<ModelLoader>，作用域结束自动析构，析构时 dlclose
 *   已 dlopen 的算法 .so。
 */

#ifndef DCP_PLUGINS_MODEL_MANAGER_LOADER_MODEL_LOADER_H
#define DCP_PLUGINS_MODEL_MANAGER_LOADER_MODEL_LOADER_H

#include <memory>
#include <string>
#include <vector>

namespace dcp {

class ModelLoader {
public:
    static std::unique_ptr<ModelLoader> Load(const std::string& modelDir, const std::string& catalogPath = "");
    ~ModelLoader();

    ModelLoader(const ModelLoader&) = delete;
    ModelLoader& operator=(const ModelLoader&) = delete;

    const std::string& GetPluginId() const      { return m_pluginId; }
    const std::string& GetVersion() const       { return m_pluginVersion; }
    const std::string& GetModelInfoJson() const { return m_modelInfoJson; }
    int GetCatalogId() const                    { return m_catalogId; }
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
