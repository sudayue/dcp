/**
 * @file BellhopCompute.cpp
 * @brief Bellhop 算法计算核心实现
 *
 * 将 bhc_interface 调用链封装为单一入口，供分布式插件进程和
 * 单机模式 AlgorithmRegistry 注册共用，消除两处重复实现。
 */

#include "BellhopCompute.h"

#include <filesystem>
#include <memory>
#include <string>

#include "bhc_interface.h"
#include "ThreadPool.h"
#include "utils/uuid.h"

namespace dcp {

int RunBellhopCompute(const std::string& payloadJson,
                      const std::string& outputDir,
                      std::string* outputPath,
                      std::string* outputFilename) {
    const std::string runId = generate_uuid_v4();

    // 创建输出目录
    std::error_code ec;
    std::filesystem::create_directories(outputDir, ec);
    if (ec) {
        return -2;
    }

    // 解析 JSON 载荷
    bhc_interface iface;
    try {
        iface.from_json_string(payloadJson);
    } catch (...) {
        return -3;
    }

    // 配置线程池
    int numThreads = iface.getNumThreads();
    if (numThreads <= 0) {
        numThreads = 1;
    }

    std::unique_ptr<ThreadPool> pool;
    try {
        pool = std::make_unique<ThreadPool>(static_cast<size_t>(numThreads));
        iface.setThreadPool(*pool);
    } catch (...) {
        return -4;
    }

    // 执行计算
    bool runOk = false;
    try {
        iface.run();
        runOk = true;
    } catch (...) {
    }

    pool.reset();
    if (!runOk) {
        return -5;
    }

    // 导出结果
    const std::filesystem::path basePath =
        std::filesystem::path(outputDir) / runId;
    try {
        iface.export_result(basePath.string());
    } catch (...) {
        return -6;
    }

    // 验证输出文件
    const std::filesystem::path tlPath(basePath.string() + "_tlt.txt");
    if (!std::filesystem::is_regular_file(tlPath)) {
        return -9;
    }

    *outputPath = tlPath.string();
    *outputFilename = tlPath.filename().string();
    return 0;
}

}  // namespace dcp
