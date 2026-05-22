/**
 * @file ResultCleanup.h
 * @brief 结果文件清理
 *
 * 根据保留策略清理过期结果文件。文件匹配模式可通过 AddPattern 注册，
 * 不再硬编码特定算法文件名。
 */

#ifndef DCP_MASTER_RESULT_CLEANUP_H
#define DCP_MASTER_RESULT_CLEANUP_H

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

namespace dcp {

class ResultCleanup {
public:
    explicit ResultCleanup(const std::string& outputDir, int retentionHours = 24);

    void SetRetentionHours(int hours) { m_retentionHours.store(hours, std::memory_order_relaxed); }
    int GetRetentionHours() const { return m_retentionHours.load(std::memory_order_relaxed); }

    /**
     * @brief 注册结果文件匹配模式
     *
     * 支持简单通配符：前缀匹配（"bellhop_tl_"）和后缀匹配（"_tlt.txt"）。
     * 调用方可在启动时注册插件声明的结果文件模式。
     */
    static void AddPattern(const std::string& pattern);

    int Cleanup();
    uint64_t GetTotalSize() const;
    int GetFileCount() const;

    /**
     * @brief 判断是否为结果文件（检查所有已注册模式）
     */
    static bool IsResultFile(const std::filesystem::path& path);

    static int GetFileAgeHours(const std::filesystem::path& path);

private:
    std::string m_outputDir;
    std::atomic<int> m_retentionHours{24};

    static std::mutex s_patternMutex;
    static std::vector<std::string> s_patterns;
};

}  // namespace dcp

#endif  // DCP_MASTER_RESULT_CLEANUP_H
