/**
 * @file ProtocolValidation.cpp
 * @brief 公共协议字段校验实现
 */

#include "ProtocolValidation.h"

#include <cstddef>

namespace dcp {

bool IsValidRouteKey(std::string_view routeKey)
{
    constexpr std::size_t kMaxRouteKeyLength = 128;
    constexpr std::size_t kMaxSegmentLength = 64;

    if (routeKey.empty() || routeKey.size() > kMaxRouteKeyLength) {
        return false;
    }

    std::size_t segmentLength = 0;
    for (const char character : routeKey) {
        if (character == '/') {
            if (segmentLength == 0) {
                return false;
            }
            segmentLength = 0;
            continue;
        }

        const bool isLowercaseLetter = character >= 'a' && character <= 'z';
        const bool isDigit = character >= '0' && character <= '9';
        if (!isLowercaseLetter && !isDigit && character != '_' && character != '-') {
            return false;
        }

        ++segmentLength;
        if (segmentLength > kMaxSegmentLength) {
            return false;
        }
    }

    return segmentLength != 0;
}

bool IsValidProcessId(std::int64_t processId)
{
    return processId > 0;
}

}  // namespace dcp
