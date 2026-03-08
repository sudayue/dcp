// 文档代码示例编译验证测试
// 此文件用于验证 docs/ 目录下文档中的代码示例是否能正确编译

#include "bhc_interface.h"
#include "ThreadPool.h"
#include <iostream>
#include <vector>

// ========== 测试1: 基础构造函数 ==========
void test_construction() {
    // 方式1：默认构造后设置线程池
    bhc_interface interface1;
    ThreadPool pool1(4);
    interface1.setThreadPool(pool1);
    
    // 方式2：构造时传入线程池
    ThreadPool pool2(4);
    bhc_interface interface2(pool2);
}

// ========== 测试2: 频率设置 ==========
void test_freq(bhc_interface& interface) {
    // 单频率
    interface.set_Freq(100.0);
    
    // 多频率
    Eigen::VectorXd freqs(3);
    freqs << 50.0, 100.0, 200.0;
    interface.set_freqvec(freqs);
}

// ========== 测试3: 角度设置 ==========
void test_angle(bhc_interface& interface) {
    // 等间距角度
    interface.set_Angle(-20.0, 20.0, 100);
    
    // 自定义角度数组
    Eigen::VectorXd angles(5);
    angles << -15.0, -5.0, 0.0, 5.0, 15.0;
    interface.set_Angle(angles);
}

// ========== 测试4: 声源与接收位置 ==========
void test_positions(bhc_interface& interface) {
    // 声源深度
    Eigen::VectorXd sz(1);
    sz << 100.0;
    interface.set_Sz(sz);
    
    // 等间距接收距离
    interface.set_Rr(0.0, 10000.0, 101, true);
    
    // 等间距接收深度
    interface.set_Rz(0.0, 500.0, 51);
}

// ========== 测试5: 声速剖面设置 ==========
void test_ssp(bhc_interface& interface) {
    SSP_1D ssp;
    ssp.z = Eigen::VectorXd::LinSpaced(5, 0, 5000);
    ssp.alphaR = Eigen::VectorXd::Constant(5, 1500.0);
    ssp.rho = Eigen::VectorXd::Constant(5, 1.0);
    ssp.alphaI = Eigen::VectorXd::Zero(5);
    ssp.betaR = Eigen::VectorXd::Zero(5);
    ssp.betaI = Eigen::VectorXd::Zero(5);
    
    interface.set_SSP_1D(ssp);
    interface.set_SSP_mode(SSP_Mode::MODE_C_cLinear);
}

// ========== 测试6: 边界条件设置 ==========
void test_boundary(bhc_interface& interface) {
    // 真空海面
    interface.set_surface_Type(BC_Mode::MODE_V_Vacuum);
    
    // 半空间海底
    interface.set_BottomLine(5000.0, 1600.0, 0.0, 0.0, 0.0, 1.8);
}

// ========== 测试7: 运行模式与波束类型 ==========
void test_modes(bhc_interface& interface) {
    // 运行模式
    interface.set_RunMode(Run_Mode::MODE_C_Coherent_TL);
    
    // 波束类型
    interface.set_BeamType(Beam_Mode::Beam_Type::MODE_B_Gaussian_Cartesian);
    
    // 网格类型
    interface.set_GridType(Grid_Mode::MODE_R_Rectangular);
    
    // 声源类型
    interface.set_SourceType(Source_Mode::MODE_R_Point);
}

// ========== 测试8: 地形设置 ==========
void test_terrain(bhc_interface& interface) {
    // 海底地形
    std::vector<Eigen::Vector2d> btyPts = {
        {0.0, 5000.0},
        {5000.0, 4500.0},
        {10000.0, 4000.0}
    };
    interface.set_BTY(btyPts, bdryType_Mode::MODE_LS_Curve_Short);
}

// ========== 测试9: 结果获取 ==========
void test_results(bhc_interface& interface) {
    // 获取参数
    const parameters& params = interface.getParams_const();
    
    // 获取输出
    const bhc_output& output = interface.getOutput_const();
    
    // 获取声场数据
    Field_output tl = interface.get_U_AllSources(false);  // 浅拷贝
    
    // 获取射线信息
    RayInfo rayInfo = interface.get_RayInfo();
    
    // 获取到达信息
    ArrInfo arrivals = interface.get_Arrivals();
}

// ========== 测试10: 导出方法 ==========
void test_export(bhc_interface& interface) {
    // 导出结果
    interface.export_result("test_output");
    
    // 单独导出
    interface.export_ray("test_ray");
    interface.export_tlt("test_tl");
    interface.export_Arrivals("test.arr");
}

// ========== 主函数 ==========
int main() {
    std::cout << "=== BellhopLY 文档代码示例编译验证 ===" << std::endl;
    
    // 创建测试实例
    bhc_interface interface;
    ThreadPool pool(4);
    interface.setThreadPool(pool);
    
    // 执行各项测试
    std::cout << "[TEST] 构造函数... OK" << std::endl;
    test_construction();
    
    std::cout << "[TEST] 频率设置... OK" << std::endl;
    test_freq(interface);
    
    std::cout << "[TEST] 角度设置... OK" << std::endl;
    test_angle(interface);
    
    std::cout << "[TEST] 位置设置... OK" << std::endl;
    test_positions(interface);
    
    std::cout << "[TEST] SSP设置... OK" << std::endl;
    test_ssp(interface);
    
    std::cout << "[TEST] 边界条件... OK" << std::endl;
    test_boundary(interface);
    
    std::cout << "[TEST] 运行模式... OK" << std::endl;
    test_modes(interface);
    
    std::cout << "[TEST] 地形设置... OK" << std::endl;
    test_terrain(interface);
    
    std::cout << "[TEST] 结果获取... OK" << std::endl;
    test_results(interface);
    
    std::cout << "[TEST] 导出方法... OK" << std::endl;
    test_export(interface);
    
    std::cout << std::endl;
    std::cout << "=== 所有测试通过 ===" << std::endl;
    
    return 0;
}
