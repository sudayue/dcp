/**
 * @file ModelLoader.cpp
 * @brief 模型包解析、动态库加载与执行运行时的组合实现
 */

#include "ModelLoader.h"

#include <filesystem>
#include <string>
#include <utility>

#include "Log/Log.h"
#include "ModelExecutionRuntime.h"
#include "plugins/Model/Package/ModelPackageParser.h"
#include "plugins/Model/Package/SharedLibraryHandle.h"

namespace dcp {

ModelLoader::ModelLoader() = default;

ModelLoader::~ModelLoader() = default;

std::unique_ptr<ModelLoader> ModelLoader::Load(const std::string& modelDir)
{
    ModelPackageParseResult parseResult = ModelPackageParser::Parse(modelDir);
    if (!parseResult.IsSuccess()) {
        ERRLOG("模型信息解析失败: %s", parseResult.error.c_str());
        return nullptr;
    }
    ModelPackageDescriptor descriptor = std::move(*parseResult.descriptor);

    SharedLibraryLoadRequest libraryRequest;
    libraryRequest.packageLibraryDirectory = std::filesystem::path(modelDir) / "lib";
    libraryRequest.libraryName = descriptor.libraryName;
    libraryRequest.symbolName = descriptor.calculationFunctionName;
    SharedLibraryLoadResult libraryResult = SharedLibraryHandle::Load(libraryRequest);
    if (!libraryResult.IsSuccess()) {
        ERRLOG("%s", libraryResult.error.c_str());
        return nullptr;
    }

    ModelExecutionCreateRequest executionRequest;
    executionRequest.sharedLibrary = std::move(libraryResult.library);
    executionRequest.functionSignature = descriptor.calculationFunctionSignature;
    executionRequest.maxPayloadBytes = descriptor.maxPayloadBytes;
    executionRequest.maxResultBytes = descriptor.maxResultBytes;
    executionRequest.maxConcurrency = descriptor.maxConcurrency;
    executionRequest.maxQueueDepth = descriptor.maxQueueDepth;
    ModelExecutionCreateResult executionResult = ModelExecutionRuntime::Create(std::move(executionRequest));
    if (!executionResult.IsSuccess()) {
        ERRLOG("模型执行运行时创建失败: %s", executionResult.error.c_str());
        return nullptr;
    }

    auto loader = std::unique_ptr<ModelLoader>(new ModelLoader());
    loader->m_modelName = std::move(descriptor.modelName);
    loader->m_metadataDigest = std::move(descriptor.metadataDigest);
    loader->m_modelInfoJson = std::move(descriptor.modelInfoJson);
    loader->m_runtimeVersion = std::move(descriptor.runtimeVersion);
    loader->m_packageInfo = std::move(descriptor.packageInfo);
    loader->m_algorithms = std::move(descriptor.algorithms);
    loader->m_executionRuntime = std::move(executionResult.runtime);

    INFOLOG("模型加载完成: modelName=%s algorithms=%zu ABI=%s concurrency=%zu queue=%zu", loader->m_modelName.c_str(),
            loader->m_algorithms.size(), descriptor.calculationFunctionSignature.c_str(), loader->GetMaxConcurrency(),
            loader->GetMaxQueueDepth());
    return loader;
}

int ModelLoader::Execute(const std::string& inputJson, std::string& outputJson)
{
    return m_executionRuntime->Execute(inputJson, outputJson);
}

bool ModelLoader::IsHealthy() const
{
    return m_executionRuntime->IsHealthy();
}

size_t ModelLoader::GetMaxPayloadBytes() const
{
    return m_executionRuntime->GetMaxPayloadBytes();
}

size_t ModelLoader::GetMaxResultBytes() const
{
    return m_executionRuntime->GetMaxResultBytes();
}

size_t ModelLoader::GetMaxConcurrency() const
{
    return m_executionRuntime->GetMaxConcurrency();
}

size_t ModelLoader::GetMaxQueueDepth() const
{
    return m_executionRuntime->GetMaxQueueDepth();
}

}  // namespace dcp
