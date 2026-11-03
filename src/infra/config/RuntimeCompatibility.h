#ifndef DCP_INFRA_CONFIG_RUNTIME_COMPATIBILITY_H
#define DCP_INFRA_CONFIG_RUNTIME_COMPATIBILITY_H

#include <nlohmann/json_fwd.hpp>

namespace dcp {
/**
 * @brief 返回当前程序的只读构建兼容摘要，不读取配置或创建运行资源。
 * @return 工程版本、RPC 版本、目标系统与规范目标架构；值来自 CMake 唯一版本来源。
 */
nlohmann::json DescribeRuntimeCompatibility();
}  // namespace dcp

#endif
