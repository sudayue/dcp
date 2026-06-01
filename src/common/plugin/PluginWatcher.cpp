/**
 * @file PluginWatcher.cpp
 * @brief 插件目录文件监控（inotify）实现
 */

#include "PluginWatcher.h"
#include "PluginUtils.h"

#include <cerrno>
#include <cstring>
#include <filesystem>
#include <sys/inotify.h>
#include <sys/select.h>
#include <unistd.h>

#include "utils/log.h"

namespace dcp {

namespace {

/// inotify 事件缓冲区大小（足够容纳数十个事件）
constexpr size_t kEventBufferSize = 4096;

/// select() 超时间隔（ms）：无事件时轮询间隔，同时决定停止响应速度
constexpr int kPollTimeoutMs = 500;

/// 检查文件名是否以 .zip 结尾（大小写不敏感）
bool IsZipFile(const std::string& name) {
    if (name.size() < 4) return false;
    size_t pos = name.size() - 4;
    return (name[pos] == '.' &&
            std::tolower(static_cast<unsigned char>(name[pos + 1])) == 'z' &&
            std::tolower(static_cast<unsigned char>(name[pos + 2])) == 'i' &&
            std::tolower(static_cast<unsigned char>(name[pos + 3])) == 'p');
}

/// 是否为隐藏文件/目录（以 . 开头）
bool IsDotfile(const std::string& name) {
    return !name.empty() && name[0] == '.';
}

}  // namespace

PluginWatcher::PluginWatcher() = default;

PluginWatcher::~PluginWatcher() {
    Stop();
}

bool PluginWatcher::Start(const std::string& zipDir,
                           const std::string& pluginDir,
                           const std::string& genericSoPath,
                           AddCallback onAdd,
                           RemoveCallback onRemove) {
    if (m_running.load()) {
        return true;  // 幂等
    }

    // 初始化 inotify
    m_inotifyFd = inotify_init1(IN_NONBLOCK);
    if (m_inotifyFd < 0) {
        ERRLOG("PluginWatcher: inotify_init1 failed: %s", std::strerror(errno));
        return false;
    }

    // 监控 ZIP 目录（文件新增）
    if (!zipDir.empty() && std::filesystem::exists(zipDir)) {
        m_zipWatchFd = inotify_add_watch(m_inotifyFd, zipDir.c_str(),
                                          IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE);
        if (m_zipWatchFd < 0) {
            WARNLOG("PluginWatcher: cannot watch zip dir '%s': %s",
                    zipDir.c_str(), std::strerror(errno));
            // 非致命：zip 目录不存在或不可读时仍可监控 pluginDir
        }
    }

    // 监控插件目录（目录删除）
    if (!pluginDir.empty() && std::filesystem::exists(pluginDir)) {
        m_pluginWatchFd = inotify_add_watch(m_inotifyFd, pluginDir.c_str(),
                                             IN_DELETE | IN_MOVED_FROM);
        if (m_pluginWatchFd < 0) {
            WARNLOG("PluginWatcher: cannot watch plugin dir '%s': %s",
                    pluginDir.c_str(), std::strerror(errno));
        }
    }

    // 至少需要监控一个目录
    if (m_zipWatchFd < 0 && m_pluginWatchFd < 0) {
        ERRLOG("PluginWatcher: no directories to watch");
        close(m_inotifyFd);
        m_inotifyFd = -1;
        return false;
    }

    m_zipDir = zipDir;
    m_pluginDir = pluginDir;
    m_genericSoPath = genericSoPath;
    m_onAdd = std::move(onAdd);
    m_onRemove = std::move(onRemove);
    m_running.store(true);
    m_watchThread = std::thread(&PluginWatcher::WatchLoop, this);

    INFOLOG("PluginWatcher started: zipDir=%s pluginDir=%s",
            zipDir.c_str(), pluginDir.c_str());
    return true;
}

void PluginWatcher::Stop() {
    if (!m_running.exchange(false)) {
        return;  // 已停止
    }

    // 唤醒 select() 并等待线程退出
    if (m_watchThread.joinable()) {
        m_watchThread.join();
    }

    // 清理 inotify 资源
    if (m_zipWatchFd >= 0) {
        inotify_rm_watch(m_inotifyFd, m_zipWatchFd);
        m_zipWatchFd = -1;
    }
    if (m_pluginWatchFd >= 0) {
        inotify_rm_watch(m_inotifyFd, m_pluginWatchFd);
        m_pluginWatchFd = -1;
    }
    if (m_inotifyFd >= 0) {
        close(m_inotifyFd);
        m_inotifyFd = -1;
    }

    INFOLOG("PluginWatcher stopped");
}

void PluginWatcher::UpdatePluginId(const std::string& dirName, const std::string& pluginId) {
    std::lock_guard<std::mutex> lock(m_cacheMutex);
    m_dirToPluginId[dirName] = pluginId;
    INFOLOG("PluginWatcher: cached %s -> %s", dirName.c_str(), pluginId.c_str());
}

void PluginWatcher::WatchLoop() {
    char buffer[kEventBufferSize];

    while (m_running.load()) {
        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(m_inotifyFd, &fds);

        struct timeval timeout;
        timeout.tv_sec = 0;
        timeout.tv_usec = kPollTimeoutMs * 1000;

        int ret = select(m_inotifyFd + 1, &fds, nullptr, nullptr, &timeout);
        if (ret < 0) {
            if (errno == EINTR) continue;
            ERRLOG("PluginWatcher: select failed: %s", std::strerror(errno));
            break;
        }
        if (ret == 0) continue;  // 超时，继续循环

        ssize_t len = read(m_inotifyFd, buffer, sizeof(buffer));
        if (len < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) continue;
            ERRLOG("PluginWatcher: read failed: %s", std::strerror(errno));
            break;
        }

        ProcessEvents(buffer, len);
    }
}

void PluginWatcher::ProcessEvents(const char* buffer, ssize_t len) {
    size_t offset = 0;
    while (offset < static_cast<size_t>(len)) {
        const auto* event = reinterpret_cast<const struct inotify_event*>(buffer + offset);
        if (event->len == 0) {
            // 无文件名的事件（如 IN_Q_OVERFLOW），跳过
            if (event->mask & IN_Q_OVERFLOW) {
                WARNLOG("PluginWatcher: inotify queue overflow, some events may be lost");
            }
            offset += sizeof(struct inotify_event);
            continue;
        }

        std::string name(event->name);
        if (IsDotfile(name)) {
            offset += sizeof(struct inotify_event) + event->len;
            continue;
        }

        uint32_t mask = event->mask;

        // ZIP 文件事件（来自 zipDir）
        // 注意：IN_CREATE 不触发处理 —— 等 IN_CLOSE_WRITE 确保文件完整写入。
        // mv 进入的文件通过 IN_MOVED_TO 单独处理（不会产生 IN_CLOSE_WRITE）。
        if (event->wd == m_zipWatchFd && !(mask & IN_ISDIR)) {
            bool isZipEvent = (mask & (IN_CLOSE_WRITE | IN_MOVED_TO)) != 0;
            if (isZipEvent && IsZipFile(name)) {
                std::string fullPath = m_zipDir + "/" + name;
                OnZipAdded(fullPath);
            }
        }

        // 目录删除事件（来自 pluginDir）
        if (event->wd == m_pluginWatchFd) {
            bool isDirRemove = false;
            if ((mask & IN_DELETE) && (mask & IN_ISDIR)) {
                isDirRemove = true;
            } else if ((mask & IN_MOVED_FROM) && (mask & IN_ISDIR)) {
                isDirRemove = true;
            }

            if (isDirRemove) {
                OnDirRemoved(name);
            }
        }

        offset += sizeof(struct inotify_event) + event->len;
    }
}

void PluginWatcher::OnZipAdded(const std::string& zipPath) {
    INFOLOG("PluginWatcher: new zip detected: %s", zipPath.c_str());

    // 解压 ZIP 到 pluginDir（幂等性由回调侧 LoadPlugin 保证：
    // PluginRuntime 会拒绝重复的 plugin_id 和算法名）
    auto result = ExtractAndPreparePlugin(zipPath, m_pluginDir, m_genericSoPath);
    if (!result.ok) {
        WARNLOG("PluginWatcher: extraction failed for %s: %s",
                zipPath.c_str(), result.error.c_str());
        return;
    }

    // 先占位缓存：解压完成时 plugin_id 尚不可知，先用目录名占位，
    // 确保 OnDirRemoved 在 UpdatePluginId 之前被调用时也能命中缓存。
    // 回调侧加载成功后通过 UpdatePluginId 更新为真实的 plugin_id。
    std::string dirName = std::filesystem::path(result.extractedDir).filename().string();
    {
        std::lock_guard<std::mutex> lock(m_cacheMutex);
        m_dirToPluginId[dirName] = dirName;  // 占位，后续 UpdatePluginId 覆盖
    }

    // 通知加载
    if (m_onAdd) {
        m_onAdd(result.extractedDir);
    }

    INFOLOG("PluginWatcher: zip processed: %s -> %s", zipPath.c_str(), result.extractedDir.c_str());
}

void PluginWatcher::OnDirRemoved(const std::string& dirName) {
    INFOLOG("PluginWatcher: directory removed: %s", dirName.c_str());

    // 从缓存查找 plugin_id
    std::string pluginId;
    {
        std::lock_guard<std::mutex> lock(m_cacheMutex);
        auto it = m_dirToPluginId.find(dirName);
        if (it != m_dirToPluginId.end()) {
            pluginId = it->second;
            m_dirToPluginId.erase(it);
        }
    }

    // 缓存未命中：使用目录名作为 plugin_id 的近似值
    if (pluginId.empty()) {
        pluginId = dirName;
    }

    // 通知卸载
    if (m_onRemove) {
        m_onRemove(pluginId);
    }
}

}  // namespace dcp
