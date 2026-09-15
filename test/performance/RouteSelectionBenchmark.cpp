/**
 * @file RouteSelectionBenchmark.cpp
 * @brief Worker 路由选择的可重复 Release 微基准
 */

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <spdlog/spdlog.h>

#include "Plugin/PluginDirectory.h"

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

dcp::worker::RegisterPluginCommand MakeCommand(std::size_t instanceNumber, std::int64_t pluginId)
{
    dcp::worker::RegisterPluginCommand command;
    command.identity = {{dcp::PluginType::kModel, "", pluginId}, "性能基准模型"};
    command.instanceId = "instance-" + std::to_string(instanceNumber);
    command.rpcEndpoint = "127.0.0.1:" + std::to_string(10000 + instanceNumber);
    return command;
}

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
        std::cerr << "用法: dcp_route_index_benchmark <总实例数> <目标候选数> <选择次数>\n";
        return 2;
    }

    try {
        const std::size_t totalInstances = ParsePositiveSize(argv[1], "总实例数");
        const std::size_t routeCandidates = ParsePositiveSize(argv[2], "目标候选数");
        const std::size_t iterations = ParsePositiveSize(argv[3], "选择次数");
        if (routeCandidates > totalInstances) {
            throw std::invalid_argument("目标候选数不能超过总实例数");
        }

        spdlog::set_level(spdlog::level::off);
        dcp::PluginDirectoryOptions directoryOptions;
        directoryOptions.heartbeatTimeout = std::chrono::hours(1);
        dcp::PluginDirectory directory(directoryOptions);
        for (std::size_t instanceNumber = 0; instanceNumber < totalInstances; ++instanceNumber) {
            const std::int64_t pluginId =
                instanceNumber < routeCandidates ? 1 : static_cast<std::int64_t>(instanceNumber - routeCandidates + 2);
            if (!directory.ReplaceVerified(MakeCommand(instanceNumber, pluginId)).IsSuccess()) {
                throw std::runtime_error("性能基准实例注册失败");
            }
        }

        const BenchmarkRouteKey routeKey = MakeBenchmarkRouteKey("model/1");
        std::vector<std::int64_t> latencies;
        latencies.reserve(iterations);
        std::size_t checksum = 0;
        for (std::size_t iteration = 0; iteration < iterations; ++iteration) {
            const auto startedAt = Clock::now();
            const auto selected = directory.Select(routeKey);
            const auto finishedAt = Clock::now();
            if (!selected.has_value()) {
                throw std::runtime_error("性能基准未选中目标实例");
            }
            checksum += selected->instanceId.size();
            latencies.push_back(std::chrono::duration_cast<std::chrono::nanoseconds>(finishedAt - startedAt).count());
        }

        std::sort(latencies.begin(), latencies.end());
        const std::int64_t median = latencies[latencies.size() / 2];
        const std::int64_t p99 = latencies[(latencies.size() * 99) / 100];
        std::cout << "total=" << totalInstances << " candidates=" << routeCandidates << " iterations=" << iterations
                  << " median_ns=" << median << " p99_ns=" << p99 << " checksum=" << checksum << '\n';
    } catch (const std::exception& error) {
        std::cerr << "性能基准失败: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
