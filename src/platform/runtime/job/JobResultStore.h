/** @file JobResultStore.h
 * @brief 有界结果磁盘存储；预留、发布与读取租约覆盖完整物理资源生命周期。
 */
#ifndef DCP_PLATFORM_RUNTIME_JOB__JOB_RESULT_STORE_H
#define DCP_PLATFORM_RUNTIME_JOB__JOB_RESULT_STORE_H

#include <cstddef>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

namespace dcp {
struct JobResultStoreOptions
{
    std::filesystem::path directory;
    std::size_t maxTotalBytes = 1024 * 1024 * 1024;
    std::size_t maxResultBytes = 128 * 1024 * 1024;
    std::size_t minFreeBytes = 256 * 1024 * 1024;
    std::size_t maxDownloads = 16;
};

enum class ResultStoreCode
{
    kNotFound,
    kNotReady,
    kCapacity,
    kDuplicate,
    kStorageError,
    kInvalidArgument
};
struct ResultStoreFailure
{
    ResultStoreCode code = ResultStoreCode::kStorageError;
    std::string message;
};

/** @brief 同一同步边界采样的存储运维值；usedBytes 包含预留和下载持有的逻辑过期文件。 */
struct JobResultStoreSnapshot
{
    std::size_t usedBytes = 0;
    std::size_t reservedBytes = 0;
    std::size_t entries = 0;
    std::size_t activeDownloads = 0;
    std::size_t cleanupFailures = 0;
    std::size_t downloadFailures = 0;
    bool cleanupFailed = false;
};

/** @brief 下载持有文件与目录独占权；逻辑清理和 Store 销毁均不会截断既有读取。 */
class JobResultLease
{
public:
    JobResultLease(JobResultLease&& other) noexcept;
    JobResultLease& operator=(JobResultLease&& other) noexcept;
    ~JobResultLease();
    JobResultLease(const JobResultLease&) = delete;
    JobResultLease& operator=(const JobResultLease&) = delete;
    std::size_t Size() const noexcept;
    /** @brief 首次读取时打开且验证结果文件，租约结束关闭；保留结果不常驻 FD。
     * 按显式偏移读取不超过 length 字节；借用 buffer 仅持续到返回。
     * @return 完整读取或到已知结果边界时为 true；存储故障返回 false，不报告截断成功。
     */
    bool Read(std::size_t offset, char* buffer, std::size_t length, std::size_t& bytesRead, std::string& error) const;
    /** @brief 记录本次下载失败；文件读取或 HTTP 写出失败可重复通知，但一个租约只计数一次。 */
    void MarkDownloadFailed() const;

private:
    friend class JobResultStore;
    struct Impl;
    explicit JobResultLease(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> m_impl;
};
using ResultStoreReadResult = std::variant<JobResultLease, ResultStoreFailure>;

/** @brief 调用方销毁前须排空存储方法；已返回的下载租约可以独立存活。 */
class JobResultStore
{
public:
    /** @brief 独占受管目录并清理上次运行的自有孤立文件；不恢复旧 Job 元数据。
     * @throws std::invalid_argument 配置无效；std::runtime_error 目录或独占权不可用。
     */
    explicit JobResultStore(JobResultStoreOptions options);
    ~JobResultStore();
    JobResultStore(const JobResultStore&) = delete;
    JobResultStore& operator=(const JobResultStore&) = delete;
    /** @brief 接纳前同时预留逻辑字节和磁盘水位；jobId 仅作 map 键，不形成路径。 */
    std::optional<ResultStoreFailure> Reserve(const std::string& jobId, std::size_t maxResultBytes);
    /** @brief 同步写入、长度核对与原子发布；失败释放本次预留，不覆盖新的同名登记。 */
    bool Publish(const std::string& jobId, std::string_view bytes, std::string& error);
    /** @brief 删除逻辑引用；正在写入或下载的文件占用保留到最后使用者退出。 */
    bool Release(const std::string& jobId);
    /** @brief 获取有界读取租约；有效期限由 JobRegistry 在同一查询事务内判断。 */
    ResultStoreReadResult Acquire(const std::string& jobId);
    /** @brief 实际保留文件及未结束的输出预留总额，包括已逻辑删除但仍在下载的文件。 */
    std::size_t UsedBytes() const;
    std::size_t EntryCount() const;
    /** @brief 只读运维快照，不影响接纳、保留期或调度。 */
    JobResultStoreSnapshot Snapshot() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
}  // namespace dcp

#endif  // DCP_PLATFORM_RUNTIME_JOB__JOB_RESULT_STORE_H
