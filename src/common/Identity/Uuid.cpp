/**
 * @file Identity/Uuid.cpp
 * @brief UUID 生成与校验实现（stduuid 适配，第三方头不外泄）
 *
 * 生成使用 Conan 管理的 stduuid；校验保留严格规范化小写 v4 逻辑
 * （stduuid 的 is_valid_uuid 接受大括号、任意大小写、任意版本与非规范连字符，
 * 不符合 DCP 合同）。
 */

#include "Identity/Uuid.h"

#include <uuid.h>  // stduuid（第三方，仅本文件出现）

#include <random>
#include <string>
#include <string_view>

namespace dcp {

std::string GenerateUuidV4()
{
    thread_local std::mt19937 engine(std::random_device{}());
    thread_local uuids::uuid_random_generator generator(engine);
    return uuids::to_string(generator());
}

bool IsValidUuid(std::string_view value)
{
    if (value.size() != 36) {
        return false;
    }

    for (std::size_t index = 0; index < value.size(); ++index) {
        const bool isSeparator = index == 8 || index == 13 || index == 18 || index == 23;
        if (isSeparator) {
            if (value[index] != '-') {
                return false;
            }
            continue;
        }

        const bool isDigit = value[index] >= '0' && value[index] <= '9';
        const bool isLowercaseHex = value[index] >= 'a' && value[index] <= 'f';
        if (!isDigit && !isLowercaseHex) {
            return false;
        }
    }

    const bool hasVersionFour = value[14] == '4';
    const bool hasRfcVariant = value[19] == '8' || value[19] == '9' || value[19] == 'a' || value[19] == 'b';
    return hasVersionFour && hasRfcVariant;
}

}  // namespace dcp
