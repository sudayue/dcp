/**
 * @file config/FlagUtils.h
 * @brief gflags 辅助工具
 *
 * 提供 gflags 相关的判定函数，与 YAML 配置加载（ConfigLoader）解耦。
 */

#ifndef DCP_COMMON_CONFIG_FLAG_UTILS_H
#define DCP_COMMON_CONFIG_FLAG_UTILS_H

#include <string>

#include <gflags/gflags.h>

namespace dcp {

/**
 * @brief 检查 gflag 是否被用户显式设置（命令行或 flagfile）
 *
 * 配置优先级判定工具：若 flag 未被显式设置则回退到 YAML 值。
 *
 * @param name gflag 名称
 * @param defaultValue 代码默认值
 * @return true 用户显式设置了该 flag
 */
inline bool IsFlagUserSet(const char* name, const std::string& defaultValue) {
    google::CommandLineFlagInfo info = google::GetCommandLineFlagInfoOrDie(name);
    return !info.is_default || info.default_value != defaultValue;
}

}  // namespace dcp

#endif  // DCP_COMMON_CONFIG_FLAG_UTILS_H
