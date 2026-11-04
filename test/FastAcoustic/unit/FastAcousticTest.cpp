#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <stdexcept>
#include <string>
#include <system_error>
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

FastAcousticLocalResult Solve(const nlohmann::json& input, ThreadPool& pool)
{
    FastAcousticLocalResult result;
    std::string message = "调用前诊断";
    EXPECT_EQ(FastAcousticLocal(input, pool, result, message), FastAcousticStatus::kSucceeded) << message;
    EXPECT_TRUE(message.empty());
    return result;
}

void ExpectFailure(const nlohmann::json& input, ThreadPool& pool, FastAcousticStatus status)
{
    FastAcousticLocalResult result{7, 11, 3, {42.0}};
    std::string message;
    EXPECT_EQ(FastAcousticLocal(input, pool, result, message), status) << message;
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

TEST(PreparedFieldFastAcousticDeathTest, AutomaticRayCountMatchesExplicitAndImplicitCoherent)
{
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    // 子进程重执行测试后才创建线程池，执行失败不会阻断其余数值回归。
    ASSERT_EXIT(
        {
            {
                ThreadPool pool(1);
                auto input = Request();
                input["Angles"]["NumRays"] = 0;
                const auto coherent = Solve(input, pool);
                input.erase("RunType");
                const auto implicit = Solve(input, pool);
                EXPECT_FALSE(input.contains("RunType"));
                EXPECT_EQ(input["Angles"]["NumRays"], 0);
                EXPECT_EQ(implicit.TLout.size(), 15U);
                EXPECT_TRUE(std::all_of(implicit.TLout.begin(), implicit.TLout.end(), [](double value) {
                    return std::isfinite(value);
                }));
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

TEST(PreparedFieldFastAcoustic, SupportsExistingBottomAndSurfaceBoundaries)
{
    ThreadPool pool(1);
    auto input = Request();
    const auto reference = Solve(input, pool);
    auto& bottom = input["Boudnary"]["Bottom"];
    bottom["InputType"] = "LinearLong";
    bottom["Geo"] = {
        {"AlphaR", {1800.0, 1800.0}},
        {"AlphaI", {0.5, 0.5}},
        {"BetaR", {0.0, 0.0}},
        {"BetaI", {0.0, 0.0}},
        {"Density", {1.8, 1.8}}
    };
    const auto longBottom = Solve(input, pool);
    EXPECT_EQ(longBottom.TLout, reference.TLout);

    input = Request();
    for (const auto* inputType : {"None", "Curve", "Linear"}) {
        auto& boundary = input["Boudnary"]["Surface"];
        boundary["InputType"] = inputType;
        boundary["Shape"] = {{"Distance", {0.0, 1000.0}}, {"Depth", {0.0, 0.0}}};
        const auto supported = Solve(input, pool);
        EXPECT_EQ(supported.TLout, reference.TLout) << inputType;
    }
}

TEST(PreparedFieldFastAcoustic, RejectsOutputsOutsideTlContractWithoutPartialField)
{
    ThreadPool pool(1);
    for (const auto* mode : {"Ray", "Arrivals", "HfmReverb", "CoherentReverb"}) {
        auto input = Request();
        input["RunType"] = mode;
        ExpectFailure(input, pool, FastAcousticStatus::kInvalidArgument);
    }
    for (const auto modelCode : {19, 20}) {
        auto input = Request();
        input["ModelCode"] = modelCode;
        ExpectFailure(input, pool, FastAcousticStatus::kInvalidArgument);
    }
    auto input = Request();
    input["GridType"] = "Irregular";
    ExpectFailure(input, pool, FastAcousticStatus::kInvalidArgument);
    input = Request();
    input["freq"] = {500.0, 1000.0};
    ExpectFailure(input, pool, FastAcousticStatus::kInvalidArgument);
}

TEST(PreparedFieldFastAcoustic, OriginalFileEntryKeepsTlCompatibilityAndReportsMissingFile)
{
    const auto input = Request();
    ThreadPool pool(1);
    const auto expected = Solve(input, pool);
    ASSERT_FALSE(expected.TLout.empty());
    const auto path =
        std::filesystem::temp_directory_path() /
        ("dcp-fastaf-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".json");
    struct RemoveInputFile
    {
        const std::filesystem::path& path;
        ~RemoveInputFile()
        {
            std::error_code error;
            std::filesystem::remove(path, error);
        }
    } cleanup{path};
    {
        std::ofstream stream(path);
        ASSERT_TRUE(stream);
        stream << input.dump();
        ASSERT_TRUE(stream);
    }
    std::vector<double> actual(expected.TLout.size(), -1.0);
    int depthCount = -1;
    int rangeCount = -1;
    const auto filename = path.string();
    EXPECT_EQ(FastAcoustic(filename.c_str(), actual.data(), depthCount, rangeCount, "", "", 0), 0U);
    EXPECT_EQ(depthCount, static_cast<int>(expected.NRz));
    EXPECT_EQ(rangeCount, static_cast<int>(expected.NRr));
    EXPECT_EQ(actual, expected.TLout);

    // 原文件入口保留多频 TL；同频重复只验证兼容性，不据此判断不同频率的加权结果。
    const auto singleFrequency = actual;
    auto repeatedFrequency = input;
    repeatedFrequency["freq"] = {1000.0, 1000.0};
    repeatedFrequency["FrequencyWeights"] = {0.5, 0.5};
    {
        std::ofstream stream(path);
        ASSERT_TRUE(stream);
        stream << repeatedFrequency.dump();
        ASSERT_TRUE(stream);
    }
    std::fill(actual.begin(), actual.end(), -1.0);
    depthCount = -1;
    rangeCount = -1;
    EXPECT_EQ(FastAcoustic(filename.c_str(), actual.data(), depthCount, rangeCount, "", "", 0), 0U);
    EXPECT_EQ(depthCount, static_cast<int>(expected.NRz));
    EXPECT_EQ(rangeCount, static_cast<int>(expected.NRr));
    for (std::size_t index = 0; index < actual.size(); ++index) {
        EXPECT_NEAR(actual[index], singleFrequency[index], 1.0e-3);
    }
    // 内存 TL 结果合同仍只接纳单频，与旧文件入口分别验证。
    ExpectFailure(repeatedFrequency, pool, FastAcousticStatus::kInvalidArgument);

    ASSERT_TRUE(std::filesystem::remove(path));
    const auto preserved = actual;
    EXPECT_THROW(FastAcoustic(filename.c_str(), actual.data(), depthCount, rangeCount, "", "", 0), std::runtime_error);
    EXPECT_EQ(actual, preserved);
    EXPECT_EQ(depthCount, static_cast<int>(expected.NRz));
    EXPECT_EQ(rangeCount, static_cast<int>(expected.NRr));
}

TEST(PreparedFieldFastAcoustic, SolvesOwnedFieldAndReusesPool)
{
    ThreadPool pool(2);
    auto input = Request();
    const auto first = Solve(input, pool);

    ASSERT_EQ(first.NRz, 3U);
    ASSERT_EQ(first.NRr, 5U);
    ASSERT_EQ(first.TLout.size(), 15U);
    EXPECT_EQ(first.NumThreads, 1U);
    for (double value : first.TLout) {
        EXPECT_TRUE(std::isfinite(value));
    }
    const auto second = Solve(input, pool);

    EXPECT_EQ(second.TLout, first.TLout);
    input["NumThreads"] = 8;
    const auto parallel = Solve(input, pool);

    EXPECT_EQ(parallel.NumThreads, 2U);
    ASSERT_EQ(parallel.TLout.size(), first.TLout.size());
    for (std::size_t index = 0; index < first.TLout.size(); ++index) {
        EXPECT_NEAR(parallel.TLout[index], first.TLout[index], 1.0e-3);
    }
    EXPECT_TRUE(pool.DrainUntil(std::chrono::steady_clock::now() + std::chrono::seconds(1)));
}

TEST(PreparedFieldFastAcoustic, UsesAvailableWorkersForShortRaySets)
{
    ThreadPool pool(16);
    auto input = Request();
    input["NumThreads"] = 16;
    for (const auto rayCount : {2, 16, 81}) {
        SCOPED_TRACE(rayCount);
        input["Angles"]["NumRays"] = rayCount;
        const auto parallel = Solve(input, pool);
        EXPECT_EQ(parallel.NumThreads, 16U);
        input["NumThreads"] = 1;
        const auto serial = Solve(input, pool);
        ASSERT_EQ(parallel.TLout.size(), serial.TLout.size());
        for (std::size_t index = 0; index < serial.TLout.size(); ++index) {
            EXPECT_NEAR(parallel.TLout[index], serial.TLout[index], 1.0e-3);
        }
        input["NumThreads"] = 16;
    }
}

TEST(PreparedFieldFastAcoustic, SmallAxesAndPchipEndpointsAreSafe)
{
    ThreadPool pool(1);
    for (int count : {1, 2}) {
        auto input = Request();
        input["RecvDepth"] = {{"Start", 50.0}, {"End", count == 1 ? 50.0 : 60.0}, {"NRz", count}};
        input["RecvRange"] = {{"Start", 500.0}, {"End", count == 1 ? 500.0 : 600.0}, {"NRr", count}};
        auto result = Solve(input, pool);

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
    for (const auto* mode : {"Coherent", "Incoherent", "SemiCoherent"}) {
        auto input = Request();
        input["RunType"] = mode;
        input["is_Velocity"] = true;
        input["TxVerticalArray"] = {
            {"Enable", true}, {"ElementDepths", {30.0, 50.0, 70.0}}, {"AmplitudeWindow", "Uniform"}, {"PhaseSign", -1}
        };
        input["RoughSurfaceLoss"] = {{"Enable", true}, {"RmsSurfaceHeightM", 0.5}};
        const auto result = Solve(input, pool);

        ASSERT_EQ(result.TLout.size(), 15U);
        for (double value : result.TLout) {
            EXPECT_TRUE(std::isfinite(value));
        }
    }
}

TEST(PreparedFieldFastAcoustic, KeepsOutsideSourceZeroPressureAndQuadExtrapolation)
{
    ThreadPool pool(1);
    for (double sourceDepth : {0.0, -1.0}) {
        auto input = Request();
        input["Angles"]["NumRays"] = 3;
        input["SrcDepth"] = {{"Start", sourceDepth}, {"End", sourceDepth}, {"NSz", 1}};
        const auto result = Solve(input, pool);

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
    const auto result = Solve(input, pool);

    EXPECT_EQ(result.TLout.size(), 15U);
    for (double value : result.TLout) {
        EXPECT_TRUE(std::isfinite(value));
    }
}

TEST(PreparedFieldFastAcoustic, KeepsOriginalAttenuationUnitsAndDefaultsForAllLossModels)
{
    ThreadPool pool(1);
    for (const auto* model : {"None", "Thorp", "Franc_Garr"}) {
        SCOPED_TRACE(model);
        auto input = Request();
        input["SSP"]["Thorp"] = std::string(model) == "Thorp";
        input["SSP"]["Franc_Garr"] = std::string(model) == "Franc_Garr";
        for (const auto* unit : {"dB/m/kHz", "Params_Lose", "dB/m", "Nepers/m", "Quality_Factor", "dB/lambda"}) {
            SCOPED_TRACE(unit);
            input["SSP"]["AttnUnit"] = unit;
            const auto result = Solve(input, pool);
            EXPECT_EQ(result.TLout.size(), 15U);
            EXPECT_TRUE(std::all_of(result.TLout.begin(), result.TLout.end(), [](double value) {
                return std::isfinite(value);
            }));
        }

        input["SSP"].erase("AttnUnit");
        const auto implicit = Solve(input, pool);
        auto defaults = input;
        defaults["SSP"]["AttnUnit"] = "dB/lambda";
        defaults["SSP"]["Thorp"] = false;
        defaults["SSP"]["Franc_Garr"] = false;
        const auto baseline = Solve(defaults, pool);
        EXPECT_EQ(implicit.TLout, baseline.TLout);
    }
}

TEST(PreparedFieldFastAcoustic, IndependentRequestsDoNotShareParameters)
{
    ThreadPool pool(2);
    auto first = Request();
    auto second = Request();
    second["SrcDepth"] = {{"Start", 30.0}, {"End", 30.0}, {"NSz", 1}};
    const auto expectedFirst = Solve(first, pool);
    const auto expectedSecond = Solve(second, pool);
    auto one = std::async(std::launch::async, [&] { return Solve(first, pool); });
    auto two = std::async(std::launch::async, [&] { return Solve(second, pool); });
    const auto actualFirst = one.get();
    const auto actualSecond = two.get();

    EXPECT_EQ(actualFirst.TLout, expectedFirst.TLout);
    EXPECT_EQ(actualSecond.TLout, expectedSecond.TLout);
}

TEST(PreparedFieldFastAcoustic, RejectsInvalidInputAndClosedPoolWithoutPartialField)
{
    ThreadPool pool(1);
    auto input = Request();
    input["NumThreads"] = "非整数";
    ExpectFailure(input, pool, FastAcousticStatus::kInvalidArgument);

    const auto recovered = Solve(Request(), pool);
    EXPECT_EQ(recovered.TLout.size(), 15U);

    pool.Close();
    ExpectFailure(Request(), pool, FastAcousticStatus::kExecutionFailed);
    EXPECT_TRUE(pool.DrainUntil(std::chrono::steady_clock::now() + std::chrono::seconds(1)));
}

TEST(PreparedFieldFastAcoustic, BinaryEntryOwnsProtocolAndPreservesTlBytesAndBudget)
{
    ThreadPool pool(1);
    auto input = Request();
    input["NumThreads"] = 1;
    const auto field = Solve(input, pool);
    std::string expected;
    for (const auto value : field.TLout) {
        const auto bits = std::bit_cast<std::uint64_t>(value);
        for (unsigned byte = 0; byte < 8; ++byte)
            expected.push_back(static_cast<char>((bits >> (8 * byte)) & 255));
    }
    ASSERT_EQ(expected.size(), 120U);
    FastAcousticRunStatistics statistics;
    FastAcousticOutputOptions options;
    options.maxResultBytes = expected.size();
    EXPECT_EQ(FastAcousticBinary(input, pool, options, statistics), expected);
    EXPECT_EQ(statistics.actualThreads, 1U);
    EXPECT_GT(statistics.solveMs, 0);
    EXPECT_GT(statistics.encodeMs, 0);
    EXPECT_TRUE(statistics.encodingStarted);

    --options.maxResultBytes;
    EXPECT_THROW(FastAcousticBinary(input, pool, options, statistics), std::length_error);
    EXPECT_TRUE(statistics.encodingStarted);
    EXPECT_EQ(FastAcousticBinary(input, pool, {}, statistics), expected);
}

TEST(PreparedFieldFastAcoustic, BinaryEntryPropagatesCheckpointAndRecoversWithoutHost)
{
    class Stop final : public std::runtime_error
    {
    public:
        Stop()
            : std::runtime_error("独立调用者停止")
        {
        }
    };
    ThreadPool pool(1);
    auto input = Request();
    input["NumThreads"] = 1;
    FastAcousticRunStatistics statistics;
    FastAcousticOutputOptions options;
    std::size_t checks = 0;
    options.checkpoint = [&] {
        ++checks;
        throw Stop();
    };
    EXPECT_THROW(FastAcousticBinary(input, pool, options, statistics), Stop);
    EXPECT_EQ(checks, 1U);
    EXPECT_GT(statistics.solveMs, 0);
    EXPECT_FALSE(statistics.encodingStarted);
    EXPECT_EQ(FastAcousticBinary(input, pool, {}, statistics).size(), 120U);

    input["NumThreads"] = 0;
    EXPECT_THROW(FastAcousticBinary(input, pool, {}, statistics), std::invalid_argument);
    input["NumThreads"] = 1;
    input["RunType"] = "未知模式";
    EXPECT_THROW(FastAcousticBinary(input, pool, {}, statistics), std::invalid_argument);
    EXPECT_EQ(statistics.actualThreads, 0U);
    EXPECT_FALSE(statistics.encodingStarted);
}

}  // namespace
