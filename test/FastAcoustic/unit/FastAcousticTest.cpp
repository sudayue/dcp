#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <future>
#include <limits>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "FastAcoustic.h"
#include "ThreadPool.h"
#include "ray_region_analyzer.h"
#include "src/algorithm/pchipMod.h"

namespace {
nlohmann::json Request()
{
    std::ifstream stream(DCP_FASTAF_FIXTURE_PATH);
    if (!stream) {
        throw std::runtime_error("无法打开 Bellhop 参考请求");
    }
    nlohmann::json input;
    stream >> input;
    return input;
}

FastAcousticLocalResult Solve(const nlohmann::json& input, ThreadPool& pool, const FastAcousticControl& control)
{
    FastAcousticLocalResult result;
    std::string message = "调用前诊断";
    EXPECT_EQ(FastAcousticLocal(input, pool, control, result, message), FastAcousticStatus::kSucceeded) << message;
    EXPECT_TRUE(message.empty());
    return result;
}

void ExpectFailure(
    const nlohmann::json& input, ThreadPool& pool, const FastAcousticControl& control, FastAcousticStatus status
)
{
    FastAcousticLocalResult result{7, 11, 3, {42.0}};
    std::string message;
    EXPECT_EQ(FastAcousticLocal(input, pool, control, result, message), status) << message;
    EXPECT_FALSE(message.empty());
    EXPECT_EQ(result.NRz, 7U);
    EXPECT_EQ(result.NRr, 11U);
    EXPECT_EQ(result.NumThreads, 3U);
    EXPECT_EQ(result.TLout, std::vector<double>{42.0});
}

TEST(FastAcousticReport, AllReportFormatsEscapeControlCharactersAndKeepUtf8Text)
{
    std::string text = "海域\"\\/";
    for (int value = 0; value < 32; ++value) {
        text.push_back(static_cast<char>(value));
    }
    AcousticFeatureReport report;
    report.input_csv = text;
    report.diagnostics = {text};
    WaveguideInfo waveguide;
    waveguide.type = text;
    waveguide.evidence = text;
    report.waveguides.push_back(waveguide);
    PhenomenonRange phenomenon;
    phenomenon.phenomenon = text;
    phenomenon.phenomenon_zh = text;
    phenomenon.source = text;
    report.range_phenomenon_table.push_back(phenomenon);
    const auto decoded = nlohmann::json::parse(report_to_json(report));
    EXPECT_EQ(decoded.at("input_csv"), text);
    EXPECT_EQ(decoded.at("diagnostics").at(0), text);
    EXPECT_EQ(decoded.at("waveguides").at(0).at("type"), text);
    EXPECT_EQ(decoded.at("waveguides").at(0).at("evidence"), text);
    EXPECT_EQ(decoded.at("range_phenomenon_table").at(0).at("phenomenon"), text);
    EXPECT_EQ(decoded.at("range_phenomenon_table").at(0).at("phenomenon_zh"), text);
    EXPECT_EQ(decoded.at("range_phenomenon_table").at(0).at("source"), text);

    AcousticFeatureBatchReport batch;
    batch.input_csv = text;
    batch.depth_reports = {report};
    batch.diagnostics = {text};
    const auto batchJson = nlohmann::json::parse(batch_report_to_json(batch));
    EXPECT_EQ(batchJson.at("input_csv"), text);
    EXPECT_EQ(batchJson.at("depth_results").at(0), decoded);
    EXPECT_EQ(batchJson.at("range_phenomenon_table").at(0).at("source"), "depth_results[0]." + text);
    EXPECT_EQ(batchJson.at("diagnostics").at(0), text);
    EXPECT_EQ(batchJson.at("diagnostics").at(1), "depth 0.00000000 m: " + text);

    FastHighValueRangeReport fast;
    fast.input_label = text;
    fast.diagnostics = {text};
    const auto fastJson = nlohmann::json::parse(fast_high_value_report_to_json(fast));
    EXPECT_EQ(fastJson.at("input"), text);
    EXPECT_EQ(fastJson.at("diagnostics").at(0), text);
}

TEST(FastAcousticReport, InvalidUtf8LabelsBecomeReplacementCharactersWithoutEncodingExceptions)
{
    const auto invalid = std::string("路径") + static_cast<char>(0xff) + "尾";
    const std::string expected = "路径\xEF\xBF\xBD尾";
    AcousticFeatureReport report;
    report.input_csv = invalid;
    const auto decoded = nlohmann::json::parse(report_to_json(report));
    EXPECT_EQ(decoded.at("input_csv"), expected);
    AcousticFeatureBatchReport batch;
    batch.input_csv = invalid;
    EXPECT_EQ(nlohmann::json::parse(batch_report_to_json(batch)).at("input_csv"), expected);
    FastHighValueRangeReport fast;
    fast.input_label = invalid;
    EXPECT_EQ(nlohmann::json::parse(fast_high_value_report_to_json(fast)).at("input"), expected);
}

TEST(FastAcousticReport, StringEscapingPreservesFieldOrderAndFixedNumericText)
{
    AcousticFeatureReport report;
    report.input_csv = "海\"\\\n";
    report.target_depth_m = 1.25;
    report.analyzed_max_range_km = 2.5;
    const auto encoded = report_to_json(report);
    const std::string prefix =
        "{\"schema_version\":\"2.2\",\"input_csv\":\"海\\\"\\\\\\n\",\"target_depth_m\":1.25000000,"
        "\"analyzed_max_range_km\":2.50000000,";
    EXPECT_EQ(encoded.compare(0, prefix.size(), prefix), 0);
}

TEST(PreparedFieldFastAcousticDeathTest, MissingRunTypeMatchesExplicitCoherent)
{
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    // 子进程重执行测试后才创建线程池，旧入口的崩溃不能终止其余回归。
    ASSERT_EXIT(
        {
            {
                ThreadPool pool(1);
                FastAcousticControl control;
                control.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
                auto input = Request();
                input["Angles"]["NumRays"] = 3;
                const auto coherent = Solve(input, pool, control);
                input.erase("RunType");
                const auto implicit = Solve(input, pool, control);
                EXPECT_FALSE(input.contains("RunType"));
                EXPECT_EQ(implicit.NRz, coherent.NRz);
                EXPECT_EQ(implicit.NRr, coherent.NRr);
                EXPECT_EQ(implicit.NumThreads, coherent.NumThreads);
                EXPECT_EQ(implicit.TLout, coherent.TLout);
            }
            std::_Exit(::testing::Test::HasFailure() ? 1 : 0);
        },
        ::testing::ExitedWithCode(0), ""
    );
}

TEST(PreparedFieldFastAcoustic, RejectsRayAndSurfaceLongWhileKeepingSupportedBoundaries)
{
    ThreadPool pool(1);
    FastAcousticControl control;
    auto input = Request();
    input["RunType"] = "Ray";
    ExpectFailure(input, pool, control, FastAcousticStatus::kInvalidArgument);

    input = Request();
    const auto reference = Solve(input, pool, control);
    auto& bottom = input["Boudnary"]["Bottom"];
    bottom["InputType"] = "LinearLong";
    bottom["Geo"] = {
        {"AlphaR", {1800.0, 1800.0}},
        {"AlphaI", {0.5, 0.5}},
        {"BetaR", {0.0, 0.0}},
        {"BetaI", {0.0, 0.0}},
        {"Density", {1.8, 1.8}}
    };
    const auto longBottom = Solve(input, pool, control);
    EXPECT_EQ(longBottom.TLout, reference.TLout);

    auto surface = bottom;
    surface["halfspace"]["Depth"] = 0.0;
    surface["Shape"]["Depth"] = {0.0, 0.0};
    input["Boudnary"]["Surface"] = std::move(surface);
    ExpectFailure(input, pool, control, FastAcousticStatus::kInvalidArgument);

    input = Request();
    for (const auto* inputType : {"None", "Curve", "Linear"}) {
        auto& boundary = input["Boudnary"]["Surface"];
        boundary["InputType"] = inputType;
        boundary["Shape"] = {{"Distance", {0.0, 1000.0}}, {"Depth", {0.0, 0.0}}};
        const auto supported = Solve(input, pool, control);
        EXPECT_EQ(supported.TLout, reference.TLout) << inputType;
    }
}

TEST(PreparedFieldFastAcoustic, SolvesOwnedFieldAndReusesPool)
{
    ThreadPool pool(2);
    FastAcousticControl control;
    auto input = Request();
    const auto first = Solve(input, pool, control);

    ASSERT_EQ(first.NRz, 3U);
    ASSERT_EQ(first.NRr, 5U);
    ASSERT_EQ(first.TLout.size(), 15U);
    EXPECT_EQ(first.NumThreads, 1U);
    for (double value : first.TLout) {
        EXPECT_TRUE(std::isfinite(value));
    }
    const auto second = Solve(input, pool, control);

    EXPECT_EQ(second.TLout, first.TLout);
    input["NumThreads"] = 8;
    const auto parallel = Solve(input, pool, control);

    EXPECT_EQ(parallel.NumThreads, 2U);
    ASSERT_EQ(parallel.TLout.size(), first.TLout.size());
    for (std::size_t index = 0; index < first.TLout.size(); ++index) {
        EXPECT_NEAR(parallel.TLout[index], first.TLout[index], 1.0e-3);
    }
    EXPECT_TRUE(pool.DrainUntil(std::chrono::steady_clock::now() + std::chrono::seconds(1)));
}

TEST(PreparedFieldFastAcoustic, SmallAxesAndPchipEndpointsAreSafe)
{
    ThreadPool pool(1);
    FastAcousticControl control;
    for (int count : {1, 2}) {
        auto input = Request();
        input["RecvDepth"] = {{"Start", 50.0}, {"End", count == 1 ? 50.0 : 60.0}, {"NRz", count}};
        input["RecvRange"] = {{"Start", 500.0}, {"End", count == 1 ? 500.0 : 600.0}, {"NRr", count}};
        auto result = Solve(input, pool, control);

        EXPECT_EQ(result.TLout.size(), static_cast<std::size_t>(count * count));
        for (double value : result.TLout) {
            EXPECT_TRUE(std::isfinite(value));
        }
    }
    double values[2] = {3.0, 3.0};
    imgaussfilt2D_double(values, values, 1, 2, 1.0, 0);
    EXPECT_NEAR(values[0], 3.0, 1.0e-12);
    EXPECT_NEAR(values[1], 3.0, 1.0e-12);
}

TEST(PreparedFieldFastAcoustic, PchipLinearProfileKeepsEndpointDerivatives)
{
    Eigen::VectorXd positions(3);
    positions << 0.0, 1.0, 2.0;
    Eigen::VectorXcd values(3);
    values << 3.0, 5.0, 7.0;
    Eigen::MatrixXcd coefficients = Eigen::MatrixXcd::Zero(4, 3);
    Eigen::MatrixXcd work = Eigen::MatrixXcd::Constant(4, 3, {99.0, 99.0});
    PCHIP(positions, values, 3, coefficients, work);
    for (int segment = 0; segment < 2; ++segment) {
        EXPECT_NEAR(coefficients(0, segment).real(), 3.0 + 2.0 * segment, 1.0e-12);
        EXPECT_NEAR(coefficients(1, segment).real(), 2.0, 1.0e-12);
        EXPECT_NEAR(std::abs(coefficients(2, segment)), 0.0, 1.0e-12);
        EXPECT_NEAR(std::abs(coefficients(3, segment)), 0.0, 1.0e-12);
    }
    EXPECT_NEAR(coefficients(1, 2).real(), 2.0, 1.0e-12);
}

TEST(PreparedFieldFastAcoustic, SupportsTlModesVerticalArrayAndRoughSurface)
{
    ThreadPool pool(1);
    FastAcousticControl control;
    for (const auto* mode : {"Coherent", "Incoherent", "SemiCoherent"}) {
        auto input = Request();
        input["RunType"] = mode;
        input["is_Velocity"] = true;
        input["TxVerticalArray"] = {
            {"Enable", true}, {"ElementDepths", {30.0, 50.0, 70.0}}, {"AmplitudeWindow", "Uniform"}, {"PhaseSign", -1}
        };
        input["RoughSurfaceLoss"] = {{"Enable", true}, {"RmsSurfaceHeightM", 0.5}};
        const auto result = Solve(input, pool, control);

        ASSERT_EQ(result.TLout.size(), 15U);
        for (double value : result.TLout) {
            EXPECT_TRUE(std::isfinite(value));
        }
    }
}

TEST(PreparedFieldFastAcoustic, KeepsOutsideSourceZeroPressureAndQuadExtrapolation)
{
    ThreadPool pool(1);
    FastAcousticControl control;
    for (double sourceDepth : {0.0, -1.0}) {
        auto input = Request();
        input["Angles"]["NumRays"] = 3;
        input["SrcDepth"] = {{"Start", sourceDepth}, {"End", sourceDepth}, {"NSz", 1}};
        const auto result = Solve(input, pool, control);

        for (double value : result.TLout) {
            EXPECT_EQ(value, 160.0);
        }
    }
    auto input = Request();
    input["Angles"]["NumRays"] = 9;
    input["SSP"]["interpType"] = "Quad";
    input["SSP"]["Dim2"] = {
        {"Distance", {0.0, 1000.0}}, {"C2D", {{1500.0, 1510.0}, {1490.0, 1500.0}, {1500.0, 1510.0}}}
    };
    input["SrcDepth"] = {{"Start", 120.0}, {"End", 120.0}, {"NSz", 1}};
    input["RecvDepth"] = {{"Start", 100.0}, {"End", 140.0}, {"NRz", 3}};
    input["Boudnary"]["Bottom"]["halfspace"]["Depth"] = 150.0;
    input["Boudnary"]["Bottom"]["Shape"]["Depth"] = {150.0, 150.0};
    input["Box"]["z"] = 600.0;
    const auto result = Solve(input, pool, control);

    EXPECT_EQ(result.TLout.size(), 15U);
    for (double value : result.TLout) {
        EXPECT_TRUE(std::isfinite(value));
    }
}

TEST(PreparedFieldFastAcoustic, RejectsMalformedShapesBeforeKernel)
{
    ThreadPool pool(1);
    FastAcousticControl control;
    auto input = Request();
    input["SSP"]["Dim1"]["C"] = {1500.0};
    ExpectFailure(input, pool, control, FastAcousticStatus::kInvalidArgument);
    input = Request();
    input["SSP"]["Dim1"]["Depth"] = {0.0, 0.0, 100.0};
    ExpectFailure(input, pool, control, FastAcousticStatus::kInvalidArgument);
    input = Request();
    input["Boudnary"]["Bottom"]["Shape"]["Depth"] = {100.0};
    ExpectFailure(input, pool, control, FastAcousticStatus::kInvalidArgument);
    input = Request();
    input["SSP"]["Dim2"] = {{"Distance", {0.0, 1000.0}}, {"C2D", {{1500.0}, {1500.0}, {1500.0}}}};
    ExpectFailure(input, pool, control, FastAcousticStatus::kInvalidArgument);
    input = Request();
    input["ModelCode"] = 19;
    ExpectFailure(input, pool, control, FastAcousticStatus::kInvalidArgument);
    input = Request();
    input["BeamType"] = "C";
    ExpectFailure(input, pool, control, FastAcousticStatus::kInvalidArgument);
    input["BeamWidth"] = "Unknown";
    ExpectFailure(input, pool, control, FastAcousticStatus::kInvalidArgument);
}

TEST(PreparedFieldFastAcoustic, BudgetsGeneratedVectorsSourcesAndCompleteField)
{
    ThreadPool pool(1);
    FastAcousticControl control;
    control.maxWorkBytes = 2 * 1024 * 1024;
    auto input = Request();
    input["Angles"]["NumRays"] = 1000000;
    ExpectFailure(input, pool, control, FastAcousticStatus::kUnavailable);
    input = Request();
    input["RecvDepth"] = {{"Start", 0.0}, {"End", 100.0}, {"NRz", 4000000}};
    input["RecvRange"] = {{"Start", 1.0}, {"End", 2.0}, {"NRr", 2}};
    ExpectFailure(input, pool, control, FastAcousticStatus::kUnavailable);
    input = Request();
    input["TxVerticalArray"] = {
        {"Enable", true}, {"ElementCount", 1000000000}, {"ElementSpacing", 1.0}, {"CenterDepth", 50.0}
    };
    ExpectFailure(input, pool, control, FastAcousticStatus::kInvalidArgument);
}

TEST(PreparedFieldFastAcoustic, ValidatesExplicitAttenuationUnitsForAllLossModels)
{
    ThreadPool pool(1);
    FastAcousticControl control;
    for (const auto* model : {"None", "Thorp", "Franc_Garr"}) {
        SCOPED_TRACE(model);
        auto input = Request();
        input["SSP"]["Thorp"] = std::string(model) == "Thorp";
        input["SSP"]["Franc_Garr"] = std::string(model) == "Franc_Garr";
        for (const auto* unit : {"dB/m/kHz", "Params_Lose", "dB/m", "Nepers/m", "Quality_Factor", "dB/lambda"}) {
            SCOPED_TRACE(unit);
            input["SSP"]["AttnUnit"] = unit;
            const auto result = Solve(input, pool, control);
            EXPECT_EQ(result.TLout.size(), 15U);
            EXPECT_TRUE(std::all_of(result.TLout.begin(), result.TLout.end(), [](double value) {
                return std::isfinite(value);
            }));
        }
        for (const auto& unit : {nlohmann::json("dB/typo"), nlohmann::json(""), nlohmann::json(17)}) {
            SCOPED_TRACE(unit.dump());
            input["SSP"]["AttnUnit"] = unit;
            ExpectFailure(input, pool, control, FastAcousticStatus::kInvalidArgument);
        }
        input["SSP"].erase("AttnUnit");
        const auto implicit = Solve(input, pool, control);
        auto defaults = input;
        defaults["SSP"]["AttnUnit"] = "dB/lambda";
        defaults["SSP"]["Thorp"] = false;
        defaults["SSP"]["Franc_Garr"] = false;
        const auto baseline = Solve(defaults, pool, control);
        EXPECT_EQ(implicit.TLout, baseline.TLout);
    }
}

TEST(PreparedFieldFastAcoustic, ReturnsInvalidArgumentForNonFiniteAndInvalidPhysicalValues)
{
    ThreadPool pool(1);
    const std::vector<std::pair<std::string, nlohmann::json>> invalidValues{
        {"/freq", 0.0},
        {"/freq", "invalid"},
        {"/freq", std::numeric_limits<double>::infinity()},
        {"/RecvDepth", nlohmann::json::array()},
        {"/RecvRange/NRr", 0},
        {"/RecvRange/End", 100.0},
        {"/SSP/Dim1/C/0", 0.0},
        {"/SSP/Dim1/Density/0", -1.0},
        {"/SSP/Dim1/AlphaI/0", std::numeric_limits<double>::quiet_NaN()},
        {"/Boudnary/Bottom/halfspace/Density", 0.0},
        {"/Boudnary/Bottom/halfspace/AlphaI", -1.0},
        {"/Boudnary/Bottom/Shape/Depth/0", "invalid"},
        {"/Box/r", 0.0},
        {"/deltas", -1.0},
        {"/RoughSurfaceLoss/RmsSurfaceHeightM", "invalid"},
        {"/TxVerticalArray", {{"Enable", true}, {"ElementCount", 2}, {"ElementSpacing", 0}, {"CenterDepth", 50}}},
        {"/TxVerticalArray", {{"Enable", true}, {"ElementDepths", {30, 50}}, {"SteerAngleDeg", "invalid"}}}
    };
    for (const auto& [path, value] : invalidValues) {
        SCOPED_TRACE(path);
        auto input = Request();
        input[nlohmann::json::json_pointer(path)] = value;
        ExpectFailure(input, pool, {}, FastAcousticStatus::kInvalidArgument);
    }
}

TEST(PreparedFieldFastAcoustic, CancelAndDeadlineDrainWorkersBeforeReturning)
{
    ThreadPool pool(2);
    auto input = Request();
    input["NumThreads"] = 2;
    input["Angles"]["NumRays"] = 1000000;
    FastAcousticControl control;
    control.deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(20);
    ExpectFailure(input, pool, control, FastAcousticStatus::kTimeout);
    EXPECT_TRUE(pool.DrainUntil(std::chrono::steady_clock::now() + std::chrono::seconds(1)));
    control.deadline = std::chrono::steady_clock::time_point::max();
    control.cancelRequested = [] { return true; };
    ExpectFailure(Request(), pool, control, FastAcousticStatus::kCancelled);
    control.cancelRequested = {};
    const auto result = Solve(Request(), pool, control);

    EXPECT_EQ(result.TLout.size(), 15U);
}

TEST(PreparedFieldFastAcoustic, LongSolveYieldsTheSharedWorkerBetweenBoundedRayBlocks)
{
    ThreadPool pool(1);
    auto input = Request();
    input["NumThreads"] = 1;
    input["Angles"]["NumRays"] = 1024;
    std::promise<void> started;
    std::promise<void> release;
    auto ready = started.get_future();
    const auto gate = release.get_future().share();
    std::atomic<std::size_t> checks{0};
    auto solving = std::async(std::launch::async, [&] {
        const auto caller = std::this_thread::get_id();
        FastAcousticControl control;
        control.cancelRequested = [&, caller] {
            if (std::this_thread::get_id() != caller && checks.fetch_add(1) == 0) {
                started.set_value();
                gate.wait();
            }
            return false;
        };
        return Solve(input, pool, control);
    });
    const auto status = ready.wait_for(std::chrono::seconds(5));
    // 即使前置条件失败，也先解除屏障，让异步求解和池析构能够实际结束。
    if (status != std::future_status::ready) {
        release.set_value();
        static_cast<void>(solving.get());
        FAIL() << "长任务未进入求解池";
    }
    auto sampled = pool.enqueue([&] { return checks.load(); });
    release.set_value();
    const auto beforeCompletion = sampled.get();
    const auto result = solving.get();
    EXPECT_EQ(result.TLout.size(), 15U);
    EXPECT_LT(beforeCompletion, checks.load() / 2) << "其他请求应在长任务完成前取得共享工作线程";
}

TEST(PreparedFieldFastAcoustic, IndependentRequestsDoNotShareParameters)
{
    ThreadPool pool(2);
    auto first = Request();
    auto second = Request();
    second["SrcDepth"] = {{"Start", 30.0}, {"End", 30.0}, {"NSz", 1}};
    const auto expectedFirst = Solve(first, pool, {});
    const auto expectedSecond = Solve(second, pool, {});
    auto one = std::async(std::launch::async, [&] { return Solve(first, pool, {}); });
    auto two = std::async(std::launch::async, [&] { return Solve(second, pool, {}); });
    const auto actualFirst = one.get();
    const auto actualSecond = two.get();

    EXPECT_EQ(actualFirst.TLout, expectedFirst.TLout);
    EXPECT_EQ(actualSecond.TLout, expectedSecond.TLout);
}

TEST(PreparedFieldFastAcoustic, ConvertsLibraryAndWorkerFailuresWithoutPartialField)
{
    ThreadPool pool(1);
    auto input = Request();
    input.erase("freq");
    ExpectFailure(input, pool, {}, FastAcousticStatus::kInvalidArgument);

    FastAcousticControl control;
    control.cancelRequested = []() -> bool { throw std::bad_alloc(); };
    ExpectFailure(Request(), pool, control, FastAcousticStatus::kUnavailable);
    control.cancelRequested = []() -> bool { throw std::runtime_error("测试查询失败"); };
    FastAcousticLocalResult failed;
    std::string message;
    EXPECT_EQ(FastAcousticLocal(Request(), pool, control, failed, message), FastAcousticStatus::kExecutionFailed);
    EXPECT_TRUE(failed.TLout.empty());
    EXPECT_EQ(message, "测试查询失败");

    const auto recovered = Solve(Request(), pool, {});
    EXPECT_EQ(recovered.TLout.size(), 15U);

    pool.Close();
    ExpectFailure(Request(), pool, {}, FastAcousticStatus::kExecutionFailed);
    EXPECT_TRUE(pool.DrainUntil(std::chrono::steady_clock::now() + std::chrono::seconds(1)));
}

TEST(PreparedFieldFastAcoustic, RemembersCancellationObservedInsideWorkers)
{
    ThreadPool pool(2);
    auto input = Request();
    input["NumThreads"] = 2;
    input["Angles"]["NumRays"] = 10000;
    std::atomic<int> checks{0};
    FastAcousticControl control;
    // 只在一次查询报告取消，确保返回状态来自本次已观察事实。
    control.cancelRequested = [&] { return checks.fetch_add(1) == 100; };
    ExpectFailure(input, pool, control, FastAcousticStatus::kCancelled);
    EXPECT_GE(checks.load(), 101);
    EXPECT_TRUE(pool.DrainUntil(std::chrono::steady_clock::now() + std::chrono::seconds(1)));
    const auto recovered = Solve(Request(), pool, {});
    EXPECT_EQ(recovered.TLout.size(), 15U);
}

TEST(PreparedFieldFastAcoustic, CancellationDuringSubmissionDrainsAcceptedTasks)
{
    ThreadPool pool(2);
    auto input = Request();
    input["NumThreads"] = 2;
    input["Angles"]["NumRays"] = 10000;
    const auto caller = std::this_thread::get_id();
    int callerChecks = 0;
    FastAcousticControl control;
    // 第四次主线程检查位于第二个工作任务提交前；已接收的第一个任务仍须排空。
    control.cancelRequested = [&] { return std::this_thread::get_id() == caller && ++callerChecks == 4; };
    ExpectFailure(input, pool, control, FastAcousticStatus::kCancelled);
    EXPECT_EQ(callerChecks, 4);
    EXPECT_TRUE(pool.DrainUntil(std::chrono::steady_clock::now() + std::chrono::seconds(1)));
    const auto recovered = Solve(Request(), pool, {});
    EXPECT_EQ(recovered.TLout.size(), 15U);
}

TEST(PreparedFieldFastAcoustic, ControlReportsStopWithoutThrowing)
{
    FastAcousticControl control;
    control.cancelRequested = [] { return true; };
    std::string message;
    EXPECT_EQ(CheckFastAcousticControl(&control, message), FastAcousticStatus::kCancelled);
    EXPECT_EQ(message, "Bellhop 求解已取消");
    control.deadline = std::chrono::steady_clock::now();
    EXPECT_EQ(CheckFastAcousticControl(&control, message), FastAcousticStatus::kTimeout);
    EXPECT_EQ(message, "Bellhop 求解超过截止时间");
    EXPECT_EQ(CheckFastAcousticControl(nullptr, message), FastAcousticStatus::kSucceeded);
}
}  // namespace
