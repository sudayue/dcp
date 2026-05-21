/**
 * @file ResultCleanup.cpp
 * @brief 结果文件清理实现
 *
 * 根据保留策略删除过期的 Bellhop 结果文件，支持：
 * - 按文件年龄自动清理
 * - 统计结果文件总大小和数量
 * - 可配置的保留时间
 *
 * @section result_file_patterns 结果文件匹配规则
 *
 * 本模块识别以下 Bellhop 结果文件模式：
 * - bellhop_tl_*.json：主要结果文件
 * - *_bellhop.json：中间配置文件
 * - *_tlt.txt：传输损失文本文件
 *
 * @see dcp::ResultCleanup
 */

#include "ResultCleanup.h"

#include <chrono>

namespace dcp {

namespace {

/**
 * @brief 获取当前时间点
 *
 * 封装 std::filesystem::file_time_type::clock::now()，
 * 便于测试时注入模拟时间。
 *
 * @return 当前时间点
 */
std::filesystem::file_time_type GetCurrentTime() {
    return std::filesystem::file_time_type::clock::now();
}

}  // namespace

/**
 * @brief 构造函数
 *
 * 初始化清理器，指定输出目录和保留时间。
 *
 * @param outputDir 输出目录路径
 * @param retentionHours 文件保留时间（小时），默认 24
 */
ResultCleanup::ResultCleanup(const std::string& outputDir, int retentionHours)
    : m_outputDir(outputDir),
      m_retentionHours(retentionHours) {
}

/**
 * @brief 清理过期结果文件
 *
 * 遍历输出目录，删除超过保留时间的结果文件。
 *
 * 清理流程：
 * 1. 检查目录是否存在
 * 2. 遍历目录中的所有文件
 * 3. 过滤非结果文件
 * 4. 检查文件年龄
 * 5. 删除过期文件
 *
 * @return 删除的文件数量
 */
int ResultCleanup::Cleanup() {
    int deletedCount = 0;

    std::error_code ec;
    // 步骤 1：检查目录是否存在
    if (!std::filesystem::exists(m_outputDir, ec)) {
        return 0;
    }

    // 步骤 2-5：遍历并清理过期文件
    for (const auto& entry : std::filesystem::directory_iterator(m_outputDir, ec)) {
        if (ec) {
            break;  // 遍历出错，终止处理
        }

        // 跳过非普通文件（目录、符号链接等）
        if (!entry.is_regular_file()) {
            continue;
        }

        // 跳过非结果文件
        if (!IsResultFile(entry.path())) {
            continue;
        }

        // 检查文件年龄，删除过期文件
        const int ageHours = GetFileAgeHours(entry.path());
        if (ageHours >= m_retentionHours.load(std::memory_order_relaxed)) {
            std::filesystem::remove(entry.path(), ec);
            if (!ec) {
                ++deletedCount;
            }
        }
    }

    return deletedCount;
}

/**
 * @brief 获取结果文件总大小
 *
 * 遍历输出目录，统计所有结果文件的总字节数。
 *
 * @return 总字节数，目录不存在时返回 0
 */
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

/**
 * @brief 获取结果文件数量
 *
 * 遍历输出目录，统计结果文件的数量。
 *
 * @return 文件数量，目录不存在时返回 0
 */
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

/**
 * @brief 判断是否为结果文件
 *
 * 根据文件名模式判断是否为 Bellhop 结果文件。
 *
 * 匹配规则：
 * - bellhop_tl_*.json：主要结果文件
 * - *_bellhop.json：中间配置文件
 * - *_tlt.txt：传输损失文本文件
 *
 * @param path 文件路径
 * @return 是否为结果文件
 */
bool ResultCleanup::IsResultFile(const std::filesystem::path& path) {
    const std::string filename = path.filename().string();

    // 用于检查字符串后缀的 lambda（兼容 C++17，std::string::ends_with 是 C++20）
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

/**
 * @brief 获取文件年龄（小时）
 *
 * 根据文件最后修改时间计算文件年龄。
 *
 * @param path 文件路径
 * @return 年龄（小时），获取失败时返回 0
 */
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
