#ifndef DCP_COMMON_ID_ID_GENERATOR_H
#define DCP_COMMON_ID_ID_GENERATOR_H

#include <cstddef>
#include <string>

namespace dcp {

/**
 * @file IdGenerator.h
 * @brief ID 生成器接口
 * 
 * 提供业务主键和请求链路 ID 的生成功能，支持多线程环境。
 */

/**
 * @brief 生成指定长度的随机字母数字字符串
 * @param length 目标字符串长度
 * @return 由数字、大写字母、小写字母组成的随机字符串
 * 
 * 字符集为 62 进制（0-9, A-Z, a-z），适用于：
 * - jobId: 作业唯一标识
 * - taskId: 任务唯一标识
 * 
 * @note 不依赖自增序号，避免跨批次/跨节点冲突
 */
std::string GenerateRandomAlphaNumericId(std::size_t length);

/**
 * @brief 生成请求链路 ID
 * @param source 请求来源标识（如 "http-submit"、"worker-poll"）
 * @return 格式为 "req-&lt;source&gt;-&lt;time_hex&gt;-&lt;random8&gt;" 的请求 ID
 * 
 * 示例：req-http-submit-18f5a3c200-AbC123dE
 * 
 * 特性：
 * - 包含时间戳，便于按时间排序
 * - 包含随机部分，多进程/多节点场景不易碰撞
 * - 可用于日志追踪和问题定位
 */
std::string GenerateRequestId(const std::string& source);

}  // namespace dcp

#endif  // DCP_COMMON_ID_ID_GENERATOR_H
