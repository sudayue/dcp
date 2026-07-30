/**
 * @file Identity/Uuid.h
 * @brief DCP UUID 生成与校验薄接口
 *
 * 业务代码只依赖本接口；第三方 stduuid 仅出现在 Uuid.cpp，不渗透业务层。
 * 接口名与 namespace 保持与旧 Base/Uuid.h 一致（namespace 迁移留待 R11）。
 */

#ifndef DCP_COMMON_IDENTITY_UUID_H
#define DCP_COMMON_IDENTITY_UUID_H

#include <string>
#include <string_view>

namespace dcp {

/**
 * @brief 生成符合 RFC 4122 的 UUID v4（随机 UUID）
 *
 * 格式：xxxxxxxx-xxxx-4xxx-yxxx-xxxxxxxxxxxx（规范化小写，36 字符）。
 *
 * @return 36 字符的 UUID 字符串（含 4 个连字符）
 *
 * @note 线程安全：基于 thread_local 随机引擎。
 */
std::string GenerateUuidV4();

/**
 * @brief 校验规范化的小写 UUID v4
 * @param value 待校验的 UUID 字符串
 * @return 满足 UUID v4 版本、变体和格式约束时返回 true
 */
bool IsValidUuid(std::string_view value);

}  // namespace dcp

#endif  // DCP_COMMON_IDENTITY_UUID_H
