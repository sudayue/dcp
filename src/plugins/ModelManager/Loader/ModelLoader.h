/**
 * @file ModelLoader.h
 * @brief 零框架依赖的模型加载器
 *
 * libdcp_model_loader.so 仅依赖 spdlog + nlohmann_json + OpenSSL::Crypto + dl + pthread，
 * 不链接 brpc/protobuf/yaml-cpp/dcp_common。由 dcp_model_manager 通过 dlopen + dlsym
 * 加载调用，保证算法 .so 的符号空间完全隔离于 manager 的框架符号。
 */

#ifndef DCP_PLUGINS_MODEL_MANAGER_LOADER_MODEL_LOADER_H
#define DCP_PLUGINS_MODEL_MANAGER_LOADER_MODEL_LOADER_H

#include <string>
#include <vector>

namespace dcp {

/**
 * @brief 模型元信息
 */
struct ModelInfo {
    std::string pluginId;        ///< SHA256(model_info.json)[:12]
    std::string pluginVersion;   ///< 版本号
    std::string modelInfoJson;   ///< model_info.json 归一化 JSON 原文
    int catalogId = -1;          ///< 匹配到的 catalog id，-1 表示无匹配
    std::vector<std::string> algorithms;  ///< 算法名列表
};

/**
 * @brief 模型加载器
 *
 * 全自动初始化：扫描 modelDir → 解析 model_info.json → SHA256 → catalog 匹配 →
 * dlopen 算法 .so → env 注入 → dlsym 函数指针。
 *
 * 由 ModelManager 通过 dlopen + dlsym("CreateModelLoader") 构造，
 * 析构时 dlclose 算法 .so 并释放资源。
 */
class ModelLoader {
public:
    /**
     * @brief 全自动初始化
     *
     * @param modelDir    算法包目录（包含 model_info.json）
     * @param catalogPath catalog JSON 文件路径，空则跳过匹配
     * @return 成功返回实例，失败返回 nullptr
     */
    static ModelLoader* Create(const std::string& modelDir, const std::string& catalogPath = "");

    ~ModelLoader();

    ModelLoader(const ModelLoader&) = delete;
    ModelLoader& operator=(const ModelLoader&) = delete;

    const ModelInfo& GetInfo() const { return m_info; }

    /// 执行算法计算，返回 0 成功
    int Execute(const std::string& inputJson, std::string& outputJson);

private:
    ModelLoader() = default;

    ModelInfo m_info;
    void* m_dlHandle = nullptr;

    int (*m_calcFuncStringRef)(const std::string& input, std::string& output) = nullptr;
    int (*m_calcFuncCstr)(const char* input, char** output) = nullptr;
    int m_calcFuncSignature = 0;  // 0=string_ref, 1=cstr
};

}  // namespace dcp

// 唯一的 C 链接入口，供 dlsym 使用
extern "C" dcp::ModelLoader* CreateModelLoader(const char* modelDir, const char* catalogPath);

#endif  // DCP_PLUGINS_MODEL_MANAGER_LOADER_MODEL_LOADER_H
