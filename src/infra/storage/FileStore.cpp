#include "FileStore.h"

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <dirent.h>
#include <limits>
#include <map>
#include <mutex>
#include <stdexcept>
#include <unordered_set>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <sqlite3.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include "infra/file/UniqueFileDescriptor.h"
#include "infra/identity/Uuid.h"
#include "infra/log/Log.h"

namespace dcp::storage {
namespace {
constexpr std::size_t kWriteChunkBytes = 64 * 1024;
constexpr std::size_t kMaxWriteBytes = 1024 * 1024;
constexpr std::string_view kResultPrefix = "Result-";
constexpr std::size_t kUuidTextBytes = 36;
constexpr std::size_t kResultSuffixBytes = 4;
constexpr int kRetentionSchemaVersion = 1;
constexpr std::string_view kRetentionIndex = "results.sqlite3";

using Statement = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;

Statement Prepare(sqlite3* database, const char* sql)
{
    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(database, sql, -1, &statement, nullptr) != SQLITE_OK) {
        throw std::runtime_error("准备结果留存索引操作失败：" + std::string(sqlite3_errmsg(database)));
    }
    return Statement(statement, sqlite3_finalize);
}

void Execute(sqlite3* database, const char* sql)
{
    if (sqlite3_exec(database, sql, nullptr, nullptr, nullptr) != SQLITE_OK) {
        throw std::runtime_error("更新结果留存索引失败：" + std::string(sqlite3_errmsg(database)));
    }
}

std::int64_t UtcMilliseconds(FileTimePoint instant)
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(instant.time_since_epoch()).count();
}

FileTimePoint UtcFromMilliseconds(std::int64_t milliseconds)
{
    const auto maximum = std::chrono::duration_cast<std::chrono::milliseconds>(FileTimePoint::max().time_since_epoch());
    if (milliseconds <= 0 || milliseconds >= maximum.count()) {
        throw std::runtime_error("结果留存索引包含无效的 UTC 时间");
    }
    return FileTimePoint(std::chrono::milliseconds(milliseconds));
}

std::string StorageError(std::string_view action)
{
    return std::string(action) + ": " + std::strerror(errno);
}

struct StorageResources
{
    file::UniqueFileDescriptor directory;
    file::UniqueFileDescriptor owner;
    mutable std::mutex mutex;
    std::size_t usedSize = 0;       ///< 受管文件与预留的逻辑总容量，单位字节。
    std::size_t unwrittenSize = 0;  ///< 全部尚未写入的预留容量，单位字节。
    std::size_t readers = 0;
    std::size_t cleanupFailures = 0;
    std::size_t readFailures = 0;
    bool cleanupBlocked = false;
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> database{nullptr, sqlite3_close};
    bool persistent = false;
};

enum class FilePhase
{
    kReserved,
    kWriting,
    kReady
};
struct StoredFile
{
    explicit StoredFile(std::shared_ptr<StorageResources> resources)
        : resources(std::move(resources))
    {
        token = GenerateUuidV4();
        temporaryName = std::string(kResultPrefix) + token + ".tmp";
        publishedName = std::string(kResultPrefix) + token + ".bin";
    }
    ~StoredFile()
    {
        if (physicallyReleased || (resources->persistent && retention)) {
            return;
        }
        // 物理文件先释放，容量后归还；最后一个下载结束前不释放磁盘额度。
        bool released = true;
        if (temporaryCreated && unlinkat(resources->directory.Get(), temporaryName.c_str(), 0) != 0 &&
            errno != ENOENT) {
            released = false;
        }
        if (publishedCreated && unlinkat(resources->directory.Get(), publishedName.c_str(), 0) != 0 &&
            errno != ENOENT) {
            released = false;
        }
        std::lock_guard<std::mutex> lock(resources->mutex);
        if (released) {
            resources->usedSize -= accountedSize;
            resources->unwrittenSize -= unwrittenSize;
        } else {
            if (resources->cleanupFailures != std::numeric_limits<std::size_t>::max()) {
                ++resources->cleanupFailures;
            }
            resources->cleanupBlocked = true;
            ERRLOG("结果文件清理失败，保留占用额度并停止接纳新结果");
        }
    }
    std::shared_ptr<StorageResources> resources;
    std::string token;
    std::string temporaryName;
    std::string publishedName;
    dev_t device = 0;
    ino_t inode = 0;
    FilePhase phase = FilePhase::kReserved;
    std::size_t accountedSize = 0;  ///< 本文件计入总额的逻辑容量，单位字节。
    std::size_t unwrittenSize = 0;  ///< 本文件尚未写入的预留容量，单位字节。
    std::size_t size = 0;
    bool temporaryCreated = false;
    bool publishedCreated = false;
    std::optional<FileRetention> retention;
    bool pendingDelete = false;
    bool deletionRecorded = false;
    bool physicallyReleased = false;
};

bool IsManagedName(std::string_view name)
{
    // 只接纳 Result-<规范 UUID v4>.tmp/.bin，布局变化不能扩大旧代清理范围。
    if (name.size() != kResultPrefix.size() + kUuidTextBytes + kResultSuffixBytes ||
        name.substr(0, kResultPrefix.size()) != kResultPrefix) {
        return false;
    }
    const auto suffix = name.substr(name.size() - kResultSuffixBytes);
    return (suffix == ".tmp" || suffix == ".bin") && IsValidUuid(name.substr(kResultPrefix.size(), kUuidTextBytes));
}

bool CleanupOrphans(int directoryDescriptor, const std::unordered_set<std::string>& retained = {})
{
    const int duplicate = dup(directoryDescriptor);
    if (duplicate < 0) {
        throw std::runtime_error(StorageError("无法读取受管结果目录"));
    }
    DIR* rawDirectory = fdopendir(duplicate);
    if (!rawDirectory) {
        close(duplicate);
        throw std::runtime_error(StorageError("无法枚举受管结果目录"));
    }
    const auto closeDirectory = [](DIR* directory) { return closedir(directory); };
    const std::unique_ptr<DIR, decltype(closeDirectory)> directory(rawDirectory, closeDirectory);
    bool onlyManagedEntries = true;
    while (true) {
        errno = 0;
        const auto* entry = readdir(directory.get());
        if (!entry) {
            if (errno != 0) {
                throw std::runtime_error(StorageError("读取受管结果目录失败"));
            }
            break;
        }
        if (!IsManagedName(entry->d_name)) {
            const std::string_view name(entry->d_name);
            if (name != "." && name != ".." && name != ".DcpResultOwner") {
                onlyManagedEntries = false;
            }
            continue;
        }
        if (retained.count(entry->d_name) != 0) {
            continue;
        }
        struct stat status
        {
        };
        if (fstatat(directoryDescriptor, entry->d_name, &status, AT_SYMLINK_NOFOLLOW) != 0) {
            throw std::runtime_error(StorageError("读取孤立结果属性失败"));
        }
        if ((S_ISREG(status.st_mode) || S_ISLNK(status.st_mode)) &&
            unlinkat(directoryDescriptor, entry->d_name, 0) != 0) {
            throw std::runtime_error(StorageError("清理孤立结果失败"));
        }
        if (!S_ISREG(status.st_mode) && !S_ISLNK(status.st_mode)) {
            onlyManagedEntries = false;
        }
    }
    return onlyManagedEntries;
}

void CleanupInactiveGenerations(const std::filesystem::path& current)
{
    const auto generation = current.filename().string();
    if (!IsValidUuid(generation)) {
        throw std::invalid_argument("代次载荷缓存目录必须以 UUID 命名");
    }
    const auto parent = current.parent_path();
    const file::UniqueFileDescriptor parentDirectory(open(parent.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    if (parentDirectory.Get() < 0) {
        throw std::runtime_error(StorageError("打开代次缓存父目录失败"));
    }
    for (const auto& entry : std::filesystem::directory_iterator(parent)) {
        const auto name = entry.path().filename().string();
        if (name == generation || !IsValidUuid(name)) {
            continue;
        }
        // 不跟随目录或 owner 符号链接；没有受管标记的目录不属于本存储。
        const file::UniqueFileDescriptor directory(
            openat(parentDirectory.Get(), name.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW)
        );
        if (directory.Get() < 0) {
            continue;
        }
        const file::UniqueFileDescriptor owner(
            openat(directory.Get(), ".DcpResultOwner", O_RDWR | O_CLOEXEC | O_NOFOLLOW)
        );
        if (owner.Get() < 0 || flock(owner.Get(), LOCK_EX | LOCK_NB) != 0) {
            continue;
        }
        // FileLease 也持有独占锁，只有实际使用期已结束的代次才能取得清理权。
        if (!CleanupOrphans(directory.Get())) {
            continue;
        }
        // UUID 代次不会复用；锁持有至目录移除完成，普通文件或未知子目录始终保留。
        // 清理器竞争时可能已有持锁者移除了同一目录，此时 ENOENT 等同于清理完成。
        if (unlinkat(directory.Get(), ".DcpResultOwner", 0) != 0 && errno != ENOENT) {
            throw std::runtime_error(StorageError("清理旧代次标记失败"));
        }
        if (unlinkat(parentDirectory.Get(), name.c_str(), AT_REMOVEDIR) != 0 && errno != ENOENT && errno != ENOTEMPTY) {
            throw std::runtime_error(StorageError("清理旧代次目录失败"));
        }
    }
}

}  // namespace

struct FileLease::Impl
{
    explicit Impl(std::shared_ptr<StoredFile> file)
        : file(std::move(file))
    {
    }
    ~Impl()
    {
        reader.Close();
        if (counted) {
            std::lock_guard<std::mutex> lock(file->resources->mutex);
            --file->resources->readers;
        }
    }
    bool Open(std::string& error)
    {
        std::lock_guard<std::mutex> lock(readerMutex);
        if (reader.Get() >= 0) {
            return true;
        }
        file::UniqueFileDescriptor candidate(
            openat(file->resources->directory.Get(), file->publishedName.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW)
        );
        struct stat status
        {
        };
        if (candidate.Get() < 0 || fstat(candidate.Get(), &status) != 0 || !S_ISREG(status.st_mode) ||
            status.st_dev != file->device || status.st_ino != file->inode) {
            error = "结果文件无法打开或已被外部替换";
            return false;
        }
        reader = std::move(candidate);
        return true;
    }
    std::shared_ptr<StoredFile> file;
    file::UniqueFileDescriptor reader;
    std::mutex readerMutex;
    bool counted = false;
    bool downloadFailed = false;
};
FileLease::FileLease(std::unique_ptr<Impl> impl)
    : m_impl(std::move(impl))
{
}
FileLease::FileLease(FileLease&& other) noexcept = default;
FileLease& FileLease::operator=(FileLease&& other) noexcept = default;
FileLease::~FileLease() = default;
std::size_t FileLease::Size() const noexcept
{
    return m_impl ? m_impl->file->size : 0;
}

bool FileLease::Read(std::size_t offset, char* buffer, std::size_t length, std::size_t& bytesRead, std::string& error)
    const
{
    bytesRead = 0;
    if (!m_impl || offset > Size() || (length != 0 && !buffer)) {
        error = "结果读取参数无效";
        return false;
    }
    if (!m_impl->Open(error)) {
        MarkReadFailed();
        return false;
    }
    const auto expected = std::min(length, Size() - offset);
    while (bytesRead < expected) {
        const auto chunkBytes = std::min(kWriteChunkBytes, expected - bytesRead);
        const auto fileOffset = static_cast<off_t>(offset + bytesRead);
        const auto readBytes = pread(m_impl->reader.Get(), buffer + bytesRead, chunkBytes, fileOffset);
        if (readBytes < 0 && errno == EINTR) {
            continue;
        }
        if (readBytes <= 0) {
            error = readBytes == 0 ? "结果文件长度异常，读取未完成" : StorageError("读取结果文件失败");
            MarkReadFailed();
            return false;
        }
        bytesRead += static_cast<std::size_t>(readBytes);
    }
    return true;
}

void FileLease::MarkReadFailed() const
{
    if (!m_impl) {
        return;
    }
    std::lock_guard<std::mutex> lock(m_impl->file->resources->mutex);
    if (!m_impl->downloadFailed) {
        m_impl->downloadFailed = true;
        ++m_impl->file->resources->readFailures;
    }
}

struct FileStore::Impl
{
    explicit Impl(FileStoreOptions options)
        : options(std::move(options))
        , resources(std::make_shared<StorageResources>())
    {
        if (this->options.directory.empty() || this->options.maxTotalSize == 0 || this->options.maxFileSize == 0 ||
            this->options.maxFileSize > this->options.maxTotalSize ||
            this->options.maxFileSize > static_cast<std::size_t>(std::numeric_limits<off_t>::max()) ||
            this->options.maxReaders == 0 || this->options.maxEntries == 0 || !this->options.utcNow ||
            (this->options.retentionMode == FileRetentionMode::kPersistent && this->options.cleanupInactiveGenerations
            )) {
            throw std::invalid_argument("结果存储目录、字节额度或下载容量无效");
        }
        std::filesystem::create_directories(this->options.directory);
        resources->directory =
            file::UniqueFileDescriptor(open(this->options.directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
        if (resources->directory.Get() < 0) {
            throw std::runtime_error(StorageError("打开结果存储目录失败"));
        }
        resources->owner = file::UniqueFileDescriptor(
            openat(resources->directory.Get(), ".DcpResultOwner", O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600)
        );
        if (resources->owner.Get() < 0 || flock(resources->owner.Get(), LOCK_EX | LOCK_NB) != 0) {
            throw std::runtime_error(StorageError("无法取得结果目录独占权"));
        }
        resources->persistent = this->options.retentionMode == FileRetentionMode::kPersistent;
        if (resources->persistent) {
            RestoreRetainedFiles();
        } else {
            struct stat indexStatus
            {
            };
            if (fstatat(resources->directory.Get(), kRetentionIndex.data(), &indexStatus, AT_SYMLINK_NOFOLLOW) == 0 ||
                errno != ENOENT) {
                throw std::runtime_error("临时存储不能接管持久结果目录，保留文件并拒绝启动");
            }
            CleanupOrphans(resources->directory.Get());
        }
        if (this->options.cleanupInactiveGenerations) {
            CleanupInactiveGenerations(this->options.directory);
        }
    }
    void RestoreRetainedFiles()
    {
        const auto indexPath = options.directory / kRetentionIndex;
        struct stat indexStatus
        {
        };
        const bool hasIndex = lstat(indexPath.c_str(), &indexStatus) == 0;
        if ((!hasIndex && errno != ENOENT) || (hasIndex && !S_ISREG(indexStatus.st_mode))) {
            throw std::runtime_error("结果留存索引不是可用的普通文件，保留目录并拒绝接纳");
        }
        if (!hasIndex) {
            for (const auto& entry : std::filesystem::directory_iterator(options.directory)) {
                if (entry.path().filename() != ".DcpResultOwner") {
                    throw std::runtime_error("非空结果目录缺少留存索引，须明确迁移后再启动");
                }
            }
        }
        const auto flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_FULLMUTEX | (hasIndex ? 0 : SQLITE_OPEN_CREATE);
        sqlite3* database = nullptr;
        const auto opened = sqlite3_open_v2(indexPath.c_str(), &database, flags, nullptr);
        resources->database.reset(database);
        if (opened != SQLITE_OK) {
            throw std::runtime_error("无法打开结果留存索引，保留文件并拒绝接纳");
        }
        sqlite3_busy_timeout(resources->database.get(), 1000);
        // DELETE journal 的最后一次提交还须同步 journal 名称删除；直接复用 SQLite 的 EXTRA 语义。
        Execute(resources->database.get(), "PRAGMA synchronous=EXTRA");
        if (!hasIndex) {
            Execute(resources->database.get(), "BEGIN IMMEDIATE");
            Execute(
                resources->database.get(),
                "CREATE TABLE results (object_id TEXT PRIMARY KEY NOT NULL, token TEXT UNIQUE NOT NULL, "
                "size INTEGER NOT NULL CHECK(size>=0), committed_utc_ms INTEGER NOT NULL, "
                "expires_utc_ms INTEGER NOT NULL, pending_delete INTEGER NOT NULL CHECK(pending_delete IN(0,1)))"
            );
            Execute(resources->database.get(), "PRAGMA user_version=1");
            Execute(resources->database.get(), "COMMIT");
            if (fsync(resources->directory.Get()) != 0) {
                throw std::runtime_error(StorageError("同步结果留存索引目录失败"));
            }
        }
        auto version = Prepare(resources->database.get(), "PRAGMA user_version");
        if (sqlite3_step(version.get()) != SQLITE_ROW ||
            sqlite3_column_int(version.get(), 0) != kRetentionSchemaVersion) {
            throw std::runtime_error("结果留存索引版本不支持，保留文件并拒绝接纳");
        }
        auto integrity = Prepare(resources->database.get(), "PRAGMA quick_check");
        if (sqlite3_step(integrity.get()) != SQLITE_ROW ||
            std::string(reinterpret_cast<const char*>(sqlite3_column_text(integrity.get(), 0))) != "ok") {
            throw std::runtime_error("结果留存索引校验失败，保留文件并拒绝接纳");
        }
        auto rows = Prepare(
            resources->database.get(),
            "SELECT object_id,token,size,committed_utc_ms,expires_utc_ms,pending_delete FROM results"
        );
        std::unordered_set<std::string> retainedNames;
        int code = SQLITE_OK;
        while ((code = sqlite3_step(rows.get())) == SQLITE_ROW) {
            auto file = std::make_shared<StoredFile>(resources);
            const auto text = [&rows](int column) {
                const auto* bytes = sqlite3_column_text(rows.get(), column);
                return bytes
                           ? std::string(reinterpret_cast<const char*>(bytes), sqlite3_column_bytes(rows.get(), column))
                           : std::string{};
            };
            const auto objectId = text(0);
            file->token = text(1);
            const auto size = sqlite3_column_int64(rows.get(), 2);
            const auto committed = UtcFromMilliseconds(sqlite3_column_int64(rows.get(), 3));
            const auto expires = UtcFromMilliseconds(sqlite3_column_int64(rows.get(), 4));
            const auto pending = sqlite3_column_int(rows.get(), 5);
            if (sqlite3_column_type(rows.get(), 0) != SQLITE_TEXT ||
                sqlite3_column_type(rows.get(), 1) != SQLITE_TEXT ||
                sqlite3_column_type(rows.get(), 2) != SQLITE_INTEGER ||
                sqlite3_column_type(rows.get(), 3) != SQLITE_INTEGER ||
                sqlite3_column_type(rows.get(), 4) != SQLITE_INTEGER ||
                sqlite3_column_type(rows.get(), 5) != SQLITE_INTEGER || objectId.empty() || objectId.size() > 128 ||
                !IsValidUuid(file->token) || size < 0 ||
                static_cast<std::uint64_t>(size) > std::numeric_limits<std::size_t>::max() || expires <= committed ||
                (pending != 0 && pending != 1) ||
                static_cast<std::size_t>(size) > std::numeric_limits<std::size_t>::max() - resources->usedSize) {
                throw std::runtime_error("结果留存索引记录无效，保留文件并拒绝接纳");
            }
            file->temporaryName = std::string(kResultPrefix) + file->token + ".tmp";
            file->publishedName = std::string(kResultPrefix) + file->token + ".bin";
            file->retention = FileRetention{committed, expires};
            file->pendingDelete = pending != 0;
            file->deletionRecorded = file->pendingDelete;
            struct stat status
            {
            };
            if (fstatat(resources->directory.Get(), file->publishedName.c_str(), &status, AT_SYMLINK_NOFOLLOW) != 0) {
                if (!file->pendingDelete || errno != ENOENT) {
                    throw std::runtime_error("已留存结果缺失，保留索引并拒绝接纳");
                }
            } else {
                if (!S_ISREG(status.st_mode) || status.st_size != size) {
                    throw std::runtime_error("已留存结果类型或长度不符，保留文件并拒绝接纳");
                }
                file->device = status.st_dev;
                file->inode = status.st_ino;
                file->publishedCreated = true;
            }
            file->size = static_cast<std::size_t>(size);
            file->accountedSize = file->size;
            file->phase = FilePhase::kReady;
            resources->usedSize += file->size;
            retainedNames.insert(file->publishedName);
            files.emplace(objectId, std::move(file));
        }
        if (code != SQLITE_DONE) {
            throw std::runtime_error("读取结果留存索引失败，保留文件并拒绝接纳");
        }
        // 全部已登记对象通过验证之后，才允许删除崩溃遗留的未登记候选。
        CleanupOrphans(resources->directory.Get(), retainedNames);
        if (fsync(resources->directory.Get()) != 0) {
            throw std::runtime_error(StorageError("同步结果孤立文件清理失败"));
        }
    }
    void MarkPending(StoredFile& file)
    {
        // 先撤销进程内候选，索引故障也不能让同时到达的迟到提交恢复它。
        file.pendingDelete = true;
        if (resources->persistent && file.retention && !file.deletionRecorded) {
            auto statement = Prepare(resources->database.get(), "UPDATE results SET pending_delete=1 WHERE token=?1");
            sqlite3_bind_text(statement.get(), 1, file.token.c_str(), -1, SQLITE_TRANSIENT);
            if (sqlite3_step(statement.get()) != SQLITE_DONE || sqlite3_changes(resources->database.get()) != 1) {
                throw std::runtime_error("标记结果待删除失败，保留文件与额度");
            }
            file.deletionRecorded = true;
        }
    }
    bool Erase(const std::string& objectId, const std::shared_ptr<StoredFile>& expected = {})
    {
        std::shared_ptr<StoredFile> removed;
        {
            std::lock_guard<std::mutex> lock(resources->mutex);
            const auto found = files.find(objectId);
            if (found == files.end() || (expected && found->second != expected)) {
                return false;
            }
            if (resources->persistent) {
                try {
                    MarkPending(*found->second);
                } catch (const std::exception& error) {
                    ++resources->cleanupFailures;
                    resources->cleanupBlocked = true;
                    ERRLOG("%s", error.what());
                    return false;
                }
                return true;
            }
            removed = std::move(found->second);
            files.erase(found);
        }
        return true;
    }
    FileStoreOptions options;
    std::shared_ptr<StorageResources> resources;
    std::map<std::string, std::shared_ptr<StoredFile>> files;
    std::string sweepCursor;
};

FileStore::FileStore(FileStoreOptions options)
    : m_impl(std::make_shared<Impl>(std::move(options)))
{
    if (m_impl->resources->persistent) {
        SweepExpired(m_impl->files.size());
    }
}
FileStore::~FileStore() = default;
std::optional<FileFailure> FileStore::Reserve(const std::string& objectId, std::size_t maxFileSize)
{
    if (objectId.empty() || objectId.size() > 128 || maxFileSize == 0 || maxFileSize > m_impl->options.maxFileSize) {
        return FileFailure{FileCode::kInvalidArgument, "结果预留标识或单次字节预算无效"};
    }
    struct statvfs filesystem
    {
    };
    if (fstatvfs(m_impl->resources->directory.Get(), &filesystem) != 0) {
        return FileFailure{FileCode::kStorageError, StorageError("读取结果目录可用空间失败")};
    }
    const auto maxBytes = std::numeric_limits<std::uint64_t>::max();
    const auto fragmentBytes = static_cast<std::uint64_t>(filesystem.f_frsize);
    const auto freeBlocks = static_cast<std::uint64_t>(filesystem.f_bavail);
    const auto availableBytes =
        fragmentBytes != 0 && freeBlocks > maxBytes / fragmentBytes ? maxBytes : freeBlocks * fragmentBytes;
    auto file = std::make_shared<StoredFile>(m_impl->resources);
    std::lock_guard<std::mutex> lock(m_impl->resources->mutex);
    if (m_impl->files.count(objectId) != 0) {
        return FileFailure{FileCode::kDuplicate, "结果预留标识重复"};
    }
    const auto& resources = *m_impl->resources;
    if (resources.cleanupBlocked) {
        return FileFailure{FileCode::kStorageError, "结果清理失败，需修复存储后重试清理"};
    }
    if (resources.usedSize > m_impl->options.maxTotalSize ||
        maxFileSize > m_impl->options.maxTotalSize - resources.usedSize ||
        m_impl->files.size() >= m_impl->options.maxEntries) {
        return FileFailure{FileCode::kCapacity, "结果存储总额度不足"};
    }
    if (availableBytes < m_impl->options.minFreeSize) {
        return FileFailure{FileCode::kCapacity, "结果目录可用空间低于安全水位"};
    }
    const auto usableBytes = availableBytes - m_impl->options.minFreeSize;
    if (resources.unwrittenSize > usableBytes || maxFileSize > usableBytes - resources.unwrittenSize) {
        return FileFailure{FileCode::kCapacity, "结果目录空间无法覆盖在途输出预留"};
    }
    m_impl->files.emplace(objectId, file);
    file->accountedSize = maxFileSize;
    file->unwrittenSize = maxFileSize;
    m_impl->resources->usedSize += maxFileSize;
    m_impl->resources->unwrittenSize += maxFileSize;
    return std::nullopt;
}

FilePublishResult FileStore::Publish(
    const std::string& objectId, std::string_view bytes, std::string_view expectedToken
)
{
    auto started = BeginWrite(objectId, bytes.size(), expectedToken);
    if (const auto* failure = std::get_if<FileFailure>(&started)) {
        return *failure;
    }
    auto& writer = std::get<FileWriter>(started);
    try {
        std::size_t offset = 0;
        while (offset < bytes.size()) {
            const auto length = std::min(kMaxWriteBytes, bytes.size() - offset);
            if (auto failure = writer.Write(bytes.substr(offset, length))) {
                return *failure;
            }
            offset += length;
        }
        return writer.Commit();
    } catch (const std::exception& error) {
        return FileFailure{FileCode::kStorageError, "流式载荷读取异常：" + std::string(error.what())};
    } catch (...) {
        return FileFailure{FileCode::kStorageError, "流式载荷读取发生未知异常"};
    }
}

struct FileWriter::Impl
{
    std::shared_ptr<FileStore::Impl> store;
    std::shared_ptr<StoredFile> file;
    std::string objectId;
    file::UniqueFileDescriptor writer;
    std::size_t length = 0;
    std::size_t written = 0;
    bool committed = false;
    std::optional<FileFailure> failure;

    ~Impl()
    {
        writer.Close();
        if (!committed && file) {
            store->Erase(objectId, file);
        }
    }
    FileFailure Fail(std::string message, FileCode code = FileCode::kStorageError)
    {
        failure = FileFailure{code, std::move(message)};
        writer.Close();
        store->Erase(objectId, file);
        // 文件身份必须保存至写入者退出，不能误删随后以相同标识创建的新对象。
        return *failure;
    }
};
FileWriter::FileWriter(std::unique_ptr<Impl> impl)
    : m_impl(std::move(impl))
{
}
FileWriter::FileWriter(FileWriter&&) noexcept = default;
FileWriter& FileWriter::operator=(FileWriter&&) noexcept = default;
FileWriter::~FileWriter() = default;

std::optional<FileFailure> FileWriter::Write(std::string_view bytes)
{
    if (!m_impl || m_impl->committed) {
        return FileFailure{FileCode::kNotReady, "文件写入会话已经结束"};
    }
    auto& state = *m_impl;
    if (state.failure) {
        return state.failure;
    }
    if (bytes.size() > kMaxWriteBytes || bytes.size() > state.length - state.written) {
        return state.Fail("输入块或累计长度超过预留", FileCode::kInvalidArgument);
    }
    try {
        std::size_t offset = 0;
        while (offset < bytes.size()) {
            const auto count = write(state.writer.Get(), bytes.data() + offset, bytes.size() - offset);
            if (count < 0 && errno == EINTR) {
                continue;
            }
            if (count <= 0) {
                return state.Fail(StorageError("写入载荷失败"));
            }
            offset += static_cast<std::size_t>(count);
        }
        state.written += bytes.size();
        return std::nullopt;
    } catch (const std::exception& error) {
        return state.Fail("载荷写入异常：" + std::string(error.what()));
    }
}
FilePublishResult FileWriter::Commit()
{
    if (!m_impl || m_impl->committed) {
        return FileFailure{FileCode::kNotReady, "文件写入会话已经结束"};
    }
    auto& state = *m_impl;
    if (state.failure) {
        return *state.failure;
    }
    if (state.written != state.length) {
        return state.Fail("载荷尚未完整接收", FileCode::kInvalidArgument);
    }
    auto& file = *state.file;
    const auto directory = file.resources->directory.Get();
    try {
        struct stat status
        {
        };
        if (fstat(state.writer.Get(), &status) != 0) {
            return state.Fail(StorageError("读取载荷属性失败"));
        }
        if (status.st_size < 0 || static_cast<std::uint64_t>(status.st_size) != state.length) {
            return state.Fail("载荷长度与声明不一致");
        }
        if (fsync(state.writer.Get()) != 0) {
            return state.Fail(StorageError("同步载荷失败"));
        }
        if (!state.writer.Close() ||
            linkat(directory, file.temporaryName.c_str(), directory, file.publishedName.c_str(), 0) != 0) {
            return state.Fail(StorageError("原子提交载荷失败"));
        }
        file.publishedCreated = true;
        if (unlinkat(directory, file.temporaryName.c_str(), 0) != 0) {
            return state.Fail(StorageError("清理临时名称失败"));
        }
        file.temporaryCreated = false;
        file::UniqueFileDescriptor reader(
            openat(directory, file.publishedName.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW)
        );
        if (reader.Get() < 0 || fstat(reader.Get(), &status) != 0) {
            return state.Fail(StorageError("打开已提交载荷或读取属性失败"));
        }
        if (!S_ISREG(status.st_mode)) {
            return state.Fail("已提交载荷不是普通文件");
        }
        if (status.st_size < 0 || static_cast<std::uint64_t>(status.st_size) != state.length) {
            return state.Fail("已提交载荷长度与声明不一致");
        }
        if (fsync(directory) != 0) {
            return state.Fail(StorageError("同步载荷目录失败"));
        }
        file.device = status.st_dev;
        file.inode = status.st_ino;
        std::lock_guard<std::mutex> lock(file.resources->mutex);
        const auto found = state.store->files.find(state.objectId);
        if (found == state.store->files.end() || found->second != state.file || file.pendingDelete) {
            // 不在存储锁内回滚；文件由此会话持有至析构，已经撤销的对象不会再次可见。
            state.failure = FileFailure{FileCode::kNotReady, "载荷写入期间预留已经撤销"};
            return *state.failure;
        }
        file.resources->usedSize -= file.accountedSize - state.length;
        file.resources->unwrittenSize -= file.unwrittenSize;
        file.accountedSize = state.length;
        file.unwrittenSize = 0;
        file.size = state.length;
        file.phase = FilePhase::kReady;
        state.committed = true;
        return FilePublication{file.size, file.token};
    } catch (const std::exception& error) {
        return state.Fail("载荷提交异常：" + std::string(error.what()));
    }
}
FileWriteResult FileStore::BeginWrite(const std::string& objectId, std::size_t length, std::string_view expectedToken)
{
    std::shared_ptr<StoredFile> file;
    {
        std::lock_guard<std::mutex> lock(m_impl->resources->mutex);
        const auto found = m_impl->files.find(objectId);
        if (found == m_impl->files.end() || found->second->phase != FilePhase::kReserved ||
            found->second->pendingDelete || (!expectedToken.empty() && found->second->token != expectedToken)) {
            return FileFailure{FileCode::kNotReady, "载荷未预留、已经提交或正在写入"};
        }
        file = found->second;
        file->phase = FilePhase::kWriting;
    }
    try {
        auto writer = std::make_unique<FileWriter::Impl>();
        writer->store = m_impl;
        writer->objectId = objectId;
        writer->file = file;
        writer->length = length;
        if (length > file->accountedSize) {
            return writer->Fail("载荷长度超过已预留容量", FileCode::kInvalidArgument);
        }
        writer->writer = file::UniqueFileDescriptor(openat(
            m_impl->resources->directory.Get(), file->temporaryName.c_str(),
            O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600
        ));
        if (writer->writer.Get() < 0) {
            return writer->Fail(StorageError("创建临时载荷失败"));
        }
        file->temporaryCreated = true;
        return FileWriter(std::move(writer));
    } catch (const std::exception& error) {
        // 分配或创建文件失败只撤销本次领取的登记，不影响同名新对象。
        m_impl->Erase(objectId, file);
        return FileFailure{FileCode::kStorageError, "开始载荷写入异常：" + std::string(error.what())};
    } catch (...) {
        m_impl->Erase(objectId, file);
        return FileFailure{FileCode::kStorageError, "开始载荷写入发生未知异常"};
    }
}

FileReadResult FileWriter::TakeFile()
{
    if (!m_impl || !m_impl->committed || !m_impl->file) {
        return FileFailure{FileCode::kNotReady, "只能转交一次已提交的载荷文件"};
    }
    auto& state = *m_impl;
    std::unique_ptr<FileLease::Impl> lease;
    try {
        lease = std::make_unique<FileLease::Impl>(state.file);
    } catch (...) {
        // 本地交付失败不能遗留无人持有的已提交缓存登记。
        state.store->Erase(state.objectId, state.file);
        throw;
    }
    {
        std::lock_guard<std::mutex> lock(state.file->resources->mutex);
        const auto found = state.store->files.find(state.objectId);
        if (found == state.store->files.end() || found->second != state.file || state.file->pendingDelete ||
            state.file->retention) {
            return FileFailure{FileCode::kNotFound, "载荷文件已经撤销"};
        }
        state.store->files.erase(found);
    }
    state.file.reset();
    return FileLease(std::move(lease));
}

FileReadResult FileWriter::ReadFile()
{
    if (!m_impl || !m_impl->committed || !m_impl->file) {
        return FileFailure{FileCode::kNotReady, "只能读取已提交且仍登记的载荷文件"};
    }
    auto lease = std::make_unique<FileLease::Impl>(m_impl->file);
    {
        std::lock_guard<std::mutex> lock(m_impl->file->resources->mutex);
        const auto found = m_impl->store->files.find(m_impl->objectId);
        if (found == m_impl->store->files.end() || found->second != m_impl->file || m_impl->file->pendingDelete) {
            return FileFailure{FileCode::kNotFound, "已提交载荷的登记已经撤销"};
        }
    }
    return FileLease(std::move(lease));
}

std::optional<std::string> FileStore::PublicationToken(const std::string& objectId, const FileLease& lease) const
{
    if (!lease.m_impl) {
        return std::nullopt;
    }
    std::lock_guard<std::mutex> lock(m_impl->resources->mutex);
    const auto found = m_impl->files.find(objectId);
    if (found == m_impl->files.end() || found->second != lease.m_impl->file ||
        found->second->phase != FilePhase::kReady || found->second->pendingDelete) {
        return std::nullopt;
    }
    return found->second->token;
}

std::optional<std::string> FileStore::ReservationToken(const std::string& objectId) const
{
    std::lock_guard<std::mutex> lock(m_impl->resources->mutex);
    const auto found = m_impl->files.find(objectId);
    if (found == m_impl->files.end() || found->second->pendingDelete) {
        return std::nullopt;
    }
    return found->second->token;
}

FileRetainResult FileStore::Retain(
    const std::string& objectId, const std::string& token, std::chrono::milliseconds lifetime
)
{
    if (lifetime.count() <= 0 || lifetime > std::chrono::hours(24 * 365)) {
        return FileFailure{FileCode::kInvalidArgument, "结果留存期无效"};
    }
    std::lock_guard<std::mutex> lock(m_impl->resources->mutex);
    const auto found = m_impl->files.find(objectId);
    if (found == m_impl->files.end() || found->second->token != token || found->second->phase != FilePhase::kReady ||
        found->second->pendingDelete) {
        return FileFailure{FileCode::kNotFound, "结果候选已撤销或发布身份不符"};
    }
    auto& file = *found->second;
    if (file.retention) {
        return *file.retention;
    }
    const auto committed = FileTimePoint(std::chrono::milliseconds(UtcMilliseconds(UtcNow())));
    if (committed <= FileTimePoint{} || committed > FileTimePoint::max() - lifetime) {
        return FileFailure{FileCode::kInvalidArgument, "结果提交 UTC 无效"};
    }
    const FileRetention retention{committed, committed + lifetime};
    try {
        if (m_impl->resources->persistent) {
            auto statement = Prepare(
                m_impl->resources->database.get(),
                "INSERT INTO results(object_id,token,size,committed_utc_ms,expires_utc_ms,"
                "pending_delete) VALUES(?1,?2,?3,?4,?5,0)"
            );
            sqlite3_bind_text(statement.get(), 1, objectId.data(), static_cast<int>(objectId.size()), SQLITE_TRANSIENT);
            sqlite3_bind_text(statement.get(), 2, token.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int64(statement.get(), 3, static_cast<sqlite3_int64>(file.size));
            sqlite3_bind_int64(statement.get(), 4, UtcMilliseconds(retention.committedAtUtc));
            sqlite3_bind_int64(statement.get(), 5, UtcMilliseconds(retention.expiresAtUtc));
            if (sqlite3_step(statement.get()) != SQLITE_DONE) {
                return FileFailure{
                    FileCode::kStorageError,
                    "提交结果留存索引失败：" + std::string(sqlite3_errmsg(m_impl->resources->database.get()))
                };
            }
        }
        file.retention = retention;
        return retention;
    } catch (const std::exception& error) {
        return FileFailure{FileCode::kStorageError, error.what()};
    }
}

std::optional<FileRetention> FileStore::Retention(const std::string& objectId) const
{
    std::lock_guard<std::mutex> lock(m_impl->resources->mutex);
    const auto found = m_impl->files.find(objectId);
    if (found == m_impl->files.end()) {
        return std::nullopt;
    }
    return found->second->retention;
}

FileTimePoint FileStore::UtcNow() const
{
    return m_impl->options.utcNow();
}

void FileStore::SweepExpired(std::size_t batchSize)
{
    const auto now = UtcNow();
    std::lock_guard<std::mutex> lock(m_impl->resources->mutex);
    if (m_impl->resources->persistent) {
        m_impl->resources->cleanupBlocked = false;
    }
    std::size_t processed = 0;
    auto found = m_impl->files.upper_bound(m_impl->sweepCursor);
    if (found == m_impl->files.end()) {
        found = m_impl->files.begin();
    }
    for (; found != m_impl->files.end() && processed < batchSize;) {
        auto& file = *found->second;
        m_impl->sweepCursor = found->first;
        if (!file.pendingDelete && (!file.retention || now < file.retention->expiresAtUtc)) {
            ++found;
            continue;
        }
        ++processed;
        try {
            m_impl->MarkPending(file);
            // map 是唯一所有者时才可删除；写入会话、本地正文和下载租约都覆盖真实使用尾部。
            if (found->second.use_count() != 1) {
                ++found;
                continue;
            }
            const auto directory = m_impl->resources->directory.Get();
            if ((file.temporaryCreated && unlinkat(directory, file.temporaryName.c_str(), 0) != 0 && errno != ENOENT) ||
                (file.publishedCreated && unlinkat(directory, file.publishedName.c_str(), 0) != 0 && errno != ENOENT) ||
                fsync(directory) != 0) {
                throw std::runtime_error(StorageError("物理删除结果或同步目录失败"));
            }
            if (m_impl->resources->persistent && file.retention) {
                auto statement = Prepare(
                    m_impl->resources->database.get(), "DELETE FROM results WHERE token=?1 AND pending_delete=1"
                );
                sqlite3_bind_text(statement.get(), 1, file.token.c_str(), -1, SQLITE_TRANSIENT);
                if (sqlite3_step(statement.get()) != SQLITE_DONE ||
                    sqlite3_changes(m_impl->resources->database.get()) != 1) {
                    throw std::runtime_error("删除结果留存索引失败，保留占用等待重试");
                }
            }
            m_impl->resources->usedSize -= file.accountedSize;
            m_impl->resources->unwrittenSize -= file.unwrittenSize;
            file.physicallyReleased = true;
            // 物理与索引删除完成后不再分配；physicallyReleased 使析构不重入存储锁。
            found = m_impl->files.erase(found);
        } catch (const std::exception& error) {
            ++m_impl->resources->cleanupFailures;
            m_impl->resources->cleanupBlocked = true;
            ERRLOG("%s", error.what());
            ++found;
        }
    }
}

FilePublishResult FileStore::Publish(
    const std::string& objectId, std::size_t length, const FileReadPort& read, std::string_view expectedToken
)
{
    auto started = BeginWrite(objectId, length, expectedToken);
    if (const auto* failure = std::get_if<FileFailure>(&started)) {
        return *failure;
    }
    auto& writer = std::get<FileWriter>(started);
    if (!read) {
        return FileFailure{FileCode::kInvalidArgument, "载荷读取端口为空"};
    }
    try {
        std::vector<char> buffer(std::min(length, kMaxWriteBytes));
        std::size_t offset = 0;
        while (offset < length) {
            const auto requested = std::min(buffer.size(), length - offset);
            std::size_t received = 0;
            std::string error;
            if (!read(offset, buffer.data(), requested, received, error) || received != requested) {
                return FileFailure{FileCode::kStorageError, "流式载荷读取失败：" + error};
            }
            if (auto failure = writer.Write(std::string_view(buffer.data(), received))) {
                return *failure;
            }
            offset += received;
        }
        return writer.Commit();
    } catch (const std::exception& error) {
        return FileFailure{FileCode::kStorageError, "流式载荷读取异常：" + std::string(error.what())};
    } catch (...) {
        return FileFailure{FileCode::kStorageError, "流式载荷读取发生未知异常"};
    }
}

bool FileStore::Release(const std::string& objectId, std::string_view expectedToken)
{
    std::shared_ptr<StoredFile> expected;
    if (!expectedToken.empty()) {
        std::lock_guard<std::mutex> lock(m_impl->resources->mutex);
        const auto found = m_impl->files.find(objectId);
        if (found == m_impl->files.end() || found->second->token != expectedToken) {
            return false;
        }
        expected = found->second;
    }
    const bool erased = m_impl->Erase(objectId, expected);
    expected.reset();
    if (erased && m_impl->resources->persistent) {
        SweepExpired();
    }
    return erased;
}
FileReadResult FileStore::Acquire(const std::string& objectId)
{
    std::unique_ptr<FileLease::Impl> lease;
    std::lock_guard<std::mutex> lock(m_impl->resources->mutex);
    const auto found = m_impl->files.find(objectId);
    if (found == m_impl->files.end()) {
        return FileFailure{FileCode::kNotFound, "结果未保存"};
    }
    if (found->second->pendingDelete) {
        return FileFailure{FileCode::kNotFound, "结果已到期或已撤销"};
    }
    const auto retention = found->second->retention;
    if (retention.has_value()) {
        const auto expiresAtUtc = retention->expiresAtUtc;
        if (UtcNow() >= expiresAtUtc) {
            return FileFailure{FileCode::kNotFound, "结果已到期或已撤销"};
        }
    }
    if (found->second->phase != FilePhase::kReady) {
        return FileFailure{FileCode::kNotReady, "结果尚未发布"};
    }
    if (m_impl->resources->readers >= m_impl->options.maxReaders) {
        return FileFailure{FileCode::kCapacity, "结果下载并发已满"};
    }
    lease = std::make_unique<FileLease::Impl>(found->second);
    ++m_impl->resources->readers;
    lease->counted = true;
    return FileLease(std::move(lease));
}
std::size_t FileStore::UsedSize() const
{
    std::lock_guard<std::mutex> lock(m_impl->resources->mutex);
    return m_impl->resources->usedSize;
}
std::size_t FileStore::EntryCount() const
{
    std::lock_guard<std::mutex> lock(m_impl->resources->mutex);
    return m_impl->files.size();
}
FileStoreSnapshot FileStore::Snapshot() const
{
    std::lock_guard<std::mutex> lock(m_impl->resources->mutex);
    const auto& resources = *m_impl->resources;
    FileStoreSnapshot snapshot;
    snapshot.usedSize = resources.usedSize;
    snapshot.reservedSize = resources.unwrittenSize;
    snapshot.entries = m_impl->files.size();
    snapshot.activeReaders = resources.readers;
    snapshot.cleanupFailures = resources.cleanupFailures;
    snapshot.readFailures = resources.readFailures;
    return snapshot;
}
}  // namespace dcp::storage
