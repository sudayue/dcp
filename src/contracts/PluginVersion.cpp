#include "PluginVersion.h"

#include <array>

namespace dcp {
namespace {
bool IsDigit(char value) noexcept
{
    return value >= '0' && value <= '9';
}
bool IsPart(char value) noexcept
{
    return IsDigit(value) || (value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z') || value == '-';
}
std::string_view TakePart(std::string_view& text) noexcept
{
    const auto end = text.find('.');
    const auto part = text.substr(0, end);
    text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1);
    return part;
}
bool Numeric(std::string_view value) noexcept
{
    if (value.empty()) {
        return false;
    }
    for (const auto character : value) {
        if (!IsDigit(character)) {
            return false;
        }
    }
    return true;
}
bool Identifiers(std::string_view value, bool prerelease) noexcept
{
    if (value.empty() || value.back() == '.') {
        return false;
    }
    while (!value.empty()) {
        const auto part = TakePart(value);
        if (part.empty() || (prerelease && Numeric(part) && part.size() > 1 && part.front() == '0')) {
            return false;
        }
        for (const auto character : part) {
            if (!IsPart(character)) {
                return false;
            }
        }
    }
    return true;
}
struct VersionParts
{
    std::array<std::string_view, 3> core{"0", "0", "0"};
    std::string_view prerelease;
};
bool Parse(std::string_view value, VersionParts& parts) noexcept
{
    if (value.empty() || value.size() > kMaxPluginVersionBytes) {
        return false;
    }
    if (value.front() == 'v' || value.front() == 'V') {
        value.remove_prefix(1);
    }
    const auto build = value.find('+');
    if (build != std::string_view::npos) {
        if (!Identifiers(value.substr(build + 1), false)) {
            return false;
        }
        value = value.substr(0, build);
    }
    const auto prerelease = value.find('-');
    if (prerelease != std::string_view::npos) {
        parts.prerelease = value.substr(prerelease + 1);
        if (!Identifiers(parts.prerelease, true)) {
            return false;
        }
        value = value.substr(0, prerelease);
    }
    if (value.empty() || value.back() == '.') {
        return false;
    }
    std::size_t index = 0;
    while (!value.empty()) {
        if (index == parts.core.size()) {
            return false;
        }
        const auto part = TakePart(value);
        if (!Numeric(part) || (part.size() > 1 && part.front() == '0')) {
            return false;
        }
        parts.core[index++] = part;
    }
    return true;
}
int CompareNumber(std::string_view left, std::string_view right) noexcept
{
    if (left.size() != right.size()) {
        return left.size() < right.size() ? -1 : 1;
    }
    return left.compare(right);
}
}  // namespace
bool IsValidPluginVersion(std::string_view value) noexcept
{
    VersionParts parts;
    return Parse(value, parts);
}
int ComparePluginVersions(std::string_view left, std::string_view right) noexcept
{
    VersionParts first;
    VersionParts second;
    if (!Parse(left, first) || !Parse(right, second)) {
        return left.compare(right);
    }
    for (std::size_t index = 0; index < first.core.size(); ++index) {
        const auto compared = CompareNumber(first.core[index], second.core[index]);
        if (compared != 0) {
            return compared;
        }
    }
    if (first.prerelease.empty() || second.prerelease.empty()) {
        if (first.prerelease == second.prerelease) {
            return 0;
        }
        return first.prerelease.empty() ? 1 : -1;
    }
    while (!first.prerelease.empty() && !second.prerelease.empty()) {
        const auto firstPart = TakePart(first.prerelease);
        const auto secondPart = TakePart(second.prerelease);
        const bool firstNumeric = Numeric(firstPart);
        const bool secondNumeric = Numeric(secondPart);
        if (firstNumeric != secondNumeric) {
            return firstNumeric ? -1 : 1;
        }
        const auto compared = firstNumeric ? CompareNumber(firstPart, secondPart) : firstPart.compare(secondPart);
        if (compared != 0) {
            return compared;
        }
    }
    if (first.prerelease.empty() == second.prerelease.empty()) {
        return 0;
    }
    return first.prerelease.empty() ? -1 : 1;
}
}  // namespace dcp
