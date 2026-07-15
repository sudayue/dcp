/*
DCP 分布式计算平台
基于 brpc 和 protobuf 构建

本程序为自由软件，遵循 GPL-3.0 许可证
*/

/**
 * @file PluginRequestAuth.cpp
 * @brief 插件注册生命周期请求的 HMAC 签名实现
 */

#include "PluginRequestAuth.h"

#include <array>
#include <chrono>
#include <iomanip>
#include <sstream>
#include <utility>

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>

#include "Uuid/Uuid.h"

namespace dcp {
namespace {

template <typename TRequest>
std::string CanonicalPayload(const char* operation, const TRequest& request)
{
    TRequest unsignedRequest(request);
    unsignedRequest.clear_auth_tag();
    return std::string(operation) + "\n" + unsignedRequest.SerializeAsString();
}

std::string ComputeHmac(const std::string& secret, const std::string& payload)
{
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned int digestLength = 0;
    HMAC(EVP_sha256(), secret.data(), static_cast<int>(secret.size()),
         reinterpret_cast<const unsigned char*>(payload.data()), payload.size(), digest.data(), &digestLength);
    std::ostringstream stream;
    stream << std::hex << std::setfill('0');
    for (unsigned int i = 0; i < digestLength; ++i) {
        stream << std::setw(2) << static_cast<unsigned int>(digest[i]);
    }
    return stream.str();
}

template <typename TRequest>
void Sign(const char* operation, const std::string& secret, TRequest* request)
{
    if (request == nullptr || secret.empty()) {
        return;
    }
    request->set_auth_timestamp_ms(CurrentUnixTimeMs());
    request->set_auth_nonce(GenerateUuidV4());
    request->set_auth_tag(ComputeHmac(secret, CanonicalPayload(operation, *request)));
}

template <typename TRequest>
bool Verify(const char* operation, const std::string& secret, const TRequest& request)
{
    if (secret.empty()) {
        return true;
    }
    if (request.auth_nonce().empty() || request.auth_tag().empty() || request.auth_timestamp_ms() <= 0) {
        return false;
    }
    const std::string expected = ComputeHmac(secret, CanonicalPayload(operation, request));
    return expected.size() == request.auth_tag().size() &&
           CRYPTO_memcmp(expected.data(), request.auth_tag().data(), expected.size()) == 0;
}

}  // namespace

std::int64_t CurrentUnixTimeMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
        .count();
}

void SignPluginRequest(const std::string& secret, dcp::worker::v1::RegisterModelRequest* request)
{
    Sign("register", secret, request);
}

void SignPluginRequest(const std::string& secret, dcp::worker::v1::RenewModelRequest* request)
{
    Sign("renew", secret, request);
}

void SignPluginRequest(const std::string& secret, dcp::worker::v1::UnregisterModelRequest* request)
{
    Sign("unregister", secret, request);
}

bool VerifyPluginRequest(const std::string& secret, const dcp::worker::v1::RegisterModelRequest& request)
{
    return Verify("register", secret, request);
}

bool VerifyPluginRequest(const std::string& secret, const dcp::worker::v1::RenewModelRequest& request)
{
    return Verify("renew", secret, request);
}

bool VerifyPluginRequest(const std::string& secret, const dcp::worker::v1::UnregisterModelRequest& request)
{
    return Verify("unregister", secret, request);
}

void SignControlPlaneRequest(const std::string& secret, dcp::v1::RegisterWorkerRequest* request)
{
    Sign("worker-register", secret, request);
}

void SignControlPlaneRequest(const std::string& secret, dcp::v1::UnregisterWorkerRequest* request)
{
    Sign("worker-unregister", secret, request);
}

void SignControlPlaneRequest(const std::string& secret, dcp::v1::UpdateWorkerAlgorithmsRequest* request)
{
    Sign("worker-algorithms", secret, request);
}

void SignControlPlaneRequest(const std::string& secret, dcp::v1::ReportWorkerSnapshotRequest* request)
{
    Sign("worker-snapshot", secret, request);
}

bool VerifyControlPlaneRequest(const std::string& secret, const dcp::v1::RegisterWorkerRequest& request)
{
    return Verify("worker-register", secret, request);
}

bool VerifyControlPlaneRequest(const std::string& secret, const dcp::v1::UnregisterWorkerRequest& request)
{
    return Verify("worker-unregister", secret, request);
}

bool VerifyControlPlaneRequest(const std::string& secret, const dcp::v1::UpdateWorkerAlgorithmsRequest& request)
{
    return Verify("worker-algorithms", secret, request);
}

bool VerifyControlPlaneRequest(const std::string& secret, const dcp::v1::ReportWorkerSnapshotRequest& request)
{
    return Verify("worker-snapshot", secret, request);
}

}  // namespace dcp
