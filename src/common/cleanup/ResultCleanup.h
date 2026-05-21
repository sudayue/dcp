/**
 * @file ResultCleanup.h
 * @brief 结果文件清理头文件
 *
 * 根据保留策略自动清理过期的 Bellhop 结果文件。
 *
 * @see dcp::BellhopAdapter
 */

#ifndef DCP_WORKER_ADAPTER_RESULT_CLEANUP_H
#define DCP_WORKER_ADAPTER_RESULT_CLEANUP_H

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>

namespace dcp {

/**
 * @class ResultCleanup
 * @brief 结果文件清理管理器
 *
 * 管理基于保留策略的结果文件自动清理，删除超过保留时间的文件。
 */
class ResultCleanup {
public:
    /**
     * @brief 构造函数
     * @param outputDir 输出目录
     * @param retentionHours 保留时间（小时），默认 24
     */
    explicit ResultCleanup(
        const std::string& outputDir,
        int retentionHours = 24);

    /**
     * @brief 设置保留时间
     * @param hours 保留时间（小时）
     */
    void SetRetentionHours(int hours) { m_retentionHours.store(hours, std::memory_order_relaxed); }

    /**
     * @brief 获取保留时间
     * @return 保留时间（小时）
     */
    int GetRetentionHours() const { return m_retentionHours.load(std::memory_order_relaxed); }

    /**
     * @brief 清理过期结果文件
     * @return 删除的文件数量
     */
    int Cleanup();

    /**
     * @brief 获取结果文件总大小
     * @return 总字节数
     */
    uint64_t GetTotalSize() const;

    /**
     * @brief 获取结果文件数量
     * @return 文件数量
     */
    int GetFileCount() const;

    /**
     * @brief 判断是否为结果文件
     * @param path 文件路径
     * @return 是否为结果文件
     */
    static bool IsResultFile(const std::filesystem::path& path);

    /**
     * @brief 获取文件年龄（小时）
     * @param path 文件路径
     * @return 年龄（小时）
     */
    static int GetFileAgeHours(const std::filesystem::path& path);

private:
    std::string m_outputDir;                ///< 输出目录
    std::atomic<int> m_retentionHours{24};  ///< 保留时间（小时），原子访问确保线程安全
};

}  // namespace dcp

#endif  // DCP_WORKER_ADAPTER_RESULT_CLEANUP_H
