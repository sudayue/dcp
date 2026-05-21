/**
 * @file BellhopCompute.h
 * @brief Bellhop 算法计算核心，供分布式插件和单机模式共享
 *
 * 统一封装 bhc_interface 的完整调用链：JSON 解析 → 线程池配置 → run() →
 * export_result → 验证输出文件。分布式（BellhopPluginService::Execute）和
 * 单机模式（BellhopAlgorithm::ExecuteBellhop）均通过 RunBellhopCompute 执行，
 * 避免算法逻辑重复。
 */

#ifndef DCP_PLUGINS_BELLHOP_COMPUTE_H
#define DCP_PLUGINS_BELLHOP_COMPUTE_H

#include <string>

namespace dcp {

/**
 * @brief 执行 Bellhop 声学计算
 *
 * @param payloadJson   JSON 输入（对应 bhc_interface::from_json_string 格式）
 * @param outputDir     输出目录
 * @param outputPath    [out] 生成的结果文件绝对路径（*_tlt.txt）
 * @param outputFilename [out] 结果文件名（不含路径）
 *
 * @return 0 成功，负值错误码：
 *   -2：创建输出目录失败
 *   -3：JSON 解析失败
 *   -4：线程池创建失败
 *   -5：计算（iface.run()）失败
 *   -6：结果导出失败
 *   -9：期望的 _tlt.txt 输出文件未找到
 */
int RunBellhopCompute(const std::string& payloadJson,
                      const std::string& outputDir,
                      std::string* outputPath,
                      std::string* outputFilename);

}  // namespace dcp

#endif  // DCP_PLUGINS_BELLHOP_COMPUTE_H
