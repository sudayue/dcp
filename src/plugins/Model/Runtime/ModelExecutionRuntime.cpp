/**
 * @file ModelExecutionRuntime.cpp
 * @brief 模型 ABI 调用、结果边界与并发容量控制实现
 */

#include "ModelExecutionRuntime.h"

#include <cstdint>
#include <cstdlib>
#include <exception>
#include <memory>
#include <string>
#include <utility>

#include "Log/Log.h"
#include "plugins/Model/Package/SharedLibraryHandle.h"
#include "plugins/sdk/DcpModelApi.h"

namespace dcp {

ModelExecutionRuntime::ModelExecutionRuntime(ModelExecutionCreateRequest request)
    : m_sharedLibrary(std::move(request.sharedLibrary)),
      m_maxPayloadBytes(request.maxPayloadBytes),
      m_maxResultBytes(request.maxResultBytes),
      m_maxConcurrency(request.maxConcurrency),
      m_maxQueueDepth(request.maxQueueDepth)
{
    m_function = m_sharedLibrary->GetSymbol();
    if (request.functionSignature == "dcp_model_api_v1") {
        m_abiKind = AbiKind::kModelApiV1;
    } else if (request.functionSignature == "cstr") {
        m_abiKind = AbiKind::kCstr;
    }
}

ModelExecutionRuntime::~ModelExecutionRuntime() = default;

ModelExecutionCreateResult ModelExecutionRuntime::Create(ModelExecutionCreateRequest request)
{
    if (request.sharedLibrary == nullptr || request.sharedLibrary->GetSymbol() == nullptr) {
        return {nullptr, "模型执行入口不能为空"};
    }
    if (request.maxPayloadBytes == 0 || request.maxResultBytes == 0 || request.maxConcurrency == 0 ||
        request.maxQueueDepth == 0) {
        return {nullptr, "模型执行容量限制必须大于 0"};
    }
    if (request.functionSignature != "string_ref" && request.functionSignature != "cstr" &&
        request.functionSignature != "dcp_model_api_v1") {
        return {nullptr, "不支持的模型 ABI: " + request.functionSignature};
    }

    auto runtime = std::unique_ptr<ModelExecutionRuntime>(new ModelExecutionRuntime(std::move(request)));
    if (runtime->m_abiKind == AbiKind::kCstr) {
        WARNLOG("模型使用已弃用 cstr ABI，请迁移到 dcp_model_api_v1");
    } else if (runtime->m_abiKind == AbiKind::kStringRef) {
        WARNLOG("模型使用已弃用 string_ref C++ ABI，请迁移到 dcp_model_api_v1");
    } else {
        const auto getApi = reinterpret_cast<DcpGetModelApiV1Function>(runtime->m_function);
        try {
            runtime->m_modelApi = getApi();
        } catch (...) {
            return {nullptr, "DcpModelApiV1 获取器越过 C ABI 抛出异常"};
        }
        if (runtime->m_modelApi == nullptr || runtime->m_modelApi->abi_version != DCP_MODEL_ABI_VERSION_1 ||
            runtime->m_modelApi->struct_size < sizeof(DcpModelApiV1) || runtime->m_modelApi->execute == nullptr ||
            runtime->m_modelApi->free_result == nullptr || runtime->m_modelApi->health_check == nullptr) {
            return {nullptr, "DcpModelApiV1 函数表无效或版本不兼容"};
        }
    }
    return {std::move(runtime), ""};
}

int ModelExecutionRuntime::Execute(const std::string& inputJson, std::string& outputJson)
{
    if (inputJson.size() > m_maxPayloadBytes) {
        return -3;
    }

    std::unique_lock<std::mutex> executionLock(m_executionMutex);
    if (m_activeExecutions >= m_maxConcurrency) {
        if (m_waitingExecutions >= m_maxQueueDepth) {
            return -2;
        }
        ++m_waitingExecutions;
        m_executionCondition.wait(executionLock, [this]() { return m_activeExecutions < m_maxConcurrency; });
        --m_waitingExecutions;
    }
    ++m_activeExecutions;
    executionLock.unlock();

    struct ExecutionGuard
    {
        ModelExecutionRuntime* runtime;
        ~ExecutionGuard()
        {
            std::lock_guard<std::mutex> lock(runtime->m_executionMutex);
            --runtime->m_activeExecutions;
            runtime->m_executionCondition.notify_one();
        }
    } executionGuard{this};

    try {
        if (m_abiKind == AbiKind::kModelApiV1) {
            std::uint8_t* rawOutput = nullptr;
            size_t outputSize = 0;
            const int returnCode = m_modelApi->execute(reinterpret_cast<const std::uint8_t*>(inputJson.data()),
                                                       inputJson.size(), &rawOutput, &outputSize);
            struct ModelApiOutputGuard
            {
                const DcpModelApiV1* modelApi;
                std::uint8_t* output;
                size_t outputSize;
                ~ModelApiOutputGuard()
                {
                    if (output != nullptr) {
                        try {
                            modelApi->free_result(output, outputSize);
                        } catch (const std::exception& error) {
                            ERRLOG("模型结果释放函数越过 C ABI 抛出异常: %s", error.what());
                        } catch (...) {
                            ERRLOG("模型结果释放函数越过 C ABI 抛出未知异常");
                        }
                    }
                }
            } outputGuard{m_modelApi, rawOutput, outputSize};
            if (outputSize > 0 && rawOutput == nullptr) {
                return -5;
            }
            if (outputSize > m_maxResultBytes) {
                return -4;
            }
            if (returnCode == 0 && rawOutput != nullptr) {
                outputJson.assign(reinterpret_cast<const char*>(rawOutput), outputSize);
            }
            return returnCode;
        }

        if (m_abiKind == AbiKind::kCstr) {
            char* rawOutput = nullptr;
            const int returnCode =
                reinterpret_cast<int (*)(const char*, char**)>(m_function)(inputJson.c_str(), &rawOutput);
            const std::unique_ptr<char, decltype(&std::free)> outputGuard(rawOutput, &std::free);
            if (rawOutput != nullptr && returnCode == 0) {
                outputJson.assign(rawOutput);
            }
            if (outputJson.size() > m_maxResultBytes) {
                outputJson.clear();
                return -4;
            }
            return returnCode;
        }

        const int returnCode =
            reinterpret_cast<int (*)(const std::string&, std::string&)>(m_function)(inputJson, outputJson);
        if (outputJson.size() > m_maxResultBytes) {
            outputJson.clear();
            return -4;
        }
        return returnCode;
    } catch (const std::exception& error) {
        ERRLOG("旧模型 ABI 抛出异常: %s", error.what());
        outputJson.clear();
        return -5;
    } catch (...) {
        ERRLOG("旧模型 ABI 抛出未知异常");
        outputJson.clear();
        return -5;
    }
}

bool ModelExecutionRuntime::IsHealthy() const
{
    if (m_abiKind != AbiKind::kModelApiV1) {
        return true;
    }
    try {
        return m_modelApi != nullptr && m_modelApi->health_check() == 0;
    } catch (const std::exception& error) {
        ERRLOG("模型健康检查异常: %s", error.what());
    } catch (...) {
        ERRLOG("模型健康检查发生未知异常");
    }
    return false;
}

}  // namespace dcp
