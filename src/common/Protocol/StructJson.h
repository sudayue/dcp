/**
 * @file StructJson.h
 * @brief protobuf Struct 与 JSON 文本的转换接口
 *
 * 供协议适配层在内部字符串表示与 protobuf Struct 之间转换；内部业务类型不直接持有 Struct。
 */

#ifndef DCP_COMMON_PROTOCOL_STRUCT_JSON_H
#define DCP_COMMON_PROTOCOL_STRUCT_JSON_H

#include <string>

#include <google/protobuf/struct.pb.h>

namespace dcp {

/**
 * @brief 将 protobuf Struct 序列化为 JSON 文本
 * @param structValue 待序列化的 Struct
 * @return 规范化 JSON 文本；空 Struct 返回 "{}"
 */
std::string StructToJsonString(const google::protobuf::Struct& structValue);

/**
 * @brief 将 JSON 文本解析为 protobuf Struct
 * @param json JSON 文本；为空时不修改 structValue 并返回 true
 * @param structValue 解析成功后写入的 Struct
 * @return JSON 合法时返回 true，否则返回 false
 */
bool ParseJsonToStruct(const std::string& json, google::protobuf::Struct* structValue);

}  // namespace dcp

#endif  // DCP_COMMON_PROTOCOL_STRUCT_JSON_H
