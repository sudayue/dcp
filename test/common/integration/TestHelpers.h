/**
 * @file TestHelpers.h
 * @brief 测试辅助工具集
 *
 * 提供可复用的测试工具：
 * - TestPluginRuntime: 轻量 PluginRuntime + JobExecutor 双实现，内置 name→execute 静态映射，
 *   供 Master/Worker 测试注入为本地执行器（替代真实插件进程）
 * - BlockingAlgorithm:  可信号控制的阻塞执行函数，用于保持 job RUNNING 状态
 * - InstantAlgorithm:   立即返回的执行函数
 * - PollUntil:           模板条件轮询工具，替代盲等 sleep
 *
 * 使用方式（header-only，无需修改 CMake）：
 * @code
 * SetUpTestSuite: TestPluginRuntime::Clear(); TestPluginRuntime::Register("my-algo", BlockingAlgorithm::Execute);
 * SetUp:          auto runtime = std::make_shared<TestPluginRuntime>(); service->SetExecutor(runtime);
 * TearDown:       BlockingAlgorithm::Signal(); Reset();
 * @endcode
 */

#ifndef DCP_TEST_COMMON_TEST_HELPERS_H
#define DCP_TEST_COMMON_TEST_HELPERS_H

#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "Executor/JobExecutor.h"
#include "scheduler.pb.h"
#include "PluginManager/PluginRuntime.h"
#include "plugin_runtime.pb.h"

namespace dcp {
namespace test {

// ==================== AlgorithmExecuteFunc ====================

/**
 * @brief 算法执行函数签名
 *
 * 与插件进程 PluginRuntimeService::Execute 一致：
 * @param request 算法执行请求
 * @param response 算法执行响应
 * @return 0 成功，非零失败
 */
using AlgorithmExecuteFunc = std::function<int(
    const dcp::plugin::v1::PluginExecuteRequest* request,
    dcp::plugin::v1::PluginExecuteResponse* response)>;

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
     * @brief 阻塞执行函数（直接注册到 TestPluginRuntime）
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
            (*response->mutable_result()->mutable_result()->mutable_fields())["message"].set_string_value(
                "blocking algorithm completed");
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
            (*response->mutable_result()->mutable_result()->mutable_fields())["message"].set_string_value("instant");
        }
        return 0;
    }
};

// ==================== TestPluginRuntime ====================

/**
 * @brief 轻量测试执行器
 *
 * 同时实现 PluginRuntime 与 JobExecutor 接口（镜像 WorkerComponent 的双继承模式），
 * 内置 name→execute 静态映射，供 Master/Worker 测试注入为本地作业执行器，
 * 替代真实插件进程，消除 RPC 与外部进程依赖。
 *
 * 注册时序：算法在 SetUpTestSuite 中通过静态 Register() 注册（先于执行器实例创建），
 * Execute 时按算法名查表调用对应函数。
 */
class TestPluginRuntime : public PluginRuntime, public JobExecutor {
public:
    // ========== 静态注册（SetUpTestSuite 调用）==========

    /**
     * @brief 注册测试算法
     *
     * @param name 算法名
     * @param execute 执行函数
     */
    static void Register(const std::string& name, AlgorithmExecuteFunc execute) {
        std::lock_guard<std::mutex> lk(RegistryMutex());
        Registry()[name] = std::move(execute);
    }

    /// 清空所有已注册算法（仅用于测试隔离）
    static void Clear() {
        std::lock_guard<std::mutex> lk(RegistryMutex());
        Registry().clear();
    }

    // ========== PluginRuntime / JobExecutor 共享接口 ==========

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
            std::lock_guard<std::mutex> lk(RegistryMutex());
            if (!Registry().empty()) {
                effectiveAlgo = Registry().begin()->first;
            }
        }

        AlgorithmExecuteFunc execute;
        {
            std::lock_guard<std::mutex> lk(RegistryMutex());
            auto it = Registry().find(effectiveAlgo);
            if (it == Registry().end()) {
                response->set_code(4004);
                response->set_message("unknown algorithm: " + effectiveAlgo);
                return false;
            }
            execute = it->second;
        }
        const int rc = execute(request, response);
        return rc == 0;
    }

    std::vector<std::string> ListAlgorithms() const override {
        std::lock_guard<std::mutex> lk(RegistryMutex());
        std::vector<std::string> names;
        names.reserve(Registry().size());
        for (const auto& kv : Registry()) {
            names.push_back(kv.first);
        }
        return names;
    }

    void StopAll() override {}

    // ========== JobExecutor 独有接口 ==========

    /// 测试桩不支持 ZIP 插件元数据查询
    std::vector<dcp::v1::PluginInfo> GetPluginsInfo() const override { return {}; }

private:
    static std::unordered_map<std::string, AlgorithmExecuteFunc>& Registry() {
        static std::unordered_map<std::string, AlgorithmExecuteFunc> registry;
        return registry;
    }

    static std::mutex& RegistryMutex() {
        static std::mutex mutex;
        return mutex;
    }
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
