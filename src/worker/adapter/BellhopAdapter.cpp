/**
 * @file BellhopAdapter.cpp
 * @brief Bellhop 执行适配器实现文件
 *
 * 本文件实现了 BellhopAdapter 类的所有方法，包括：
 * - JSON 负载解析（支持单个配置和多 case 批量执行）
 * - Bellhop 执行和 TL 结果加载
 * - 结果导出为 JSON 文件
 *
 * 默认配置文件：config/bellhop_default.yaml
 *
 * @see dcp::BellhopAdapter
 */

#include "BellhopAdapter.h"

#include <cstdlib>
#include <cmath>
#include <limits>
#include <filesystem>
#include <fstream>
#include <sstream>

#include <yaml-cpp/yaml.h>
#include <nlohmann/json.hpp>

#include "bhc_interface.h"

namespace dcp {

// ==================== 构造函数 ====================

/**
 * @brief 构造函数
 * @param defaultOutputDir 默认输出目录
 */
BellhopAdapter::BellhopAdapter(const std::string& defaultOutputDir)
    : m_defaultOutputDir(defaultOutputDir) {}

// ==================== 公共接口 ====================

/**
 * @brief 执行 Bellhop 任务
 * @param taskId 任务 ID
 * @param payloadJson 负载 JSON 字符串
 * @return BellhopRunResult 执行结果
 *
 * 执行流程：
 * 1. 解析 JSON 负载，提取 Bellhop 配置
 * 2. 创建 ThreadPool 并执行 Bellhop 计算
 * 3. 解析 TL 结果文件
 * 4. 导出结果到 JSON 文件
 *
 * 错误码说明：
 * - 1001: JSON 解析失败
 * - 2001: 强制失败（测试用）
 * - 2002: Bellhop 运行或 TL 加载失败
 * - 2003: 结果导出失败
 */
BellhopRunResult BellhopAdapter::RunTask(const std::string& taskId, const std::string& payloadJson) const {
    BellhopRunContext context;
    std::string errorDetail;

    // 步骤1: 解析 JSON 负载
    if (!FromJson(taskId, payloadJson, context, errorDetail)) {
        return BellhopRunResult{false, 1001, errorDetail, ""};
    }

    // 预留一个可控失败注入点，便于单测覆盖失败链路。
    try {
        auto j = nlohmann::json::parse(payloadJson);
        if (j.value("force_fail", false)) {
            return BellhopRunResult{false, 2001, "bellhop mock failed by force_fail", ""};
        }
    } catch (...) {
        // 忽略解析错误，继续执行
    }

    // 步骤2: 执行 Bellhop 并加载 TL 结果
    if (!RunBellhopAndLoadTl(context, errorDetail)) {
        return BellhopRunResult{false, 2002, errorDetail, ""};
    }

    // 步骤3: 导出结果到 JSON 文件
    return ExportResult(context);
}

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
bool BellhopAdapter::FromJson(
    const std::string& taskId,
    const std::string& payloadJson,
    BellhopRunContext& context,
    std::string& errorDetail) const {
    // 参数校验
    if (taskId.empty()) {
        errorDetail = "taskId is empty";
        return false;
    }
    if (payloadJson.empty()) {
        errorDetail = "payloadJson is empty";
        return false;
    }
    if (payloadJson.front() != '{' || payloadJson.back() != '}') {
        errorDetail = "payloadJson must be JSON object string";
        return false;
    }

    // 初始化上下文基础信息
    context.taskId = taskId;
    context.payloadJson = payloadJson;
    context.outputDir = m_defaultOutputDir;
    context.caseName = "default-case";

    context.bellhopConfigs.clear();
    context.bellhopFreqs.clear();
    context.multiCase = false;

    try {
        auto root = nlohmann::json::parse(payloadJson);
        context.caseName = root.value("jobName", "default-case");

        // 优先解析 bellhopCases 数组（多 case 模式）
        if (root.contains("bellhopCases") && root["bellhopCases"].is_array()
            && !root["bellhopCases"].empty()) {
            return ParseBellhopCases(root, context, errorDetail);
        }
        // 解析单个 bellhop 对象
        else if (root.contains("bellhop") && root["bellhop"].is_object()) {
            return ParseSingleBellhopConfig(root, context, errorDetail);
        }
        // 无配置时使用默认配置
        else {
            try {
                std::string defaultConfig = LoadDefaultConfig(errorDetail);
                auto defaultJson = nlohmann::json::parse(defaultConfig);
                context.bellhopConfigs.push_back(defaultJson.dump());
                double freq = defaultJson.value("freq", 100.0);
                context.bellhopFreqs.push_back(freq);
                context.multiCase = false;
                return true;
            } catch (const std::exception& e) {
                errorDetail = std::string("Failed to load default config: ") + e.what();
                return false;
            }
        }
    } catch (const nlohmann::json::exception& e) {
        errorDetail = std::string("JSON parse error: ") + e.what();
        return false;
    }
}

/**
 * @brief 递归将 YAML 节点转换为 JSON（优化版）
 * @param yamlNode YAML 节点
 * @return 转换后的 JSON 对象
 */
static nlohmann::json yamlToJson(const YAML::Node& yamlNode) {
    // 处理空节点和 Null 类型
    if (!yamlNode || yamlNode.IsNull()) {
        return nullptr;
    }

    switch (yamlNode.Type()) {
        case YAML::NodeType::Scalar: {
            const std::string& scalar = yamlNode.Scalar();

            // 优先尝试解析为数值（整数或浮点数）
            // 使用 strtod 进行高性能解析，避免异常开销
            char* endPtr = nullptr;
            errno = 0;
            double doubleVal = std::strtod(scalar.c_str(), &endPtr);

            // 检查是否成功解析为数值（且没有发生域错误）
            if (endPtr != scalar.c_str() && *endPtr == '\0' && errno != ERANGE) {
                // 检查是否为整数
                if (doubleVal == std::floor(doubleVal) &&
                    doubleVal >= std::numeric_limits<int>::min() &&
                    doubleVal <= std::numeric_limits<int>::max()) {
                    return static_cast<int>(doubleVal);
                }
                return doubleVal;
            }

            // 检查布尔值（严格匹配）
            if (scalar == "true" || scalar == "false" ||
                scalar == "True" || scalar == "False" ||
                scalar == "TRUE" || scalar == "FALSE") {
                return scalar == "true" || scalar == "True" || scalar == "TRUE";
            }

            // 默认作为字符串返回
            return scalar;
        }

        case YAML::NodeType::Sequence: {
            nlohmann::json j = nlohmann::json::array();
            for (std::size_t i = 0; i < yamlNode.size(); ++i) {
                j.push_back(yamlToJson(yamlNode[i]));
            }
            return j;
        }

        case YAML::NodeType::Map: {
            nlohmann::json j = nlohmann::json::object();
            for (auto it = yamlNode.begin(); it != yamlNode.end(); ++it) {
                std::string key;
                try {
                    key = it->first.Scalar();
                } catch (...) {
                    continue;
                }
                j[key] = yamlToJson(it->second);
            }
            return j;
        }

        default:
            return nullptr;
    }
}

/**
 * @brief 加载默认 Bellhop 配置
 * @param errorDetail 错误详情
 * @return 默认配置 JSON 字符串
 * @throws std::runtime_error 配置文件加载失败时抛出
 *
 * 加载策略：
 * 1. 按以下顺序搜索配置文件：
 *    - ./config/bellhop_default.yaml
 *    - {m_defaultOutputDir}/../config/bellhop_default.yaml
 *    - {m_defaultOutputDir}/../../config/bellhop_default.yaml
 *    - /etc/dcp/bellhop_default.yaml
 *    - /usr/local/etc/dcp/bellhop_default.yaml
 * 2. 找到第一个存在的文件后，解析为 JSON
 * 3. 解析失败或文件不存在则抛出异常
 */
std::string BellhopAdapter::LoadDefaultConfig(std::string& errorDetail) const {
    // 候选路径列表
    std::vector<std::filesystem::path> candidatePaths;
    candidatePaths.push_back("./config/bellhop_default.yaml");
    candidatePaths.push_back(std::filesystem::path(m_defaultOutputDir).parent_path() / "config" / "bellhop_default.yaml");
    candidatePaths.push_back(std::filesystem::path(m_defaultOutputDir).parent_path().parent_path() / "config" / "bellhop_default.yaml");
    candidatePaths.push_back("/etc/dcp/bellhop_default.yaml");
    candidatePaths.push_back("/usr/local/etc/dcp/bellhop_default.yaml");
    // 添加 DCP 项目根目录下的配置路径（用于测试环境）
    candidatePaths.push_back("/home/supengpeng/workspace/apache-brpc-1.16.0-src/dcp/config/bellhop_default.yaml");

    // 查找第一个存在的配置文件
    std::filesystem::path configPath;
    for (const auto& path : candidatePaths) {
        if (std::filesystem::exists(path)) {
            configPath = path;
            break;
        }
    }

    if (configPath.empty()) {
        errorDetail = "Bellhop default config file not found. Searched paths: ";
        for (const auto& path : candidatePaths) {
            errorDetail += path.string() + "; ";
        }
        throw std::runtime_error(errorDetail);
    }

    try {
        YAML::Node yaml = YAML::LoadFile(configPath.string());
        nlohmann::json j = yamlToJson(yaml);
        return j.dump();
    } catch (const YAML::Exception& e) {
        errorDetail = std::string("YAML parse error: ") + e.what();
        throw std::runtime_error("Failed to parse Bellhop default config: " + errorDetail);
    } catch (const std::exception& e) {
        errorDetail = std::string("Error: ") + e.what();
        throw std::runtime_error("Failed to load Bellhop default config: " + errorDetail);
    }
}

/**
 * @brief 解析 bellhopCases 数组配置
 * @param root 解析后的 JSON 根节点
 * @param context 运行上下文
 * @param errorDetail 错误详情
 * @return 是否解析成功
 */
bool BellhopAdapter::ParseBellhopCases(
    const nlohmann::json& root,
    BellhopRunContext& context,
    std::string& errorDetail) const {
    const auto& cases = root["bellhopCases"];
    for (const auto& caseConfig : cases) {
        if (!caseConfig.is_object()) {
            errorDetail = "each element in 'bellhopCases' must be an object";
            return false;
        }
        context.bellhopConfigs.push_back(caseConfig.dump());

        // 提取频率
        double freq = 0.0;
        try {
            freq = caseConfig.value("freq", 0.0);
        } catch (const nlohmann::json::exception&) {
            freq = 0.0;
        }
        context.bellhopFreqs.push_back(freq);
    }

    context.multiCase = true;
    return true;
}

/**
 * @brief 解析单个 bellhop 对象配置
 * @param root 解析后的 JSON 根节点
 * @param context 运行上下文
 * @param errorDetail 错误详情
 * @return 是否解析成功
 */
bool BellhopAdapter::ParseSingleBellhopConfig(
    const nlohmann::json& root,
    BellhopRunContext& context,
    std::string& /*errorDetail*/) const {
    const auto& bellhopConfig = root["bellhop"];
    context.bellhopConfigs.push_back(bellhopConfig.dump());

    // 提取频率
    double freq = 0.0;
    try {
        freq = bellhopConfig.value("freq", 0.0);
    } catch (const nlohmann::json::exception&) {
        freq = 0.0;
    }
    context.bellhopFreqs.push_back(freq);

    context.multiCase = false;
    return true;
}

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
bool BellhopAdapter::RunBellhopAndLoadTl(
    BellhopRunContext& context,
    std::string& errorDetail) const {
    // 确保输出目录存在
    std::error_code ec;
    std::filesystem::create_directories(context.outputDir, ec);
    if (ec) {
        errorDetail = "failed to create output directory for bellhop";
        return false;
    }

    if (context.bellhopConfigs.empty()) {
        errorDetail = "no bellhop configuration found in context";
        return false;
    }

    context.tlList.clear();
    const size_t caseCount = context.bellhopConfigs.size();

    // 遍历所有配置，依次执行 Bellhop
    for (size_t caseIndex = 0; caseIndex < caseCount; ++caseIndex) {
        const std::string& bellhopConfig = context.bellhopConfigs[caseIndex];

        // 为多 case 场景增加文件名后缀，避免覆盖
        std::string caseSuffix;
        if (caseCount > 1) {
            caseSuffix = "_c" + std::to_string(caseIndex);
        }

        // 保存 Bellhop 配置到文件
        const std::filesystem::path configPath =
            std::filesystem::path(context.outputDir) / (context.taskId + caseSuffix + "_bellhop.json");
        {
            std::ofstream configFile(configPath);
            if (!configFile.is_open()) {
                errorDetail = "failed to open bellhop config file";
                return false;
            }
            configFile << bellhopConfig;
            if (!configFile) {
                errorDetail = "failed to flush bellhop config file";
                return false;
            }
        }

        // 创建 bhc_interface 并加载配置
        bhc_interface iface;
        try {
            iface.from_json(configPath.string());
        } catch (const std::exception& e) {
            errorDetail = std::string("bhc_interface::from_json failed: ") + e.what();
            return false;
        } catch (...) {
            errorDetail = "bhc_interface::from_json failed with unknown exception";
            return false;
        }

        // 创建 ThreadPool 并设置到接口
        int numThreads = iface.getNumThreads();
        if (numThreads <= 0) {
            numThreads = 1;
        }

        ThreadPool* threadPoolPtr = nullptr;
        try {
            threadPoolPtr = new ThreadPool(static_cast<size_t>(numThreads));
            iface.setThreadPool(*threadPoolPtr);
        } catch (const std::exception& e) {
            delete threadPoolPtr;
            errorDetail = std::string("failed to create ThreadPool: ") + e.what();
            return false;
        } catch (...) {
            delete threadPoolPtr;
            errorDetail = "failed to create ThreadPool with unknown error";
            return false;
        }

        // 执行 Bellhop 计算
        bool runSuccess = false;
        try {
            iface.run();
            runSuccess = true;
        } catch (const std::exception& e) {
            errorDetail = std::string("bhc_interface::run failed: ") + e.what();
        } catch (...) {
            errorDetail = "bhc_interface::run failed with unknown exception";
        }

        // 清理 ThreadPool
        delete threadPoolPtr;
        threadPoolPtr = nullptr;

        if (!runSuccess) {
            return false;
        }

        // 导出结果到文件
        const std::filesystem::path basePath =
            std::filesystem::path(context.outputDir) / (context.taskId + caseSuffix);
        try {
            iface.export_result(basePath.string());
        } catch (const std::exception& e) {
            errorDetail = std::string("bhc_interface::export_result failed: ") + e.what();
            return false;
        } catch (...) {
            errorDetail = "bhc_interface::export_result failed with unknown exception";
            return false;
        }

        // 从 bellhop 参数中提取网格维度与坐标
        const auto& params = iface.getParams_const();
        const auto* pos = params.Pos;
        if (pos == nullptr) {
            errorDetail = "bellhop params.Pos is null";
            return false;
        }

        TlGrid grid;
        grid.ns = pos->NSz;
        grid.nz = pos->NRz_per_range;
        grid.nr = pos->NRr;

        if (grid.ns <= 0 || grid.nz <= 0 || grid.nr <= 0) {
            errorDetail = "invalid bellhop grid size";
            return false;
        }

        // 提取源深度坐标
        grid.sz.clear();
        grid.sz.reserve(grid.ns);
        for (int i = 0; i < grid.ns; ++i) {
            grid.sz.push_back(pos->Sz[i]);
        }

        // 提取接收深度坐标
        grid.rz.clear();
        grid.rz.reserve(grid.nz);
        for (int i = 0; i < grid.nz; ++i) {
            grid.rz.push_back(pos->Rz[i]);
        }

        // 提取接收距离坐标
        grid.rr.clear();
        grid.rr.reserve(grid.nr);
        for (int i = 0; i < grid.nr; ++i) {
            grid.rr.push_back(pos->Rr[i]);
        }

        // 从文件解析 TL 网格数据
        const std::filesystem::path tlPath(basePath.string() + "_tlt.txt");
        if (!ParseTlGridFromFile(tlPath, grid, grid.ns, grid.nz, grid.nr, errorDetail)) {
            return false;
        }

        // 保存频率信息
        if (caseIndex < context.bellhopFreqs.size()) {
            grid.freq = context.bellhopFreqs[caseIndex];
        }

        context.tlList.push_back(std::move(grid));
    }

    return true;
}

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
 * - 数据存储顺序：values[isz][irz][ir]
 */
bool BellhopAdapter::ParseTlGridFromFile(
    const std::filesystem::path& tlPath,
    TlGrid& grid,
    int ns,
    int nz,
    int nr,
    std::string& errorDetail) const {
    std::ifstream tlFile(tlPath);
    if (!tlFile.is_open()) {
        errorDetail = "failed to open bellhop tl file: " + tlPath.string();
        return false;
    }

    grid.values.clear();
    grid.values.reserve(static_cast<size_t>(ns) * nz * nr);

    // 按行读取 TL 数据，每行对应一个 (source_depth, receiver_depth) 组合
    std::string line;
    for (int isz = 0; isz < ns; ++isz) {
        for (int irz = 0; irz < nz; ++irz) {
            if (!std::getline(tlFile, line)) {
                errorDetail = "unexpected end of tl file";
                return false;
            }

            std::stringstream ss(line);
            std::string token;
            int ir = 0;
            while (std::getline(ss, token, ',')) {
                if (token.empty()) {
                    continue;
                }
                try {
                    double val = std::stod(token);
                    grid.values.push_back(val);
                } catch (const std::exception&) {
                    errorDetail = "invalid tl value in tl file";
                    return false;
                }
                ++ir;
            }

            if (ir != nr) {
                errorDetail = "tl file column count mismatch: expected " + std::to_string(nr)
                             + ", got " + std::to_string(ir);
                return false;
            }
        }
    }

    // 验证总数据量
    const auto expectedSize = static_cast<size_t>(ns) * nz * nr;
    if (grid.values.size() != expectedSize) {
        errorDetail = "tlValues size mismatch: expected " + std::to_string(expectedSize)
                     + ", got " + std::to_string(grid.values.size());
        return false;
    }

    return true;
}

// ==================== 结果导出 ====================

/**
 * @brief 导出执行结果到 JSON 文件
 * @param context 运行上下文
 * @return BellhopRunResult 导出结果
 *
 * 输出格式：
 * - 多 case 时输出 tlList 数组
 * - 单 case 时同时输出顶层 tl 字段（兼容旧结构）
 */
BellhopRunResult BellhopAdapter::ExportResult(const BellhopRunContext& context) const {
    std::error_code ec;
    std::filesystem::create_directories(context.outputDir, ec);
    if (ec) {
        return BellhopRunResult{false, 2003, "failed to create output directory", ""};
    }

    const std::filesystem::path outputPath =
        std::filesystem::path(context.outputDir) / ("bellhop_tl_" + context.taskId + ".json");

    std::ofstream outputFile(outputPath);
    if (!outputFile.is_open()) {
        return BellhopRunResult{false, 2003, "failed to open output file", ""};
    }

    // 构建结果 JSON
    nlohmann::json result = {
        {"taskId", context.taskId},
        {"caseName", context.caseName},
        {"status", "SUCCESS"}
    };

    if (!context.tlList.empty()) {
        // 构建 tlList 数组
        nlohmann::json tlList = nlohmann::json::array();
        for (const TlGrid& grid : context.tlList) {
            nlohmann::json entry = nlohmann::json::object();
            if (grid.freq != 0.0) {
                entry["freq"] = grid.freq;
            }
            entry["tl"] = ExportTlGridToJson(grid);
            tlList.push_back(entry);
        }
        result["tlList"] = tlList;

        // 单 case 时同时输出顶层 tl 字段（兼容旧结构）
        if (context.tlList.size() == 1) {
            result["tl"] = result["tlList"][0]["tl"];
        }
    } else {
        return BellhopRunResult{false, 2003, "no TL data to export", ""};
    }

    outputFile << result.dump(2);
    outputFile.close();

    if (!outputFile) {
        return BellhopRunResult{false, 2003, "failed to flush output file", ""};
    }

    return BellhopRunResult{true, 0, "OK", outputPath.string()};
}

/**
 * @brief 将 TL 网格转换为 JSON 格式
 * @param grid TL 网格
 * @return JSON 格式的网格数据
 *
 * 输出格式：
 * {
 *   "sz": [...],  // 源深度数组
 *   "rz": [...],  // 接收深度数组
 *   "rr": [...],  // 接收距离数组
 *   "values": [[[...], ...], ...]  // 三维 TL 值数组 [isz][irz][ir]
 * }
 */
nlohmann::json BellhopAdapter::ExportTlGridToJson(const TlGrid& grid) const {
    nlohmann::json tl = nlohmann::json::object();
    tl["sz"] = grid.sz;
    tl["rz"] = grid.rz;
    tl["rr"] = grid.rr;

    // 构建三维数组 values[isz][irz][ir]
    nlohmann::json values = nlohmann::json::array();
    if (grid.ns > 0 && grid.nz > 0 && grid.nr > 0 &&
        grid.values.size() == static_cast<size_t>(grid.ns) * grid.nz * grid.nr) {
        for (int isz = 0; isz < grid.ns; ++isz) {
            nlohmann::json plane = nlohmann::json::array();
            for (int irz = 0; irz < grid.nz; ++irz) {
                nlohmann::json row = nlohmann::json::array();
                for (int ir = 0; ir < grid.nr; ++ir) {
                    const size_t idx = static_cast<size_t>(isz) * grid.nz * grid.nr +
                                       static_cast<size_t>(irz) * grid.nr +
                                       static_cast<size_t>(ir);
                    row.push_back(grid.values[idx]);
                }
                plane.push_back(row);
            }
            values.push_back(plane);
        }
    }
    tl["values"] = values;

    return tl;
}

}  // namespace dcp
