/**
 * @file TestHelpers.h
 * @brief 测试辅助工具集
 *
 * 提供可复用的测试工具：
 * - TestPluginRuntime: 轻量 PluginRuntime，委托 AlgorithmRegistry
 * - BlockingAlgorithm:  可信号控制的阻塞执行函数，用于保持 job RUNNING 状态
 * - InstantAlgorithm:   立即返回的执行函数
 * - PollUntil:           模板条件轮询工具，替代盲等 sleep
 *
 * 使用方式（header-only，无需修改 CMake）：
 * @code
 * #include "TestHelpers.h"
 *
 * SetUpTestSuite: AlgorithmRegistry::Clear(); Register("my-algo", {.execute = BlockingAlgorithm::Execute});
 * SetUp:          创建 TestPluginRuntime + LocalJobExecutor + SetExecutor + Init
 * TearDown:       BlockingAlgorithm::Signal(); Reset();
 * @endcode
 */

#ifndef DCP_TEST_COMMON_TEST_HELPERS_H
#define DCP_TEST_COMMON_TEST_HELPERS_H

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "algorithm/AlgorithmRegistry.h"
#include "plugin/PluginRuntime.h"

namespace dcp {
namespace test {

// ==================== BlockingAlgorithm ====================

/**
 * @brief 可信号控制的阻塞算法
 *
 * Execute 函数在内部条件变量上阻塞，直到外部调用 Signal()。
 * 用于需要观察 job RUNNING 状态的集成测试。
 *
 * 每个测试在 SetUp 中注册此算法，在 TearDown 中 Signal() + Reset()。
 *
 * @note 单例模式：同一进程中所有测试共享此实例，
 *       因此每个测试必须在 TearDown 中 Signal() 释放前一测试的阻塞。
 */
class BlockingAlgorithm {
public:
    /**
     * @brief 阻塞执行函数（直接传入 AlgorithmRegistry）
     *
     * 阻塞当前 bthread，直到 Signal() 被调用。
     *
     * @return 0 成功（Signal 后）
     */
    static int Execute(const dcp::plugin::v1::PluginExecuteRequest* /*request*/,
                       dcp::plugin::v1::PluginExecuteResponse* response) {
        Instance().Wait();
        response->set_code(0);
        response->set_message("ok");
        if (response->mutable_result() != nullptr) {
            response->mutable_result()->set_result("blocking algorithm completed");
        }
        return 0;
    }

    /// 唤醒所有阻塞中的 Execute 调用
    static void Signal() { Instance().DoSignal(); }

    /// 重置信号状态（下一测试复用，必须在 bthread 完成后调用）
    static void Reset() { Instance().DoReset(); }

private:
    static BlockingAlgorithm& Instance() {
        static BlockingAlgorithm inst;
        return inst;
    }

    void Wait() {
        std::unique_lock<std::mutex> lk(m_mutex);
        m_cv.wait(lk, [this] { return m_signaled; });
    }

    void DoSignal() {
        {
            std::lock_guard<std::mutex> lk(m_mutex);
            m_signaled = true;
        }
        m_cv.notify_all();
    }

    void DoReset() {
        std::lock_guard<std::mutex> lk(m_mutex);
        m_signaled = false;
    }

    std::mutex m_mutex;
    std::condition_variable m_cv;
    bool m_signaled = false;
};

// ==================== InstantAlgorithm ====================

/**
 * @brief 立即完成的算法
 *
 * Execute 立即返回成功，用于不需要观察 RUNNING 状态的简单测试。
 */
struct InstantAlgorithm {
    static int Execute(const dcp::plugin::v1::PluginExecuteRequest* /*request*/,
                       dcp::plugin::v1::PluginExecuteResponse* response) {
        response->set_code(0);
        response->set_message("ok");
        if (response->mutable_result() != nullptr) {
            response->mutable_result()->set_result("instant");
        }
        return 0;
    }
};

// ==================== TestPluginRuntime ====================

/**
 * @brief 轻量 TestPluginRuntime
 *
 * 委托 AlgorithmRegistry 进行算法查找和执行。
 * LoadFromDirectory 不扫描文件系统，仅检查 AlgorithmRegistry 是否有注册。
 *
 * 复用自 LocalJobExecutorTest.cpp 中的 TestPluginRuntime。
 */
class TestPluginRuntime : public PluginRuntime {
public:
    bool LoadFromDirectory(const std::string& /*pluginDir*/) override {
        m_loaded = !AlgorithmRegistry::Instance().ListAlgorithms().empty();
        return m_loaded;
    }

    void StopAll() override { m_loaded = false; }

    bool HasAlgorithm(const std::string& algorithm) const override {
        return AlgorithmRegistry::Instance().HasAlgorithm(algorithm);
    }

    std::vector<std::string> ListAlgorithms() const override {
        return AlgorithmRegistry::Instance().ListAlgorithms();
    }

    bool Execute(const dcp::plugin::v1::PluginExecuteRequest* request,
                 dcp::plugin::v1::PluginExecuteResponse* response) override {
        if (!request || !response) return false;

        // 解析有效算法名：优先使用 algorithm 字段，
        // 若为空则尝试 plugin_id 作为算法名（测试常见模式），
        // 仍为空则取已注册的第一个算法（兜底）
        std::string effectiveAlgo = request->algorithm();
        if (effectiveAlgo.empty() && !request->plugin_id().empty()) {
            effectiveAlgo = request->plugin_id();
        }
        if (effectiveAlgo.empty()) {
            auto algos = AlgorithmRegistry::Instance().ListAlgorithms();
            if (!algos.empty()) {
                effectiveAlgo = algos[0];
            }
        }

        auto info = AlgorithmRegistry::Instance().GetAlgorithm(effectiveAlgo);
        if (!info.has_value()) {
            response->set_code(4004);
            response->set_message("unknown algorithm: " + effectiveAlgo);
            return false;
        }
        const int rc = info->execute(request, response);
        return rc == 0;
    }

    bool LoadPlugin(const std::string& /*pluginId*/, PluginInfo* /*out*/) override { return false; }
    bool UnloadPlugin(const std::string& /*pluginId*/) override { return false; }
    std::vector<PluginInfo> ListLoadedPlugins() const override { return {}; }

private:
    bool m_loaded = false;
};

// ==================== PollUntil ====================

/**
 * @brief 条件轮询工具
 *
 * 以固定间隔轮询条件谓词，直到条件满足或超时。
 *
 * @tparam Predicate 可调用对象 bool()
 * @param pred        条件谓词
 * @param timeoutMs   超时（毫秒）
 * @param intervalMs  轮询间隔（毫秒）
 * @return true 条件在超时前满足，false 超时
 *
 * @code
 * // 等待 Worker 注册（最多 2s，每 50ms 检查）
 * EXPECT_TRUE(PollUntil([&]() { return service.IsWorkerRegistered("127.0.0.1:9001"); }, 2000, 50));
 * @endcode
 */
template <typename Predicate>
bool PollUntil(Predicate pred, int timeoutMs = 5000, int intervalMs = 10) {
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (std::chrono::steady_clock::now() < deadline) {
        if (pred()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(intervalMs));
    }
    return pred();
}

}  // namespace test
}  // namespace dcp

#endif  // DCP_TEST_COMMON_TEST_HELPERS_H
