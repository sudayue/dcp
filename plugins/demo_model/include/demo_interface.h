/**
 * @file demo_interface.h
 * @brief Demo 算法接口 — 与真实插件接口签名完全一致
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
