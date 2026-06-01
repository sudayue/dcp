/**
 * @file PluginWatcher.h
 * @brief 插件目录文件监控（inotify），支持 ZIP 热添加和目录热删除
 *
 * 基于 Linux inotify 监控插件 ZIP 目录和插件运行目录：
 * - 新 .zip 文件出现 → 自动解压到 pluginDir → 回调通知加载
 * - 插件目录被删除 → 回调通知卸载
 *
 * 使用后台线程 + select() 事件循环，支持安全停止。
 */

#ifndef DCP_COMMON_PLUGIN_PLUGIN_WATCHER_H
#define DCP_COMMON_PLUGIN_PLUGIN_WATCHER_H

#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>

namespace dcp {

/**
 * @class PluginWatcher
 * @brief 基于 inotify 的插件目录热加载监控器
 *
 * 生命周期：
 * 1. 构造（无副作用）
 * 2. Start() 启动后台监控线程
 * 3. 事件到达时回调 onAdd / onRemove
 * 4. Stop() 停止线程（阻塞等待线程退出）
 * 5. 析构自动 Stop()
 *
 * 线程安全：回调在监控线程中执行，注意避免死锁。
 */
class PluginWatcher {
public:
    /// ZIP 热添加回调：参数为解压后的插件目录绝对路径
    using AddCallback = std::function<void(const std::string& extractedDir)>;

    /// 目录删除回调：参数为被删除的目录名（basename）或 plugin_id
    using RemoveCallback = std::function<void(const std::string& name)>;

    PluginWatcher();
    ~PluginWatcher();

    PluginWatcher(const PluginWatcher&) = delete;
    PluginWatcher& operator=(const PluginWatcher&) = delete;

    /**
     * @brief 启动后台监控线程
     *
     * @param zipDir        ZIP 包存放目录（监控 .zip 新增）
     * @param pluginDir     插件运行目录（监控子目录删除）
     * @param genericSoPath 通用 wrapper .so 路径（解压 ZIP 时生成 plugin.yaml 用）
     * @param onAdd         ZIP 解压完成回调
     * @param onRemove      插件目录被删除回调
     * @return true 启动成功，false 失败（目录不存在或 inotify 错误）
     */
    bool Start(const std::string& zipDir,
               const std::string& pluginDir,
               const std::string& genericSoPath,
               AddCallback onAdd,
               RemoveCallback onRemove);

    /// 停止监控线程，等待线程退出
    void Stop();

    /**
     * @brief 更新 dirName → pluginId 缓存
     *
     * 供 onAdd 回调使用：插件加载成功后，将目录名与实际 plugin_id 关联，
     * 以便后续目录删除时能正确查找 plugin_id。
     *
     * @param dirName  插件目录名（basename）
     * @param pluginId 实际的 plugin_id
     */
    void UpdatePluginId(const std::string& dirName, const std::string& pluginId);

private:
    void WatchLoop();
    void ProcessEvents(const char* buffer, ssize_t len);
    void OnZipAdded(const std::string& zipPath);
    void OnDirRemoved(const std::string& dirName);

    int m_inotifyFd = -1;
    int m_zipWatchFd = -1;
    int m_pluginWatchFd = -1;

    std::string m_zipDir;
    std::string m_pluginDir;
    std::string m_genericSoPath;

    std::atomic<bool> m_running{false};
    std::thread m_watchThread;

    AddCallback m_onAdd;
    RemoveCallback m_onRemove;

    /// dirName(basename) → pluginId 缓存，供目录删除时查找
    mutable std::mutex m_cacheMutex;
    std::unordered_map<std::string, std::string> m_dirToPluginId;
};

}  // namespace dcp

#endif  // DCP_COMMON_PLUGIN_PLUGIN_WATCHER_H
