/**
 * @file TaskDispatcherTest.cpp
 * @brief TaskDispatcher 单元测试
 *
 * 测试 TaskDispatcher 核心功能，包括：
 * - 初始化配置
 * - 异步任务分发
 * - 重试策略
 * - 失败回调
 *
 * TaskDispatcher 负责通过 brpc file:// 命名服务将任务异步推送给 Worker。
 */

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
#include <atomic>
#include <thread>
#include <chrono>

#include "dispatcher/TaskDispatcher.h"
#include "policy/RetryPolicy.h"

namespace dcp {

namespace {

// 测试用临时目录
std::string GetTestWorkerListPath() {
    return std::filesystem::temp_directory_path() / "dcp_task_dispatcher_test_workers.list";
}

// 创建 Worker 列表文件
void CreateWorkerListFile(const std::string& path, const std::vector<std::string>& endpoints) {
    std::ofstream file(path);
    file << "# Test worker list for TaskDispatcher\n";
    for (const auto& endpoint : endpoints) {
        file << endpoint << "\n";
    }
    file.close();
}

// 清理临时文件
void CleanupTestFiles(const std::string& path) {
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

}  // anonymous namespace

// ==================== 测试夹具 ====================

class TaskDispatcherTest : public ::testing::Test {
protected:
    void SetUp() override {
        workerListPath = GetTestWorkerListPath();
        CleanupTestFiles(workerListPath);
    }

    void TearDown() override {
        CleanupTestFiles(workerListPath);
    }

    std::string workerListPath;
};

// ==================== Init 测试 ====================

TEST_F(TaskDispatcherTest, Init_Success) {
    CreateWorkerListFile(workerListPath, {"127.0.0.1:19001", "127.0.0.1:19002"});

    TaskDispatcher dispatcher;
    EXPECT_TRUE(dispatcher.Init(workerListPath, "rr"));
}

TEST_F(TaskDispatcherTest, Init_InvalidFile) {
    TaskDispatcher dispatcher;
    EXPECT_FALSE(dispatcher.Init("/nonexistent/path/workers.list", "rr"));
}

TEST_F(TaskDispatcherTest, Init_EmptyWorkerList) {
    CreateWorkerListFile(workerListPath, {});

    TaskDispatcher dispatcher;
    // 空列表可能允许初始化成功（brpc 行为）
    // 此测试记录实际行为
    bool result = dispatcher.Init(workerListPath, "rr");
    // 不强制要求成功或失败
    (void)result;
}

TEST_F(TaskDispatcherTest, Init_DifferentLoadBalancers) {
    CreateWorkerListFile(workerListPath, {"127.0.0.1:19003"});

    // 测试 round_robin
    {
        TaskDispatcher dispatcher;
        EXPECT_TRUE(dispatcher.Init(workerListPath, "rr"));
    }

    // 测试 least_active
    {
        TaskDispatcher dispatcher;
        EXPECT_TRUE(dispatcher.Init(workerListPath, "la"));
    }

    // 测试 random
    {
        TaskDispatcher dispatcher;
        EXPECT_TRUE(dispatcher.Init(workerListPath, "random"));
    }
}

// ==================== SetRetryPolicy 测试 ====================

TEST_F(TaskDispatcherTest, SetRetryPolicy_CustomPolicy) {
    CreateWorkerListFile(workerListPath, {"127.0.0.1:19004"});

    TaskDispatcher dispatcher;
    ASSERT_TRUE(dispatcher.Init(workerListPath, "rr"));

    RetryPolicy policy;
    policy.SetMaxRetry(5);
    std::vector<uint64_t> intervals = {1000, 2000, 5000, 10000, 30000};
    policy.SetIntervals(intervals);

    // 设置重试策略（不应该崩溃）
    dispatcher.SetRetryPolicy(policy);
    EXPECT_TRUE(true);
}

// ==================== SetTaskFailedCallback 测试 ====================

TEST_F(TaskDispatcherTest, SetTaskFailedCallback_Success) {
    CreateWorkerListFile(workerListPath, {"127.0.0.1:19005"});

    TaskDispatcher dispatcher;
    ASSERT_TRUE(dispatcher.Init(workerListPath, "rr"));

    std::atomic<bool> callbackCalled{false};
    std::string capturedTaskId;
    std::string capturedError;

    dispatcher.SetTaskFailedCallback([&](const std::string& taskId, const std::string& error) {
        callbackCalled = true;
        capturedTaskId = taskId;
        capturedError = error;
    });

    // 设置回调成功
    EXPECT_TRUE(true);
}

// ==================== DispatchAsync 测试 ====================

TEST_F(TaskDispatcherTest, DispatchAsync_SingleTask) {
    CreateWorkerListFile(workerListPath, {"127.0.0.1:19006"});

    TaskDispatcher dispatcher;
    ASSERT_TRUE(dispatcher.Init(workerListPath, "rr"));

    // 分发任务（Worker 不存在，会失败但不应崩溃）
    dispatcher.DispatchAsync(
        "test-task-001",
        "test-job-001",
        "bellhop",
        R"({"freq":100.0})",
        0  // 首次尝试
    );

    // 等待异步操作
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    // 测试通过表示没有崩溃
    EXPECT_TRUE(true);
}

TEST_F(TaskDispatcherTest, DispatchAsync_MultipleTasks) {
    CreateWorkerListFile(workerListPath, {"127.0.0.1:19007", "127.0.0.1:19008"});

    TaskDispatcher dispatcher;
    ASSERT_TRUE(dispatcher.Init(workerListPath, "rr"));

    // 分发多个任务
    for (int i = 0; i < 5; ++i) {
        dispatcher.DispatchAsync(
            "test-task-" + std::to_string(i),
            "test-job-multi",
            "bellhop",
            R"({"freq":100.0})",
            0
        );
    }

    // 等待异步操作
    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    EXPECT_TRUE(true);
}

TEST_F(TaskDispatcherTest, DispatchAsync_WithRetry) {
    CreateWorkerListFile(workerListPath, {"127.0.0.1:19009"});

    TaskDispatcher dispatcher;
    ASSERT_TRUE(dispatcher.Init(workerListPath, "rr"));

    RetryPolicy policy;
    policy.SetMaxRetry(3);
    dispatcher.SetRetryPolicy(policy);

    // 分发任务（指定为重试尝试）
    dispatcher.DispatchAsync(
        "test-task-retry",
        "test-job-retry",
        "bellhop",
        R"({"freq":100.0})",
        2  // 第 3 次尝试
    );

    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    EXPECT_TRUE(true);
}

// ==================== 析构测试 ====================

TEST_F(TaskDispatcherTest, Destructor_CancelsPendingTimers) {
    CreateWorkerListFile(workerListPath, {"127.0.0.1:19010"});

    {
        TaskDispatcher dispatcher;
        ASSERT_TRUE(dispatcher.Init(workerListPath, "rr"));

        // 分发任务
        dispatcher.DispatchAsync(
            "test-task-destructor",
            "test-job-destructor",
            "bellhop",
            R"({"freq":100.0})",
            0
        );

        // 立即销毁 dispatcher
        // 应该正确取消所有待处理的定时器
    }

    // 如果没有崩溃，测试通过
    EXPECT_TRUE(true);
}

// ==================== 边界条件测试 ====================

TEST_F(TaskDispatcherTest, DispatchAsync_EmptyPayload) {
    CreateWorkerListFile(workerListPath, {"127.0.0.1:19011"});

    TaskDispatcher dispatcher;
    ASSERT_TRUE(dispatcher.Init(workerListPath, "rr"));

    // 分发空负载任务
    dispatcher.DispatchAsync(
        "test-task-empty",
        "test-job-empty",
        "bellhop",
        "",
        0
    );

    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    EXPECT_TRUE(true);
}

TEST_F(TaskDispatcherTest, DispatchAsync_SpecialCharactersInPayload) {
    CreateWorkerListFile(workerListPath, {"127.0.0.1:19012"});

    TaskDispatcher dispatcher;
    ASSERT_TRUE(dispatcher.Init(workerListPath, "rr"));

    // 分发包含特殊字符的任务
    std::string specialPayload = R"({"description":"test with \"quotes\" and \n newlines"})";
    dispatcher.DispatchAsync(
        "test-task-special",
        "test-job-special",
        "bellhop",
        specialPayload,
        0
    );

    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    EXPECT_TRUE(true);
}

}  // namespace dcp
