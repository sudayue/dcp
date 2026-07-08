/**
 * @file service/PayloadNormalizer.h
 * @brief HTTP body 预规范化 — 将 JSON object/array 格式的 input_payload 转为 string
 *
 * 与 brpc ServiceOptions.allow_http_body_to_pb = false 配合使用：
 *   1. brpc 将原始 HTTP body 保留在 cntl->request_attachment()
 *   2. 调用 NormalizeInputPayload 规范化 input_payload 字段
 *   3. 使用 json2pb::JsonToProtoMessage 手动解析为 protobuf
 */

#ifndef DCP_MASTER_SERVICE_PAYLOAD_NORMALIZER_H
#define DCP_MASTER_SERVICE_PAYLOAD_NORMALIZER_H

#include <string>

namespace dcp {

/**
 * @brief 将 HTTP JSON body 中的 input_payload 从 object/array 规范化为 string
 *
 * 示例：
 *   {"id": 5, "input_payload": {"data": "hello"}}
 *   → {"id": 5, "input_payload": "{\"data\":\"hello\"}"}
 *
 * 已为 string 类型的 input_payload 原样返回（向后兼容）。
 * 没有 input_payload 字段或 JSON 解析失败时返回原始 body（保留原有错误提示）。
 *
 * @param rawBody 原始 HTTP body（JSON 字符串）
 * @return 规范化后的 JSON body
 */
std::string NormalizeInputPayload(const std::string& rawBody);

}  // namespace dcp

#endif  // DCP_MASTER_SERVICE_PAYLOAD_NORMALIZER_H
