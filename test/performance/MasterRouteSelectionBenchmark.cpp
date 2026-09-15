/**
 * @file MasterRouteSelectionBenchmark.cpp
 * @brief Master 路由选择的可重复 Release 微基准
 */

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <spdlog/spdlog.h>

#include "Runtime/RuntimeDb.h"
#include "Worker/WorkerService.h"

#if __has_include("common/Execution/ExecutionContract.h")
#include "common/Execution/ExecutionContract.h"
#define DCP_BENCHMARK_INDEXED_ROUTE_KEY 1
#else
#define DCP_BENCHMARK_INDEXED_ROUTE_KEY 0
#endif

namespace {

using Clock = std::chrono::steady_clock;

#if DCP_BENCHMARK_INDEXED_ROUTE_KEY
using BenchmarkRouteKey = dcp::execution_contract::RouteKey;

BenchmarkRouteKey MakeBenchmarkRouteKey(std::string_view value)
{
    return *BenchmarkRouteKey::Parse(value);
}
#else
using BenchmarkRouteKey = std::string;

BenchmarkRouteKey MakeBenchmarkRouteKey(std::string_view value)
{
    return std::string(value);
}
#endif

std::size_t ParsePositiveSize(const char* value, const char* name)
{
    const std::size_t parsed = std::stoull(value);
    if (parsed == 0) {
        throw std::invalid_argument(std::string(name) + " 必须大于 0");
    }
    return parsed;
}

}  // namespace

int main(int argc, char** argv)
{
    if (argc != 4) {
        std::cerr << "用法: dcp_master_route_index_benchmark <总 Worker 数> <目标候选数> <选择次数>\n";
        return 2;
    }

    try {
        const std::size_t totalWorkers = ParsePositiveSize(argv[1], "总 Worker 数");
        const std::size_t routeCandidates = ParsePositiveSize(argv[2], "目标候选数");
        const std::size_t iterations = ParsePositiveSize(argv[3], "选择次数");
        if (routeCandidates > totalWorkers) {
            throw std::invalid_argument("目标候选数不能超过总 Worker 数");
        }

        spdlog::set_level(spdlog::level::off);
        dcp::RuntimeDb runtimeDb({"/tmp/dcp_master_route_benchmark_unused.db", "master"});
        dcp::WorkerServiceOptions serviceOptions;
        serviceOptions.heartbeatTimeout = std::chrono::milliseconds::max();
        dcp::WorkerService service(serviceOptions, runtimeDb);
        for (std::size_t workerNumber = 0; workerNumber < totalWorkers; ++workerNumber) {
            const std::string endpoint = "worker-" + std::to_string(workerNumber);
            const std::string instanceId = "instance-" + std::to_string(workerNumber);
            if (!service.RegisterWorkerV2(endpoint, instanceId, std::numeric_limits<std::uint32_t>::max()).accepted) {
                throw std::runtime_error("性能基准 Worker 注册失败");
            }
            const std::int64_t pluginId =
                workerNumber < routeCandidates ? 1 : static_cast<std::int64_t>(workerNumber - routeCandidates + 2);
            dcp::WorkerPluginReport report;
            report.session = {endpoint, instanceId};
            report.plugins.push_back({{dcp::PluginType::kModel, "", pluginId}, "性能基准模型"});
            if (!service.ApplyPluginReport(report).accepted) {
                throw std::runtime_error("性能基准 Plugin 报告失败");
            }
        }

        const BenchmarkRouteKey routeKey = MakeBenchmarkRouteKey("model/1");
        std::vector<std::int64_t> latencies;
        latencies.reserve(iterations);
        std::size_t checksum = 0;
        for (std::size_t iteration = 0; iteration < iterations; ++iteration) {
            const auto startedAt = Clock::now();
            auto selected = service.ReserveWorker(routeKey);
            const auto finishedAt = Clock::now();
            if (!std::holds_alternative<dcp::WorkerReservation>(selected)) {
                throw std::runtime_error("性能基准未选中目标 Worker");
            }
            checksum += std::get<dcp::WorkerReservation>(selected).Target().endpoint.size();
            latencies.push_back(std::chrono::duration_cast<std::chrono::nanoseconds>(finishedAt - startedAt).count());
        }

        std::sort(latencies.begin(), latencies.end());
        const std::int64_t median = latencies[latencies.size() / 2];
        const std::int64_t p99 = latencies[(latencies.size() * 99) / 100];
        std::cout << "total=" << totalWorkers << " candidates=" << routeCandidates << " iterations=" << iterations
                  << " median_ns=" << median << " p99_ns=" << p99 << " checksum=" << checksum << '\n';
    } catch (const std::exception& error) {
        std::cerr << "性能基准失败: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
