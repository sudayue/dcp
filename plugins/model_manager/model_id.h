/**
 * @file model_id.h
 * @brief model_info.json 的 model_id 计算（SHA256[:12]）
 *
 * ZIP 插件身份标识：由 model_info.json 完整内容算 SHA256，取前 12 hex 位。
 * 供 model_manager.so 在 Initialize() 计算自注册用的 plugin_id。
 */

#ifndef DCP_PLUGIN_MODEL_MANAGER_MODEL_ID_H
#define DCP_PLUGIN_MODEL_MANAGER_MODEL_ID_H

#include <string>

namespace dcp {

/**
 * @brief 计算 model_info.json 的 model_id（SHA256[:12]）
 *
 * @param jsonStr model_info.json 的原始 JSON 字符串
 * @return 12 字符 hex 字符串
 */
std::string ComputeModelId(const std::string& jsonStr);

}  // namespace dcp

#endif  // DCP_PLUGIN_MODEL_MANAGER_MODEL_ID_H
