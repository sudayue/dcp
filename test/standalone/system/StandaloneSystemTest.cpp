/**
 * @file StandaloneSystemTest.cpp
 * @brief Standalone 模式系统测试
 *
 * 测试系统级特性：
 * - 性能基准
 * - 内存压力
 * - 长时间运行稳定性
 * - 资源清理
 */

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <thread>
#include <vector>

#include "standalone/StandaloneApp.h"
#include "master/service/MasterServiceImpl.h"
#include "algorithm/AlgorithmRegistry.h"
#include "MasterHttp.pb.h"
#include "scheduler.pb.h"

namespace dcp {
namespace {

// 模拟不同负载的算法
int QuickExecute(const google::protobuf::Message* request,
                  google::protobuf::Message* response) {
    auto* pluginReq = static_cast<const dcp::plugin::v1::PluginExecuteRequest*>(request);
    auto* pluginResp = static_cast<dcp::plugin::v1::PluginExecuteResponse*>(response);

    dcp::plugin::v1::AlgorithmResult algoResult;
    algoResult.set_result_type(dcp::plugin::v1::AlgorithmResult::RESULT_TYPE_FILE_REF);
    algoResult.set_result_path(pluginReq->output_dir() + "/quick.txt");
    algoResult.set_result_filename("quick.txt");
    pluginResp->mutable_result()->CopyFrom(algoResult);

    pluginResp->set_code(0);
    pluginResp->set_message("ok");
    return 0;
}

int MediumExecute(const google::protobuf::Message* request,
                   google::protobuf::Message* response) {
    auto* pluginReq = static_cast<const dcp::plugin::v1::PluginExecuteRequest*>(request);
    auto* pluginResp = static_cast<dcp::plugin::v1::PluginExecuteResponse*>(response);
    std::this_thread::sleep_for(std::chrono::milliseconds(10));

    dcp::plugin::v1::AlgorithmResult algoResult;
    algoResult.set_result_type(dcp::plugin::v1::AlgorithmResult::RESULT_TYPE_FILE_REF);
    algoResult.set_result_path(pluginReq->output_dir() + "/medium.txt");
    algoResult.set_result_filename("medium.txt");
    pluginResp->mutable_result()->CopyFrom(algoResult);

    pluginResp->set_code(0);
    pluginResp->set_message("ok");
    return 0;
}

int HeavyExecute(const google::protobuf::Message* request,
                  google::protobuf::Message* response) {
    auto* pluginReq = static_cast<const dcp::plugin::v1::PluginExecuteRequest*>(request);
    auto* pluginResp = static_cast<dcp::plugin::v1::PluginExecuteResponse*>(response);
    // 分配一些内存来模拟真实工作负载
    std::vector<char> buffer(1024 * 1024);  // 1MB
    std::fill(buffer.begin(), buffer.end(), 'x');

    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    dcp::plugin::v1::AlgorithmResult algoResult;
    algoResult.set_result_type(dcp::plugin::v1::AlgorithmResult::RESULT_TYPE_FILE_REF);
    algoResult.set_result_path(pluginReq->output_dir() + "/heavy.txt");
    algoResult.set_result_filename("heavy.txt");
    pluginResp->mutable_result()->CopyFrom(algoResult);

    pluginResp->set_code(0);
    pluginResp->set_message("ok");
    return 0;
}

class StandaloneSystemTest : public ::testing::Test {
protected:
    static void SetUpTestSuite() {
        AlgorithmRegistry::Instance().Clear();

        AlgorithmInfo quickInfo;
        quickInfo.name = "quick-test";
        quickInfo.execute = QuickExecute;
        AlgorithmRegistry::Instance().Register("quick-test", quickInfo);

        AlgorithmInfo mediumInfo;
        mediumInfo.name = "medium-test";
        mediumInfo.execute = MediumExecute;
        AlgorithmRegistry::Instance().Register("medium-test", mediumInfo);

        AlgorithmInfo heavyInfo;
        heavyInfo.name = "heavy-test";
        heavyInfo.execute = HeavyExecute;
        AlgorithmRegistry::Instance().Register("heavy-test", heavyInfo);
    }

    void SetUp() override {
        outputDir_ = (std::filesystem::temp_directory_path() / "dcp_system_test").string();
        std::filesystem::create_directories(outputDir_);
    }

    void TearDown() override {
        std::error_code ec;
        std::filesystem::remove_all(outputDir_, ec);
    }

    std::string outputDir_;
};

// ==================== 性能基准测试 ====================

TEST_F(StandaloneSystemTest, Performance_Latency) {
    StandaloneApp::Options options;
    options.port = 19010;
    options.outputDir = outputDir_;

    StandaloneApp app(options);
    ASSERT_TRUE(app.Start());

    MasterServiceImpl* service = app.GetMasterService();

    // 预热
    dcp::v1::SubmitJobResponse warmupResp;
    service->SubmitJob("quick-test", "{}", &warmupResp);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    // 测量延迟
    constexpr int kIterations = 100;
    std::vector<long long> latencies;

    for (int i = 0; i < kIterations; ++i) {
        auto start = std::chrono::high_resolution_clock::now();

        dcp::v1::SubmitJobResponse resp;
        service->SubmitJob("quick-test", "{}", &resp);

        auto end = std::chrono::high_resolution_clock::now();
        latencies.push_back(
            std::chrono::duration_cast<std::chrono::microseconds>(end - start).count());
    }

    // 计算统计
    std::sort(latencies.begin(), latencies.end());
    long long p50 = latencies[kIterations / 2];
    long long p99 = latencies[kIterations * 99 / 100];

    std::cout << "[PERF] Latency P50: " << p50 << " us, P99: " << p99 << " us" << std::endl;

    // 验证延迟在合理范围内
    EXPECT_LT(p50, 10000);  // P50 < 10ms
    EXPECT_LT(p99, 50000);  // P99 < 50ms

    app.Stop();
}

TEST_F(StandaloneSystemTest, Performance_Throughput) {
    StandaloneApp::Options options;
    options.port = 19011;
    options.outputDir = outputDir_;

    StandaloneApp app(options);
    ASSERT_TRUE(app.Start());

    MasterServiceImpl* service = app.GetMasterService();

    constexpr int kTotalJobs = 1000;
    auto start = std::chrono::high_resolution_clock::now();

    for (int i = 0; i < kTotalJobs; ++i) {
        dcp::v1::SubmitJobResponse resp;
        service->SubmitJob("quick-test", "{}", &resp);
    }

    auto end = std::chrono::high_resolution_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(end - start);

    double throughput = static_cast<double>(kTotalJobs) * 1000.0 / duration.count();

    std::cout << "[PERF] Throughput: " << throughput << " jobs/sec" << std::endl;

    // 验证吞吐量在合理范围内
    EXPECT_GT(throughput, 100);  // > 100 jobs/sec

    app.Stop();
}

// ==================== 并发压力测试 ====================

TEST_F(StandaloneSystemTest, Stress_HighConcurrency) {
    StandaloneApp::Options options;
    options.port = 19012;
    options.outputDir = outputDir_;

    StandaloneApp app(options);
    ASSERT_TRUE(app.Start());

    MasterServiceImpl* service = app.GetMasterService();

    constexpr int kNumThreads = 20;
    constexpr int kJobsPerThread = 50;
    std::atomic<int> successCount{0};
    std::atomic<int> failCount{0};

    auto start = std::chrono::high_resolution_clock::now();

    std::vector<std::thread> threads;
    for (int t = 0; t < kNumThreads; ++t) {
        threads.emplace_back([&service, &successCount, &failCount]() {
            for (int i = 0; i < kJobsPerThread; ++i) {
                dcp::v1::SubmitJobResponse resp;
                service->SubmitJob("quick-test", "{}", &resp);

                if (resp.code() == 0) {
                    successCount++;
                } else {
                    failCount++;
                }
            }
        });
    }

    for (auto& t : threads) {
        t.join();
    }

    auto end = std::chrono::high_resolution_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(end - start);

    int totalJobs = kNumThreads * kJobsPerThread;
    double successRate = static_cast<double>(successCount.load()) / totalJobs * 100.0;

    std::cout << "[STRESS] " << totalJobs << " jobs submitted in " << duration.count()
              << " ms, success rate: " << successRate << "%" << std::endl;

    // 所有 Job 都应该成功提交
    EXPECT_EQ(successCount.load(), totalJobs);
    EXPECT_EQ(failCount.load(), 0);

    app.Stop();
}

// ==================== 内存压力测试 ====================

TEST_F(StandaloneSystemTest, Memory_ManyJobs) {
    StandaloneApp::Options options;
    options.port = 19013;
    options.outputDir = outputDir_;

    StandaloneApp app(options);
    ASSERT_TRUE(app.Start());

    MasterServiceImpl* service = app.GetMasterService();

    // 提交大量 Job，测试内存压力下系统不崩溃
    constexpr int kNumJobs = 10000;
    std::vector<std::string> jobIds;
    jobIds.reserve(kNumJobs);

    for (int i = 0; i < kNumJobs; ++i) {
        dcp::v1::SubmitJobResponse resp;
        service->SubmitJob("quick-test", "{}", &resp);
        jobIds.push_back(resp.job_id());
    }

    // 等待执行
    std::this_thread::sleep_for(std::chrono::seconds(2));

    // 验证淘汰机制：max_completed_jobs=1000 时，只保留最近完成的作业
    int querySuccess = 0;
    for (const auto& jobId : jobIds) {
        dcp::v1::QueryJobResponse resp;
        service->GetJobRuntime()->QueryJob(jobId, &resp);
        if (resp.code() == 0) {
            querySuccess++;
        }
    }

    std::cout << "[MEMORY] " << kNumJobs << " jobs stored, "
              << querySuccess << " queries successful" << std::endl;

    // 淘汰机制确保至少保留 1000（max_completed_jobs 默认值）个最近完成的作业
    EXPECT_GE(querySuccess, 1000);

    app.Stop();
}

// ==================== 长时间运行测试 ====================

TEST_F(StandaloneSystemTest, Stability_LongRunning) {
    StandaloneApp::Options options;
    options.port = 19014;
    options.outputDir = outputDir_;

    StandaloneApp app(options);
    ASSERT_TRUE(app.Start());

    MasterServiceImpl* service = app.GetMasterService();

    // 持续提交 Job 30 秒
    constexpr auto kDuration = std::chrono::seconds(30);
    auto startTime = std::chrono::steady_clock::now();

    int jobCount = 0;
    int errorCount = 0;

    while (std::chrono::steady_clock::now() - startTime < kDuration) {
        dcp::v1::SubmitJobResponse resp;
        service->SubmitJob("quick-test", "{}", &resp);

        if (resp.code() == 0) {
            jobCount++;
        } else {
            errorCount++;
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    std::cout << "[STABILITY] " << jobCount << " jobs submitted, "
              << errorCount << " errors in 30 seconds" << std::endl;

    // 应该没有错误
    EXPECT_EQ(errorCount, 0);
    EXPECT_GT(jobCount, 100);  // 至少 100 个 Job

    app.Stop();
}

// ==================== 资源清理测试 ====================

TEST_F(StandaloneSystemTest, ResourceCleanup_AfterStop) {
    {
        StandaloneApp::Options options;
        options.port = 19015;
        options.outputDir = outputDir_;

        StandaloneApp app(options);
        ASSERT_TRUE(app.Start());

        MasterServiceImpl* service = app.GetMasterService();

        // 提交一些 Job
        for (int i = 0; i < 100; ++i) {
            dcp::v1::SubmitJobResponse resp;
            service->SubmitJob("quick-test", "{}", &resp);
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(100));

        // 停止服务
        app.Stop();

        // app 析构时应该清理所有资源
    }

    // 如果能到达这里，说明没有崩溃或死锁
    SUCCEED();
}

// ==================== 混合负载测试 ====================

TEST_F(StandaloneSystemTest, MixedLoad_DifferentAlgorithms) {
    StandaloneApp::Options options;
    options.port = 19016;
    options.outputDir = outputDir_;

    StandaloneApp app(options);
    ASSERT_TRUE(app.Start());

    MasterServiceImpl* service = app.GetMasterService();

    std::atomic<int> quickCount{0};
    std::atomic<int> mediumCount{0};
    std::atomic<int> heavyCount{0};

    std::vector<std::thread> threads;

    // 快速任务线程
    threads.emplace_back([&]() {
        for (int i = 0; i < 100; ++i) {
            dcp::v1::SubmitJobResponse resp;
            service->SubmitJob("quick-test", "{}", &resp);
            if (resp.code() == 0) quickCount++;
        }
    });

    // 中等任务线程
    threads.emplace_back([&]() {
        for (int i = 0; i < 50; ++i) {
            dcp::v1::SubmitJobResponse resp;
            service->SubmitJob("medium-test", "{}", &resp);
            if (resp.code() == 0) mediumCount++;
        }
    });

    // 重任务线程
    threads.emplace_back([&]() {
        for (int i = 0; i < 20; ++i) {
            dcp::v1::SubmitJobResponse resp;
            service->SubmitJob("heavy-test", "{}", &resp);
            if (resp.code() == 0) heavyCount++;
        }
    });

    for (auto& t : threads) {
        t.join();
    }

    // 等待所有任务完成
    std::this_thread::sleep_for(std::chrono::seconds(3));

    std::cout << "[MIXED] Quick: " << quickCount.load()
              << ", Medium: " << mediumCount.load()
              << ", Heavy: " << heavyCount.load() << std::endl;

    // 所有任务应该成功
    EXPECT_EQ(quickCount.load(), 100);
    EXPECT_EQ(mediumCount.load(), 50);
    EXPECT_EQ(heavyCount.load(), 20);

    app.Stop();
}

// ==================== JobRuntime 内存效率 ====================

TEST_F(StandaloneSystemTest, JobRuntime_MemoryEfficiency) {
    StandaloneApp::Options options;
    options.port = 19017;
    options.outputDir = outputDir_;

    StandaloneApp app(options);
    ASSERT_TRUE(app.Start());

    MasterServiceImpl* service = app.GetMasterService();

    // 提交大量 Job
    constexpr int kNumJobs = 5000;
    for (int i = 0; i < kNumJobs; ++i) {
        dcp::v1::SubmitJobResponse resp;
        service->SubmitJob("quick-test", "{}", &resp);
    }

    // 每个 Job 在内存中大约占用多少空间？
    // 这是一个定性测试，主要确保不会崩溃
    std::this_thread::sleep_for(std::chrono::seconds(1));

    // 查询随机 Job
    dcp::v1::QueryJobResponse resp;
    service->GetJobRuntime()->QueryJob("non-existent", &resp);
    EXPECT_NE(resp.code(), 0);

    app.Stop();

    SUCCEED();
}

}  // namespace
}  // namespace dcp
