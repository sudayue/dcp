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
#include <utility>
#include <vector>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include "infra/crypto/Sha256.h"
#include "infra/file/UniqueFileDescriptor.h"
#include "infra/identity/Uuid.h"
#include "infra/log/Log.h"

namespace dcp::storage {
namespace {
constexpr std::size_t kWriteChunkBytes = 64 * 1024;
constexpr std::size_t kMaxWriteBytes = 1024 * 1024;
constexpr std::string_view kResultPrefix = "Result-";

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
            resources->usedSize -= accountedSize;
            resources->unwrittenSize -= unwrittenSize;
        } else {
            if (resources->cleanupFailures != std::numeric_limits<std::size_t>::max()) {
                ++resources->cleanupFailures;
            }
            ERRLOG("结果文件清理失败，保留占用额度并停止接纳新结果");
        }
    }
    std::shared_ptr<StorageResources> resources;
    std::string temporaryName;
    std::string publishedName;
    dev_t device = 0;
    ino_t inode = 0;
    FilePhase phase = FilePhase::kReserved;
    std::size_t accountedSize = 0;  ///< 本文件计入总额的逻辑容量，单位字节。
    std::size_t unwrittenSize = 0;  ///< 本文件尚未写入的预留容量，单位字节。
    std::size_t size = 0;
    std::string sha256;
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

bool CleanupOrphans(int directoryDescriptor)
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
        if (CleanupOrphans(directory.Get())) {
            // UUID 代次不会复用；锁持有至目录移除完成，普通文件或未知子目录始终保留。
            // 清理器竞争时可能已有持锁者移除了同一目录，此时 ENOENT 等同于清理完成。
            if (unlinkat(directory.Get(), ".DcpResultOwner", 0) != 0 && errno != ENOENT) {
                throw std::runtime_error(StorageError("清理旧代次标记失败"));
            }
            if (unlinkat(parentDirectory.Get(), name.c_str(), AT_REMOVEDIR) != 0 && errno != ENOENT &&
                errno != ENOTEMPTY) {
                throw std::runtime_error(StorageError("清理旧代次目录失败"));
            }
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
const std::string& FileLease::Sha256() const noexcept
{
    static const std::string kEmpty;
    return m_impl ? m_impl->file->sha256 : kEmpty;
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
        const auto readBytes = pread(
            m_impl->reader.Get(), buffer + bytesRead, std::min(kWriteChunkBytes, expected - bytesRead),
            static_cast<off_t>(offset + bytesRead)
        );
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
            this->options.maxReaders == 0) {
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
        CleanupOrphans(resources->directory.Get());
        if (this->options.cleanupInactiveGenerations) {
            CleanupInactiveGenerations(this->options.directory);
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
            removed = std::move(found->second);
            files.erase(found);
        }
        return true;
    }
    FileStoreOptions options;
    std::shared_ptr<StorageResources> resources;
    std::map<std::string, std::shared_ptr<StoredFile>> files;
};

FileStore::FileStore(FileStoreOptions options)
    : m_impl(std::make_shared<Impl>(std::move(options)))
{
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
    if (resources.cleanupFailures > 0) {
        return FileFailure{FileCode::kStorageError, "结果清理失败，需修复目录权限后重启恢复接纳"};
    }
    if (maxFileSize > m_impl->options.maxTotalSize - resources.usedSize) {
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

FilePublishResult FileStore::Publish(const std::string& objectId, std::string_view bytes)
{
    return Publish(
        objectId, bytes.size(),
        [bytes](std::size_t offset, char* buffer, std::size_t length, std::size_t& read, std::string&) {
            read = std::min(length, bytes.size() - offset);
            if (read != 0) {
                std::copy_n(bytes.data() + offset, read, buffer);
            }
            return true;
        }
    );
}

struct FileWriter::Impl
{
    std::shared_ptr<FileStore::Impl> store;
    std::shared_ptr<StoredFile> file;
    std::string objectId;
    file::UniqueFileDescriptor writer;
    crypto::Sha256 digest;
    std::string expectedSha256;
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
        state.digest.Update(bytes.data(), bytes.size());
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
        file.sha256 = state.digest.Finish();
        if (!state.expectedSha256.empty() && file.sha256 != state.expectedSha256) {
            return state.Fail("载荷 SHA-256 不一致", FileCode::kInvalidArgument);
        }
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
        if (found == state.store->files.end() || found->second != state.file) {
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
        return FilePublication{file.size, file.sha256};
    } catch (const std::exception& error) {
        return state.Fail("载荷提交异常：" + std::string(error.what()));
    }
}
FileWriteResult FileStore::BeginWrite(const std::string& objectId, std::size_t length, std::string_view expectedSha256)
{
    std::shared_ptr<StoredFile> file;
    {
        std::lock_guard<std::mutex> lock(m_impl->resources->mutex);
        const auto found = m_impl->files.find(objectId);
        if (found == m_impl->files.end() || found->second->phase != FilePhase::kReserved) {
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
        writer->expectedSha256 = expectedSha256;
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
        // 包括摘要初始化和捕获分配失败；只撤销本次领取的登记，不影响同名新对象。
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
        if (found == state.store->files.end() || found->second != state.file) {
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
        if (found == m_impl->store->files.end() || found->second != m_impl->file) {
            return FileFailure{FileCode::kNotFound, "已提交载荷的登记已经撤销"};
        }
    }
    return FileLease(std::move(lease));
}

bool FileStore::Owns(const std::string& objectId, const FileLease& lease) const
{
    if (!lease.m_impl) {
        return false;
    }
    std::lock_guard<std::mutex> lock(m_impl->resources->mutex);
    const auto found = m_impl->files.find(objectId);
    return found != m_impl->files.end() && found->second->phase == FilePhase::kReady &&
           found->second == lease.m_impl->file;
}

FilePublishResult FileStore::Publish(
    const std::string& objectId, std::size_t length, const FileReadPort& read, std::string_view expectedSha256
)
{
    auto started = BeginWrite(objectId, length, expectedSha256);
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

bool FileStore::Release(const std::string& objectId)
{
    return m_impl->Erase(objectId);
}
FileReadResult FileStore::Acquire(const std::string& objectId)
{
    std::unique_ptr<FileLease::Impl> lease;
    std::lock_guard<std::mutex> lock(m_impl->resources->mutex);
    const auto found = m_impl->files.find(objectId);
    if (found == m_impl->files.end()) {
        return FileFailure{FileCode::kNotFound, "结果未保存"};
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
    snapshot.cleanupFailed = resources.cleanupFailures > 0;
    return snapshot;
}
}  // namespace dcp::storage
