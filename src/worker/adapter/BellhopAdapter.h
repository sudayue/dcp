/**
 * @file BellhopAdapter.h
 * @brief Bellhop 执行适配器头文件
 *
 * 本文件定义了 Bellhop 算法的执行适配器，负责将任务负载转换为 Bellhop 输入，
 * 执行 Bellhop 计算，并导出结果。
 *
 * 支持的输入格式：
 * - 单个 bellhop 对象
 * - bellhopCases 数组（多 case 批量执行）
 *
 * @see dcp::BellhopRunContext
 * @see dcp::BellhopRunResult
 */

#ifndef DCP_WORKER_ADAPTER_BELLHOP_ADAPTER_H
#define DCP_WORKER_ADAPTER_BELLHOP_ADAPTER_H

#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace dcp {

/**
 * @struct TlGrid
 * @brief Bellhop 单个 TL（传播损失）网格结果
 *
 * 存储三维 TL 网格数据，包括源深度、接收深度、接收距离坐标轴和对应的 TL 值。
 * 数据存储顺序：values[isz][irz][ir]，其中：
 * - isz: 源深度索引 [0, ns)
 * - irz: 接收深度索引 [0, nz)
 * - ir: 接收距离索引 [0, nr)
 */
struct TlGrid {
    std::vector<double> sz;     ///< 源深度数组 (米)
    std::vector<double> rz;     ///< 接收深度数组 (米)
    std::vector<double> rr;     ///< 接收距离数组 (米)
    std::vector<double> values; ///< TL 值数组，按 [isz][irz][ir] 顺序存储
    int ns = 0;                 ///< 源深度数量
    int nz = 0;                 ///< 接收深度数量
    int nr = 0;                 ///< 接收距离数量
    double freq = 0.0;          ///< 频率 (Hz)
};

/**
 * @struct BellhopRunContext
 * @brief Bellhop 运行上下文
 *
 * 包含任务执行所需的所有信息：
 * - 任务标识信息 (taskId, caseName)
 * - Bellhop 配置列表 (bellhopConfigs)
 * - 执行结果 (tlList)
 */
struct BellhopRunContext {
    std::string taskId;                     ///< 任务 ID
    std::string payloadJson;                ///< 原始负载 JSON
    std::string outputDir;                  ///< 输出目录
    std::string caseName;                   ///< 案例名称

    std::vector<std::string> bellhopConfigs; ///< Bellhop 配置 JSON 字符串列表
    std::vector<double> bellhopFreqs;        ///< 各配置对应的频率 (Hz)
    bool multiCase = false;                  ///< 是否为多 case 模式

    std::vector<TlGrid> tlList;              ///< TL 网格列表，每个配置对应一个网格
};

/**
 * @struct BellhopRunResult
 * @brief Bellhop 执行结果
 *
 * 包含执行状态、错误信息和结果文件路径。
 */
struct BellhopRunResult {
    bool success = false;    ///< 是否成功
    int errorCode = 0;       ///< 错误码（0 表示无错误）
    std::string message;     ///< 错误消息或状态描述
    std::string resultRef;   ///< 结果文件路径
};

/**
 * @class BellhopAdapter
 * @brief Bellhop 执行适配器
 *
 * 负责将任务负载转换为 Bellhop 输入，执行 Bellhop 计算，并导出结果。
 *
 * 执行流程：
 * 1. 解析 JSON 负载，提取 Bellhop 配置
 * 2. 创建 ThreadPool 并执行 Bellhop 计算
 * 3. 解析 TL 结果文件
 * 4. 导出结果到 JSON 文件
 */
class BellhopAdapter {
public:
    /**
     * @brief 构造函数
     * @param defaultOutputDir 默认输出目录
     */
    explicit BellhopAdapter(const std::string& defaultOutputDir = "./outputs");

    /**
     * @brief 执行 Bellhop 任务
     * @param taskId 任务 ID
     * @param payloadJson 负载 JSON 字符串
     * @return BellhopRunResult 执行结果
     *
     * 执行流程：
     * 1. 解析 JSON 负载
     * 2. 执行 Bellhop 计算
     * 3. 导出结果文件
     */
    BellhopRunResult RunTask(const std::string& taskId, const std::string& payloadJson) const;

private:
    // ==================== 配置解析 ====================

    /**
     * @brief 从 JSON 解析 Bellhop 配置
     * @param taskId 任务 ID
     * @param payloadJson 负载 JSON
     * @param context 输出的运行上下文
     * @param errorDetail 错误详情
     * @return 是否解析成功
     *
     * 支持的 JSON 格式：
     * - bellhopCases 数组：多 case 批量执行
     * - bellhop 对象：单个 case 执行
     * - 无配置时使用默认配置文件
     */
    bool FromJson(
        const std::string& taskId,
        const std::string& payloadJson,
        BellhopRunContext& context,
        std::string& errorDetail) const;

    /**
     * @brief 加载默认 Bellhop 配置
     * @param errorDetail 错误详情
     * @return 默认配置 JSON 字符串，失败返回空字符串
     *
     * 优先从配置文件加载，失败时使用内嵌硬编码默认配置。
     */
    std::string LoadDefaultConfig(std::string& errorDetail) const;

    /**
     * @brief 解析 bellhopCases 数组配置
     * @param root 解析后的 JSON 根节点
     * @param context 运行上下文
     * @param errorDetail 错误详情
     * @return 是否解析成功
     */
    bool ParseBellhopCases(
        const nlohmann::json& root,
        BellhopRunContext& context,
        std::string& errorDetail) const;

    /**
     * @brief 解析单个 bellhop 对象配置
     * @param root 解析后的 JSON 根节点
     * @param context 运行上下文
     * @param errorDetail 错误详情
     * @return 是否解析成功
     */
    bool ParseSingleBellhopConfig(
        const nlohmann::json& root,
        BellhopRunContext& context,
        std::string& errorDetail) const;

    // ==================== 执行与加载 ====================

    /**
     * @brief 执行 Bellhop 并加载 TL 结果
     * @param context 运行上下文（会被修改）
     * @param errorDetail 错误详情
     * @return 是否执行成功
     *
     * 执行流程：
     * 1. 创建输出目录
     * 2. 遍历所有配置，依次执行 Bellhop
     * 3. 解析 TL 文件并加载到上下文
     */
    bool RunBellhopAndLoadTl(
        BellhopRunContext& context,
        std::string& errorDetail) const;

    /**
     * @brief 从 TL 文件解析网格数据
     * @param tlPath TL 文件路径
     * @param grid 输出网格数据
     * @param ns 源深度数量
     * @param nz 接收深度数量
     * @param nr 接收距离数量
     * @param errorDetail 错误详情
     * @return 是否解析成功
     *
     * TL 文件格式：
     * - 文件名格式：<base>_tlt.txt
     * - 每行对应一个 (source_depth, receiver_depth) 组合
     * - 每行包含 nr 个逗号分隔的 TL 值，对应不同接收距离
     */
    bool ParseTlGridFromFile(
        const std::filesystem::path& tlPath,
        TlGrid& grid,
        int ns,
        int nz,
        int nr,
        std::string& errorDetail) const;

    // ==================== 结果导出 ====================

    /**
     * @brief 导出执行结果到 JSON 文件
     * @param context 运行上下文
     * @return BellhopRunResult 导出结果
     *
     * 输出格式：
     * - 多 case 时输出 tlList 数组
     * - 单 case 时输出顶层 tl 字段
     */
    BellhopRunResult ExportResult(const BellhopRunContext& context) const;

    /**
     * @brief 将 TL 网格转换为 JSON 格式
     * @param grid TL 网格
     * @return JSON 格式的网格数据
     */
    nlohmann::json ExportTlGridToJson(const TlGrid& grid) const;

    std::string m_defaultOutputDir;  ///< 默认输出目录
};

}  // namespace dcp

#endif  // DCP_WORKER_ADAPTER_BELLHOP_ADAPTER_H
