/**
 * @file ManagerStoreConcurrencyTest.cpp
 * @brief ManagerStore 并发测试
 *
 * 使用 protobuf 类型接口（dcp::v1::*）。
 */

#include <gtest/gtest.h>
#include "store/ManagerStore.h"
#include "store/WorkerStore.h"
#include "model/JobModel.h"
#include "scheduler.pb.h"
#include <chrono>
#include <thread>
#include <vector>
#include <string>
#include <atomic>

namespace dcp {
namespace {

ManagerStore CreateConcurrencyStore() {
    return ManagerStore([]() -> uint64_t {
        return std::chrono::steady_clock::now().time_since_epoch().count() / 1000000;
    });
}

WorkerStore CreateConcurrencyWorkerStore() {
    return WorkerStore([]() -> uint64_t {
        return std::chrono::steady_clock::now().time_since_epoch().count() / 1000000;
    });
}

std::vector<std::string> MakeConcurrencyShardPayloads(int count) {
    std::vector<std::string> payloads;
    for (int i = 0; i < count; ++i) {
        payloads.push_back("{\"shard\":" + std::to_string(i) + "}");
    }
    return payloads;
}

}  // anonymous namespace

TEST(ManagerStoreConcurrencyTest, ConcurrentJobCreation) {
    auto store = CreateConcurrencyStore();
    const int numThreads = 10;
    const int jobsPerThread = 10;
    std::atomic<int> successCount{0};
    std::vector<std::thread> threads;

    for (int t = 0; t < numThreads; ++t) {
        threads.emplace_back([&store, &successCount, t, jobsPerThread]() {
            for (int i = 0; i < jobsPerThread; ++i) {
                std::string requestId = "req-" + std::to_string(t) + "-" + std::to_string(i);
                auto shardPayloads = MakeConcurrencyShardPayloads(2);
                dcp::v1::SubmitJobResponse response;
                store.CreateJob(requestId, shardPayloads, &response);
                if (response.code() == 0) {
                    successCount.fetch_add(1);
                }
            }
        });
    }

    for (auto& thread : threads) {
        thread.join();
    }

    EXPECT_EQ(successCount.load(), numThreads * jobsPerThread);
}

TEST(ManagerStoreConcurrencyTest, ConcurrentJobQuery) {
    auto store = CreateConcurrencyStore();

    const int jobCount = 20;
    std::vector<std::string> jobIds;
    for (int i = 0; i < jobCount; ++i) {
        std::string requestId = "req-init-" + std::to_string(i);
        auto shardPayloads = MakeConcurrencyShardPayloads(2);
        dcp::v1::SubmitJobResponse response;
        store.CreateJob(requestId, shardPayloads, &response);
        if (response.code() == 0) {
            jobIds.push_back(response.job_id());
        }
    }

    std::atomic<int> successCount{0};
    std::vector<std::thread> threads;
    const int numThreads = 10;

    for (int t = 0; t < numThreads; ++t) {
        threads.emplace_back([&store, &jobIds, &successCount, t]() {
            for (int i = 0; i < 10; ++i) {
                const std::string& jobId = jobIds[i % jobIds.size()];
                dcp::v1::QueryJobResponse response;
                store.QueryJob(jobId, &response);
                if (response.code() == 0) {
                    successCount.fetch_add(1);
                }
            }
        });
    }

    for (auto& thread : threads) {
        thread.join();
    }

    EXPECT_EQ(successCount.load(), numThreads * 10);
}

TEST(ManagerStoreConcurrencyTest, ConcurrentWorkerRegistration) {
    auto workerStore = CreateConcurrencyWorkerStore();
    const int numThreads = 10;
    std::atomic<int> successCount{0};
    std::vector<std::thread> threads;

    for (int t = 0; t < numThreads; ++t) {
        threads.emplace_back([&workerStore, &successCount, t]() {
            dcp::v1::RegisterWorkerRequest req;
            req.set_endpoint("127.0.0.1:" + std::to_string(9000 + t));

            dcp::v1::RegisterWorkerResponse resp;
            workerStore.RegisterWorker(req, &resp, 30);
            if (resp.code() == 0) {
                successCount.fetch_add(1);
            }
        });
    }

    for (auto& thread : threads) {
        thread.join();
    }

    EXPECT_EQ(successCount.load(), numThreads);
}

}  // namespace dcp
