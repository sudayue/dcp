#include "FastAcoustic.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <memory>
#include <stdexcept>
#include <utility>

#include "bhc_interface.h"

namespace {
using Json = nlohmann::json;
constexpr std::size_t kMaxFieldCells = 4000000;
constexpr std::size_t kMaxSources = 4096;
constexpr std::size_t kMaxRays = 1000000;

bool Charge(std::size_t& used, std::size_t count, std::size_t width, std::size_t limit)
{
    if (width != 0 && count > (limit - std::min(used, limit)) / width) {
        return false;
    }
    used += count * width;
    return true;
}

FastAcousticStatus MeasureDom(const Json& value, std::size_t& bytes, std::size_t limit, std::size_t depth = 0)
{
    if (depth > 64) {
        return FastAcousticStatus::kInvalidArgument;
    }
    if (!Charge(bytes, 1, 128, limit) ||
        (value.is_string() && !Charge(bytes, value.get_ref<const std::string&>().size(), 2, limit))) {
        return FastAcousticStatus::kUnavailable;
    }
    if (value.is_object() || value.is_array()) {
        for (auto entry = value.begin(); entry != value.end(); ++entry) {
            if (value.is_object() && !Charge(bytes, entry.key().size(), 2, limit)) {
                return FastAcousticStatus::kUnavailable;
            }
            const auto status = MeasureDom(entry.value(), bytes, limit, depth + 1);
            if (status != FastAcousticStatus::kSucceeded) {
                return status;
            }
        }
    }
    return FastAcousticStatus::kSucceeded;
}

bool IsFiniteNumber(const Json& value)
{
    return value.is_number() && std::isfinite(value.get<double>());
}

bool IsValidCount(const Json& value, std::size_t maximum)
{
    return value.is_number_integer() && IsFiniteNumber(value) && value.get<double>() >= 1 &&
           value.get<double>() <= maximum;
}

const char* CheckNumericArray(const Json& values, bool increasing, std::size_t minimum = 0)
{
    if (!values.is_array() || values.size() < minimum) {
        return "Bellhop 数组类型或长度不合法";
    }
    double previous = -std::numeric_limits<double>::infinity();
    for (const auto& value : values) {
        if (!IsFiniteNumber(value)) {
            return "Bellhop 物理参数必须是有限数值";
        }
        const double current = value.get<double>();
        if (increasing && current <= previous) {
            return "Bellhop 坐标必须严格递增";
        }
        previous = current;
    }
    return nullptr;
}

FastAcousticStatus CheckAxis(const Json& value, const char* countName, std::size_t maximum, std::size_t minimum = 1)
{
    if (value.is_array()) {
        if (CheckNumericArray(value, true, minimum)) {
            return FastAcousticStatus::kInvalidArgument;
        }
        if (value.size() > maximum) {
            return FastAcousticStatus::kUnavailable;
        }
        return FastAcousticStatus::kSucceeded;
    }
    if (!value.is_object() || !IsValidCount(value.at(countName), maximum) || !IsFiniteNumber(value.at("Start")) ||
        !IsFiniteNumber(value.at("End"))) {
        return FastAcousticStatus::kInvalidArgument;
    }
    const auto count = value.at(countName).get<std::size_t>();
    if (count < minimum || (count > 1 && !(value.at("End").get<double>() > value.at("Start").get<double>()))) {
        return FastAcousticStatus::kInvalidArgument;
    }
    return FastAcousticStatus::kSucceeded;
}

// 只在 CheckAxis 已校验成功后读取数量。
std::size_t AxisCount(const Json& value, const char* countName)
{
    return value.is_array() ? value.size() : value.at(countName).get<std::size_t>();
}

const char* CheckMatchedArray(const Json& value, std::size_t count, bool positive = false)
{
    if (const auto* error = CheckNumericArray(value, false)) {
        return error;
    }
    if (value.size() != count) {
        return "Bellhop 物理数组长度不匹配";
    }
    if (positive) {
        for (const auto& item : value) {
            if (item.get<double>() <= 0) {
                return "Bellhop 声速或密度必须为正";
            }
        }
    }
    return nullptr;
}

const char* CheckBoundary(const Json& boundary)
{
    const auto type = boundary.at("type").get<std::string>();
    if (type != "halfspace" && type != "rigid" && type != "vacuum" && type != "file") {
        return "Bellhop 不支持该边界类型";
    }
    if (type == "halfspace") {
        const auto& halfspace = boundary.at("halfspace");
        for (const auto* field : {"Depth", "AlphaR", "AlphaI", "BetaR", "BetaI", "Density"}) {
            if (!IsFiniteNumber(halfspace.at(field)) || halfspace.at(field).get<double>() < 0) {
                return "Bellhop 半空间参数必须是非负有限数值";
            }
        }
        if (halfspace.at("AlphaR").get<double>() <= 0 || halfspace.at("Density").get<double>() <= 0) {
            return "Bellhop 半空间声速和密度必须为正";
        }
    }
    const auto& shape = boundary.at("Shape");
    if (const auto* error = CheckNumericArray(shape.at("Distance"), true)) {
        return error;
    }
    const auto count = shape.at("Distance").size();
    if (const auto* error = CheckMatchedArray(shape.at("Depth"), count)) {
        return error;
    }
    if (count != 0 && count < 2) {
        return "Bellhop 边界形状至少需要两个点";
    }
    const auto inputType = boundary.at("InputType").get<std::string>();
    if (inputType != "None" && inputType != "Curve" && inputType != "Linear" && inputType != "LinearLong") {
        return "Bellhop 边界输入类型不支持";
    }
    if (inputType == "LinearLong") {
        for (const auto* field : {"AlphaR", "AlphaI", "BetaR", "BetaI", "Density"}) {
            if (const auto* error =
                    CheckMatchedArray(boundary.at("Geo").at(field), count, std::string(field) == "Density")) {
                return error;
            }
        }
    }
    return nullptr;
}

FastAcousticStatus ValidateInput(const Json& input, std::size_t limit, Run_Mode& runMode, std::string& message)
{
    if (!input.is_object()) {
        message = "Bellhop 请求必须是 JSON 对象";
        return FastAcousticStatus::kInvalidArgument;
    }
    std::size_t domBytes = 0;
    const auto domStatus = MeasureDom(input, domBytes, limit);
    if (domStatus != FastAcousticStatus::kSucceeded) {
        message = domStatus == FastAcousticStatus::kInvalidArgument ? "Bellhop JSON 嵌套超过 64 层"
                                                                    : "Bellhop 请求超过工作内存预算";
        return domStatus;
    }
    // DOM、解析时临时向量、持有模型及 SSP 预处理矩阵同时存活；每节点预算覆盖其副本。
    std::size_t workBytes = 0;
    if (!Charge(workBytes, domBytes, 4, limit) || !Charge(workBytes, 1, 1024 * 1024, limit)) {
        message = "Bellhop 请求超过工作内存预算";
        return FastAcousticStatus::kUnavailable;
    }
    const auto mode = input.value("RunType", std::string("Coherent"));
    if (mode == "Coherent") {
        runMode = Run_Mode::MODE_C_Coherent_TL;
    } else if (mode == "Incoherent") {
        runMode = Run_Mode::MODE_I_Incoherent_TL;
    } else if (mode == "SemiCoherent") {
        runMode = Run_Mode::MODE_S_SemiCoherent_TL;
    } else {
        message = "Bellhop 仅支持完整 TL 场模式";
        return FastAcousticStatus::kInvalidArgument;
    }
    if (input.value("ModelCode", 14) == 19 || input.value("ModelCode", 14) == 20 ||
        (input.contains("LocalTL") && input.at("LocalTL").value("Backend", std::string("Bellhop")) != "Bellhop")) {
        message = "此入口仅支持 Bellhop";
        return FastAcousticStatus::kInvalidArgument;
    }
    const auto beam = input.value("BeamType", std::string("B"));
    if (beam != "G" && beam != "B" && beam != "C" && beam != "SGB") {
        message = "Bellhop 波束类型不支持";
        return FastAcousticStatus::kInvalidArgument;
    }
    const auto width = input.value("BeamWidth", std::string("None"));
    if (width != "None" && width != "Fill" && width != "Minimum" && width != "WKB") {
        message = "Bellhop 波束宽度不支持";
        return FastAcousticStatus::kInvalidArgument;
    }
    if (beam == "C" && width == "None") {
        message = "Bellhop Cerveny 波束需要 Fill/Minimum/WKB 宽度";
        return FastAcousticStatus::kInvalidArgument;
    }
    if (input.value("GridType", std::string("Rectangular")) != "Rectangular") {
        message = "Bellhop 输出仅支持矩形接收网格";
        return FastAcousticStatus::kInvalidArgument;
    }
    if (!IsFiniteNumber(input.at("freq")) || input.at("freq").get<double>() <= 0) {
        message = "Bellhop 频率必须为正，本期仅支持单频";
        return FastAcousticStatus::kInvalidArgument;
    }
    if (input.contains("NumThreads")) {
        if (!IsValidCount(input.at("NumThreads"), std::numeric_limits<int>::max())) {
            message = "Bellhop 网格/声源/声线计数越界";
            return FastAcousticStatus::kInvalidArgument;
        }
    }
    const auto nrzStatus = CheckAxis(input.at("RecvDepth"), "NRz", kMaxFieldCells);
    if (nrzStatus != FastAcousticStatus::kSucceeded) {
        message = "Bellhop NRz 坐标不合法或数量越界";
        return nrzStatus;
    }
    const auto nrz = AxisCount(input.at("RecvDepth"), "NRz");
    const auto nrrStatus = CheckAxis(input.at("RecvRange"), "NRr", kMaxFieldCells);
    if (nrrStatus != FastAcousticStatus::kSucceeded) {
        message = "Bellhop NRr 坐标不合法或数量越界";
        return nrrStatus;
    }
    const auto nrr = AxisCount(input.at("RecvRange"), "NRr");
    if (nrr > kMaxFieldCells / nrz) {
        message = "Bellhop TL 场超过 4000000 个网格点";
        return FastAcousticStatus::kUnavailable;
    }
    const auto nszStatus = CheckAxis(input.at("SrcDepth"), "NSz", kMaxSources);
    if (nszStatus != FastAcousticStatus::kSucceeded) {
        message = "Bellhop NSz 坐标不合法或数量越界";
        return nszStatus;
    }
    auto nsz = AxisCount(input.at("SrcDepth"), "NSz");
    const auto rayCountStatus = CheckAxis(input.at("Angles"), "NumRays", kMaxRays, 2);
    if (rayCountStatus != FastAcousticStatus::kSucceeded) {
        message = "Bellhop NumRays 坐标不合法或数量越界";
        return rayCountStatus;
    }
    const auto rayCount = AxisCount(input.at("Angles"), "NumRays");
    if (!Charge(workBytes, rayCount, 32, limit) || !Charge(workBytes, nrz + nrr, 16, limit)) {
        message = "Bellhop 请求超过工作内存预算";
        return FastAcousticStatus::kUnavailable;
    }
    const auto& dim1 = input.at("SSP").at("Dim1");
    if (const auto* error = CheckNumericArray(dim1.at("Depth"), true, 2)) {
        message = error;
        return FastAcousticStatus::kInvalidArgument;
    }
    const auto depths = dim1.at("Depth").size();
    for (const auto* field : {"C", "AlphaI", "BetaR", "BetaI", "Density"}) {
        if (const auto* error = CheckMatchedArray(
                dim1.at(field), depths, std::string(field) == "C" || std::string(field) == "Density"
            )) {
            message = error;
            return FastAcousticStatus::kInvalidArgument;
        }
    }
    const auto& ssp = input.at("SSP");
    if (ssp.contains("AttnUnit")) {
        const auto unit = ssp.at("AttnUnit").get<std::string>();
        if (unit != "dB/m/kHz" && unit != "Params_Lose" && unit != "dB/m" && unit != "Nepers/m" &&
            unit != "Quality_Factor" && unit != "dB/lambda") {
            message = "Bellhop 衰减单位不支持";
            return FastAcousticStatus::kInvalidArgument;
        }
    }
    if (ssp.contains("Dim2") && !ssp.at("Dim2").at("C2D").empty()) {
        const auto& dim2 = ssp.at("Dim2");
        if (const auto* error = CheckNumericArray(dim2.at("Distance"), true, 2)) {
            message = error;
            return FastAcousticStatus::kInvalidArgument;
        }
        const auto columns = dim2.at("Distance").size();
        const auto& matrix = dim2.at("C2D");
        if (!matrix.is_array() || matrix.size() != depths) {
            message = "Bellhop 二维 SSP 行数不匹配";
            return FastAcousticStatus::kInvalidArgument;
        }
        for (const auto& row : matrix) {
            if (const auto* error = CheckMatchedArray(row, columns, true)) {
                message = error;
                return FastAcousticStatus::kInvalidArgument;
            }
        }
    } else if (ssp.value("interpType", std::string("cLinear")) == "Quad") {
        message = "Bellhop Quad 插值需要二维 SSP";
        return FastAcousticStatus::kInvalidArgument;
    }
    const auto interp = ssp.value("interpType", std::string("cLinear"));
    if (interp != "n2Linear" && interp != "cLinear" && interp != "cPCHIP" && interp != "cCubic" && interp != "Quad") {
        message = "Bellhop SSP 插值类型不支持";
        return FastAcousticStatus::kInvalidArgument;
    }
    const auto& boundary = input.at("Boudnary");
    if (const auto* error = CheckBoundary(boundary.at("Surface"))) {
        message = error;
        return FastAcousticStatus::kInvalidArgument;
    }
    if (boundary.at("Surface").at("InputType") == "LinearLong") {
        message = "Bellhop Surface 尚不支持 LinearLong 分段材料";
        return FastAcousticStatus::kInvalidArgument;
    }
    if (const auto* error = CheckBoundary(boundary.at("Bottom"))) {
        message = error;
        return FastAcousticStatus::kInvalidArgument;
    }
    for (const auto* side : {"Surface", "Bottom"}) {
        if (boundary.at(side).at("type") == "file" &&
            (!input.contains("ReflCoef") || !input.at("ReflCoef").contains(side))) {
            message = "Bellhop file 边界必须提供反射系数";
            return FastAcousticStatus::kInvalidArgument;
        }
    }
    if (input.contains("ReflCoef")) {
        for (const auto* side : {"Surface", "Bottom"}) {
            if (!input.at("ReflCoef").contains(side)) {
                continue;
            }
            const auto& reflection = input.at("ReflCoef").at(side);
            if (const auto* error = CheckNumericArray(reflection.at("theta"), true)) {
                message = error;
                return FastAcousticStatus::kInvalidArgument;
            }
            const auto count = reflection.at("theta").size();
            if (const auto* error = CheckMatchedArray(reflection.at("R"), count)) {
                message = error;
                return FastAcousticStatus::kInvalidArgument;
            }
            if (const auto* error = CheckMatchedArray(reflection.at("phi"), count)) {
                message = error;
                return FastAcousticStatus::kInvalidArgument;
            }
            if (boundary.at(side).at("type") == "file" && count < 2) {
                message = "Bellhop file 边界至少需要两个反射系数";
                return FastAcousticStatus::kInvalidArgument;
            }
        }
    }
    if (input.contains("SBP")) {
        if (const auto* error = CheckNumericArray(input.at("SBP").at("theta"), true, 2)) {
            message = error;
            return FastAcousticStatus::kInvalidArgument;
        }
        const auto count = input.at("SBP").at("theta").size();
        if (const auto* error = CheckMatchedArray(input.at("SBP").at("pat"), count)) {
            message = error;
            return FastAcousticStatus::kInvalidArgument;
        }
    }
    bool tx = false;
    if (input.contains("TxVerticalArray")) {
        const auto& array = input.at("TxVerticalArray");
        tx = array.value("Enable", false);
        if (tx) {
            if (array.contains("ElementDepths") && !array.at("ElementDepths").empty()) {
                const auto status = CheckAxis(array.at("ElementDepths"), "NSz", kMaxSources);
                if (status != FastAcousticStatus::kSucceeded) {
                    message = "Bellhop 垂直阵深度不合法或数量越界";
                    return status;
                }
                nsz = AxisCount(array.at("ElementDepths"), "NSz");
            } else {
                if (!IsValidCount(array.at("ElementCount"), kMaxSources)) {
                    message = "Bellhop 网格/声源/声线计数越界";
                    return FastAcousticStatus::kInvalidArgument;
                }
                nsz = array.at("ElementCount").get<std::size_t>();
                if (!IsFiniteNumber(array.at("ElementSpacing")) || array.at("ElementSpacing").get<double>() <= 0 ||
                    !IsFiniteNumber(array.at("CenterDepth"))) {
                    message = "Bellhop 垂直阵间距/中心深度不合法";
                    return FastAcousticStatus::kInvalidArgument;
                }
            }
            if (!IsFiniteNumber(array.value("SteerAngleDeg", Json(0)))) {
                message = "Bellhop 垂直阵束控角必须是有限数值";
                return FastAcousticStatus::kInvalidArgument;
            }
            if (array.value("AmplitudeWindow", std::string("Uniform")) != "Uniform") {
                message = "Bellhop 垂直阵束控角或幅度窗口不支持";
                return FastAcousticStatus::kInvalidArgument;
            }
            const auto phase = array.value("PhaseSign", -1);
            if (phase != -1 && phase != 1) {
                message = "Bellhop 垂直阵相位符号必须是 -1 或 1";
                return FastAcousticStatus::kInvalidArgument;
            }
        }
    }
    if (rayCount > static_cast<std::size_t>(std::numeric_limits<int>::max()) / nsz) {
        message = "Bellhop 声线任务计数溢出";
        return FastAcousticStatus::kUnavailable;
    }
    const auto cells = nrz * nrr;
    // 声压/可选双振速、阵列合成、TL/高斯中间值，以及后续编码同时存活的副本。
    if (!Charge(workBytes, nsz * cells, input.value("is_Velocity", false) ? 24 : 8, limit) ||
        !Charge(workBytes, cells, tx ? 40 : 32, limit) || !Charge(workBytes, nsz, 256, limit)) {
        message = "Bellhop 请求超过工作内存预算";
        return FastAcousticStatus::kUnavailable;
    }
    if (input.contains("Box")) {
        if (!IsFiniteNumber(input.at("Box").at("r")) || !IsFiniteNumber(input.at("Box").at("z")) ||
            input.at("Box").at("r").get<double>() <= 0 || input.at("Box").at("z").get<double>() <= 0) {
            message = "Bellhop 传播范围必须为正";
            return FastAcousticStatus::kInvalidArgument;
        }
    }
    if (input.contains("deltas") && (!IsFiniteNumber(input.at("deltas")) || input.at("deltas").get<double>() < 0)) {
        message = "Bellhop 声线步长不得为负";
        return FastAcousticStatus::kInvalidArgument;
    }
    if (input.contains("RoughSurfaceLoss")) {
        const auto& rough = input.at("RoughSurfaceLoss");
        rough.value("Enable", false);
        if ((!IsFiniteNumber(rough.value("RmsSurfaceHeightM", Json(0))) || rough.value("RmsSurfaceHeightM", 0.0) < 0)) {
            message = "Bellhop RMS 浪高不得为负";
            return FastAcousticStatus::kInvalidArgument;
        }
    }
    return FastAcousticStatus::kSucceeded;
}
struct GaussianGrid
{
    int rows;
    int cols;
    double sigma;
    int kernelSize;
};
FastAcousticStatus GaussianFilter(
    const double* input, double* output, GaussianGrid grid, const FastAcousticControl* control, std::string& message
);
}  // namespace

FastAcousticStatus CheckFastAcousticControl(const FastAcousticControl* control, std::string& message)
{
    if (!control) {
        return FastAcousticStatus::kSucceeded;
    }
    if (std::chrono::steady_clock::now() >= control->deadline) {
        message = "Bellhop 求解超过截止时间";
        return FastAcousticStatus::kTimeout;
    }
    if (control->cancelRequested && control->cancelRequested()) {
        message = "Bellhop 求解已取消";
        return FastAcousticStatus::kCancelled;
    }
    return FastAcousticStatus::kSucceeded;
}

FastAcousticStatus FastAcousticLocal(
    const nlohmann::json& input, ThreadPool& pool, const FastAcousticControl& requestedControl,
    FastAcousticLocalResult& output, std::string& message
)
{
    std::atomic<bool> cancelled{false};
    try {
        auto control = requestedControl;
        if (requestedControl.cancelRequested) {
            // 工作线程可能先观察到取消；排空后不重新查询回调来猜测失败原因。
            control.cancelRequested = [&] {
                if (cancelled.load(std::memory_order_relaxed)) {
                    return true;
                }
                const bool requested = requestedControl.cancelRequested();
                if (requested) {
                    cancelled.store(true, std::memory_order_relaxed);
                }
                return requested;
            };
        }
        auto status = CheckFastAcousticControl(&control, message);
        if (status != FastAcousticStatus::kSucceeded) {
            return status;
        }
        Run_Mode runMode{};
        status = ValidateInput(input, control.maxWorkBytes, runMode, message);
        if (status != FastAcousticStatus::kSucceeded) {
            return status;
        }
        bhc_interface interface(pool);
        interface.from_json_value(input);
        // TL 接入按同一次解析得到的模式执行，不沿用通用原核的 Ray 默认。
        interface.set_RunMode(runMode);
        const int requested = input.value("NumThreads", 1);
        interface.setNumThreads(std::min(requested, static_cast<int>(pool.Size())));
        interface.params->executionControl = &control;
        const auto& params = *interface.params;
        // 输入角度仍为度；这里只拒绝转 float 后失去有限性的数值。
        // SSP 首末层外推、界外源及负接收坐标沿用原核语义。
        if (!params.Angles->alpha.allFinite()) {
            message = "Bellhop 发射角不能由求解数值类型表示";
            return FastAcousticStatus::kInvalidArgument;
        }
        // 业务仅接收 TL；未知兼容字段不得隐式启用事件或碰撞大缓存。
        interface.params->legacyRayCollisionOutput = false;
        interface.params->reverbCompute.enableWithTL = false;
        interface.params->reverbCompute.enableWithRay = false;
        status = CheckFastAcousticControl(&control, message);
        if (status != FastAcousticStatus::kSucceeded) {
            return status;
        }
        interface.run();
        status = CheckFastAcousticControl(&control, message);
        if (status != FastAcousticStatus::kSucceeded) {
            return status;
        }
        FastAcousticLocalResult result;
        result.NRz = static_cast<std::uint32_t>(interface.params->Pos->NRz_per_range);
        result.NRr = static_cast<std::uint32_t>(interface.params->Pos->NRr);
        result.NumThreads = static_cast<std::uint32_t>(interface.getNumThreads());
        result.TLout.resize(static_cast<std::size_t>(result.NRz) * result.NRr);
        double* TLout = result.TLout.data();
        // 保留原 Bellhop 的 float 声强、Gaussian 与 float TL -> double 输出顺序。
        const bool useVerticalArray =
            interface.params->txVerticalArray.enable && !interface.output->u_VerticalArray.empty();
        for (std::uint32_t depth = 0; depth < result.NRz; ++depth) {
            const auto stopped = CheckFastAcousticControl(&control, message);
            if (stopped != FastAcousticStatus::kSucceeded) {
                return stopped;
            }
            for (std::uint32_t range = 0; range < result.NRr; ++range) {
                const std::size_t address = static_cast<std::size_t>(depth) * result.NRr + range;
                const std::complex<float> pressure = useVerticalArray ? interface.output->u_VerticalArray[address]
                                                                      : interface.output->u_AllSources[address];
                const float intensity = std::abs(pressure) * std::abs(pressure);
                TLout[address] = intensity;
            }
        }
        const auto filtered = GaussianFilter(
            TLout, TLout, {static_cast<int>(result.NRz), static_cast<int>(result.NRr), 1.0, 0}, &control, message
        );
        if (filtered != FastAcousticStatus::kSucceeded) {
            return filtered;
        }
        status = CheckFastAcousticControl(&control, message);
        if (status != FastAcousticStatus::kSucceeded) {
            return status;
        }
        for (double& value : result.TLout) {
            float amplitude = std::sqrt(value);
            if (!std::isfinite(amplitude)) {
                amplitude = 1.0e-6f;
            } else if (amplitude < 1.0e-8f) {
                amplitude = 1.0e-8f;
            }
            const float tl = -20.0 * log10(amplitude);
            value = tl;
        }
        status = CheckFastAcousticControl(&control, message);
        if (status != FastAcousticStatus::kSucceeded) {
            return status;
        }
        output = std::move(result);
        message.clear();
        return FastAcousticStatus::kSucceeded;
    } catch (const nlohmann::json::exception& error) {
        message = std::string("Bellhop JSON 字段不合法：") + error.what();
        return FastAcousticStatus::kInvalidArgument;
    } catch (const std::invalid_argument& error) {
        message = error.what();
        return FastAcousticStatus::kInvalidArgument;
    } catch (const std::length_error& error) {
        message = error.what();
        return FastAcousticStatus::kUnavailable;
    } catch (const std::bad_alloc&) {
        message = "Bellhop 断面内存分配失败";
        return FastAcousticStatus::kUnavailable;
    } catch (const std::exception& error) {
        message = error.what();
        return FastAcousticStatus::kExecutionFailed;
    }
}

namespace {
FastAcousticStatus GaussianFilter(
    const double* input, double* output, GaussianGrid grid, const FastAcousticControl* control, std::string& message
)
{
    if (!input || !output || grid.rows <= 0 || grid.cols <= 0 || !std::isfinite(grid.sigma) || grid.sigma <= 0) {
        message = "Bellhop Gaussian 输入或网格不合法";
        return FastAcousticStatus::kInvalidArgument;
    }
    int kernelSize = grid.kernelSize;
    if (kernelSize <= 0) {
        if (grid.sigma > 512) {
            message = "Bellhop Gaussian sigma 过大";
            return FastAcousticStatus::kInvalidArgument;
        }
        kernelSize = std::max(3, static_cast<int>(std::ceil(6 * grid.sigma)));
        if (kernelSize % 2 == 0)
            ++kernelSize;
    }
    if (kernelSize > 4095 || kernelSize % 2 == 0) {
        message = "Bellhop Gaussian 核大小不合法";
        return FastAcousticStatus::kInvalidArgument;
    }
    const int half = kernelSize / 2;
    std::vector<double> kernel(kernelSize);
    double sum = 0;
    for (int index = -half; index <= half; ++index) {
        const double value = std::exp(-(index * index) / (2 * grid.sigma * grid.sigma));
        kernel[index + half] = value;
        sum += value;
    }
    for (double& value : kernel)
        value /= sum;
    const std::size_t cells = static_cast<std::size_t>(grid.rows) * grid.cols;
    if (cells > kMaxFieldCells) {
        message = "Bellhop Gaussian 网格超过上限";
        return FastAcousticStatus::kUnavailable;
    }
    std::vector<double> temporary(cells);
    // 周期为 2*N 的镜像扩展，小网格同样得到有效坐标。
    const auto reflect = [](int position, int length) {
        const int period = 2 * length;
        position %= period;
        if (position < 0)
            position += period;
        return position < length ? position : period - position - 1;
    };
    for (int row = 0; row < grid.rows; ++row) {
        const auto stopped = CheckFastAcousticControl(control, message);
        if (stopped != FastAcousticStatus::kSucceeded) {
            return stopped;
        }
        for (int column = 0; column < grid.cols; ++column) {
            double value = 0;
            for (int offset = -half; offset <= half; ++offset)
                value += input[static_cast<std::size_t>(row) * grid.cols + reflect(column + offset, grid.cols)] *
                         kernel[offset + half];
            temporary[static_cast<std::size_t>(row) * grid.cols + column] = value;
        }
    }
    for (int column = 0; column < grid.cols; ++column) {
        const auto stopped = CheckFastAcousticControl(control, message);
        if (stopped != FastAcousticStatus::kSucceeded) {
            return stopped;
        }
        for (int row = 0; row < grid.rows; ++row) {
            double value = 0;
            for (int offset = -half; offset <= half; ++offset)
                value += temporary[static_cast<std::size_t>(reflect(row + offset, grid.rows)) * grid.cols + column] *
                         kernel[offset + half];
            output[static_cast<std::size_t>(row) * grid.cols + column] = value;
        }
    }
    return FastAcousticStatus::kSucceeded;
}

}  // namespace

void imgaussfilt2D_double(const double* input, double* output, int rows, int cols, double sigma, int kernelSize)
{
    std::string message;
    const auto status = GaussianFilter(input, output, {rows, cols, sigma, kernelSize}, nullptr, message);
    if (status == FastAcousticStatus::kInvalidArgument) {
        throw std::invalid_argument(message);
    }
    if (status == FastAcousticStatus::kUnavailable) {
        throw std::length_error(message);
    }
}
