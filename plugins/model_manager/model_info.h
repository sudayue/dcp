/**
 * @file model_info.h
 * @brief 从 model_info.json 构建 PluginManifest
 *
 * ZIP 插件包以 model_info.json 为描述符（无 plugin.yaml）。本模块解析 model_info.json，
 * 推导 pluginId / algorithms / library / calcFunctionName 等 manifest 字段。
 * 仅供 model_manager.so（ZIP 插件）使用，框架侧不再持有 model_info.json 解析逻辑。
 */

#ifndef DCP_PLUGIN_MODEL_MANAGER_MODEL_INFO_H
#define DCP_PLUGIN_MODEL_MANAGER_MODEL_INFO_H

#include <string>

#include <nlohmann/json.hpp>

#include "plugin/PluginManifest.h"

namespace dcp {

/**
 * @brief 从 model_info.json 的 name 字段推导 pluginId（CamelCase → snake_case）
 */
std::string DerivePluginId(const std::string& name);

/**
 * @brief 从 function 名推导算法名（pluginId + "-" + suffix）
 *
 * 取 function 最后一个 _ 后的后缀并转小写，与 pluginId 拼接。
 * 例：func="DemoModel_TL", pluginId="demo_model" → "demo_model-tl"
 */
std::string DeriveAlgorithmFromFunction(const std::string& func, const std::string& pluginId);

/**
 * @brief 从已解析的 model_info.json JSON 对象填充 PluginManifest 字段
 *
 * @param j model_info.json 的 nlohmann::json 对象
 * @param[out] manifest 被填充的 manifest
 * @param[out] error 失败时的错误信息
 * @return true 成功
 */
bool BuildManifestFromModelJson(const nlohmann::json& j,
                                PluginManifest* manifest,
                                std::string* error);

/**
 * @brief 从 modelInfoDir/model_info.json 构建 PluginManifest
 *
 * 读取并解析 model_info.json，填充 manifest，并设置 pluginBaseDir。
 *
 * @param modelInfoDir 包含 model_info.json 的目录
 * @param[out] manifest 成功时写入构建的清单
 * @param[out] error 失败时的错误原因
 * @return true 成功
 */
bool BuildManifestFromModelJson(const std::string& modelInfoDir,
                                PluginManifest* manifest,
                                std::string* error);

}  // namespace dcp

#endif  // DCP_PLUGIN_MODEL_MANAGER_MODEL_INFO_H
