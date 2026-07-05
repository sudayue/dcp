/**
 * @file model_id.cpp
 * @brief model_info.json 的 model_id 计算实现
 */

#include "model_id.h"

#include <openssl/sha.h>

#include <cstdio>

#include "loader_log.h"

namespace dcp {

std::string ComputeModelId(const std::string& jsonStr)
{
    unsigned char hash[SHA256_DIGEST_LENGTH];
    SHA256(reinterpret_cast<const unsigned char*>(jsonStr.data()), jsonStr.size(), hash);

    char modelId[32];
    for (int i = 0; i < 6; ++i) {  // 前 12 hex 位（6 字节）
        snprintf(modelId + i * 2, 3, "%02x", hash[i]);
    }
    modelId[12] = '\0';
    return modelId;
}

}  // namespace dcp
