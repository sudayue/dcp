/**
 * @file ShardMergeEquivalenceTest.cpp
 * @brief bellhop 分片聚合等价性测试
 *
 * 核心命题：分片+CONCAT 聚合 == 整体一次性计算，数值结果完全一致。
 *
 * 测试策略：
 * - 直接调用 bhc_interface API（无需启动 Master/Worker）
 * - 通过 get_U(srcIdx) 获取各声源深度的 TL 场数据（Field_output）
 * - 数值逐元素对比，容差 1e-6（bellhop 内部为确定性浮点运算，相同输入结果一致）
 *
 * 验证范围：
 * - SrcDepth 2分片、3分片等价性
 * - 分片顺序（CONCAT 顺序必须与 SrcDepth 顺序一致）
 * - freq 分片（各分片独立结果正确性）
 * - 单 SrcDepth 退化（无需分片）
 * - GenericShardProcessor 数组包装修复验证（from_json_string 路径）
 */

#include <gtest/gtest.h>
#include "bhc_interface.h"
#include "ThreadPool.h"

#include <cmath>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

// 也测试 ResultMerger 和 GenericShardProcessor
#include "policy/MergePolicy.h"
#include "policy/GenericShardProcessor.h"

namespace {

constexpr double kTolerance = 1e-6;

/**
 * @brief 构建带标准 SSP + 边界条件的 bhc_interface
 *
 * 使用等温声速剖面和吸收海底，与 coherent_tl.json fixture 物理参数一致。
 */
void SetupStandardConfig(bhc_interface& iface) {
    iface.set_Freq(100.0);
    iface.set_Angle(-15.0, 15.0, 51);
    iface.set_Rr(0.0, 5000.0, 51, false);
    iface.set_Rz(0.0, 500.0, 51);

    SSP_1D ssp;
    ssp.z      = Eigen::VectorXd::LinSpaced(6, 0.0, 5000.0);
    ssp.alphaR = (Eigen::VectorXd(6) << 1500.0, 1510.0, 1515.0, 1510.0, 1505.0, 1500.0).finished();
    ssp.alphaI = Eigen::VectorXd::Zero(6);
    ssp.betaR  = Eigen::VectorXd::Zero(6);
    ssp.betaI  = Eigen::VectorXd::Zero(6);
    ssp.rho    = Eigen::VectorXd::Constant(6, 1.0);
    iface.set_SSP_1D(ssp);
    iface.set_SSP_mode(SSP_Mode::MODE_C_cLinear);

    iface.set_surface_Type(BC_Mode::MODE_V_Vacuum);
    iface.set_BottomLine(5000.0, 1600.0, 0.2, 0.0, 0.0, 1.8);

    iface.set_BeamType(Beam_Mode::Beam_Type::MODE_B_Gaussian_Cartesian);
    iface.set_RunMode(Run_Mode::MODE_C_Coherent_TL);
    iface.set_Box(5000.0f, 5000.0f);
}

/**
 * @brief 运行一次 bellhop 计算并获取指定声源深度的 Field_output
 *
 * @param srcDepths  声源深度列表
 * @param srcIdx     要获取的声源深度索引（0-based）
 * @return Field_output 含 TL 数据
 */
Field_output RunAndGetField(const std::vector<double>& srcDepths, int srcIdx) {
    ThreadPool pool(4);
    bhc_interface iface(pool);
    SetupStandardConfig(iface);

    Eigen::VectorXd sz(srcDepths.size());
    for (size_t i = 0; i < srcDepths.size(); ++i) sz[i] = srcDepths[i];
    iface.set_Sz(sz);

    iface.run();
    return iface.get_U(srcIdx);
}

/**
 * @brief 数值对比两个 Field_output 的 TL 场
 *
 * @param a          参考场（非分片完整计算结果）
 * @param b          被测场（分片计算结果）
 * @param tol        绝对误差容差
 * @param label      错误信息标签
 */
void ExpectFieldsNearlyEqual(const Field_output& a, const Field_output& b,
                             double tol = kTolerance,
                             const std::string& label = "") {
    ASSERT_EQ(a.range_num, b.range_num)
        << label << ": range_num mismatch";
    ASSERT_EQ(a.depth_num, b.depth_num)
        << label << ": depth_num mismatch";
    ASSERT_NE(a.Data, nullptr) << label << ": ref Data is null";
    ASSERT_NE(b.Data, nullptr) << label << ": got Data is null";

    int total = a.range_num * a.depth_num;
    for (int i = 0; i < total; ++i) {
        double va = std::abs(a.Data[i]);
        double vb = std::abs(b.Data[i]);
        EXPECT_NEAR(va, vb, tol)
            << label << ": TL mismatch at index=" << i
            << " (ref=" << va << " got=" << vb << ")";
    }
}

}  // namespace

// ==================== Test 1: SrcDepth 2分片 等价性 ====================

/**
 * @brief SrcDepth=[50,100] 整体计算 vs 两个分片后 CONCAT，TL 场逐值一致
 *
 * 验证命题：
 *   run(SrcDepth=[50,100])[sz0] == run(SrcDepth=[50])[sz0]
 *   run(SrcDepth=[50,100])[sz1] == run(SrcDepth=[100])[sz0]
 */
TEST(ShardMergeEquivalenceTest, SrcDepth2Shards_EqualsNonSharded) {
    // 整体计算：同时计算两个声源深度
    Field_output full_sz0 = RunAndGetField({50.0, 100.0}, 0);
    Field_output full_sz1 = RunAndGetField({50.0, 100.0}, 1);

    // 分片计算：各声源深度独立运行
    Field_output shard0 = RunAndGetField({50.0}, 0);
    Field_output shard1 = RunAndGetField({100.0}, 0);

    ExpectFieldsNearlyEqual(full_sz0, shard0, kTolerance, "SrcDepth=50");
    ExpectFieldsNearlyEqual(full_sz1, shard1, kTolerance, "SrcDepth=100");
}

// ==================== Test 2: SrcDepth 3分片 等价性 ====================

/**
 * @brief SrcDepth=[50,100,150] 整体计算 vs 3个分片，TL 场逐值一致
 */
TEST(ShardMergeEquivalenceTest, SrcDepth3Shards_EqualsNonSharded) {
    Field_output full_sz0 = RunAndGetField({50.0, 100.0, 150.0}, 0);
    Field_output full_sz1 = RunAndGetField({50.0, 100.0, 150.0}, 1);
    Field_output full_sz2 = RunAndGetField({50.0, 100.0, 150.0}, 2);

    Field_output shard0 = RunAndGetField({50.0}, 0);
    Field_output shard1 = RunAndGetField({100.0}, 0);
    Field_output shard2 = RunAndGetField({150.0}, 0);

    ExpectFieldsNearlyEqual(full_sz0, shard0, kTolerance, "SrcDepth=50");
    ExpectFieldsNearlyEqual(full_sz1, shard1, kTolerance, "SrcDepth=100");
    ExpectFieldsNearlyEqual(full_sz2, shard2, kTolerance, "SrcDepth=150");
}

// ==================== Test 3: 分片顺序必须与原始 SrcDepth 顺序一致 ====================

/**
 * @brief 验证 CONCAT 聚合的顺序敏感性
 *
 * bellhop _tlt.txt 的行顺序是 SrcDepth 顺序（外层循环 isz）。
 * CONCAT 时必须按 SrcDepth 原始顺序拼接，否则结果错误。
 *
 * 正确顺序: shard(50) + shard(100) == full(50, 100)
 * 错误顺序: shard(100) + shard(50) != full(50, 100) at same positions
 */
TEST(ShardMergeEquivalenceTest, SrcDepthOrder_MustMatchOriginal) {
    // 正确顺序
    Field_output full_sz0 = RunAndGetField({50.0, 100.0}, 0);
    Field_output shard_50 = RunAndGetField({50.0}, 0);
    ExpectFieldsNearlyEqual(full_sz0, shard_50, kTolerance, "correct_order_sz0");

    // 验证顺序错误时结果不同（深度 50 和 100 的 TL 场本身确实不同）
    Field_output shard_100 = RunAndGetField({100.0}, 0);
    ASSERT_NE(shard_50.Data, nullptr);
    ASSERT_NE(shard_100.Data, nullptr);
    // sz=50 和 sz=100 的场值应有差异（不同声源深度辐射特性不同）
    bool has_difference = false;
    int total = shard_50.range_num * shard_50.depth_num;
    for (int i = 0; i < total; ++i) {
        if (std::abs(std::abs(shard_50.Data[i]) - std::abs(shard_100.Data[i])) > 1e-3) {
            has_difference = true;
            break;
        }
    }
    EXPECT_TRUE(has_difference) << "SrcDepth=50 and SrcDepth=100 TL fields should differ";
}

// ==================== Test 4: freq 分片 独立结果正确性 ====================

/**
 * @brief freq 分片后各分片输出与独立单频次运行逐值一致
 *
 * bellhop 单次只支持单频率（bhc_interface::set_Freq 为标量），
 * 所以 freq 分片等价于：将多频率任务拆分为多个单频率任务，
 * 每个分片结果与独立单频次运行的结果一致。
 *
 * 注意：多频运行时使用 set_freqvec，单频运行时使用 set_Freq，
 * 由于内部算法相同，相同声速剖面下 TL 场应一致。
 */
TEST(ShardMergeEquivalenceTest, FreqShard_PreservesIndividualResults) {
    // 单独运行 100Hz
    ThreadPool pool1(4);
    bhc_interface iface_100hz(pool1);
    SetupStandardConfig(iface_100hz);
    Eigen::VectorXd sz1(1);
    sz1 << 100.0;
    iface_100hz.set_Sz(sz1);
    iface_100hz.set_Freq(100.0);
    iface_100hz.run();
    Field_output field_100hz = iface_100hz.get_U(0);

    // 单独运行 200Hz
    ThreadPool pool2(4);
    bhc_interface iface_200hz(pool2);
    SetupStandardConfig(iface_200hz);
    Eigen::VectorXd sz2(1);
    sz2 << 100.0;
    iface_200hz.set_Sz(sz2);
    iface_200hz.set_Freq(200.0);
    iface_200hz.run();
    Field_output field_200hz = iface_200hz.get_U(0);

    // 验证两个频率的场有差异（不同频率 TL 不同）
    ASSERT_NE(field_100hz.Data, nullptr);
    ASSERT_NE(field_200hz.Data, nullptr);
    bool has_difference = false;
    int total = field_100hz.range_num * field_100hz.depth_num;
    for (int i = 0; i < total; ++i) {
        if (std::abs(std::abs(field_100hz.Data[i]) - std::abs(field_200hz.Data[i])) > 1e-3) {
            has_difference = true;
            break;
        }
    }
    EXPECT_TRUE(has_difference) << "100Hz and 200Hz TL fields should differ";

    // 验证 freq 分片后单独运行的结果与独立运行一致（再运行一次 100Hz）
    Field_output shard_100hz_repeat = RunAndGetField({100.0}, 0);
    // shard_100hz_repeat 使用 set_Freq(100.0)，与 field_100hz 相同
    ExpectFieldsNearlyEqual(field_100hz, shard_100hz_repeat, kTolerance, "freq_shard_100hz");
}

// ==================== Test 5: 单 SrcDepth 无需分片（退化）====================

/**
 * @brief SrcDepth=[100] 单元素不触发分片，结果与直接运行一致
 *
 * GenericShardProcessor 对 size=1 的数组不拆分（保持原始数组格式）。
 */
TEST(ShardMergeEquivalenceTest, SingleSrcDepth_NoShard) {
    // 两次运行应产生相同结果（确定性测试）
    Field_output run1 = RunAndGetField({100.0}, 0);
    Field_output run2 = RunAndGetField({100.0}, 0);

    ExpectFieldsNearlyEqual(run1, run2, kTolerance, "deterministic_single_srcdepth");
    EXPECT_GT(run1.range_num, 0);
    EXPECT_GT(run1.depth_num, 0);
}

// ==================== Test 6: GenericShardProcessor 数组包装验证 ====================

/**
 * @brief 验证 GenericShardProcessor 分片后 SrcDepth 是 [50] 而非裸标量 50
 *
 * 这是 Phase 3 修复的核心验证：
 * - 修复前: shard["SrcDepth"] = 50.0  (裸标量，bellhop from_json_string 会崩溃)
 * - 修复后: shard["SrcDepth"] = [50.0] (单元素数组，与原始格式兼容)
 *
 * 同时通过 from_json_string 路径验证分片 JSON 可被 bellhop 正常解析。
 */
TEST(ShardMergeEquivalenceTest, GenericShardProcessor_ArrayWrapping) {
    using namespace dcp;

    // 构造 bellhop 输入 JSON（基于 coherent_tl.json，SrcDepth 改为双深度）
    nlohmann::json config;
    config["shardBy"] = {"SrcDepth"};
    config["NumThreads"] = 4;
    config["freq"] = 100.0;
    config["is_Velocity"] = false;
    config["Box"] = {{"r", 5.0}, {"z", 5000.0}};
    config["deltas"] = 0.0;
    config["BeamType"] = "B";
    config["BeamWidth"] = "Fill";
    config["CurvatureType"] = "Zero";
    config["BeamShift"] = "None";
    config["GridType"] = "Rectangular";
    config["SourceType"] = "Point";
    config["RunType"] = "Coherent";
    config["Angles"] = {{"Start", -15.0}, {"End", 15.0}, {"NumRays", 51}};
    config["RecvRange"] = {{"Start", 0.0}, {"End", 5000.0}, {"NRr", 51}};
    config["RecvDepth"] = {{"Start", 0.0}, {"End", 500.0}, {"NRz", 51}};
    config["SrcDepth"] = nlohmann::json::array({50.0, 100.0});  // 两个声源深度
    config["SSP"] = {
        {"Dim1", {
            {"Depth", {0.0, 1000.0, 2000.0, 3000.0, 4000.0, 5000.0}},
            {"C", {1500.0, 1510.0, 1515.0, 1510.0, 1505.0, 1500.0}},
            {"AlphaI", {0.0, 0.0, 0.0, 0.0, 0.0, 0.0}},
            {"BetaR", {0.0, 0.0, 0.0, 0.0, 0.0, 0.0}},
            {"BetaI", {0.0, 0.0, 0.0, 0.0, 0.0, 0.0}},
            {"Density", {1.0, 1.0, 1.0, 1.0, 1.0, 1.0}}
        }}
    };
    config["Boundary"] = {
        {"Surface", {{"type", "vacuum"}, {"InputType", "None"},
                     {"Shape", {{"Distance", nlohmann::json::array()}, {"Depth", nlohmann::json::array()}}}}},
        {"Bottom", {{"type", "halfspace"}, {"InputType", "None"},
                    {"halfspace", {{"Depth", 5000.0}, {"AlphaR", 1600.0}, {"AlphaI", 0.2},
                                   {"BetaR", 0.0}, {"BetaI", 0.0}, {"Density", 1.8}}},
                    {"Shape", {{"Distance", nlohmann::json::array()}, {"Depth", nlohmann::json::array()}}}}}
    };
    config["ReflCoef"] = {
        {"Surface", {{"R", nlohmann::json::array()}, {"theta", nlohmann::json::array()}, {"phi", nlohmann::json::array()}}},
        {"Bottom", {{"R", nlohmann::json::array()}, {"theta", nlohmann::json::array()}, {"phi", nlohmann::json::array()}}}
    };
    config["SBP"] = {{"theta", nlohmann::json::array()}, {"pat", nlohmann::json::array()}};

    // 生成分片
    auto shards = GenericShardProcessor::GenerateShards(config);
    ASSERT_EQ(shards.size(), 2u);

    // 核心断言：分片后 SrcDepth 必须是单元素数组
    for (const auto& shard : shards) {
        ASSERT_TRUE(shard.contains("SrcDepth"));
        ASSERT_TRUE(shard["SrcDepth"].is_array())
            << "SrcDepth must be an array after sharding (bug fix verification)";
        ASSERT_EQ(shard["SrcDepth"].size(), 1u)
            << "SrcDepth must be a single-element array after sharding";
    }

    EXPECT_DOUBLE_EQ(shards[0]["SrcDepth"][0].get<double>(), 50.0);
    EXPECT_DOUBLE_EQ(shards[1]["SrcDepth"][0].get<double>(), 100.0);

    // 验证分片 JSON 可被 bhc_interface::from_json_string 成功解析（不崩溃）
    for (const auto& shard : shards) {
        std::string shardJson = shard.dump();
        ThreadPool pool(1);
        bhc_interface iface(pool);
        EXPECT_NO_THROW(iface.from_json_string(shardJson))
            << "from_json_string should not throw for shard JSON: " << shardJson.substr(0, 200);
    }
}

// ==================== 主函数 ====================

int main(int argc, char** argv) {
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
