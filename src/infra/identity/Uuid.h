/**
 * @file Identity/Uuid.h
 * @brief DCP UUID 生成与校验薄接口
 *
 * 业务代码只依赖本接口；第三方 stduuid 仅出现在 Uuid.cpp，不渗透业务层。
 */

#ifndef DCP_INFRA_IDENTITY_UUID_H
#define DCP_INFRA_IDENTITY_UUID_H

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
 * @throws std::system_error 首次根种子初始化时 getrandom 与 /dev/urandom 均不可用。
 * @note 进程首次初始化取得 256 位系统熵，之后各线程从完整根种子派生独立 PRNG 状态；
 * 已初始化后不再读取系统熵，支持初始化完成后的普通 fork，子进程按 pid 和单调代次重新派生。
 * UUID 仅作身份标识，不作为安全凭证；并发生成不共享引擎锁。
 */
std::string GenerateUuidV4();

/**
 * @brief 校验规范化的小写 UUID v4
 * @param value 待校验的 UUID 字符串
 * @return 满足 UUID v4 版本、变体和格式约束时返回 true
 */
bool IsValidUuid(std::string_view value);

}  // namespace dcp

#endif  // DCP_INFRA_IDENTITY_UUID_H
