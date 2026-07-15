/*
DCP 分布式计算平台
基于 brpc 和 protobuf 构建

本程序为自由软件，遵循 GPL-3.0 许可证
*/

/**
 * @file PluginRequestAuth.h
 * @brief 插件注册生命周期请求的 HMAC 签名
 */

#ifndef DCP_COMMON_SECURITY_PLUGIN_REQUEST_AUTH_H
#define DCP_COMMON_SECURITY_PLUGIN_REQUEST_AUTH_H

#include <cstdint>
#include <string>

#include "plugin_registry.pb.h"
#include "scheduler.pb.h"

namespace dcp {

/** @brief 返回当前 Unix 毫秒时间 */
std::int64_t CurrentUnixTimeMs();

/** @brief 为注册请求写入时间戳、nonce 和 HMAC */
void SignPluginRequest(const std::string& secret, dcp::worker::v1::RegisterModelRequest* request);

/** @brief 为续租请求写入时间戳、nonce 和 HMAC */
void SignPluginRequest(const std::string& secret, dcp::worker::v1::RenewModelRequest* request);

/** @brief 为注销请求写入时间戳、nonce 和 HMAC */
void SignPluginRequest(const std::string& secret, dcp::worker::v1::UnregisterModelRequest* request);

/** @brief 验证注册请求 HMAC，不检查时间窗或 nonce 是否已使用 */
bool VerifyPluginRequest(const std::string& secret, const dcp::worker::v1::RegisterModelRequest& request);

/** @brief 验证续租请求 HMAC，不检查时间窗或 nonce 是否已使用 */
bool VerifyPluginRequest(const std::string& secret, const dcp::worker::v1::RenewModelRequest& request);

/** @brief 验证注销请求 HMAC，不检查时间窗或 nonce 是否已使用 */
bool VerifyPluginRequest(const std::string& secret, const dcp::worker::v1::UnregisterModelRequest& request);

void SignControlPlaneRequest(const std::string& secret, dcp::v1::RegisterWorkerRequest* request);
void SignControlPlaneRequest(const std::string& secret, dcp::v1::UnregisterWorkerRequest* request);
void SignControlPlaneRequest(const std::string& secret, dcp::v1::UpdateWorkerAlgorithmsRequest* request);
void SignControlPlaneRequest(const std::string& secret, dcp::v1::ReportWorkerSnapshotRequest* request);
bool VerifyControlPlaneRequest(const std::string& secret, const dcp::v1::RegisterWorkerRequest& request);
bool VerifyControlPlaneRequest(const std::string& secret, const dcp::v1::UnregisterWorkerRequest& request);
bool VerifyControlPlaneRequest(const std::string& secret, const dcp::v1::UpdateWorkerAlgorithmsRequest& request);
bool VerifyControlPlaneRequest(const std::string& secret, const dcp::v1::ReportWorkerSnapshotRequest& request);

}  // namespace dcp

#endif  // DCP_COMMON_SECURITY_PLUGIN_REQUEST_AUTH_H
