/**
 * @file CalculationTest.cpp
 * @brief 集成测试 - 完整计算流程测试
 * 
 * 测试 BellhopLY 的完整计算流程，包括：
 * - 射线追踪计算
 * - 传播损失计算
 * - 到达结构计算
 * - 特征声线计算
 */

#include <gtest/gtest.h>
#include "bhc_interface.h"
#include "ThreadPool.h"
#include <memory>
#include <cmath>
#include "compat/FilesystemCompat.h"
#include <string>

namespace fs = dcp::fs;  // C++11: 使用 compat 层别名

namespace {

fs::path project_root() {
    fs::path source = fs::path(__FILE__).parent_path();
    return source.parent_path().parent_path().parent_path().parent_path();
}

fs::path test_runtime_dir() {
    fs::path dir = project_root() / ".runtime" / "bellhop-tests" / "integration";
    fs::create_directories(dir);
    return dir;
}

std::string output_base(const std::string& name) {
    return (test_runtime_dir() / name).string();
}

}  // namespace

// ==================== 测试夹具基类 ====================

class CalculationTestBase : public ::testing::Test {
protected:
    void SetUp() override {
        pool = std::make_unique<ThreadPool>(4);
        interface = std::make_unique<bhc_interface>(*pool);
        setupBasicConfig();
    }
    
    void TearDown() override {
        interface.reset();
        pool.reset();
    }
    
    // 设置基本配置
    void setupBasicConfig() {
        // 频率
        interface->set_Freq(100.0);
        
        // 角度范围
        interface->set_Angle(-10.0, 10.0, 21);
        
        // 声源深度
        Eigen::VectorXd sz(1);
        sz << 100.0;
        interface->set_Sz(sz);
        
        // 接收距离和深度
        interface->set_Rr(0.0, 1000.0, 11, false);
        interface->set_Rz(0.0, 200.0, 11);
        
        // 声速剖面（等温层）
        SSP_1D ssp;
        ssp.z = Eigen::VectorXd::LinSpaced(3, 0, 5000);
        ssp.alphaR = Eigen::VectorXd::Constant(3, 1500.0);
        ssp.rho = Eigen::VectorXd::Constant(3, 1.0);
        ssp.alphaI = Eigen::VectorXd::Zero(3);
        ssp.betaR = Eigen::VectorXd::Zero(3);
        ssp.betaI = Eigen::VectorXd::Zero(3);
        interface->set_SSP_1D(ssp);
        interface->set_SSP_mode(SSP_Mode::MODE_C_cLinear);
        
        // 边界条件
        interface->set_surface_Type(BC_Mode::MODE_V_Vacuum);
        interface->set_BottomLine(5000.0, 1600.0, 0.5, 0.0, 0.0, 1.8);
        
        // 波束类型
        interface->set_BeamType(Beam_Mode::Beam_Type::MODE_G_Geometric_Cartesian);
        
        // 计算范围
        interface->set_Box(1000.0f, 5000.0f);
    }
    
    std::unique_ptr<ThreadPool> pool;
    std::unique_ptr<bhc_interface> interface;
};

// ==================== 射线计算测试 ====================

class RayCalculationTest : public CalculationTestBase {
protected:
    void SetUp() override {
        CalculationTestBase::SetUp();
        interface->set_RunMode(Run_Mode::MODE_R_Ray);
    }
};

TEST_F(RayCalculationTest, SimpleRayTrace) {
    // 简单射线追踪测试
    EXPECT_NO_THROW(interface->run());
}

TEST_F(RayCalculationTest, RayTraceWithOutput) {
    // 射线追踪并获取输出
    interface->run();
    
    RayInfo rayInfo = interface->get_RayInfo();
    // 验证射线信息不为空
    EXPECT_GT(rayInfo.NRays, 0);
}

TEST_F(RayCalculationTest, RayExport) {
    // 射线导出测试
    interface->run();
    
    EXPECT_NO_THROW(interface->export_ray(output_base("test_ray_output")));
}

TEST_F(RayCalculationTest, RayWithReflection) {
    // 带反射的射线追踪
    // 使用更小的角度范围以确保射线反射
    interface->set_Angle(-5.0, 5.0, 11);
    interface->set_Box(5000.0f, 5000.0f);
    
    EXPECT_NO_THROW(interface->run());
}

TEST_F(RayCalculationTest, RayWithMultipleSources) {
    // 多声源射线追踪
    Eigen::VectorXd sz(3);
    sz << 50.0, 100.0, 150.0;
    interface->set_Sz(sz);
    
    EXPECT_NO_THROW(interface->run());
}

// ==================== 传播损失计算测试 ====================

class TransmissionLossTest : public CalculationTestBase {
protected:
    void SetUp() override {
        CalculationTestBase::SetUp();
    }
};

TEST_F(TransmissionLossTest, CoherentTL) {
    // 相干传播损失
    interface->set_RunMode(Run_Mode::MODE_C_Coherent_TL);
    interface->set_BeamType(Beam_Mode::Beam_Type::MODE_B_Gaussian_Cartesian);
    
    EXPECT_NO_THROW(interface->run());
}

TEST_F(TransmissionLossTest, IncoherentTL) {
    // 非相干传播损失
    interface->set_RunMode(Run_Mode::MODE_I_Incoherent_TL);
    interface->set_BeamType(Beam_Mode::Beam_Type::MODE_G_Geometric_Cartesian);
    
    EXPECT_NO_THROW(interface->run());
}

TEST_F(TransmissionLossTest, SemiCoherentTL) {
    // 半相干传播损失
    interface->set_RunMode(Run_Mode::MODE_S_SemiCoherent_TL);
    interface->set_BeamType(Beam_Mode::Beam_Type::MODE_G_Geometric_Cartesian);
    
    EXPECT_NO_THROW(interface->run());
}

TEST_F(TransmissionLossTest, TLExport) {
    // 传播损失导出测试
    interface->set_RunMode(Run_Mode::MODE_C_Coherent_TL);
    interface->set_BeamType(Beam_Mode::Beam_Type::MODE_B_Gaussian_Cartesian);
    interface->run();
    
    EXPECT_NO_THROW(interface->export_tlt(output_base("test_tl_output")));
}

TEST_F(TransmissionLossTest, TLFieldOutput) {
    // 声场输出测试
    interface->set_RunMode(Run_Mode::MODE_C_Coherent_TL);
    interface->set_BeamType(Beam_Mode::Beam_Type::MODE_B_Gaussian_Cartesian);
    interface->run();
    
    Field_output field = interface->get_U(0);
    EXPECT_GT(field.range_num, 0);
    EXPECT_GT(field.depth_num, 0);
}

TEST_F(TransmissionLossTest, TLWithVelocity) {
    // 带振速的传播损失计算
    interface->set_RunMode(Run_Mode::MODE_C_Coherent_TL);
    interface->set_BeamType(Beam_Mode::Beam_Type::MODE_B_Gaussian_Cartesian);
    interface->set_Velocity_enable(true);
    
    EXPECT_NO_THROW(interface->run());
}

// ==================== 到达结构计算测试 ====================

class ArrivalsCalculationTest : public CalculationTestBase {
protected:
    void SetUp() override {
        CalculationTestBase::SetUp();
        interface->set_RunMode(Run_Mode::MODE_A_Arrivals);
        interface->set_BeamType(Beam_Mode::Beam_Type::MODE_G_Geometric_Cartesian);
    }
};

TEST_F(ArrivalsCalculationTest, SimpleArrivals) {
    // 简单到达结构计算
    EXPECT_NO_THROW(interface->run());
}

TEST_F(ArrivalsCalculationTest, ArrivalsOutput) {
    // 到达结构输出
    interface->run();
    
    ArrInfo arrivals = interface->get_Arrivals();
    // 验证到达信息结构
    EXPECT_GE(arrivals.MaxNArr, 0);
}

TEST_F(ArrivalsCalculationTest, ArrivalsExport) {
    // 到达结构导出测试
    interface->run();
    
    EXPECT_NO_THROW(interface->export_Arrivals(output_base("test.arr")));
}

// ==================== 特征声线计算测试 ====================

class EigenRayCalculationTest : public CalculationTestBase {
protected:
    void SetUp() override {
        CalculationTestBase::SetUp();
        interface->set_RunMode(Run_Mode::MODE_E_EigenRay);
        interface->set_BeamType(Beam_Mode::Beam_Type::MODE_G_Geometric_Cartesian);
    }
};

TEST_F(EigenRayCalculationTest, FindEigenRays) {
    // 特征声线计算
    EXPECT_NO_THROW(interface->run());
}

TEST_F(EigenRayCalculationTest, EigenRayExport) {
    // 特征声线导出测试
    interface->run();
    
    EXPECT_NO_THROW(interface->export_eigenray(output_base("test_eigenray")));
}

// ==================== 波束类型对比测试 ====================

class BeamTypeComparisonTest : public CalculationTestBase {
};

TEST_F(BeamTypeComparisonTest, GeometricVsGaussian) {
    // 比较几何波束和高斯波束
    interface->set_RunMode(Run_Mode::MODE_R_Ray);
    
    // 几何波束
    interface->set_BeamType(Beam_Mode::Beam_Type::MODE_G_Geometric_Cartesian);
    EXPECT_NO_THROW(interface->run());
    
    // 清空结果
    interface->clearResults();
    
    // 高斯波束
    interface->set_BeamType(Beam_Mode::Beam_Type::MODE_B_Gaussian_Cartesian);
    EXPECT_NO_THROW(interface->run());
}

TEST_F(BeamTypeComparisonTest, CervenyBeam) {
    // Cerveny 波束测试
    interface->set_RunMode(Run_Mode::MODE_R_Ray);
    interface->set_BeamType(Beam_Mode::Beam_Type::MODE_C_Cerveny_Cartesian);
    interface->set_BeamWidthType(Beam_Mode::Beam_Width_Type::MODE_F_Space_Filling);
    interface->set_BeamCurvatureType(Beam_Mode::Beam_Curvature_Type::MODE_D_Double);
    
    EXPECT_NO_THROW(interface->run());
}

// ==================== 多频率测试 ====================

class MultiFrequencyTest : public CalculationTestBase {
};

TEST_F(MultiFrequencyTest, MultipleFrequencies) {
    // 多频率计算测试
    Eigen::VectorXd freqs(3);
    freqs << 50.0, 100.0, 200.0;
    interface->set_freqvec(freqs);
    interface->set_RunMode(Run_Mode::MODE_C_Coherent_TL);
    interface->set_BeamType(Beam_Mode::Beam_Type::MODE_B_Gaussian_Cartesian);
    
    EXPECT_NO_THROW(interface->run());
}

// ==================== 边界条件测试 ====================

class BoundaryConditionTest : public CalculationTestBase {
};

TEST_F(BoundaryConditionTest, RigidSurface) {
    // 刚性表面
    interface->set_surface_Type(BC_Mode::MODE_R_Rigid);
    interface->set_RunMode(Run_Mode::MODE_R_Ray);
    
    EXPECT_NO_THROW(interface->run());
}

TEST_F(BoundaryConditionTest, HalfSpaceBottom) {
    // 半空间海底
    interface->set_bottom_Type(BC_Mode::MODE_A_Half_space);
    interface->set_BottomLine(5000.0, 1800.0, 0.3, 500.0, 0.1, 2.0);
    interface->set_RunMode(Run_Mode::MODE_R_Ray);
    
    EXPECT_NO_THROW(interface->run());
}

TEST_F(BoundaryConditionTest, WithTerrain) {
    // 带地形
    std::vector<Eigen::Vector2d> btyPts = {
        {0.0, 5000.0},
        {500.0, 4800.0},
        {1000.0, 4500.0}
    };
    interface->set_BTY(btyPts, bdryType_Mode::MODE_LS_Curve_Short);
    interface->set_RunMode(Run_Mode::MODE_R_Ray);
    
    EXPECT_NO_THROW(interface->run());
}

// ==================== 主函数 ====================

int main(int argc, char **argv) {
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
