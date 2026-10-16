/** @file FileStore.h
 * @brief 有界本地载荷存储；预留、提交与读取权覆盖完整物理资源生命周期。
 */
#ifndef DCP_INFRA_STORAGE_FILE_STORE_H
#define DCP_INFRA_STORAGE_FILE_STORE_H

#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

namespace dcp::storage {
enum class FileCode
{
    kNotFound,
    kNotReady,
    kCapacity,
    kDuplicate,
    kStorageError,
    kInvalidArgument
};
struct FileFailure
{
    FileCode code = FileCode::kStorageError;
    std::string message;
};

struct FileStoreOptions
{
    std::filesystem::path directory;
    std::size_t maxTotalSize = 1024 * 1024 * 1024;  ///< 所有受管文件与预留的总容量，单位字节。
    std::size_t maxFileSize = 128 * 1024 * 1024;    ///< 单文件容量上限，单位字节。
    std::size_t minFreeSize = 256 * 1024 * 1024;    ///< 必须保留的磁盘空闲容量，单位字节。
    std::size_t maxReaders = 16;
    /// 用于 UUID 代次缓存目录；清理同级已无独占持有者的受管文件及空代次目录，不恢复任务。
    bool cleanupInactiveGenerations = false;
};

/** @brief 已原子发布的文件元数据；不借读取租约、不消耗下载容量。 */
struct FilePublication
{
    std::size_t length;
    std::string sha256;
};
using FilePublishResult = std::variant<FilePublication, FileFailure>;

/** @brief 同一同步边界采样的存储运维值；usedSize 包含预留和下载持有的逻辑过期文件。 */
struct FileStoreSnapshot
{
    std::size_t usedSize = 0;      ///< 已占用及已预留的逻辑总容量，单位字节。
    std::size_t reservedSize = 0;  ///< 尚未写入的预留容量，单位字节。
    std::size_t entries = 0;
    std::size_t activeReaders = 0;
    std::size_t cleanupFailures = 0;
    std::size_t readFailures = 0;
    bool cleanupFailed = false;
};

/** @brief 本地读取权持有文件与目录独占权；逻辑清理和 Store 销毁均不会截断既有读取。 */
class FileLease
{
public:
    FileLease(FileLease&& other) noexcept;
    FileLease& operator=(FileLease&& other) noexcept;
    ~FileLease();
    FileLease(const FileLease&) = delete;
    FileLease& operator=(const FileLease&) = delete;
    std::size_t Size() const noexcept;
    const std::string& Sha256() const noexcept;
    /** @brief 首次读取时打开且验证结果文件，租约结束关闭；保留结果不常驻 FD。
     * 按显式偏移读取不超过 length 字节；借用 buffer 仅持续到返回。
     * @return 完整读取或到已知结果边界时为 true；存储故障返回 false，不报告截断成功。
     */
    bool Read(std::size_t offset, char* buffer, std::size_t length, std::size_t& bytesRead, std::string& error) const;
    /** @brief 记录本次下载失败；文件读取或 HTTP 写出失败可重复通知，但一个租约只计数一次。 */
    void MarkReadFailed() const;

private:
    friend class FileStore;
    friend class FileWriter;
    struct Impl;
    explicit FileLease(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> m_impl;
};
using FileReadResult = std::variant<FileLease, FileFailure>;
/** @brief 同步有界读取；完整读取本次请求才能成功，借用缓冲只持续到返回。 */
using FileReadPort = std::function<bool(std::size_t, char*, std::size_t, std::size_t&, std::string&)>;

/** @brief 单次写入所有者；Write/Commit 由调用方串行调用，析构回滚未提交对象。 */
class FileWriter
{
public:
    FileWriter(FileWriter&&) noexcept;
    FileWriter& operator=(FileWriter&&) noexcept;
    ~FileWriter();
    FileWriter(const FileWriter&) = delete;
    FileWriter& operator=(const FileWriter&) = delete;
    /** @brief 顺序追加不超过单块上限的字节；错误撤销本次写入，不能再次提交。 */
    std::optional<FileFailure> Write(std::string_view bytes);
    /** @brief 完整长度及摘要匹配后原子提交；失败或销毁自动回滚。 */
    FilePublishResult Commit();
    /** @brief 提交后把文件独占转交给本地载荷，移除存储登记。
     * 不占用 HTTP 下载名额；转交只能成功一次，文件字节计费保持到最后读取者退出。
     */
    FileReadResult TakeFile();
    /** @brief 提交后取得本地读取权，保留业务登记；不占用下载名额。 */
    FileReadResult ReadFile();

private:
    friend class FileStore;
    struct Impl;
    explicit FileWriter(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> m_impl;
};
using FileWriteResult = std::variant<FileWriter, FileFailure>;

/** @brief 方法使用期须覆盖 Store；已返回的写入者和读取权可以独立存活。 */
class FileStore
{
public:
    /** @brief 独占受管目录并清理上次运行的自有孤立文件；不恢复旧任务元数据。
     * @throws std::invalid_argument 配置无效；std::runtime_error 目录或独占权不可用。
     */
    explicit FileStore(FileStoreOptions options);
    ~FileStore();
    FileStore(const FileStore&) = delete;
    FileStore& operator=(const FileStore&) = delete;
    /** @brief 接纳前同时预留逻辑字节和磁盘水位；objectId 仅作 map 键，不形成路径。 */
    std::optional<FileFailure> Reserve(const std::string& objectId, std::size_t maxFileSize);
    /** @brief 接管已预留的对象并开始增量写入；同一对象只能有一个写入者。
     * 写入者可独立于 Store 存活，持有目录和预算至提交或回滚。
     */
    FileWriteResult BeginWrite(const std::string& objectId, std::size_t length, std::string_view expectedSha256 = {});
    /** @brief 同步写入、长度核对与原子发布；失败释放本次预留，不覆盖新的同名登记。 */
    FilePublishResult Publish(const std::string& objectId, std::string_view bytes);
    /** @brief 有界流式写入；完整长度与可选SHA-256核对通过后原子发布。
     * 输入读取/校验失败或撤销预留时不发布；读函数不得重入本对象的发布方法。
     */
    FilePublishResult Publish(
        const std::string& objectId, std::size_t length, const FileReadPort& read, std::string_view expectedSha256 = {}
    );
    /** @brief 删除逻辑引用；正在写入或下载的文件占用保留到最后使用者退出。 */
    bool Release(const std::string& objectId);
    /** @brief 获取有界读取租约；业务有效期限由调用方在其同步边界内判断。 */
    FileReadResult Acquire(const std::string& objectId);
    /** @brief 核对读取权是否属于当前已提交对象；旧对象不匹配随后同名的预留。 */
    bool Owns(const std::string& objectId, const FileLease& lease) const;
    /** @brief 实际保留文件及未结束的输出预留总额，包括已逻辑删除但仍在下载的文件。 */
    /** @brief 返回含预留的受管逻辑容量，单位字节。 */
    std::size_t UsedSize() const;
    std::size_t EntryCount() const;
    /** @brief 只读运维快照，不影响接纳、保留期或调度。 */
    FileStoreSnapshot Snapshot() const;

private:
    friend class FileWriter;
    struct Impl;
    std::shared_ptr<Impl> m_impl;
};
}  // namespace dcp::storage

#endif  // DCP_INFRA_STORAGE_FILE_STORE_H
