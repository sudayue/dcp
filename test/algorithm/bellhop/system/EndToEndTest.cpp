/**
 * @file EndToEndTest.cpp
 * @brief 系统测试 - 端到端测试
 * 
 * 测试完整的输入-处理-输出流程，包括：
 * - JSON 配置输入
 * - 输出文件格式验证
 * - 完整工作流程验证
 */

#include <gtest/gtest.h>
#include "bhc_interface.h"
#include "ThreadPool.h"
#include <memory>
#include <fstream>
#include <sstream>
#include <string>
#include "compat/FilesystemCompat.h"

namespace fs = dcp::fs;  // C++11: 使用 compat 层别名

namespace {

fs::path project_root() {
    fs::path source = fs::path(__FILE__).parent_path();
    return source.parent_path().parent_path().parent_path().parent_path();
}

fs::path test_runtime_dir(const std::string& suite_name) {
    fs::path dir = project_root() / ".runtime" / "bellhop-tests" / suite_name;
    fs::create_directories(dir);
    return dir;
}

}  // namespace

// ==================== 测试夹具 ====================

class EndToEndTest : public ::testing::Test {
protected:
    void SetUp() override {
        pool = std::make_unique<ThreadPool>(4);
        interface = std::make_unique<bhc_interface>(*pool);
        
        // 获取测试夹具目录路径
        fixturesDir = std::string(__FILE__);
        fixturesDir = fixturesDir.substr(0, fixturesDir.find_last_of("/\\"));
        fixturesDir += "/../fixtures";
        
        // 输出目录
        outputDir = test_runtime_dir("system-e2e").string();
    }
    
    void TearDown() override {
        interface.reset();
        pool.reset();
        
        fs::remove_all(outputDir);
    }
    
    // 读取文件内容
    std::string readFile(const std::string& path) {
        std::ifstream file(path);
        std::stringstream buffer;
        buffer << file.rdbuf();
        return buffer.str();
    }
    
    // 检查文件是否存在
    bool fileExists(const std::string& path) {
        return fs::exists(path);
    }
    
    std::unique_ptr<ThreadPool> pool;
    std::unique_ptr<bhc_interface> interface;
    std::string fixturesDir;
    std::string outputDir;
};

// ==================== JSON 输入测试 ====================

class JsonInputTest : public EndToEndTest {
};

TEST_F(JsonInputTest, LoadFromJsonFile) {
    std::string jsonPath = fixturesDir + "/simple_ray.json";
    
    if (!fileExists(jsonPath)) {
        GTEST_SKIP() << "Test fixture not found: " << jsonPath;
    }
    
    EXPECT_NO_THROW(interface->from_json(jsonPath));
}

TEST_F(JsonInputTest, JsonToParams) {
    std::string jsonPath = fixturesDir + "/simple_ray.json";
    
    if (!fileExists(jsonPath)) {
        GTEST_SKIP() << "Test fixture not found: " << jsonPath;
    }
    
    interface->from_json(jsonPath);
    
    const parameters& params = interface->getParams_const();
    // 验证参数已正确加载
    EXPECT_GT(params.Pos->NRr, 0);  // 验证接收器距离点数
}

TEST_F(JsonInputTest, ExportToJson) {
    // 设置基本参数
    interface->set_Freq(100.0);
    interface->set_Angle(-10.0, 10.0, 21);
    
    std::string outputPath = outputDir + "/exported_config.json";
    
    EXPECT_NO_THROW(interface->to_json(outputPath));
    EXPECT_TRUE(fileExists(outputPath));
}

// ==================== 输出文件格式测试 ====================

class OutputFilesTest : public EndToEndTest {
protected:
    void setupRayMode() {
        interface->set_Freq(100.0);
        interface->set_Angle(-10.0, 10.0, 21);
        
        Eigen::VectorXd sz(1);
        sz << 100.0;
        interface->set_Sz(sz);
        
        interface->set_Rr(0.0, 1000.0, 11, false);
        interface->set_Rz(0.0, 200.0, 11);
        
        SSP_1D ssp;
        ssp.z = Eigen::VectorXd::LinSpaced(3, 0, 5000);
        ssp.alphaR = Eigen::VectorXd::Constant(3, 1500.0);
        ssp.rho = Eigen::VectorXd::Constant(3, 1.0);
        ssp.alphaI = Eigen::VectorXd::Zero(3);
        ssp.betaR = Eigen::VectorXd::Zero(3);
        ssp.betaI = Eigen::VectorXd::Zero(3);
        interface->set_SSP_1D(ssp);
        
        interface->set_surface_Type(BC_Mode::MODE_V_Vacuum);
        interface->set_BottomLine(5000.0, 1600.0, 0.5, 0.0, 0.0, 1.8);
        interface->set_BeamType(Beam_Mode::Beam_Type::MODE_G_Geometric_Cartesian);
        interface->set_RunMode(Run_Mode::MODE_R_Ray);
        interface->set_Box(1000.0f, 5000.0f);
    }
    
    void setupTLMode() {
        setupRayMode();
        interface->set_RunMode(Run_Mode::MODE_C_Coherent_TL);
        interface->set_BeamType(Beam_Mode::Beam_Type::MODE_B_Gaussian_Cartesian);
    }
    
    void setupArrivalsMode() {
        setupRayMode();
        interface->set_RunMode(Run_Mode::MODE_A_Arrivals);
    }
};

TEST_F(OutputFilesTest, RayFileFormat) {
    setupRayMode();
    interface->run();
    
    // export_ray 会在文件名后添加 "_ray.txt" 后缀
    std::string rayBase = outputDir + "/test_ray";
    interface->export_ray(rayBase);
    
    std::string rayFile = rayBase + "_ray.txt";  // 实际创建的文件
    EXPECT_TRUE(fileExists(rayFile)) << "Ray file not created: " << rayFile;
    
    // 验证文件格式
    std::string content = readFile(rayFile);
    EXPECT_FALSE(content.empty()) << "Ray file is empty";
    
    // 验证包含坐标数据（CSV 格式）
    // 格式：r, z（每行一个坐标点）
    EXPECT_TRUE(content.find(",") != std::string::npos) << "Ray file should contain CSV data";
}

TEST_F(OutputFilesTest, TltFileFormat) {
    setupTLMode();
    interface->run();
    
    // export_tlt 会在文件名后添加 "_tlt.txt" 后缀
    std::string tltBase = outputDir + "/test_tlt";
    interface->export_tlt(tltBase);
    
    std::string tltFile = tltBase + "_tlt.txt";  // 实际创建的文件
    EXPECT_TRUE(fileExists(tltFile)) << "TLT file not created: " << tltFile;
    
    std::string content = readFile(tltFile);
    EXPECT_FALSE(content.empty()) << "TLT file is empty";
}

TEST_F(OutputFilesTest, ArrFileFormat) {
    setupArrivalsMode();
    interface->run();
    
    std::string arrFile = outputDir + "/test.arr";
    interface->export_Arrivals(arrFile);
    
    EXPECT_TRUE(fileExists(arrFile)) << "ARR file not created: " << arrFile;
}

TEST_F(OutputFilesTest, PressureOutput) {
    setupTLMode();
    interface->run();
    
    std::string presFile = outputDir + "/test_pressure";
    EXPECT_NO_THROW(interface->export_Pressure(presFile));
}

TEST_F(OutputFilesTest, ShdOutput) {
    setupTLMode();
    interface->run();
    
    std::string shdFile = outputDir + "/test.shd";
    EXPECT_NO_THROW(interface->export_Pressure2shd(shdFile));
}

TEST_F(OutputFilesTest, VelocityOutput) {
    setupTLMode();
    interface->set_Velocity_enable(true);
    interface->run();
    
    std::string vFile = outputDir + "/test_V.bin";
    std::string hFile = outputDir + "/test_H.bin";
    
    EXPECT_NO_THROW(interface->export_Vertical_Velocity(vFile));
    EXPECT_NO_THROW(interface->export_Horizontal_Velocity(hFile));
}

// ==================== 完整工作流程测试 ====================

class FullWorkflowTest : public EndToEndTest {
};

TEST_F(FullWorkflowTest, RayModeWorkflow) {
    // 1. 设置参数
    interface->set_Freq(100.0);
    interface->set_Angle(-10.0, 10.0, 21);
    
    Eigen::VectorXd sz(1);
    sz << 100.0;
    interface->set_Sz(sz);
    
    interface->set_Rr(0.0, 1000.0, 11, false);
    interface->set_Rz(0.0, 200.0, 11);
    
    SSP_1D ssp;
    ssp.z = Eigen::VectorXd::LinSpaced(3, 0, 5000);
    ssp.alphaR = Eigen::VectorXd::Constant(3, 1500.0);
    ssp.rho = Eigen::VectorXd::Constant(3, 1.0);
    ssp.alphaI = Eigen::VectorXd::Zero(3);
    ssp.betaR = Eigen::VectorXd::Zero(3);
    ssp.betaI = Eigen::VectorXd::Zero(3);
    interface->set_SSP_1D(ssp);
    interface->set_SSP_mode(SSP_Mode::MODE_C_cLinear);
    
    interface->set_surface_Type(BC_Mode::MODE_V_Vacuum);
    interface->set_BottomLine(5000.0, 1600.0, 0.5, 0.0, 0.0, 1.8);
    interface->set_BeamType(Beam_Mode::Beam_Type::MODE_G_Geometric_Cartesian);
    interface->set_RunMode(Run_Mode::MODE_R_Ray);
    interface->set_Box(1000.0f, 5000.0f);
    
    // 2. 执行计算
    EXPECT_NO_THROW(interface->run());
    
    // 3. 获取结果
    RayInfo rayInfo = interface->get_RayInfo();
    EXPECT_GT(rayInfo.NRays, 0);
    
    // 4. 导出结果
    EXPECT_NO_THROW(interface->export_ray(outputDir + "/workflow_ray"));
}

TEST_F(FullWorkflowTest, FieldModeWorkflow) {
    // 1. 设置参数
    interface->set_Freq(100.0);
    interface->set_Angle(-10.0, 10.0, 51);
    
    Eigen::VectorXd sz(1);
    sz << 100.0;
    interface->set_Sz(sz);
    
    interface->set_Rr(0.0, 1000.0, 21, false);
    interface->set_Rz(0.0, 200.0, 21);
    
    SSP_1D ssp;
    ssp.z = Eigen::VectorXd::LinSpaced(3, 0, 5000);
    ssp.alphaR = Eigen::VectorXd::Constant(3, 1500.0);
    ssp.rho = Eigen::VectorXd::Constant(3, 1.0);
    ssp.alphaI = Eigen::VectorXd::Zero(3);
    ssp.betaR = Eigen::VectorXd::Zero(3);
    ssp.betaI = Eigen::VectorXd::Zero(3);
    interface->set_SSP_1D(ssp);
    
    interface->set_surface_Type(BC_Mode::MODE_V_Vacuum);
    interface->set_BottomLine(5000.0, 1600.0, 0.5, 0.0, 0.0, 1.8);
    interface->set_BeamType(Beam_Mode::Beam_Type::MODE_B_Gaussian_Cartesian);
    interface->set_RunMode(Run_Mode::MODE_C_Coherent_TL);
    
    // 2. 执行计算
    EXPECT_NO_THROW(interface->run());
    
    // 3. 获取声场
    Field_output field = interface->get_U_AllSources();
    EXPECT_GT(field.range_num, 0);
    EXPECT_GT(field.depth_num, 0);
    
    // 4. 导出结果
    EXPECT_NO_THROW(interface->export_tlt(outputDir + "/workflow_tlt"));
}

TEST_F(FullWorkflowTest, ArrivalsModeWorkflow) {
    // 1. 设置参数
    interface->set_Freq(100.0);
    interface->set_Angle(-20.0, 20.0, 41);
    
    Eigen::VectorXd sz(1);
    sz << 100.0;
    interface->set_Sz(sz);
    
    interface->set_Rr(0.0, 1000.0, 5, false);
    interface->set_Rz(0.0, 200.0, 5);
    
    SSP_1D ssp;
    ssp.z = Eigen::VectorXd::LinSpaced(3, 0, 5000);
    ssp.alphaR = Eigen::VectorXd::Constant(3, 1500.0);
    ssp.rho = Eigen::VectorXd::Constant(3, 1.0);
    ssp.alphaI = Eigen::VectorXd::Zero(3);
    ssp.betaR = Eigen::VectorXd::Zero(3);
    ssp.betaI = Eigen::VectorXd::Zero(3);
    interface->set_SSP_1D(ssp);
    
    interface->set_surface_Type(BC_Mode::MODE_V_Vacuum);
    interface->set_BottomLine(5000.0, 1600.0, 0.5, 0.0, 0.0, 1.8);
    interface->set_BeamType(Beam_Mode::Beam_Type::MODE_G_Geometric_Cartesian);
    interface->set_RunMode(Run_Mode::MODE_A_Arrivals);
    
    // 2. 执行计算
    EXPECT_NO_THROW(interface->run());
    
    // 3. 获取到达信息
    ArrInfo arrivals = interface->get_Arrivals();
    
    // 4. 导出结果
    EXPECT_NO_THROW(interface->export_Arrivals(outputDir + "/workflow.arr"));
}

// ==================== 环境文件输入测试 ====================

class EnvInputTest : public EndToEndTest {
};

TEST_F(EnvInputTest, LoadFromEnvFile) {
    std::string envPath = fixturesDir + "/test.env";
    
    if (!fileExists(envPath)) {
        GTEST_SKIP() << "Test fixture not found: " << envPath;
    }
    
    EXPECT_NO_THROW(interface->from_env(envPath));
}

// ==================== 性能测试 ====================

class PerformanceTest : public EndToEndTest {
};

TEST_F(PerformanceTest, DISABLED_LargeScaleRayTrace) {
    // 大规模射线追踪测试（默认禁用）
    interface->set_Freq(100.0);
    interface->set_Angle(-30.0, 30.0, 1001);  // 大量角度
    
    Eigen::VectorXd sz(5);
    sz << 50.0, 100.0, 150.0, 200.0, 250.0;
    interface->set_Sz(sz);
    
    interface->set_Rr(0.0, 10000.0, 101, false);
    interface->set_Rz(0.0, 500.0, 51);
    
    SSP_1D ssp;
    ssp.z = Eigen::VectorXd::LinSpaced(10, 0, 5000);
    ssp.alphaR = Eigen::VectorXd::Constant(10, 1500.0);
    ssp.rho = Eigen::VectorXd::Constant(10, 1.0);
    ssp.alphaI = Eigen::VectorXd::Zero(10);
    ssp.betaR = Eigen::VectorXd::Zero(10);
    ssp.betaI = Eigen::VectorXd::Zero(10);
    interface->set_SSP_1D(ssp);
    
    interface->set_surface_Type(BC_Mode::MODE_V_Vacuum);
    interface->set_BottomLine(5000.0, 1600.0, 0.5, 0.0, 0.0, 1.8);
    interface->set_BeamType(Beam_Mode::Beam_Type::MODE_G_Geometric_Cartesian);
    interface->set_RunMode(Run_Mode::MODE_R_Ray);
    
    auto start = std::chrono::high_resolution_clock::now();
    interface->run();
    auto end = std::chrono::high_resolution_clock::now();
    
    auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(end - start);
    std::cout << "Large scale ray trace took " << duration.count() << " ms" << std::endl;
}

// ==================== 主函数 ====================

int main(int argc, char **argv) {
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
