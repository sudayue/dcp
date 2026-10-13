#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <future>
#include <stdexcept>
#include <string>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "FastAcoustic.h"
#include "ThreadPool.h"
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

TEST(PreparedFieldFastAcoustic, SolvesOwnedFieldAndReusesPool)
{
    ThreadPool pool(2);
    FastAcousticControl control;
    auto input = Request();
    const auto first = FastAcousticLocal(input, pool, control);
    ASSERT_EQ(first.NRz, 3U);
    ASSERT_EQ(first.NRr, 5U);
    ASSERT_EQ(first.TLout.size(), 15U);
    EXPECT_EQ(first.NumThreads, 1U);
    for (double value : first.TLout) {
        EXPECT_TRUE(std::isfinite(value));
    }
    const auto second = FastAcousticLocal(input.dump(), pool, control);
    EXPECT_EQ(second.TLout, first.TLout);
    input["NumThreads"] = 8;
    const auto parallel = FastAcousticLocal(input, pool, control);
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
        auto result = FastAcousticLocal(input, pool, control);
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
        const auto result = FastAcousticLocal(input, pool, control);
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
        const auto result = FastAcousticLocal(input, pool, control);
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
    const auto result = FastAcousticLocal(input, pool, control);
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
    EXPECT_THROW(FastAcousticLocal(input, pool, control), std::invalid_argument);
    input = Request();
    input["SSP"]["Dim1"]["Depth"] = {0.0, 0.0, 100.0};
    EXPECT_THROW(FastAcousticLocal(input, pool, control), std::invalid_argument);
    input = Request();
    input["Boudnary"]["Bottom"]["Shape"]["Depth"] = {100.0};
    EXPECT_THROW(FastAcousticLocal(input, pool, control), std::invalid_argument);
    input = Request();
    input["SSP"]["Dim2"] = {{"Distance", {0.0, 1000.0}}, {"C2D", {{1500.0}, {1500.0}, {1500.0}}}};
    EXPECT_THROW(FastAcousticLocal(input, pool, control), std::invalid_argument);
    input = Request();
    input["ModelCode"] = 19;
    EXPECT_THROW(FastAcousticLocal(input, pool, control), std::invalid_argument);
    input = Request();
    input["BeamType"] = "C";
    EXPECT_THROW(FastAcousticLocal(input, pool, control), std::invalid_argument);
    input["BeamWidth"] = "Unknown";
    EXPECT_THROW(FastAcousticLocal(input, pool, control), std::invalid_argument);
}

TEST(PreparedFieldFastAcoustic, BudgetsGeneratedVectorsSourcesAndCompleteField)
{
    ThreadPool pool(1);
    FastAcousticControl control;
    control.maxWorkBytes = 2 * 1024 * 1024;
    auto input = Request();
    input["Angles"]["NumRays"] = 1000000;
    EXPECT_THROW(FastAcousticLocal(input, pool, control), std::length_error);
    input = Request();
    input["RecvDepth"] = {{"Start", 0.0}, {"End", 100.0}, {"NRz", 4000000}};
    input["RecvRange"] = {{"Start", 1.0}, {"End", 2.0}, {"NRr", 2}};
    EXPECT_THROW(FastAcousticLocal(input, pool, control), std::length_error);
    input = Request();
    input["TxVerticalArray"] = {
        {"Enable", true}, {"ElementCount", 1000000000}, {"ElementSpacing", 1.0}, {"CenterDepth", 50.0}
    };
    EXPECT_THROW(FastAcousticLocal(input, pool, control), std::invalid_argument);
    EXPECT_THROW(FastAcousticLocal(std::string("{"), pool, control), std::invalid_argument);
}

TEST(PreparedFieldFastAcoustic, CancelAndDeadlineDrainWorkersBeforeReturning)
{
    ThreadPool pool(2);
    auto input = Request();
    input["NumThreads"] = 2;
    input["Angles"]["NumRays"] = 1000000;
    FastAcousticControl control;
    control.deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(20);
    EXPECT_THROW(FastAcousticLocal(input, pool, control), FastAcousticDeadlineExceeded);
    EXPECT_TRUE(pool.DrainUntil(std::chrono::steady_clock::now() + std::chrono::seconds(1)));
    control.deadline = std::chrono::steady_clock::time_point::max();
    control.cancelRequested = [] { return true; };
    EXPECT_THROW(FastAcousticLocal(Request(), pool, control), FastAcousticCancelled);
    control.cancelRequested = {};
    const auto result = FastAcousticLocal(Request(), pool, control);
    EXPECT_EQ(result.TLout.size(), 15U);
}

TEST(PreparedFieldFastAcoustic, IndependentRequestsDoNotShareParameters)
{
    ThreadPool pool(2);
    auto first = Request();
    auto second = Request();
    second["SrcDepth"] = {{"Start", 30.0}, {"End", 30.0}, {"NSz", 1}};
    const auto expectedFirst = FastAcousticLocal(first, pool, {});
    const auto expectedSecond = FastAcousticLocal(second, pool, {});
    auto one = std::async(std::launch::async, [&] { return FastAcousticLocal(first, pool, {}); });
    auto two = std::async(std::launch::async, [&] { return FastAcousticLocal(second, pool, {}); });
    EXPECT_EQ(one.get().TLout, expectedFirst.TLout);
    EXPECT_EQ(two.get().TLout, expectedSecond.TLout);
}
}  // namespace
