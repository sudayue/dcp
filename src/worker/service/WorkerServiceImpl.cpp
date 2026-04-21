/**
 * @file WorkerServiceImpl.cpp
 * @brief Worker 端 RPC 服务实现文件
 *
 * 实现 WorkerService 接口，处理 Master 下发的作业执行请求。
 * ExecuteJob 将 ExecuteJobRequest.payload(Any) 透传到 PluginExecuteRequest.payload(Any)，
 * 调用 PluginRuntime::Execute 后将 PluginExecuteResponse.result(Any) 中的 AlgorithmResult
 * 转换并打包到 ExecuteJobResponse.result(Any)。
 */

#include "WorkerServiceImpl.h"

#include <filesystem>
#include <fstream>

#include <brpc/closure_guard.h>
#include "utils/log.h"

namespace dcp {
namespace {

// 单个结果文件大小上限（32MB），防止 OOM
constexpr size_t kMaxResultFileSize = 32 * 1024 * 1024;

bool ReadResultFile(const std::filesystem::path& path, std::string* data) {
    std::error_code ec;
    auto fileSize = std::filesystem::file_size(path, ec);
    if (ec || fileSize > kMaxResultFileSize) {
        return false;
    }
    std::ifstream input(path, std::ios::binary);
    if (!input.is_open()) {
        return false;
    }
    try {
        data->resize(static_cast<size_t>(fileSize));
        input.read(data->data(), static_cast<std::streamsize>(fileSize));
    } catch (...) {
        return false;
    }
    return input || input.eof();
}

bool IsPathWithinDirectory(const std::filesystem::path& file,
                           const std::filesystem::path& directory) {
    auto fileIt = file.begin();
    auto dirIt = directory.begin();
    for (; dirIt != directory.end(); ++dirIt, ++fileIt) {
        if (fileIt == file.end() || *fileIt != *dirIt) {
            return false;
        }
    }
    return true;
}

/**
 * @brief 异常安全地获取规范路径
 *
 * weakly_canonical 在路径不存在时可能抛异常，用 error_code 版本替代。
 */
std::filesystem::path SafeCanonical(const std::filesystem::path& p) {
    std::error_code ec;
    auto result = std::filesystem::weakly_canonical(p, ec);
    if (ec) {
        return p;
    }
    return result;
}

}  // namespace

/**
 * @brief 构造函数实现
 *
 * 初始化成员变量，记录创建日志。
 */
WorkerServiceImpl::WorkerServiceImpl(PluginRuntime* pluginRuntime, const std::string& outputDir)
    : m_pluginRuntime(pluginRuntime), m_outputDir(outputDir) {
    INFOLOG("WorkerServiceImpl created");
}

/**
 * @brief 析构函数实现
 *
 * 使用默认析构，成员变量均为非拥有指针，无需手动释放。
 */
WorkerServiceImpl::~WorkerServiceImpl() = default;

/**
 * @brief 执行作业
 *
 * 作业执行流程：
 * 1. 使用 ClosureGuard 确保 done 回调在方法返回时被调用
 * 2. 检查 PluginRuntime 是否已初始化
 * 3. 按 algorithm 查找插件，未找到返回 404
 * 4. 将 ExecuteJobRequest.payload(Any) 透传到 PluginExecuteRequest.payload(Any)
 * 5. 调用 PluginRuntime::Execute 获取 PluginExecuteResponse
 * 6. 从 PluginExecuteResponse.result(Any) 解包 AlgorithmResult
 * 7. 对 FILE_REF 类型读取文件内容，构造完整的 AlgorithmResult
 * 8. 将 AlgorithmResult 打包到 ExecuteJobResponse.result(Any)
 *
 * @param controller RPC 控制器（未使用）
 * @param request 作业执行请求
 * @param response 作业执行响应
 * @param done 异步回调
 *
 * @note ClosureGuard 在析构时自动调用 done，确保 RPC 完成
 */
void WorkerServiceImpl::ExecuteJob(google::protobuf::RpcController* controller,
                                   const dcp::v1::ExecuteJobRequest* request,
                                   dcp::v1::ExecuteJobResponse* response,
                                   google::protobuf::Closure* done) {
    (void)controller;
    brpc::ClosureGuard guard(done);

    if (m_pluginRuntime == nullptr) {
        ERRLOG("PluginRuntime not initialized");
        response->set_code(500);
        response->set_message("plugin runtime not initialized");
        return;
    }

    const std::string& algorithm = request->algorithm();
    if (!m_pluginRuntime->HasAlgorithm(algorithm)) {
        ERRLOG("Unknown algorithm: %s", algorithm.c_str());
        response->set_code(404);
        response->set_message("unknown algorithm: " + algorithm);
        return;
    }

    const std::filesystem::path jobOutputDir = std::filesystem::path(m_outputDir) / request->job_id();
    std::error_code ec;
    std::filesystem::create_directories(jobOutputDir, ec);
    if (ec) {
        response->set_code(500);
        response->set_message("failed to create output dir");
        return;
    }

    // 构造 PluginExecuteRequest：透传 payload(Any) 和上下文参数
    dcp::plugin::v1::PluginExecuteRequest execRequest;
    execRequest.set_request_id(request->job_id());
    execRequest.set_algorithm(algorithm);
    execRequest.mutable_payload()->CopyFrom(request->payload());
    execRequest.set_output_dir(jobOutputDir.string());

    dcp::plugin::v1::PluginExecuteResponse execResponse;
    if (!m_pluginRuntime->Execute(&execRequest, &execResponse)) {
        ERRLOG("Plugin transport failed: algorithm=%s, msg=%s",
               algorithm.c_str(), execResponse.message().c_str());
        response->set_code(execResponse.code() == 0 ? 500 : execResponse.code());
        response->set_message(execResponse.message().empty() ? "plugin runtime unavailable" : execResponse.message());
        return;
    }

    if (execResponse.code() != 0) {
        ERRLOG("Plugin returned business error: algorithm=%s, code=%d, msg=%s",
               algorithm.c_str(), execResponse.code(), execResponse.message().c_str());
        response->set_code(execResponse.code());
        response->set_message(execResponse.message());
        return;
    }

    // 从 PluginExecuteResponse.result(Any) 解包 AlgorithmResult
    dcp::plugin::v1::AlgorithmResult algoResult;
    if (!execResponse.result().Is<dcp::plugin::v1::AlgorithmResult>()) {
        response->set_code(500);
        response->set_message("plugin result is not AlgorithmResult");
        return;
    }
    execResponse.result().UnpackTo(&algoResult);

    // 根据结果类型处理
    switch (algoResult.result_type()) {
        case dcp::plugin::v1::AlgorithmResult::RESULT_TYPE_FILE_REF: {
            if (algoResult.result_path().empty() || algoResult.result_filename().empty()) {
                response->set_code(500);
                response->set_message("plugin file result missing path or filename");
                return;
            }

            const auto canonicalOutputDir = SafeCanonical(jobOutputDir);
            const auto canonicalResultPath = SafeCanonical(algoResult.result_path());
            std::error_code fileEc;
            if (!IsPathWithinDirectory(canonicalResultPath, canonicalOutputDir) ||
                !std::filesystem::is_regular_file(canonicalResultPath, fileEc) || fileEc) {
                response->set_code(500);
                response->set_message("plugin file result is outside allowed output dir");
                return;
            }
            // 读取文件内容到 result_data
            std::string fileData;
            if (!ReadResultFile(canonicalResultPath, &fileData)) {
                response->set_code(500);
                response->set_message("failed to read plugin file result");
                return;
            }
            // 构造含文件内容的 AlgorithmResult 打包到响应
            dcp::plugin::v1::AlgorithmResult responseResult;
            responseResult.set_result_type(dcp::plugin::v1::AlgorithmResult::RESULT_TYPE_FILE_REF);
            responseResult.set_result_filename(algoResult.result_filename());
            responseResult.set_result_data(fileData);
            response->mutable_result()->PackFrom(responseResult);
            break;
        }
        case dcp::plugin::v1::AlgorithmResult::RESULT_TYPE_JSON:
        case dcp::plugin::v1::AlgorithmResult::RESULT_TYPE_TEXT: {
            // JSON/TEXT 结果直接透传
            response->mutable_result()->PackFrom(algoResult);
            break;
        }
        default: {
            response->set_code(500);
            response->set_message("unsupported plugin result_type");
            return;
        }
    }

    response->set_code(0);
    response->set_message(execResponse.message().empty() ? "ok" : execResponse.message());
}

}  // namespace dcp
