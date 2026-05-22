/**
 * @file ResultCleanup.cpp
 * @brief 结果文件清理实现
 */

#include "ResultCleanup.h"

#include <chrono>
#include <mutex>

namespace dcp {

std::mutex ResultCleanup::s_patternMutex;
std::vector<std::string> ResultCleanup::s_patterns;

ResultCleanup::ResultCleanup(const std::string& outputDir, int retentionHours)
    : m_outputDir(outputDir),
      m_retentionHours(retentionHours) {}

void ResultCleanup::AddPattern(const std::string& pattern) {
    std::lock_guard<std::mutex> lock(s_patternMutex);
    s_patterns.push_back(pattern);
}

int ResultCleanup::Cleanup() {
    int deletedCount = 0;

    std::error_code ec;
    if (!std::filesystem::exists(m_outputDir, ec)) {
        return 0;
    }

    for (const auto& entry : std::filesystem::directory_iterator(m_outputDir, ec)) {
        if (ec) break;

        if (!entry.is_regular_file()) continue;
        if (!IsResultFile(entry.path())) continue;

        const int ageHours = GetFileAgeHours(entry.path());
        if (ageHours >= m_retentionHours.load(std::memory_order_relaxed)) {
            std::filesystem::remove(entry.path(), ec);
            if (!ec) ++deletedCount;
        }
    }

    return deletedCount;
}

uint64_t ResultCleanup::GetTotalSize() const {
    uint64_t totalSize = 0;
    std::error_code ec;
    if (!std::filesystem::exists(m_outputDir, ec)) return 0;

    for (const auto& entry : std::filesystem::directory_iterator(m_outputDir, ec)) {
        if (ec) break;
        if (!entry.is_regular_file()) continue;
        if (!IsResultFile(entry.path())) continue;
        totalSize += entry.file_size(ec);
    }
    return totalSize;
}

int ResultCleanup::GetFileCount() const {
    int count = 0;
    std::error_code ec;
    if (!std::filesystem::exists(m_outputDir, ec)) return 0;

    for (const auto& entry : std::filesystem::directory_iterator(m_outputDir, ec)) {
        if (ec) break;
        if (!entry.is_regular_file()) continue;
        if (IsResultFile(entry.path())) ++count;
    }
    return count;
}

bool ResultCleanup::IsResultFile(const std::filesystem::path& path) {
    const std::string filename = path.filename().string();

    auto endsWith = [](const std::string& str, const std::string& suffix) -> bool {
        return str.size() >= suffix.size() &&
               str.compare(str.size() - suffix.size(), suffix.size(), suffix) == 0;
    };
    auto startsWith = [](const std::string& str, const std::string& prefix) -> bool {
        return str.compare(0, prefix.size(), prefix) == 0;
    };

    std::lock_guard<std::mutex> lock(s_patternMutex);

    // 未注册任何模式时，使用默认行为（向后兼容）
    if (s_patterns.empty()) {
        return (startsWith(filename, "bellhop_tl_") && endsWith(filename, ".json")) ||
               endsWith(filename, "_bellhop.json") ||
               endsWith(filename, "_tlt.txt");
    }

    for (const auto& pattern : s_patterns) {
        if (!pattern.empty() && pattern.front() == '*') {
            if (endsWith(filename, pattern.substr(1))) return true;
        } else if (!pattern.empty() && pattern.back() == '*') {
            if (startsWith(filename, pattern.substr(0, pattern.size() - 1))) return true;
        } else {
            if (filename == pattern) return true;
        }
    }
    return false;
}

int ResultCleanup::GetFileAgeHours(const std::filesystem::path& path) {
    std::error_code ec;
    const auto fileTime = std::filesystem::last_write_time(path, ec);
    if (ec) return 0;

    const auto now = std::filesystem::file_time_type::clock::now();
    const auto duration = now - fileTime;
    const auto hours = std::chrono::duration_cast<std::chrono::hours>(duration);
    return static_cast<int>(hours.count());
}

}  // namespace dcp
