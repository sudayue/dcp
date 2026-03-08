/**
 * @file ResultCleanup.cpp
 * @brief 结果文件清理实现
 *
 * 根据保留策略删除过期的 Bellhop 结果文件。
 *
 * @see dcp::ResultCleanup
 */

#include "ResultCleanup.h"

#include <chrono>

namespace dcp {

namespace {

/**
 * @brief 获取当前时间点
 * @return 当前时间点
 */
std::filesystem::file_time_type GetCurrentTime() {
    return std::filesystem::file_time_type::clock::now();
}

}  // namespace

ResultCleanup::ResultCleanup(const std::string& outputDir, int retentionHours)
    : m_outputDir(outputDir),
      m_retentionHours(retentionHours) {
}

int ResultCleanup::Cleanup() {
    int deletedCount = 0;

    std::error_code ec;
    if (!std::filesystem::exists(m_outputDir, ec)) {
        return 0;
    }

    for (const auto& entry : std::filesystem::directory_iterator(m_outputDir, ec)) {
        if (ec) {
            break;
        }

        if (!entry.is_regular_file()) {
            continue;
        }

        if (!IsResultFile(entry.path())) {
            continue;
        }

        const int ageHours = GetFileAgeHours(entry.path());
        if (ageHours >= m_retentionHours) {
            std::filesystem::remove(entry.path(), ec);
            if (!ec) {
                ++deletedCount;
            }
        }
    }

    return deletedCount;
}

uint64_t ResultCleanup::GetTotalSize() const {
    uint64_t totalSize = 0;

    std::error_code ec;
    if (!std::filesystem::exists(m_outputDir, ec)) {
        return 0;
    }

    for (const auto& entry : std::filesystem::directory_iterator(m_outputDir, ec)) {
        if (ec) {
            break;
        }

        if (!entry.is_regular_file()) {
            continue;
        }

        if (!IsResultFile(entry.path())) {
            continue;
        }

        totalSize += entry.file_size(ec);
    }

    return totalSize;
}

int ResultCleanup::GetFileCount() const {
    int count = 0;

    std::error_code ec;
    if (!std::filesystem::exists(m_outputDir, ec)) {
        return 0;
    }

    for (const auto& entry : std::filesystem::directory_iterator(m_outputDir, ec)) {
        if (ec) {
            break;
        }

        if (!entry.is_regular_file()) {
            continue;
        }

        if (IsResultFile(entry.path())) {
            ++count;
        }
    }

    return count;
}

bool ResultCleanup::IsResultFile(const std::filesystem::path& path) {
    const std::string filename = path.filename().string();

    // 用于检查字符串后缀的 lambda（兼容 C++17）
    auto endsWith = [](const std::string& str, const std::string& suffix) -> bool {
        return str.size() >= suffix.size() && 
               str.compare(str.size() - suffix.size(), suffix.size(), suffix) == 0;
    };

    // 检查 Bellhop 结果文件模式：bellhop_tl_*.json
    if (filename.find("bellhop_tl_") == 0 && endsWith(filename, ".json")) {
        return true;
    }

    // 检查中间文件：*_bellhop.json, *_tlt.txt
    if (endsWith(filename, "_bellhop.json") || endsWith(filename, "_tlt.txt")) {
        return true;
    }

    return false;
}

int ResultCleanup::GetFileAgeHours(const std::filesystem::path& path) {
    std::error_code ec;
    const auto fileTime = std::filesystem::last_write_time(path, ec);
    if (ec) {
        return 0;
    }

    const auto now = GetCurrentTime();
    const auto duration = now - fileTime;
    const auto hours = std::chrono::duration_cast<std::chrono::hours>(duration);

    return static_cast<int>(hours.count());
}

}  // namespace dcp
