/**
 * @file demo_interface.h
 * @brief Demo 算法接口 — 与真实模型包 calc_function_name 调用签名一致
 *
 * 注意：extern "C" 仅去除名称修饰；std::string 参数仍依赖 C++ ABI，
 * 宿主与算法库必须由同一工具链兼容构建（同 IPlugin.h 的跨 .so 前提）。
 */

#pragma once

#include <string>

extern "C" {

/**
 * @brief Demo 声传播模型计算
 * @param input  JSON 格式输入参数
 * @param output JSON 格式输出结果
 * @return 0 成功，非零失败
 */
int SolveDemoModel(const std::string& input, std::string& output);

}  // extern "C"
