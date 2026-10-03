#include "TaskPlanner.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

#include "acoustic/InputContract.h"

namespace dcp::acoustic {
std::optional<CalculationError> ValidateRequest(const TlRequest& request)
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
    if (request.mode != CalculationMode::kSingle && request.mode != CalculationMode::kAct &&
        request.mode != CalculationMode::kMix) {
        return invalid("不支持的计算模式");
    }
    const auto validDepth = [](double value) { return std::isfinite(value) && value > 0.0 && value <= 100000.0; };
    if ((request.mode == CalculationMode::kSingle && !validDepth(request.sourceDepthM)) ||
        (request.mode != CalculationMode::kSingle &&
         (!validDepth(request.transmitDepthM) || !validDepth(request.receiveDepthM)))) {
        return invalid("声源角色深度无效");
    }
    const auto& solver = request.solver;
    if (static_cast<unsigned>(solver.fieldMode) > 2 || static_cast<unsigned>(solver.beamType) > 6 ||
        static_cast<unsigned>(solver.beamWidth) > 4 || static_cast<unsigned>(solver.beamCurvature) > 2 ||
        static_cast<unsigned>(solver.soundSpeedInterpolation) > 4 ||
        static_cast<unsigned>(solver.surfaceBoundary) > 1 || static_cast<unsigned>(solver.bottomBoundary) > 2 ||
        static_cast<unsigned>(solver.absorptionModel) > 2 || solver.rayCount < 2 || solver.rayCount > 100000 ||
        !std::isfinite(solver.minLaunchAngleDeg) || !std::isfinite(solver.maxLaunchAngleDeg) ||
        solver.minLaunchAngleDeg < -180.0 || solver.maxLaunchAngleDeg > 180.0 ||
        solver.minLaunchAngleDeg >= solver.maxLaunchAngleDeg || !std::isfinite(solver.stepM) || solver.stepM < 0.0 ||
        !std::isfinite(solver.boxRangeM) || solver.boxRangeM < 0.0 || !std::isfinite(solver.boxDepthM) ||
        solver.boxDepthM < 0.0) {
        return invalid("求解枚举、射线、角度或传播箱体配置无效");
    }
    if (solver.beamType == BeamType::kCervenyRayCentered ||
        (solver.beamType == BeamType::kCervenyCartesian &&
         (solver.beamWidth == BeamWidth::kNone || solver.beamWidth == BeamWidth::kCerveny))) {
        return invalid("原 TL 核心尚未实现所选 Cerveny 组合");
    }
    const auto& array = solver.verticalArray;
    if (!std::isfinite(array.elementSpacingM) || array.elementSpacingM <= 0.0 ||
        !std::isfinite(array.steeringAngleDeg) || (array.phaseSign != -1 && array.phaseSign != 1) ||
        array.elementCount > 64 || array.elementDepthsM.size() > 64 ||
        (array.enabled && array.elementCount == 0 && array.elementDepthsM.empty()) ||
        !std::all_of(array.elementDepthsM.begin(), array.elementDepthsM.end(), validDepth)) {
        return invalid("垂直阵配置无效");
    }
    return std::nullopt;
}

std::variant<std::vector<PlannedTask>, CalculationError> PlanTasks(
    const TlRequest& request, double maximumDepthM, std::size_t maxResultBytes
)
{
    if (const auto failure = ValidateRequest(request)) {
        return *failure;
    }
    const double ranges = std::floor(request.maxRangeM / request.rangeStepM) + 1.0;
    const double depths = std::floor(maximumDepthM / request.depthStepM) + 1.0;
    const std::size_t roles = request.mode == CalculationMode::kSingle ? 1 : 2;
    if (!std::isfinite(maximumDepthM) || maximumDepthM <= 0.0 || maximumDepthM > 100000.0 || !std::isfinite(ranges) ||
        !std::isfinite(depths) || ranges > 65536.0 || depths > 65536.0) {
        return CalculationError{CalculationErrorCode::kCapacity, "按所选声速覆盖深度预留的总结果或单断面网格超过预算"};
    }
    const ReceiverGrid grid{0.0, request.maxRangeM, static_cast<std::size_t>(ranges),
                            0.0, maximumDepthM,     static_cast<std::size_t>(depths)};
    const auto fieldBytes = InputContract::ResultBytes(grid);
    const auto taskCount = request.bearingsDeg.size() * roles;
    // 保留全部角色结果；四份额外预留覆盖 HTTP 字节、protobuf 扩容和转换数组。
    // 来源、参数与告警另留 32 KiB/份；用除法比较避免总量乘法溢出。
    if (!fieldBytes || *fieldBytes + 32768 > maxResultBytes / (taskCount + 4)) {
        return CalculationError{CalculationErrorCode::kCapacity, "按所选声速覆盖深度预留的总结果或单断面网格超过预算"};
    }
    std::vector<PlannedTask> result;
    result.reserve(request.bearingsDeg.size() * roles);
    for (std::size_t section = 0; section < request.bearingsDeg.size(); ++section) {
        if (roles == 1) {
            result.push_back({section, SourceRole::kSingle, request.sourceDepthM});
        } else {
            result.push_back({section, SourceRole::kTransmit, request.transmitDepthM});
            result.push_back({section, SourceRole::kReceive, request.receiveDepthM});
        }
    }
    return result;
}
}  // namespace dcp::acoustic
