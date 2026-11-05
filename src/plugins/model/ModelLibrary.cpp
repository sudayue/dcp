
#include "ModelLibrary.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <elf.h>
#include <exception>
#include <fstream>
#include <limits>
#include <utility>

#include <dlfcn.h>
#include <nlohmann/json.hpp>

#include "infra/log/Log.h"

namespace dcp::plugin {
namespace {

using execution_contract::ExecutionCode;

bool CheckArchitecture(const std::filesystem::path& library, std::string& error)
{
    std::ifstream stream(library, std::ios::binary);
    std::array<unsigned char, sizeof(Elf64_Ehdr)> header{};
    stream.read(reinterpret_cast<char*>(header.data()), static_cast<std::streamsize>(header.size()));
    if (!stream || header[EI_MAG0] != ELFMAG0 || header[EI_MAG1] != ELFMAG1 || header[EI_MAG2] != ELFMAG2 ||
        header[EI_MAG3] != ELFMAG3) {
        error = "算法库不是完整 ELF 文件: " + library.string();
        return false;
    }
#if defined(__x86_64__)
    constexpr std::uint16_t kExpectedMachine = EM_X86_64;
#elif defined(__aarch64__)
    constexpr std::uint16_t kExpectedMachine = EM_AARCH64;
#else
#error "DCP Model 目前仅支持 x86_64 与 aarch64"
#endif
    // ELF64 的 e_machine 为小端 uint16；按字节读取，避免未对齐结构体转换。
    constexpr auto kMachineOffset = offsetof(Elf64_Ehdr, e_machine);
    const auto machineLowByte = static_cast<std::uint16_t>(header[kMachineOffset]);
    const auto machineHighByte = static_cast<std::uint16_t>(header[kMachineOffset + 1]);
    const auto machine = static_cast<std::uint16_t>(machineLowByte | (machineHighByte << 8));
    if (header[EI_CLASS] != ELFCLASS64 || header[EI_DATA] != ELFDATA2LSB || machine != kExpectedMachine) {
        error = "算法库架构不兼容: library_machine=" + std::to_string(machine) + " path=" + library.string();
        return false;
    }
    return true;
}

}  // namespace

void ModelLibrary::LibraryCloser::operator()(void* handle) const noexcept
{
    if (handle != nullptr) {
        dlclose(handle);
    }
}

ModelLibrary::ModelLibrary(std::unique_ptr<void, LibraryCloser> handle, void* function, ModelAbi abi, int successCode)
    : m_handle(std::move(handle))
    , m_function(function)
    , m_abi(abi)
    , m_successCode(successCode)
{
}

ModelLibrary::~ModelLibrary() = default;

std::unique_ptr<ModelLibrary> ModelLibrary::Load(const ModelPackage& package, std::string& error)
{
    error.clear();
    if (!CheckArchitecture(package.libraryPath, error)) {
        return nullptr;
    }
    std::unique_ptr<void, LibraryCloser> handle(dlopen(package.libraryPath.c_str(), RTLD_NOW | RTLD_LOCAL));
    if (!handle) {
        const char* details = dlerror();
        error = "dlopen 加载失败: " + std::string(details == nullptr ? "未知错误" : details);
        return nullptr;
    }
    dlerror();
    auto* function = dlsym(handle.get(), package.functionName.c_str());
    const char* details = dlerror();
    if (details != nullptr || function == nullptr) {
        error = "dlsym 查找函数失败: function=" + package.functionName;
        if (details != nullptr) {
            error.append(" error=").append(details);
        }
        return nullptr;
    }
    return std::unique_ptr<ModelLibrary>(new ModelLibrary(std::move(handle), function, package.abi, package.successCode)
    );
}

ExecutorOutcome ModelLibrary::Invoke(const std::string& input, std::size_t maxResultSize) const
{
    if (maxResultSize == 0 || maxResultSize == std::numeric_limits<std::size_t>::max()) {
        return ExecutorOutcome::Failed(ExecutionCode::kInvalidArgument, "模型结果上限无效");
    }
    std::string output;
    int returnCode = 0;
    try {
        if (m_abi == ModelAbi::kCstr) {
            if (input.find('\0') != std::string::npos) {
                return ExecutorOutcome::Failed(ExecutionCode::kInvalidArgument, "cstr 模型输入不能包含 NUL");
            }
            std::unique_ptr<char, decltype(&std::free)> outputOwner(nullptr, &std::free);
            char* deliveredOutput = nullptr;
            try {
                returnCode =
                    reinterpret_cast<int (*)(const char*, char**)>(m_function)(input.c_str(), &deliveredOutput);
            } catch (...) {
                // 外部函数可能先写出 malloc 缓冲，再抛出异常；接管后再交给外层隔离。
                outputOwner.reset(deliveredOutput);
                throw;
            }
            outputOwner.reset(deliveredOutput);
            if (outputOwner) {
                const auto length = ::strnlen(outputOwner.get(), maxResultSize + 1);
                if (length > maxResultSize) {
                    WARNLOG(
                        "模型结果超过大小限制：return_code=%d success_code=%d result_bytes_at_least=%zu "
                        "limit_bytes=%zu",
                        returnCode, m_successCode, length, maxResultSize
                    );
                    return ExecutorOutcome::Failed(ExecutionCode::kExecutionFailed, "模型结果超过大小限制");
                }
                output.assign(outputOwner.get(), length);
            }
        } else {
            returnCode = reinterpret_cast<int (*)(const std::string&, std::string&)>(m_function)(input, output);
        }
        if (output.size() > maxResultSize) {
            WARNLOG(
                "模型结果超过大小限制：return_code=%d success_code=%d result_bytes=%zu limit_bytes=%zu", returnCode,
                m_successCode, output.size(), maxResultSize
            );
            return ExecutorOutcome::Failed(ExecutionCode::kExecutionFailed, "模型结果超过大小限制");
        }
    } catch (const std::exception& error) {
        // 在复制前限制扫描长度，避免为超长外部异常文本再分配整份诊断。
        const auto* diagnostics = error.what();
        return ExecutorOutcome::Failed(
            ExecutionCode::kExecutionFailed, "模型执行异常", std::string(diagnostics, ::strnlen(diagnostics, 4096))
        );
    } catch (...) {
        return ExecutorOutcome::Failed(ExecutionCode::kExecutionFailed, "模型执行发生未知异常");
    }
    INFOLOG(
        "模型导出函数返回：return_code=%d success_code=%d result_bytes=%zu", returnCode, m_successCode, output.size()
    );
    if (returnCode != m_successCode) {
        auto message = "返回值 " + std::to_string(returnCode);
        // 原算法三项错误信息合并为说明，正文错误码不覆盖函数返回值或 DCP 公开错误码。
        const auto details = nlohmann::json::parse(output, nullptr, false);
        if (details.is_object()) {
            const auto errorCode = details.find("error_code");
            if (errorCode != details.end() && errorCode->is_number_integer()) {
                message += ", 错误码 " + errorCode->dump();
            }
            const auto found = details.find("error_message");
            if (found != details.end() && found->is_string()) {
                const auto& errorMessage = found->get_ref<const std::string&>();
                if (!errorMessage.empty()) {
                    // 最终消息仍由框架统一限制为 4096 字节，HTTP 编码边界处理截断 UTF-8。
                    message += ", 错误信息: " + errorMessage.substr(0, 4096);
                }
            }
        }
        return ExecutorOutcome::Failed(
            ExecutionCode::kExecutionFailed, std::move(message), std::move(output), returnCode
        );
    }
    if (output.empty()) {
        return ExecutorOutcome::Failed(ExecutionCode::kExecutionFailed, "模型返回空结果");
    }
    return ExecutorOutcome::Succeeded(std::move(output));
}

}  // namespace dcp::plugin
