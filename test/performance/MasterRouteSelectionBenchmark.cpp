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
#include <variant>
#include <vector>

#include <spdlog/spdlog.h>

#include "node/NodeService.h"
#include "support/BenchmarkArguments.h"
#include "support/ExecutionFixture.h"
#include "support/PluginAdvertisementTestSupport.h"

namespace {

using Clock = std::chrono::steady_clock;

}  // namespace

int main(int argc, char** argv)
{
    if (argc != 4 && argc != 5) {
        std::cerr << "用法: dcp_platform_node_route_index_benchmark <总 Worker 数> <目标候选数> <选择次数> "
                     "[reserve|admission|list|freeze|freeze_uncached]\n";
        return 2;
    }

    try {
        const std::size_t totalWorkers = dcp::test::ParsePositiveSize(argv[1], "总 Worker 数");
        const std::size_t routeCandidates = dcp::test::ParsePositiveSize(argv[2], "目标候选数");
        const std::size_t iterations = dcp::test::ParsePositiveSize(argv[3], "选择次数");
        const std::string operation = argc == 5 ? argv[4] : "reserve";
        if (operation != "reserve" && operation != "admission" && operation != "list" && operation != "freeze" &&
            operation != "freeze_uncached") {
            throw std::invalid_argument("性能操作非法");
        }
        if (routeCandidates > totalWorkers) {
            throw std::invalid_argument("目标候选数不能超过总 Worker 数");
        }

        if (iterations > static_cast<std::size_t>(dcp::NodeServiceTimePoint::duration::max().count())) {
            throw std::invalid_argument("选择次数超出显式采样时钟的范围");
        }
        spdlog::set_level(spdlog::level::off);
        auto sampledNow = dcp::NodeServiceTimePoint{};
        dcp::NodeServiceOptions serviceOptions;
        if (operation == "freeze" || operation == "freeze_uncached") {
            serviceOptions.clockNow = [&] { return sampledNow; };
        }
        serviceOptions.heartbeatTimeout = std::chrono::milliseconds::max();
        dcp::NodeService service(serviceOptions);
        for (std::size_t workerNumber = 0; workerNumber < totalWorkers; ++workerNumber) {
            const std::string endpoint = "worker-" + std::to_string(workerNumber);
            const std::string instanceId = "instance-" + std::to_string(workerNumber);
            if (!service.RegisterNode(endpoint, instanceId, std::numeric_limits<std::uint32_t>::max()).accepted) {
                throw std::runtime_error("性能基准 Worker 注册失败");
            }
            const std::int64_t pluginId =
                workerNumber < routeCandidates ? 1 : static_cast<std::int64_t>(workerNumber - routeCandidates + 2);
            dcp::NodePluginReport report;
            report.reportSequence = 1;
            report.session = {endpoint, instanceId};
            report.instances.push_back(
                {"plugin-" + std::to_string(workerNumber), "plugin-endpoint-" + std::to_string(workerNumber),
                 "benchmark",
                 dcp::test::AdvertisePublication(
                     dcp::test::TestDescriptor("benchmark.model." + std::to_string(pluginId))
                 )}
            );
            if (!service.ApplyReleaseReport(report).accepted) {
                throw std::runtime_error("性能基准 Plugin 报告失败");
            }
        }

        const auto selection = dcp::test::TestSelection("benchmark.model.1");
        std::vector<std::int64_t> latencies;
        latencies.reserve(iterations);
        std::size_t checksum = 0;
        for (std::size_t iteration = 0; iteration < iterations; ++iteration) {
            if (operation == "freeze_uncached") {
                // 倒退采样触发正式缓存的保守重算；无限租约保持同一在线目录，不把目录更新计入耗时。
                sampledNow -= dcp::NodeServiceTimePoint::duration{1};
            }
            const auto startedAt = Clock::now();
            if (operation == "reserve") {
                auto selected = service.ReserveNode(selection, 1);
                if (!std::holds_alternative<dcp::NodeReservation>(selected)) {
                    throw std::runtime_error("性能基准未选中目标 Worker");
                }
                checksum += std::get<dcp::NodeReservation>(selected).Target().endpoint.size();
            } else if (operation == "admission") {
                const auto admission = service.CheckAdmission(selection, 1);
                const auto* contract = std::get_if<dcp::PluginOperation>(&admission);
                if (!contract) {
                    throw std::runtime_error("性能基准合同准入失败");
                }
                checksum += static_cast<std::size_t>(contract->outputEncoding);
            } else if (operation == "freeze" || operation == "freeze_uncached") {
                const auto frozen = service.FreezeReleases();
                if (!frozen->contains(selection.release.pluginId)) {
                    throw std::runtime_error("性能基准未冻结目标发布");
                }
                checksum += frozen->size();
            } else {
                bool found = false;
                const auto publications = service.ListPluginPublications();
                for (const auto& descriptor : std::get<std::vector<dcp::AvailablePluginPublication>>(publications)) {
                    if (descriptor.release == selection.release) {
                        const auto* schema = dcp::FindPluginOperation(descriptor.operations, selection.operation);
                        if (schema && descriptor.publishedLimits.maxInputBytes >= 1) {
                            checksum += static_cast<std::size_t>(schema->outputEncoding);
                            found = true;
                            break;
                        }
                    }
                }
                if (!found) {
                    throw std::runtime_error("性能基准全量目录准入失败");
                }
            }
            const auto finishedAt = Clock::now();
            latencies.push_back(std::chrono::duration_cast<std::chrono::nanoseconds>(finishedAt - startedAt).count());
        }

        std::sort(latencies.begin(), latencies.end());
        const std::int64_t median = latencies[latencies.size() / 2];
        const std::int64_t p99 = latencies[(latencies.size() * 99) / 100];
        std::cout << "total=" << totalWorkers << " candidates=" << routeCandidates << " iterations=" << iterations
                  << " operation=" << operation << " median_ns=" << median << " p99_ns=" << p99
                  << " checksum=" << checksum << '\n';
    } catch (const std::exception& error) {
        std::cerr << "性能基准失败: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
