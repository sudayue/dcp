#include "ValueFormat.h"

#include <algorithm>

namespace dcp {
bool IsValidIdentifier(std::string_view value) noexcept
{
    if (value.empty() || value.size() > 128 || value.front() < 'a' || value.front() > 'z') {
        return false;
    }
    return std::all_of(value.begin(), value.end(), [](char character) {
        return (character >= 'a' && character <= 'z') || (character >= '0' && character <= '9') || character == '.' ||
               character == '_' || character == '-';
    });
}
bool IsValidRequestId(std::string_view value) noexcept
{
    return !value.empty() && value.size() <= 128 &&
           std::all_of(value.begin(), value.end(), [](unsigned char character) {
               return character >= 33 && character <= 126;
           });
}
bool IsCanonicalSha256(std::string_view value) noexcept
{
    return value.size() == 64 && std::all_of(value.begin(), value.end(), [](char character) {
               return (character >= '0' && character <= '9') || (character >= 'a' && character <= 'f');
           });
}
}  // namespace dcp
