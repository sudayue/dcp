/**
 * @file config/ConfigLoader.h
 * @brief YAML 配置加载器
 *
 * 从 YAML 文件加载 AppConfig，复用项目已有的 yaml-cpp 依赖。
 * 解析模式参照 PluginManifest.cpp 中 LoadPluginManifest() 的验证风格。
 */

#ifndef DCP_COMMON_CONFIG_CONFIG_LOADER_H
#define DCP_COMMON_CONFIG_CONFIG_LOADER_H

#include <string>

#include "AppConfig.h"

namespace dcp {

/**
 * @brief 从 YAML 文件加载应用配置
 *
 * 配置优先级（由调用方保证）：
 * 1. 命令行 gflags 覆盖
 * 2. YAML 配置文件
 * 3. AppConfig 结构体默认值
 *
 * @param path YAML 文件路径
 * @param config 输出配置
 * @param error 失败时写入人类可读原因
 * @return true 成功
 */
bool LoadAppConfig(const std::string& path, AppConfig* config, std::string* error);

}  // namespace dcp

#endif  // DCP_COMMON_CONFIG_CONFIG_LOADER_H
