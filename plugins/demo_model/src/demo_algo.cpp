/**
 * @file demo_algo.cpp
 * @brief Demo 算法 Mock 实现 — 验证通用插件框架端到端流程
 */

#include "demo_interface.h"

#include <cmath>
#include <iostream>
#include <sstream>

extern "C" {

int SolveDemoModel(const std::string& input, std::string& output) {
    std::cerr << "[Demo Algo] called, input=" << input.size() << " bytes" << std::endl;

    if (input.empty()) {
        std::cerr << "[Demo Algo] ERROR: empty input" << std::endl;
        return -1;
    }

    // 返回简单的计算结果
    std::ostringstream oss;
    oss << "{"
        << "\"code\":200,"
        << "\"message\":\"demo completed\","
        << "\"model\":\"DemoModel v1.0\","
        << "\"tl_values\":[";
    for (int i = 0; i < 5; ++i) {
        if (i > 0) oss << ",";
        double range = (i + 1) * 1.0;
        oss << "{\"range_km\":" << range
            << ",\"tl_db\":" << (20.0 * std::log10(range + 1)) << "}";
    }
    oss << "]}";

    output = oss.str();
    std::cerr << "[Demo Algo] output=" << output.size() << " bytes" << std::endl;
    return 0;
}

}  // extern "C"
