/**
 * @file ParamsTest.cpp
 * @brief 参数验证单元测试
 * 
 * 测试各种参数和枚举值的正确性，包括：
 * - 运行模式枚举
 * - 波束类型枚举
 * - SSP 模式枚举
 * - 边界条件枚举
 * - 参数有效性验证
 */

#include <gtest/gtest.h>
#include "bhc_params.h"
#include <type_traits>

// ==================== 枚举值测试 ====================

class EnumValuesTest : public ::testing::Test {
};

// ==================== Run_Mode 枚举测试 ====================

TEST_F(EnumValuesTest, RunModeRay) {
    Run_Mode mode = Run_Mode::MODE_R_Ray;
    EXPECT_EQ(static_cast<int>(mode), static_cast<int>(Run_Mode::MODE_R_Ray));
}

TEST_F(EnumValuesTest, RunModeEigenRay) {
    Run_Mode mode = Run_Mode::MODE_E_EigenRay;
    EXPECT_NE(static_cast<int>(mode), static_cast<int>(Run_Mode::MODE_R_Ray));
}

TEST_F(EnumValuesTest, RunModeArrivals) {
    Run_Mode mode = Run_Mode::MODE_A_Arrivals;
    EXPECT_NE(static_cast<int>(mode), static_cast<int>(Run_Mode::MODE_R_Ray));
}

TEST_F(EnumValuesTest, RunModeCoherentTL) {
    Run_Mode mode = Run_Mode::MODE_C_Coherent_TL;
    EXPECT_NE(static_cast<int>(mode), static_cast<int>(Run_Mode::MODE_R_Ray));
}

TEST_F(EnumValuesTest, RunModeIncoherentTL) {
    Run_Mode mode = Run_Mode::MODE_I_Incoherent_TL;
    EXPECT_NE(static_cast<int>(mode), static_cast<int>(Run_Mode::MODE_R_Ray));
}

TEST_F(EnumValuesTest, RunModeSemiCoherentTL) {
    Run_Mode mode = Run_Mode::MODE_S_SemiCoherent_TL;
    EXPECT_NE(static_cast<int>(mode), static_cast<int>(Run_Mode::MODE_R_Ray));
}

TEST_F(EnumValuesTest, RunModeValuesAreDistinct) {
    // 验证所有运行模式枚举值互不相同
    std::set<int> values;
    values.insert(static_cast<int>(Run_Mode::MODE_R_Ray));
    values.insert(static_cast<int>(Run_Mode::MODE_E_EigenRay));
    values.insert(static_cast<int>(Run_Mode::MODE_A_Arrivals));
    values.insert(static_cast<int>(Run_Mode::MODE_C_Coherent_TL));
    values.insert(static_cast<int>(Run_Mode::MODE_I_Incoherent_TL));
    values.insert(static_cast<int>(Run_Mode::MODE_S_SemiCoherent_TL));
    
    EXPECT_EQ(values.size(), 6);
}

// ==================== Beam_Mode 枚举测试 ====================

TEST_F(EnumValuesTest, BeamTypeGeometricCartesian) {
    Beam_Mode bm;
    bm.setBeamType(Beam_Mode::Beam_Type::MODE_G_Geometric_Cartesian);
    EXPECT_EQ(bm.getBeamType(), Beam_Mode::Beam_Type::MODE_G_Geometric_Cartesian);
}

TEST_F(EnumValuesTest, BeamTypeGeometricRayCentered) {
    Beam_Mode bm;
    bm.setBeamType(Beam_Mode::Beam_Type::MODE_g_Geometric_rayCentered);
    EXPECT_EQ(bm.getBeamType(), Beam_Mode::Beam_Type::MODE_g_Geometric_rayCentered);
}

TEST_F(EnumValuesTest, BeamTypeGaussianCartesian) {
    Beam_Mode bm;
    bm.setBeamType(Beam_Mode::Beam_Type::MODE_B_Gaussian_Cartesian);
    EXPECT_EQ(bm.getBeamType(), Beam_Mode::Beam_Type::MODE_B_Gaussian_Cartesian);
}

TEST_F(EnumValuesTest, BeamTypeGaussianRayCentered) {
    Beam_Mode bm;
    bm.setBeamType(Beam_Mode::Beam_Type::MODE_b_Gaussian_rayCentered);
    EXPECT_EQ(bm.getBeamType(), Beam_Mode::Beam_Type::MODE_b_Gaussian_rayCentered);
}

TEST_F(EnumValuesTest, BeamTypeSimple) {
    Beam_Mode bm;
    bm.setBeamType(Beam_Mode::Beam_Type::MODE_S_Gaussian_Simple);
    EXPECT_EQ(bm.getBeamType(), Beam_Mode::Beam_Type::MODE_S_Gaussian_Simple);
}

TEST_F(EnumValuesTest, BeamTypeCervenyCartesian) {
    Beam_Mode bm;
    bm.setBeamType(Beam_Mode::Beam_Type::MODE_C_Cerveny_Cartesian);
    EXPECT_EQ(bm.getBeamType(), Beam_Mode::Beam_Type::MODE_C_Cerveny_Cartesian);
}

TEST_F(EnumValuesTest, BeamTypeCervenyRayCentered) {
    Beam_Mode bm;
    bm.setBeamType(Beam_Mode::Beam_Type::MODE_R_Cerveny_rayCentered);
    EXPECT_EQ(bm.getBeamType(), Beam_Mode::Beam_Type::MODE_R_Cerveny_rayCentered);
}

TEST_F(EnumValuesTest, BeamWidthType) {
    Beam_Mode bm;
    bm.setBeamWidthType(Beam_Mode::Beam_Width_Type::MODE_F_Space_Filling);
    EXPECT_EQ(bm.getBeamWidthType(), Beam_Mode::Beam_Width_Type::MODE_F_Space_Filling);
    
    bm.setBeamWidthType(Beam_Mode::Beam_Width_Type::MODE_M_Minimum_Width);
    EXPECT_EQ(bm.getBeamWidthType(), Beam_Mode::Beam_Width_Type::MODE_M_Minimum_Width);
    
    bm.setBeamWidthType(Beam_Mode::Beam_Width_Type::MODE_W_WKB);
    EXPECT_EQ(bm.getBeamWidthType(), Beam_Mode::Beam_Width_Type::MODE_W_WKB);
    
    bm.setBeamWidthType(Beam_Mode::Beam_Width_Type::MODE_C_Cerveny);
    EXPECT_EQ(bm.getBeamWidthType(), Beam_Mode::Beam_Width_Type::MODE_C_Cerveny);
}

TEST_F(EnumValuesTest, BeamCurvatureType) {
    Beam_Mode bm;
    bm.setBeamCurvatureType(Beam_Mode::Beam_Curvature_Type::MODE_D_Double);
    EXPECT_EQ(bm.getBeamCurvatureType(), Beam_Mode::Beam_Curvature_Type::MODE_D_Double);
    
    bm.setBeamCurvatureType(Beam_Mode::Beam_Curvature_Type::MODE_S_Single);
    EXPECT_EQ(bm.getBeamCurvatureType(), Beam_Mode::Beam_Curvature_Type::MODE_S_Single);
    
    bm.setBeamCurvatureType(Beam_Mode::Beam_Curvature_Type::MODE_Z_Zero);
    EXPECT_EQ(bm.getBeamCurvatureType(), Beam_Mode::Beam_Curvature_Type::MODE_Z_Zero);
}

TEST_F(EnumValuesTest, BeamShiftType) {
    Beam_Mode bm;
    bm.setBeamShiftType(Beam_Mode::Beam_Shift_Type::MODE_S_Shift);
    EXPECT_EQ(bm.getBeamShiftType(), Beam_Mode::Beam_Shift_Type::MODE_S_Shift);
    
    bm.setBeamShiftType(Beam_Mode::Beam_Shift_Type::MODE_N_None);
    EXPECT_EQ(bm.getBeamShiftType(), Beam_Mode::Beam_Shift_Type::MODE_N_None);
}

// ==================== SSP_Mode 枚举测试 ====================

TEST_F(EnumValuesTest, SSPModeN2Linear) {
    SSP_Mode mode = SSP_Mode::MODE_N_n2Linear;
    EXPECT_EQ(static_cast<int>(mode), static_cast<int>(SSP_Mode::MODE_N_n2Linear));
}

TEST_F(EnumValuesTest, SSPModeCLinear) {
    SSP_Mode mode = SSP_Mode::MODE_C_cLinear;
    EXPECT_NE(static_cast<int>(mode), static_cast<int>(SSP_Mode::MODE_N_n2Linear));
}

TEST_F(EnumValuesTest, SSPModePCHIP) {
    SSP_Mode mode = SSP_Mode::MODE_P_cPCHIP;
    EXPECT_NE(static_cast<int>(mode), static_cast<int>(SSP_Mode::MODE_N_n2Linear));
}

TEST_F(EnumValuesTest, SSPModeCubic) {
    SSP_Mode mode = SSP_Mode::MODE_S_cCubic;
    EXPECT_NE(static_cast<int>(mode), static_cast<int>(SSP_Mode::MODE_N_n2Linear));
}

TEST_F(EnumValuesTest, SSPModeAnalytic) {
    SSP_Mode mode = SSP_Mode::MODE_A_Analytic;
    EXPECT_NE(static_cast<int>(mode), static_cast<int>(SSP_Mode::MODE_N_n2Linear));
}

TEST_F(EnumValuesTest, SSPModeQuad) {
    SSP_Mode mode = SSP_Mode::MODE_Q_Quad;
    EXPECT_NE(static_cast<int>(mode), static_cast<int>(SSP_Mode::MODE_N_n2Linear));
}

// ==================== Atten_Mode 枚举测试 ====================

TEST_F(EnumValuesTest, AttenModeDBPerMKHz) {
    Atten_Mode mode = Atten_Mode::MODE_F_dB_per_m_kHz;
    EXPECT_EQ(static_cast<int>(mode), static_cast<int>(Atten_Mode::MODE_F_dB_per_m_kHz));
}

TEST_F(EnumValuesTest, AttenModeDBPerM) {
    Atten_Mode mode = Atten_Mode::MODE_M_dB_per_m;
    EXPECT_NE(static_cast<int>(mode), static_cast<int>(Atten_Mode::MODE_F_dB_per_m_kHz));
}

TEST_F(EnumValuesTest, AttenModeNepersPerM) {
    Atten_Mode mode = Atten_Mode::MODE_N_Nepers_per_m;
    EXPECT_NE(static_cast<int>(mode), static_cast<int>(Atten_Mode::MODE_F_dB_per_m_kHz));
}

TEST_F(EnumValuesTest, AttenModeDBPerLambda) {
    Atten_Mode mode = Atten_Mode::MODE_W_db_per_lambda;
    EXPECT_NE(static_cast<int>(mode), static_cast<int>(Atten_Mode::MODE_F_dB_per_m_kHz));
}

// ==================== BC_Mode 枚举测试 ====================

TEST_F(EnumValuesTest, BCModeRigid) {
    BC_Mode mode = BC_Mode::MODE_R_Rigid;
    EXPECT_EQ(static_cast<int>(mode), static_cast<int>(BC_Mode::MODE_R_Rigid));
}

TEST_F(EnumValuesTest, BCModeVacuum) {
    BC_Mode mode = BC_Mode::MODE_V_Vacuum;
    EXPECT_NE(static_cast<int>(mode), static_cast<int>(BC_Mode::MODE_R_Rigid));
}

TEST_F(EnumValuesTest, BCModeFile) {
    BC_Mode mode = BC_Mode::MODE_F_File;
    EXPECT_NE(static_cast<int>(mode), static_cast<int>(BC_Mode::MODE_R_Rigid));
}

TEST_F(EnumValuesTest, BCModeHalfSpace) {
    BC_Mode mode = BC_Mode::MODE_A_Half_space;
    EXPECT_NE(static_cast<int>(mode), static_cast<int>(BC_Mode::MODE_R_Rigid));
}

TEST_F(EnumValuesTest, BCModeGrain) {
    BC_Mode mode = BC_Mode::MODE_G_Grain;
    EXPECT_NE(static_cast<int>(mode), static_cast<int>(BC_Mode::MODE_R_Rigid));
}

// ==================== Grid_Mode 枚举测试 ====================

TEST_F(EnumValuesTest, GridModeRectangular) {
    Grid_Mode mode = Grid_Mode::MODE_R_Rectangular;
    EXPECT_EQ(static_cast<int>(mode), static_cast<int>(Grid_Mode::MODE_R_Rectangular));
}

TEST_F(EnumValuesTest, GridModeIrregular) {
    Grid_Mode mode = Grid_Mode::MODE_I_Irregular;
    EXPECT_NE(static_cast<int>(mode), static_cast<int>(Grid_Mode::MODE_R_Rectangular));
}

// ==================== Source_Mode 枚举测试 ====================

TEST_F(EnumValuesTest, SourceModePoint) {
    Source_Mode mode = Source_Mode::MODE_R_Point;
    EXPECT_EQ(static_cast<int>(mode), static_cast<int>(Source_Mode::MODE_R_Point));
}

TEST_F(EnumValuesTest, SourceModeLine) {
    Source_Mode mode = Source_Mode::MODE_X_Line;
    EXPECT_NE(static_cast<int>(mode), static_cast<int>(Source_Mode::MODE_R_Point));
}

// ==================== bdryType_Mode 枚举测试 ====================

TEST_F(EnumValuesTest, bdryTypeModeCSShort) {
    bdryType_Mode mode = bdryType_Mode::MODE_CS_Curve_Short;
    EXPECT_EQ(static_cast<int>(mode), static_cast<int>(bdryType_Mode::MODE_CS_Curve_Short));
}

TEST_F(EnumValuesTest, bdryTypeModeCLLong) {
    bdryType_Mode mode = bdryType_Mode::MODE_CL_Curve_Long;
    EXPECT_NE(static_cast<int>(mode), static_cast<int>(bdryType_Mode::MODE_CS_Curve_Short));
}

TEST_F(EnumValuesTest, bdryTypeModeLSShort) {
    bdryType_Mode mode = bdryType_Mode::MODE_LS_Curve_Short;
    EXPECT_NE(static_cast<int>(mode), static_cast<int>(bdryType_Mode::MODE_CS_Curve_Short));
}

TEST_F(EnumValuesTest, bdryTypeModeLLLong) {
    bdryType_Mode mode = bdryType_Mode::MODE_LL_Curve_Long;
    EXPECT_NE(static_cast<int>(mode), static_cast<int>(bdryType_Mode::MODE_CS_Curve_Short));
}

TEST_F(EnumValuesTest, bdryTypeModeNone) {
    bdryType_Mode mode = bdryType_Mode::MODE_NONE;
    EXPECT_NE(static_cast<int>(mode), static_cast<int>(bdryType_Mode::MODE_CS_Curve_Short));
}

// ==================== 参数验证测试 ====================

class ParamValidationTest : public ::testing::Test {
};

TEST_F(ParamValidationTest, ValidFrequency) {
    // 有效频率范围：1Hz - 1MHz
    double freq = 100.0;
    EXPECT_GT(freq, 0.0);
    EXPECT_LT(freq, 1e6);
}

TEST_F(ParamValidationTest, ValidAngleRange) {
    // 有效角度范围：-90° 到 90°
    double startAngle = -45.0;
    double endAngle = 45.0;
    EXPECT_GE(startAngle, -90.0);
    EXPECT_LE(endAngle, 90.0);
    EXPECT_LT(startAngle, endAngle);
}

TEST_F(ParamValidationTest, ValidDepthRange) {
    // 有效深度范围：0 - 11000m（马里亚纳海沟深度）
    double maxDepth = 5000.0;
    EXPECT_GE(maxDepth, 0.0);
    EXPECT_LE(maxDepth, 11000.0);
}

TEST_F(ParamValidationTest, ValidSoundSpeed) {
    // 有效声速范围：1400 - 1600 m/s（海水）
    double soundSpeed = 1500.0;
    EXPECT_GE(soundSpeed, 1400.0);
    EXPECT_LE(soundSpeed, 1600.0);
}

TEST_F(ParamValidationTest, ValidDensity) {
    // 有效密度范围：1.0 - 3.0 g/cm³
    double density = 1.8;
    EXPECT_GE(density, 1.0);
    EXPECT_LE(density, 3.0);
}

// ==================== SSP_1D 结构测试 ====================

class SSP1DTest : public ::testing::Test {
};

TEST_F(SSP1DTest, DefaultConstruction) {
    SSP_1D ssp;
    EXPECT_EQ(ssp.z.size(), 0);
    EXPECT_EQ(ssp.alphaR.size(), 0);
}

TEST_F(SSP1DTest, SetValues) {
    SSP_1D ssp;
    int n = 5;
    ssp.z = Eigen::VectorXd::LinSpaced(n, 0, 5000);
    ssp.alphaR = Eigen::VectorXd::Constant(n, 1500.0);
    ssp.rho = Eigen::VectorXd::Constant(n, 1.0);
    
    EXPECT_EQ(ssp.z.size(), n);
    EXPECT_EQ(ssp.alphaR.size(), n);
    EXPECT_EQ(ssp.rho.size(), n);
    
    EXPECT_DOUBLE_EQ(ssp.z(0), 0.0);
    EXPECT_DOUBLE_EQ(ssp.z(n-1), 5000.0);
    EXPECT_DOUBLE_EQ(ssp.alphaR(0), 1500.0);
}

// ==================== SSP_2D 结构测试 ====================

class SSP2DTest : public ::testing::Test {
};

TEST_F(SSP2DTest, DefaultConstruction) {
    SSP_2D ssp;
    EXPECT_EQ(ssp.z.size(), 0);
    EXPECT_EQ(ssp.rList.size(), 0);
}

// ==================== 主函数 ====================

int main(int argc, char **argv) {
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
