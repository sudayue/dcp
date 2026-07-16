/**
 * @file PluginResultJson.h
 * @brief 插件 JSON object 结果与 protobuf Struct 的转换接口
 */

#ifndef DCP_PLUGINS_PLUGIN_RESULT_JSON_H
#define DCP_PLUGINS_PLUGIN_RESULT_JSON_H

#include <string>

#include <google/protobuf/struct.pb.h>

namespace dcp {

/**
 * @brief 将插件算法输出解析为对象型结果
 * @param resultJson 插件算法返回的 JSON 文本
 * @param result 解析成功后写入的 Struct
 * @return JSON 合法且根节点为 object 时返回 true，否则返回 false
 */
bool ParsePluginResultJson(const std::string& resultJson, google::protobuf::Struct* result);

}  // namespace dcp

#endif  // DCP_PLUGINS_PLUGIN_RESULT_JSON_H
