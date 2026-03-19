/**
 * @file InterfaceTest.cpp
 * @brief bhc_interface 类单元测试
 * 
 * 测试 bhc_interface 的各个 API 方法，包括：
 * - 构造函数
 * - 参数设置方法
 * - 运行模式设置
 * - 结果获取方法
 */

#include <gtest/gtest.h>
#include "bhc_interface.h"
#include "ThreadPool.h"
#include <memory>

// ==================== 测试夹具 ====================

class InterfaceConstructionTest : public ::testing::Test {
protected:
    void SetUp() override {
        pool = std::make_unique<ThreadPool>(4);
    }
    void TearDown() override {
        pool.reset();
    }
    std::unique_ptr<ThreadPool> pool;
};

class FrequencySettingTest : public ::testing::Test {
protected:
    void SetUp() override {
        pool = std::make_unique<ThreadPool>(4);
        interface = std::make_unique<bhc_interface>(*pool);
    }
    void TearDown() override {
        interface.reset();
        pool.reset();
    }
    std::unique_ptr<ThreadPool> pool;
    std::unique_ptr<bhc_interface> interface;
};

class AngleSettingTest : public ::testing::Test {
protected:
    void SetUp() override {
        pool = std::make_unique<ThreadPool>(4);
        interface = std::make_unique<bhc_interface>(*pool);
    }
    void TearDown() override {
        interface.reset();
        pool.reset();
    }
    std::unique_ptr<ThreadPool> pool;
    std::unique_ptr<bhc_interface> interface;
};

class PositionSettingTest : public ::testing::Test {
protected:
    void SetUp() override {
        pool = std::make_unique<ThreadPool>(4);
        interface = std::make_unique<bhc_interface>(*pool);
    }
    void TearDown() override {
        interface.reset();
        pool.reset();
    }
    std::unique_ptr<ThreadPool> pool;
    std::unique_ptr<bhc_interface> interface;
};

class SSPSettingTest : public ::testing::Test {
protected:
    void SetUp() override {
        pool = std::make_unique<ThreadPool>(4);
        interface = std::make_unique<bhc_interface>(*pool);
    }
    void TearDown() override {
        interface.reset();
        pool.reset();
    }
    std::unique_ptr<ThreadPool> pool;
    std::unique_ptr<bhc_interface> interface;
};

class BoundarySettingTest : public ::testing::Test {
protected:
    void SetUp() override {
        pool = std::make_unique<ThreadPool>(4);
        interface = std::make_unique<bhc_interface>(*pool);
    }
    void TearDown() override {
        interface.reset();
        pool.reset();
    }
    std::unique_ptr<ThreadPool> pool;
    std::unique_ptr<bhc_interface> interface;
};

class ModeSettingTest : public ::testing::Test {
protected:
    void SetUp() override {
        pool = std::make_unique<ThreadPool>(4);
        interface = std::make_unique<bhc_interface>(*pool);
    }
    void TearDown() override {
        interface.reset();
        pool.reset();
    }
    std::unique_ptr<ThreadPool> pool;
    std::unique_ptr<bhc_interface> interface;
};

// ==================== 构造函数测试 ====================

TEST_F(InterfaceConstructionTest, DefaultConstructor) {
    EXPECT_NO_THROW({
        bhc_interface iface;
    });
}

TEST_F(InterfaceConstructionTest, PoolConstructor) {
    EXPECT_NO_THROW({
        bhc_interface iface(*pool);
    });
}

TEST_F(InterfaceConstructionTest, SetThreadPoolAfterConstruction) {
    bhc_interface iface;
    EXPECT_NO_THROW(iface.setThreadPool(*pool));
}

// ==================== 频率设置测试 ====================

TEST_F(FrequencySettingTest, SetSingleFreq) {
    EXPECT_NO_THROW(interface->set_Freq(100.0));
    
    double freq = interface->get_freq();
    EXPECT_DOUBLE_EQ(freq, 100.0);
}

TEST_F(FrequencySettingTest, SetFreqVector) {
    Eigen::VectorXd freqs(3);
    freqs << 50.0, 100.0, 200.0;
    
    EXPECT_NO_THROW(interface->set_freqvec(freqs));
}

TEST_F(FrequencySettingTest, SetFreqZero) {
    // 零频率应该被接受或拒绝，取决于实现
    EXPECT_NO_THROW(interface->set_Freq(0.0));
}

TEST_F(FrequencySettingTest, SetFreqNegative) {
    // 负频率测试
    EXPECT_NO_THROW(interface->set_Freq(-100.0));
}

TEST_F(FrequencySettingTest, SetFreqHighValue) {
    // 高频测试
    EXPECT_NO_THROW(interface->set_Freq(100000.0));
}

// ==================== 角度设置测试 ====================

TEST_F(AngleSettingTest, SetAngleRange) {
    EXPECT_NO_THROW(interface->set_Angle(-20.0, 20.0, 100));
    
    Eigen::VectorXd angles = interface->get_Angles();
    EXPECT_EQ(angles.size(), 100);
    EXPECT_DOUBLE_EQ(angles(0), -20.0);
    EXPECT_DOUBLE_EQ(angles(angles.size()-1), 20.0);
}

TEST_F(AngleSettingTest, SetAngleArray) {
    Eigen::VectorXd angles(5);
    angles << -15.0, -5.0, 0.0, 5.0, 15.0;
    
    EXPECT_NO_THROW(interface->set_Angle(angles));
    
    Eigen::VectorXd retrieved = interface->get_Angles();
    EXPECT_EQ(retrieved.size(), 5);
    EXPECT_DOUBLE_EQ(retrieved(0), -15.0);
    EXPECT_DOUBLE_EQ(retrieved(4), 15.0);
}

TEST_F(AngleSettingTest, SetAngleZeroRange) {
    // 角度范围为0时至少需要2个点
    // N=1 会导致 linspace 失败，应使用至少 N=2
    EXPECT_NO_THROW(interface->set_Angle(0.0, 0.0, 2));
    
    Eigen::VectorXd angles = interface->get_Angles();
    EXPECT_EQ(angles.size(), 2);
}

TEST_F(AngleSettingTest, SetAngleSingleValue) {
    Eigen::VectorXd angles(1);
    angles << 10.0;
    
    EXPECT_NO_THROW(interface->set_Angle(angles));
}

// ==================== 位置设置测试 ====================

TEST_F(PositionSettingTest, SetSourceDepth) {
    Eigen::VectorXd sz(1);
    sz << 100.0;
    
    EXPECT_NO_THROW(interface->set_Sz(sz));
    
    Eigen::VectorXd retrieved = interface->get_Sz();
    EXPECT_EQ(retrieved.size(), 1);
    EXPECT_DOUBLE_EQ(retrieved(0), 100.0);
}

TEST_F(PositionSettingTest, SetSourceDepthRange) {
    EXPECT_NO_THROW(interface->set_Sz(0.0, 500.0, 11));
    
    Eigen::VectorXd sz = interface->get_Sz();
    EXPECT_EQ(sz.size(), 11);
}

TEST_F(PositionSettingTest, SetReceiverRange) {
    EXPECT_NO_THROW(interface->set_Rr(0.0, 10000.0, 101, true));
    
    Eigen::VectorXd rr = interface->get_Rr();
    EXPECT_EQ(rr.size(), 101);
}

TEST_F(PositionSettingTest, SetReceiverRangeMeters) {
    EXPECT_NO_THROW(interface->set_Rr(0.0, 10000.0, 101, false));
}

TEST_F(PositionSettingTest, SetReceiverDepth) {
    EXPECT_NO_THROW(interface->set_Rz(0.0, 500.0, 51));
    
    Eigen::VectorXd rz = interface->get_Rz();
    EXPECT_EQ(rz.size(), 51);
}

TEST_F(PositionSettingTest, SetReceiverDepthArray) {
    Eigen::VectorXd rz(3);
    rz << 0.0, 250.0, 500.0;
    
    EXPECT_NO_THROW(interface->set_Rz(rz));
}

// ==================== SSP 设置测试 ====================

TEST_F(SSPSettingTest, SetSSP1D) {
    SSP_1D ssp;
    ssp.z = Eigen::VectorXd::LinSpaced(5, 0, 5000);
    ssp.alphaR = Eigen::VectorXd::Constant(5, 1500.0);
    ssp.rho = Eigen::VectorXd::Constant(5, 1.0);
    ssp.alphaI = Eigen::VectorXd::Zero(5);
    ssp.betaR = Eigen::VectorXd::Zero(5);
    ssp.betaI = Eigen::VectorXd::Zero(5);
    
    EXPECT_NO_THROW(interface->set_SSP_1D(ssp));
}

TEST_F(SSPSettingTest, SetSSPMode) {
    EXPECT_NO_THROW(interface->set_SSP_mode(SSP_Mode::MODE_C_cLinear));
    EXPECT_NO_THROW(interface->set_SSP_mode(SSP_Mode::MODE_N_n2Linear));
    EXPECT_NO_THROW(interface->set_SSP_mode(SSP_Mode::MODE_P_cPCHIP));
    EXPECT_NO_THROW(interface->set_SSP_mode(SSP_Mode::MODE_S_cCubic));
}

TEST_F(SSPSettingTest, SetAttenUnit) {
    EXPECT_NO_THROW(interface->set_AttenUnit(Atten_Mode::MODE_W_db_per_lambda));
    EXPECT_NO_THROW(interface->set_AttenUnit(Atten_Mode::MODE_F_dB_per_m_kHz));
    EXPECT_NO_THROW(interface->set_AttenUnit(Atten_Mode::MODE_M_dB_per_m));
}

TEST_F(SSPSettingTest, GetSSP1D) {
    SSP_1D ssp;
    ssp.z = Eigen::VectorXd::LinSpaced(5, 0, 5000);
    ssp.alphaR = Eigen::VectorXd::Constant(5, 1500.0);
    ssp.rho = Eigen::VectorXd::Constant(5, 1.0);
    ssp.alphaI = Eigen::VectorXd::Zero(5);
    ssp.betaR = Eigen::VectorXd::Zero(5);
    ssp.betaI = Eigen::VectorXd::Zero(5);
    
    interface->set_SSP_1D(ssp);
    
    SSP_1D retrieved = interface->get_SSP_1D();
    EXPECT_EQ(retrieved.z.size(), 5);
    EXPECT_EQ(retrieved.alphaR.size(), 5);
}

// ==================== 边界条件设置测试 ====================

TEST_F(BoundarySettingTest, SetSurfaceTypeVacuum) {
    EXPECT_NO_THROW(interface->set_surface_Type(BC_Mode::MODE_V_Vacuum));
}

TEST_F(BoundarySettingTest, SetSurfaceTypeRigid) {
    EXPECT_NO_THROW(interface->set_surface_Type(BC_Mode::MODE_R_Rigid));
}

TEST_F(BoundarySettingTest, SetBottomTypeRigid) {
    EXPECT_NO_THROW(interface->set_bottom_Type(BC_Mode::MODE_R_Rigid));
}

TEST_F(BoundarySettingTest, SetBottomHalfSpace) {
    EXPECT_NO_THROW(interface->set_BottomLine(5000.0, 1600.0, 0.5, 0.0, 0.0, 1.8));
}

TEST_F(BoundarySettingTest, SetSurfaceHalfSpace) {
    EXPECT_NO_THROW(interface->set_SurfaceLine(0.0, 1500.0, 0.0, 0.0, 0.0, 1.0));
}

TEST_F(BoundarySettingTest, SetSurfaceGrain) {
    EXPECT_NO_THROW(interface->set_Surface_Grain(0.0, 0.001));
}

TEST_F(BoundarySettingTest, SetBottomGrain) {
    EXPECT_NO_THROW(interface->set_Bottom_Grain(5000.0, 0.001));
}

TEST_F(BoundarySettingTest, SetBTY) {
    std::vector<Eigen::Vector2d> btyPts = {
        {0.0, 5000.0},
        {5000.0, 4500.0},
        {10000.0, 4000.0}
    };
    
    EXPECT_NO_THROW(interface->set_BTY(btyPts, bdryType_Mode::MODE_LS_Curve_Short));
    
    std::vector<Eigen::Vector2d> retrieved = interface->get_BTY();
    // 输入3个点，底层添加边界点后NatiPts=5，返回NatiPts-1=4个点
    EXPECT_EQ(retrieved.size(), 4);
}

TEST_F(BoundarySettingTest, SetATI) {
    std::vector<Eigen::Vector2d> atiPts = {
        {0.0, 0.0},
        {5000.0, 10.0},
        {10000.0, 5.0}
    };
    
    EXPECT_NO_THROW(interface->set_ATI(atiPts, bdryType_Mode::MODE_LS_Curve_Short));
    
    std::vector<Eigen::Vector2d> retrieved = interface->get_ATI();
    // 输入3个点，底层添加边界点后NatiPts=5，返回NatiPts-1=4个点
    EXPECT_EQ(retrieved.size(), 4);
}

// ==================== 运行模式设置测试 ====================

TEST_F(ModeSettingTest, SetRunModeRay) {
    EXPECT_NO_THROW(interface->set_RunMode(Run_Mode::MODE_R_Ray));
}

TEST_F(ModeSettingTest, SetRunModeEigenRay) {
    EXPECT_NO_THROW(interface->set_RunMode(Run_Mode::MODE_E_EigenRay));
}

TEST_F(ModeSettingTest, SetRunModeArrivals) {
    EXPECT_NO_THROW(interface->set_RunMode(Run_Mode::MODE_A_Arrivals));
}

TEST_F(ModeSettingTest, SetRunModeCoherentTL) {
    EXPECT_NO_THROW(interface->set_RunMode(Run_Mode::MODE_C_Coherent_TL));
}

TEST_F(ModeSettingTest, SetRunModeIncoherentTL) {
    EXPECT_NO_THROW(interface->set_RunMode(Run_Mode::MODE_I_Incoherent_TL));
}

TEST_F(ModeSettingTest, SetRunModeSemiCoherentTL) {
    EXPECT_NO_THROW(interface->set_RunMode(Run_Mode::MODE_S_SemiCoherent_TL));
}

TEST_F(ModeSettingTest, SetBeamTypeGeometric) {
    EXPECT_NO_THROW(interface->set_BeamType(Beam_Mode::Beam_Type::MODE_G_Geometric_Cartesian));
}

TEST_F(ModeSettingTest, SetBeamTypeGaussian) {
    EXPECT_NO_THROW(interface->set_BeamType(Beam_Mode::Beam_Type::MODE_B_Gaussian_Cartesian));
}

TEST_F(ModeSettingTest, SetBeamTypeCerveny) {
    EXPECT_NO_THROW(interface->set_BeamType(Beam_Mode::Beam_Type::MODE_C_Cerveny_Cartesian));
}

TEST_F(ModeSettingTest, SetGridType) {
    EXPECT_NO_THROW(interface->set_GridType(Grid_Mode::MODE_R_Rectangular));
    EXPECT_NO_THROW(interface->set_GridType(Grid_Mode::MODE_I_Irregular));
}

TEST_F(ModeSettingTest, SetSourceType) {
    EXPECT_NO_THROW(interface->set_SourceType(Source_Mode::MODE_R_Point));
    EXPECT_NO_THROW(interface->set_SourceType(Source_Mode::MODE_X_Line));
}

TEST_F(ModeSettingTest, SetBox) {
    EXPECT_NO_THROW(interface->set_Box(10000.0f, 5000.0f));
}

TEST_F(ModeSettingTest, SetDeltas) {
    EXPECT_NO_THROW(interface->set_Deltas(100.0f));
}

TEST_F(ModeSettingTest, SetVelocityEnable) {
    EXPECT_NO_THROW(interface->set_Velocity_enable(true));
    EXPECT_NO_THROW(interface->set_Velocity_enable(false));
}

// ==================== 线程数设置测试 ====================

TEST_F(ModeSettingTest, SetNumThreads) {
    EXPECT_NO_THROW(interface->setNumThreads(4));
    EXPECT_EQ(interface->getNumThreads(), 4);
}

TEST_F(ModeSettingTest, SetNumThreadsOne) {
    EXPECT_NO_THROW(interface->setNumThreads(1));
    EXPECT_EQ(interface->getNumThreads(), 1);
}

// ==================== 参数获取测试 ====================

TEST_F(ModeSettingTest, GetParams) {
    EXPECT_NO_THROW({
        const parameters& params = interface->getParams_const();
        (void)params;  // 避免未使用警告
    });
}

TEST_F(ModeSettingTest, GetParamsCopy) {
    EXPECT_NO_THROW({
        parameters params = interface->getParams_Copy();
        (void)params;
    });
}

TEST_F(ModeSettingTest, GetOutput) {
    EXPECT_NO_THROW({
        const bhc_output& output = interface->getOutput_const();
        (void)output;
    });
}

TEST_F(ModeSettingTest, GetOutputCopy) {
    EXPECT_NO_THROW({
        bhc_output output = interface->getOutput_Copy();
        (void)output;
    });
}

// ==================== from_json_string 测试 ====================

class FromJsonStringTest : public ::testing::Test {
protected:
    void SetUp() override {
        pool = std::make_unique<ThreadPool>(4);
    }
    void TearDown() override {
        pool.reset();
    }
    std::unique_ptr<ThreadPool> pool;

    // 最小合法 bhc JSON（与 fixtures/coherent_tl.json 格式一致）
    static const char* kMinimalValidBhcJson;
};

const char* FromJsonStringTest::kMinimalValidBhcJson = R"({
    "NumThreads": 2,
    "freq": 100.0,
    "is_Velocity": false,
    "Box": {"r": 5.0, "z": 500.0},
    "deltas": 0.0,
    "BeamType": "B",
    "BeamWidth": "Fill",
    "CurvatureType": "Zero",
    "BeamShift": "None",
    "GridType": "Rectangular",
    "SourceType": "Point",
    "RunType": "Coherent",
    "Angles": {"Start": -15.0, "End": 15.0, "NumRays": 21},
    "RecvRange": {"Start": 0.0, "End": 1000.0, "NRr": 11},
    "RecvDepth": {"Start": 0.0, "End": 200.0, "NRz": 11},
    "SrcDepth": [100.0],
    "SSP": {
        "Dim1": {
            "Depth": [0.0, 250.0, 500.0],
            "C": [1500.0, 1500.0, 1500.0],
            "AlphaI": [0.0, 0.0, 0.0],
            "BetaR": [0.0, 0.0, 0.0],
            "BetaI": [0.0, 0.0, 0.0],
            "Density": [1.0, 1.0, 1.0]
        }
    },
    "Boundary": {
        "Surface": {"type": "vacuum", "InputType": "None", "Shape": {"Distance": [], "Depth": []}},
        "Bottom": {
            "type": "halfspace",
            "InputType": "None",
            "halfspace": {"Depth": 500.0, "AlphaR": 1600.0, "AlphaI": 0.2, "BetaR": 0.0, "BetaI": 0.0, "Density": 1.8},
            "Shape": {"Distance": [], "Depth": []}
        }
    },
    "ReflCoef": {"Surface": {"R": [], "theta": [], "phi": []}, "Bottom": {"R": [], "theta": [], "phi": []}},
    "SBP": {"theta": [0.0], "pat": [1.0]}
})";

TEST_F(FromJsonStringTest, ParsesValidConfig) {
    bhc_interface iface;
    EXPECT_NO_THROW(iface.from_json_string(kMinimalValidBhcJson));
    EXPECT_EQ(iface.getNumThreads(), 2);
    EXPECT_DOUBLE_EQ(iface.get_freq(), 100.0);
}

TEST_F(FromJsonStringTest, ThrowsOnInvalidJson) {
    bhc_interface iface;
    EXPECT_THROW(iface.from_json_string("{invalid json"), std::exception);
    EXPECT_THROW(iface.from_json_string(""), std::exception);
}

// ==================== 主函数 ====================

int main(int argc, char **argv) {
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
