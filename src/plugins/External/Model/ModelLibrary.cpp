#include "ModelLibrary.h"

#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <elf.h>
#include <exception>
#include <fstream>
#include <limits>
#include <utility>

#include <dlfcn.h>

namespace dcp::plugin {
namespace {

using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;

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
    constexpr std::uint16_t kMachine = EM_X86_64;
#elif defined(__aarch64__)
    constexpr std::uint16_t kMachine = EM_AARCH64;
#else
#error "DCP Model 目前仅支持 x86_64 与 aarch64"
#endif
    const auto machine = static_cast<std::uint16_t>(header[18] | (static_cast<std::uint16_t>(header[19]) << 8));
    if (header[EI_CLASS] != ELFCLASS64 || header[EI_DATA] != ELFDATA2LSB || machine != kMachine) {
        error = "算法库架构不兼容: library_machine=" + std::to_string(machine) + " path=" + library.string();
        return false;
    }
    return true;
}

struct LibraryCloser
{
    void operator()(void* handle) const noexcept
    {
        if (handle != nullptr) {
            dlclose(handle);
        }
    }
};

}  // namespace

struct ModelLibrary::Impl
{
    std::unique_ptr<void, LibraryCloser> handle;
    void* function = nullptr;  // 借用 handle 中的导出符号。
    ModelAbi abi = ModelAbi::kStringRef;
};

ModelLibrary::ModelLibrary(std::unique_ptr<Impl> impl)
    : m_impl(std::move(impl))
{
}

ModelLibrary::~ModelLibrary() = default;

std::unique_ptr<ModelLibrary> ModelLibrary::Load(const ModelPackage& package, std::string& error)
{
    error.clear();
    if (!CheckArchitecture(package.libraryPath, error)) {
        return nullptr;
    }
    auto impl = std::make_unique<Impl>();
    impl->handle.reset(dlopen(package.libraryPath.c_str(), RTLD_NOW | RTLD_LOCAL));
    if (!impl->handle) {
        const char* details = dlerror();
        error = "dlopen 加载失败: " + std::string(details == nullptr ? "未知错误" : details);
        return nullptr;
    }
    dlerror();
    impl->function = dlsym(impl->handle.get(), package.functionName.c_str());
    const char* details = dlerror();
    if (details != nullptr || impl->function == nullptr) {
        error = "dlsym 查找函数失败: function=" + package.functionName;
        if (details != nullptr) {
            error.append(" error=").append(details);
        }
        return nullptr;
    }
    impl->abi = package.abi;
    return std::unique_ptr<ModelLibrary>(new ModelLibrary(std::move(impl)));
}

ExecutionOutcome ModelLibrary::Invoke(const std::string& input, std::size_t maxResultBytes) const
{
    if (maxResultBytes == 0 || maxResultBytes == std::numeric_limits<std::size_t>::max()) {
        return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "模型结果上限无效");
    }
    std::string output;
    int returnCode = 0;
    try {
        if (m_impl->abi == ModelAbi::kCstr) {
            if (input.find('\0') != std::string::npos) {
                return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "cstr 模型输入不能包含 NUL");
            }
            std::unique_ptr<char, decltype(&std::free)> outputOwner(nullptr, &std::free);
            char* deliveredOutput = nullptr;
            try {
                returnCode =
                    reinterpret_cast<int (*)(const char*, char**)>(m_impl->function)(input.c_str(), &deliveredOutput);
            } catch (...) {
                // 外部函数可能先写出 malloc 缓冲，再抛出异常；接管后再交给外层隔离。
                outputOwner.reset(deliveredOutput);
                throw;
            }
            outputOwner.reset(deliveredOutput);
            if (outputOwner) {
                const auto length = ::strnlen(outputOwner.get(), maxResultBytes + 1);
                if (length > maxResultBytes) {
                    return ExecutionOutcome::Failed(ExecutionCode::kExecutionFailed, "模型结果超过大小限制");
                }
                output.assign(outputOwner.get(), length);
            }
        } else {
            returnCode = reinterpret_cast<int (*)(const std::string&, std::string&)>(m_impl->function)(input, output);
        }
        if (output.size() > maxResultBytes) {
            return ExecutionOutcome::Failed(ExecutionCode::kExecutionFailed, "模型结果超过大小限制");
        }
    } catch (const std::exception&) {
        return ExecutionOutcome::Failed(ExecutionCode::kExecutionFailed, "模型执行异常");
    } catch (...) {
        return ExecutionOutcome::Failed(ExecutionCode::kExecutionFailed, "模型执行发生未知异常");
    }
    if (returnCode != 0) {
        return ExecutionOutcome::Failed(ExecutionCode::kExecutionFailed, "算法返回错误码 " + std::to_string(returnCode),
                                        std::move(output), returnCode);
    }
    if (output.empty()) {
        return ExecutionOutcome::Failed(ExecutionCode::kExecutionFailed, "模型返回空结果");
    }
    return ExecutionOutcome::Succeeded(std::move(output));
}

}  // namespace dcp::plugin
