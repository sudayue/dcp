#include "TaskPlanner.h"

#include <algorithm>
#include <cmath>

#include "acoustic/InputContract.h"

namespace dcp::acoustic {
std::variant<TaskPlan, CalculationError> PlanTasks(const TlRequest& request)
{
    const auto invalid = [](const char* message) {
        return CalculationError{CalculationErrorCode::kInvalidArgument, message};
    };
    if (!std::isfinite(request.longitudeDeg) || request.longitudeDeg < -180.0 || request.longitudeDeg > 360.0 ||
        !std::isfinite(request.latitudeDeg) || std::abs(request.latitudeDeg) > 90.0 ||
        !std::isfinite(request.frequencyHz) || request.frequencyHz <= 0.0 || request.frequencyHz > 1000000.0 ||
        !std::isfinite(request.maxRangeM) || request.maxRangeM <= 0.0 || request.maxRangeM > 1000000.0 ||
        !std::isfinite(request.rangeStepM) || request.rangeStepM <= 0.0 || !std::isfinite(request.depthStepM) ||
        request.depthStepM <= 0.0 || request.bearingsDeg.empty() || request.bearingsDeg.size() > 64 ||
        !std::all_of(request.bearingsDeg.begin(), request.bearingsDeg.end(), [](double value) {
            return std::isfinite(value);
        })) {
        return invalid("坐标、频率、范围、网格或方位数量无效；首期最多 64 个方位");
    }
    TaskPlan plan;
    plan.sectionCount = request.bearingsDeg.size();
    switch (request.mode) {
        case CalculationMode::kSingle:
            plan.sources = {{SourceRole::kSingle, request.sourceDepthM}};
            break;
        case CalculationMode::kAct:
        case CalculationMode::kMix:
            plan.sources = {
                {SourceRole::kTransmit, request.transmitDepthM}, {SourceRole::kReceive, request.receiveDepthM}
            };
            plan.applyObservation = true;
            break;
        default:
            return invalid("不支持的计算模式");
    }
    const auto validDepth = [](double value) { return std::isfinite(value) && value > 0.0 && value <= 100000.0; };
    if (!std::all_of(plan.sources.begin(), plan.sources.end(), [&](const auto& source) {
            return validDepth(source.sourceDepthM);
        })) {
        return invalid("声源角色深度无效");
    }
    if (const auto failure = InputContract::CheckParameters(request.solver)) {
        return CalculationError{CalculationErrorCode::kInvalidArgument, failure->message};
    }
    return plan;
}

std::optional<CalculationError> CheckResultBudget(
    const TlRequest& request, const TaskPlan& plan, double maximumDepthM, std::size_t maxResultBytes
)
{
    const double ranges = std::floor(request.maxRangeM / request.rangeStepM) + 1.0;
    const double depths = std::floor(maximumDepthM / request.depthStepM) + 1.0;
    if (!std::isfinite(maximumDepthM) || maximumDepthM <= 0.0 || maximumDepthM > 100000.0 || !std::isfinite(ranges) ||
        !std::isfinite(depths) || ranges > 65536.0 || depths > 65536.0) {
        return CalculationError{CalculationErrorCode::kCapacity, "按所选声速覆盖深度预留的总结果或单断面网格超过预算"};
    }
    const ReceiverGrid grid{0.0, request.maxRangeM, static_cast<std::size_t>(ranges),
                            0.0, maximumDepthM,     static_cast<std::size_t>(depths)};
    const auto fieldBytes = InputContract::ResultBytes(grid);
    const auto taskCount = plan.TaskCount();
    // 保留全部角色结果；四份额外预留覆盖 HTTP 字节、protobuf 扩容和转换数组。
    // 来源、参数与告警另留 32 KiB/份；用除法比较避免总量乘法溢出。
    if (!fieldBytes || *fieldBytes + 32768 > maxResultBytes / (taskCount + 4)) {
        return CalculationError{CalculationErrorCode::kCapacity, "按所选声速覆盖深度预留的总结果或单断面网格超过预算"};
    }
    return std::nullopt;
}
}  // namespace dcp::acoustic
