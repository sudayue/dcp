#include "JobResultStore.h"

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <dirent.h>
#include <limits>
#include <map>
#include <mutex>
#include <stdexcept>
#include <utility>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include "Identity/Uuid.h"
#include "Log/Log.h"

namespace dcp {
namespace {
constexpr std::size_t kWriteChunkBytes = 64 * 1024;
constexpr std::string_view kResultPrefix = "Result-";

std::string StorageError(std::string_view action)
{
    return std::string(action) + "：" + std::strerror(errno);
}

class FileDescriptor
{
public:
    explicit FileDescriptor(int descriptor = -1)
        : m_descriptor(descriptor)
    {
    }
    ~FileDescriptor()
    {
        if (m_descriptor >= 0) {
            close(m_descriptor);
        }
    }
    FileDescriptor(const FileDescriptor&) = delete;
    FileDescriptor& operator=(const FileDescriptor&) = delete;
    FileDescriptor(FileDescriptor&& other) noexcept
        : m_descriptor(std::exchange(other.m_descriptor, -1))
    {
    }
    FileDescriptor& operator=(FileDescriptor&& other) noexcept
    {
        if (this != &other) {
            FileDescriptor previous(std::exchange(m_descriptor, std::exchange(other.m_descriptor, -1)));
        }
        return *this;
    }
    int Get() const noexcept { return m_descriptor; }
    bool Close() noexcept
    {
        const int descriptor = std::exchange(m_descriptor, -1);
        return descriptor < 0 || close(descriptor) == 0;
    }

private:
    int m_descriptor;
};

struct StorageResources
{
    FileDescriptor directory;
    FileDescriptor owner;
    mutable std::mutex mutex;
    std::size_t usedBytes = 0;
    std::size_t unwrittenBytes = 0;
    std::size_t downloads = 0;
    bool cleanupFailed = false;
    std::size_t cleanupFailures = 0;
    std::size_t downloadFailures = 0;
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
        const auto token = GenerateUuidV4();
        temporaryName = std::string(kResultPrefix) + token + ".tmp";
        publishedName = std::string(kResultPrefix) + token + ".bin";
    }
    ~StoredFile()
    {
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
            resources->usedBytes -= accountedBytes;
            resources->unwrittenBytes -= unwrittenBytes;
        } else {
            resources->cleanupFailed = true;
            ++resources->cleanupFailures;
            ERRLOG("结果文件清理失败，保留占用额度并停止接纳新结果");
        }
    }
    std::shared_ptr<StorageResources> resources;
    std::string temporaryName;
    std::string publishedName;
    dev_t device = 0;
    ino_t inode = 0;
    FilePhase phase = FilePhase::kReserved;
    std::size_t accountedBytes = 0;
    std::size_t unwrittenBytes = 0;
    std::size_t size = 0;
    bool temporaryCreated = false;
    bool publishedCreated = false;
};

bool IsManagedName(std::string_view name)
{
    if (name.size() != kResultPrefix.size() + 36 + 4 || name.substr(0, kResultPrefix.size()) != kResultPrefix) {
        return false;
    }
    const auto suffix = name.substr(name.size() - 4);
    return (suffix == ".tmp" || suffix == ".bin") && IsValidUuid(name.substr(kResultPrefix.size(), 36));
}

void CleanupOrphans(int directoryDescriptor)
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
    }
}

bool WriteFile(int directoryDescriptor, StoredFile& file, std::string_view bytes, std::string& error)
{
    FileDescriptor writer(openat(
        directoryDescriptor, file.temporaryName.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600
    ));
    if (writer.Get() < 0) {
        error = StorageError("创建临时结果失败");
        return false;
    }
    file.temporaryCreated = true;
    std::size_t offset = 0;
    while (offset < bytes.size()) {
        const auto written =
            write(writer.Get(), bytes.data() + offset, std::min(kWriteChunkBytes, bytes.size() - offset));
        if (written < 0 && errno == EINTR) {
            continue;
        }
        if (written <= 0) {
            error = StorageError("写入结果失败");
            return false;
        }
        offset += static_cast<std::size_t>(written);
    }
    struct stat status
    {
    };
    if (fstat(writer.Get(), &status) != 0 || status.st_size < 0 ||
        static_cast<std::uint64_t>(status.st_size) != bytes.size() || fsync(writer.Get()) != 0) {
        error = StorageError("校验或同步结果失败");
        return false;
    }
    if (!writer.Close() ||
        linkat(directoryDescriptor, file.temporaryName.c_str(), directoryDescriptor, file.publishedName.c_str(), 0) !=
            0) {
        error = StorageError("关闭或原子发布结果失败");
        return false;
    }
    // linkat 对已存在的目标失败，不会覆盖目录中任何其他文件。
    file.publishedCreated = true;
    if (unlinkat(directoryDescriptor, file.temporaryName.c_str(), 0) != 0) {
        error = StorageError("清理已发布结果的临时名称失败");
        return false;
    }
    file.temporaryCreated = false;
    FileDescriptor reader(openat(directoryDescriptor, file.publishedName.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
    if (reader.Get() < 0 || fstat(reader.Get(), &status) != 0 || !S_ISREG(status.st_mode) || status.st_size < 0 ||
        static_cast<std::uint64_t>(status.st_size) != bytes.size() || fsync(directoryDescriptor) != 0) {
        error = StorageError("打开或同步已发布结果失败");
        return false;
    }
    file.device = status.st_dev;
    file.inode = status.st_ino;
    return true;
}
}  // namespace

struct JobResultLease::Impl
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
            --file->resources->downloads;
        }
    }
    bool Open(std::string& error)
    {
        std::lock_guard<std::mutex> lock(readerMutex);
        if (reader.Get() >= 0) {
            return true;
        }
        FileDescriptor candidate(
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
    FileDescriptor reader;
    std::mutex readerMutex;
    bool counted = false;
    bool downloadFailed = false;
};
JobResultLease::JobResultLease(std::unique_ptr<Impl> impl)
    : m_impl(std::move(impl))
{
}
JobResultLease::JobResultLease(JobResultLease&& other) noexcept = default;
JobResultLease& JobResultLease::operator=(JobResultLease&& other) noexcept = default;
JobResultLease::~JobResultLease() = default;
std::size_t JobResultLease::Size() const noexcept
{
    return m_impl ? m_impl->file->size : 0;
}
bool JobResultLease::Read(
    std::size_t offset, char* buffer, std::size_t length, std::size_t& bytesRead, std::string& error
) const
{
    bytesRead = 0;
    if (!m_impl || offset > Size() || (length != 0 && !buffer)) {
        error = "结果读取参数无效";
        return false;
    }
    if (!m_impl->Open(error)) {
        MarkDownloadFailed();
        return false;
    }
    const auto expected = std::min(length, Size() - offset);
    while (bytesRead < expected) {
        const auto readBytes = pread(
            m_impl->reader.Get(), buffer + bytesRead, std::min(kWriteChunkBytes, expected - bytesRead),
            static_cast<off_t>(offset + bytesRead)
        );
        if (readBytes < 0 && errno == EINTR) {
            continue;
        }
        if (readBytes <= 0) {
            error = readBytes == 0 ? "结果文件长度异常，读取未完成" : StorageError("读取结果文件失败");
            MarkDownloadFailed();
            return false;
        }
        bytesRead += static_cast<std::size_t>(readBytes);
    }
    return true;
}

void JobResultLease::MarkDownloadFailed() const
{
    if (!m_impl) {
        return;
    }
    std::lock_guard<std::mutex> lock(m_impl->file->resources->mutex);
    if (!m_impl->downloadFailed) {
        m_impl->downloadFailed = true;
        ++m_impl->file->resources->downloadFailures;
    }
}

struct JobResultStore::Impl
{
    explicit Impl(JobResultStoreOptions options)
        : options(std::move(options))
        , resources(std::make_shared<StorageResources>())
    {
        if (this->options.directory.empty() || this->options.maxTotalBytes == 0 || this->options.maxResultBytes == 0 ||
            this->options.maxResultBytes > this->options.maxTotalBytes ||
            this->options.maxResultBytes > static_cast<std::size_t>(std::numeric_limits<int>::max()) ||
            this->options.maxDownloads == 0) {
            throw std::invalid_argument("结果存储目录、字节额度或下载容量无效");
        }
        std::filesystem::create_directories(this->options.directory);
        resources->directory =
            FileDescriptor(open(this->options.directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
        if (resources->directory.Get() < 0) {
            throw std::runtime_error(StorageError("打开结果存储目录失败"));
        }
        resources->owner = FileDescriptor(
            openat(resources->directory.Get(), ".DcpResultOwner", O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600)
        );
        if (resources->owner.Get() < 0 || flock(resources->owner.Get(), LOCK_EX | LOCK_NB) != 0) {
            throw std::runtime_error(StorageError("无法取得结果目录独占权"));
        }
        CleanupOrphans(resources->directory.Get());
    }
    bool Erase(const std::string& jobId, const std::shared_ptr<StoredFile>& expected = {})
    {
        std::shared_ptr<StoredFile> removed;
        {
            std::lock_guard<std::mutex> lock(resources->mutex);
            const auto found = files.find(jobId);
            if (found == files.end() || (expected && found->second != expected)) {
                return false;
            }
            removed = std::move(found->second);
            files.erase(found);
        }
        return true;
    }
    JobResultStoreOptions options;
    std::shared_ptr<StorageResources> resources;
    std::map<std::string, std::shared_ptr<StoredFile>> files;
};

JobResultStore::JobResultStore(JobResultStoreOptions options)
    : m_impl(std::make_unique<Impl>(std::move(options)))
{
}
JobResultStore::~JobResultStore() = default;
std::optional<ResultStoreFailure> JobResultStore::Reserve(const std::string& jobId, std::size_t maxResultBytes)
{
    if (jobId.empty() || jobId.size() > 128 || maxResultBytes == 0 || maxResultBytes > m_impl->options.maxResultBytes) {
        return ResultStoreFailure{ResultStoreCode::kInvalidArgument, "结果预留标识或单次字节预算无效"};
    }
    struct statvfs filesystem
    {
    };
    if (fstatvfs(m_impl->resources->directory.Get(), &filesystem) != 0) {
        return ResultStoreFailure{ResultStoreCode::kStorageError, StorageError("读取结果目录可用空间失败")};
    }
    const auto maxBytes = std::numeric_limits<std::uint64_t>::max();
    const auto fragmentBytes = static_cast<std::uint64_t>(filesystem.f_frsize);
    const auto freeBlocks = static_cast<std::uint64_t>(filesystem.f_bavail);
    const auto availableBytes =
        fragmentBytes != 0 && freeBlocks > maxBytes / fragmentBytes ? maxBytes : freeBlocks * fragmentBytes;
    auto file = std::make_shared<StoredFile>(m_impl->resources);
    std::lock_guard<std::mutex> lock(m_impl->resources->mutex);
    if (m_impl->files.count(jobId) != 0) {
        return ResultStoreFailure{ResultStoreCode::kDuplicate, "结果预留标识重复"};
    }
    const auto& resources = *m_impl->resources;
    if (resources.cleanupFailed) {
        return ResultStoreFailure{ResultStoreCode::kStorageError, "结果清理失败，需修复目录权限后重启恢复接纳"};
    }
    if (maxResultBytes > m_impl->options.maxTotalBytes - resources.usedBytes) {
        return ResultStoreFailure{ResultStoreCode::kCapacity, "结果存储总额度不足"};
    }
    if (availableBytes < m_impl->options.minFreeBytes) {
        return ResultStoreFailure{ResultStoreCode::kCapacity, "结果目录可用空间低于安全水位"};
    }
    const auto usableBytes = availableBytes - m_impl->options.minFreeBytes;
    if (resources.unwrittenBytes > usableBytes || maxResultBytes > usableBytes - resources.unwrittenBytes) {
        return ResultStoreFailure{ResultStoreCode::kCapacity, "结果目录空间无法覆盖在途输出预留"};
    }
    m_impl->files.emplace(jobId, file);
    file->accountedBytes = maxResultBytes;
    file->unwrittenBytes = maxResultBytes;
    m_impl->resources->usedBytes += maxResultBytes;
    m_impl->resources->unwrittenBytes += maxResultBytes;
    return std::nullopt;
}

bool JobResultStore::Publish(const std::string& jobId, std::string_view bytes, std::string& error)
{
    std::shared_ptr<StoredFile> file;
    {
        std::lock_guard<std::mutex> lock(m_impl->resources->mutex);
        const auto found = m_impl->files.find(jobId);
        if (found == m_impl->files.end() || found->second->phase != FilePhase::kReserved) {
            error = "结果未预留、已经发布或正在写入";
            return false;
        }
        file = found->second;
        file->phase = FilePhase::kWriting;
    }
    if (bytes.size() > file->accountedBytes) {
        error = "成功结果超过接纳时预留的字节额度";
        m_impl->Erase(jobId, file);
        return false;
    }
    if (!WriteFile(m_impl->resources->directory.Get(), *file, bytes, error)) {
        m_impl->Erase(jobId, file);
        return false;
    }
    std::lock_guard<std::mutex> lock(m_impl->resources->mutex);
    const auto found = m_impl->files.find(jobId);
    if (found == m_impl->files.end() || found->second != file) {
        error = "结果写入期间预留已经撤销";
        return false;
    }
    m_impl->resources->usedBytes -= file->accountedBytes - bytes.size();
    m_impl->resources->unwrittenBytes -= file->unwrittenBytes;
    file->accountedBytes = bytes.size();
    file->unwrittenBytes = 0;
    file->size = bytes.size();
    file->phase = FilePhase::kReady;
    return true;
}

bool JobResultStore::Release(const std::string& jobId)
{
    return m_impl->Erase(jobId);
}
ResultStoreReadResult JobResultStore::Acquire(const std::string& jobId)
{
    std::unique_ptr<JobResultLease::Impl> lease;
    std::lock_guard<std::mutex> lock(m_impl->resources->mutex);
    const auto found = m_impl->files.find(jobId);
    if (found == m_impl->files.end()) {
        return ResultStoreFailure{ResultStoreCode::kNotFound, "结果未保存"};
    }
    if (found->second->phase != FilePhase::kReady) {
        return ResultStoreFailure{ResultStoreCode::kNotReady, "结果尚未发布"};
    }
    if (m_impl->resources->downloads >= m_impl->options.maxDownloads) {
        return ResultStoreFailure{ResultStoreCode::kCapacity, "结果下载并发已满"};
    }
    lease = std::make_unique<JobResultLease::Impl>(found->second);
    ++m_impl->resources->downloads;
    lease->counted = true;
    return JobResultLease(std::move(lease));
}
std::size_t JobResultStore::UsedBytes() const
{
    std::lock_guard<std::mutex> lock(m_impl->resources->mutex);
    return m_impl->resources->usedBytes;
}
std::size_t JobResultStore::EntryCount() const
{
    std::lock_guard<std::mutex> lock(m_impl->resources->mutex);
    return m_impl->files.size();
}
JobResultStoreSnapshot JobResultStore::Snapshot() const
{
    std::lock_guard<std::mutex> lock(m_impl->resources->mutex);
    const auto& resources = *m_impl->resources;
    return {resources.usedBytes,       resources.unwrittenBytes,   m_impl->files.size(),   resources.downloads,
            resources.cleanupFailures, resources.downloadFailures, resources.cleanupFailed};
}
}  // namespace dcp
