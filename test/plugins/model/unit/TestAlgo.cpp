/**
 * @file TestAlgo.cpp
 * @brief 测试用极小算法 .so：实现 ModelPlugin 正式支持的 string_ref / cstr 调用约定
 *
 * 构建为 libtest_algo.so，供 ModelPlugin 与 ModelHost 测试加载。
 */

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>

#include <unistd.h>

// 本库模拟无需重编的外部 C++17 包；string_ref 使用既有 libstdc++11 ABI。
static_assert(__cplusplus == 201703L, "Model 外部算法兼容夹具必须使用 C++17");
static_assert(_GLIBCXX_USE_CXX11_ABI == 1, "Model string_ref 夹具必须使用 libstdc++11 ABI");

/// string_ref：int(const std::string&, std::string&)
extern "C" int SolveTestStringRef(const std::string& input, std::string& output)
{
    output = "{\"echo\":" + input + "}";
    return 0;
}

/// 原样返回载荷，验证模型边界允许任意合法 JSON 输入和成功输出。
extern "C" int SolvePassthroughStringRef(const std::string& input, std::string& output)
{
    output = input;
    return 0;
}

/// string_ref：按输入 JSON 中的 sleep_ms 字段休眠后回显，供容量打满等故障 E2E 占用 Worker 并发槽位。
extern "C" int SolveSleepStringRef(const std::string& input, std::string& output)
{
    long long sleepMs = 500;
    const std::string key = "\"sleep_ms\"";
    const std::string::size_type keyPos = input.find(key);
    if (keyPos != std::string::npos) {
        const std::string::size_type colonPos = input.find(':', keyPos + key.size());
        if (colonPos != std::string::npos) {
            const long long parsed = std::strtoll(input.c_str() + colonPos + 1, nullptr, 10);
            if (parsed > 0) {
                sleepMs = parsed;
            }
        }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(sleepMs));
    output = "{\"echo\":" + input + "}";
    return 0;
}

/// 测试专用非协作计算：正文是 JSON 字符串路径，以文件信号证明进入算法并控制真实退出。
extern "C" int SolveGatedStringRef(const std::string& input, std::string& output)
{
    std::string path;
    std::istringstream encoded(input);
    if (!(encoded >> std::quoted(path)) || path.empty()) {
        return -1;
    }
    std::ofstream started(path + ".started");
    started << "已进入算法\n";
    started.close();
    std::cout << "受管计算进入\n" << std::flush;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
    while (!std::filesystem::exists(path + ".release")) {
        if (std::chrono::steady_clock::now() >= deadline) {
            return -1;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    output = "{\"echo\":" + input + "}";
    std::cout << "受管计算完成\n" << std::flush;
    return 0;
}

/// 用于验证 calc_function_name 确实按模型配置动态解析。
extern "C" int SolveAlternateStringRef(const std::string& input, std::string& output)
{
    output = "{\"alternate\":" + input + "}";
    return 0;
}

/// 主进程意外退出后仍保留同会话派生进程，验证监督恢复不能将主进程退出当作整代排空。
extern "C" int SolveSpawnDescendantStringRef(const std::string& input, std::string& output)
{
    std::string path;
    std::istringstream encoded(input);
    if (!(encoded >> std::quoted(path)) || path.empty()) {
        return -1;
    }
    const auto child = ::fork();
    if (child == 0) {
        // fork 后仅执行异步信号安全操作；不在继承的多线程 C++ 运行时中分配或加锁。
        if (::setpgid(0, 0) != 0) {
            ::_exit(126);
        }
        ::execl(
            "/bin/sh", "sh", "-c",
            "trap '' TERM; echo $$ > \"$1.child\"; while [ ! -e \"$1.release\" ]; do sleep 0.02; done", "sh",
            path.c_str(), static_cast<char*>(nullptr)
        );
        ::_exit(127);
    }
    if (child < 0) {
        return -1;
    }
    output = "{\"echo\":" + input + "}";
    return 0;
}

/// cstr：int(const char*, char**)，输出由 malloc 分配、调用方 free。
extern "C" int SolveTestCstr(const char* input, char** output)
{
    if (output == nullptr) {
        return -1;
    }
    const std::string result = "{\"echo\":" + std::string(input == nullptr ? "" : input) + "}";
    char* buffer = static_cast<char*>(std::malloc(result.size() + 1));
    if (buffer == nullptr) {
        *output = nullptr;
        return -1;
    }
    std::memcpy(buffer, result.data(), result.size());
    buffer[result.size()] = '\0';
    *output = buffer;
    return 0;
}

/// 声明非零成功码的模型，正文保持原有回显合同。
extern "C" int SolveNonzeroSuccessStringRef(const std::string& input, std::string& output)
{
    output = "{\"echo\":" + input + "}";
    return 200;
}

/// 非零成功码不改变 cstr 输出的分配和释放约定。
extern "C" int SolveNonzeroSuccessCstr(const char* input, char** output)
{
    const auto returnCode = SolveTestCstr(input, output);
    if (returnCode != 0) {
        return returnCode;
    }
    return 200;
}

extern "C" int SolveErrorStringRef(const std::string& /*input*/, std::string& /*output*/)
{
    return 17;
}

extern "C" int SolveLargeStringRef(const std::string& /*input*/, std::string& output)
{
    output.assign(128, 'x');
    return 0;
}

extern "C" int SolveThrowingStringRef(const std::string& /*input*/, std::string& /*output*/)
{
    throw std::runtime_error("测试算法异常");
}

/// 用原始输入构造异常文本，验证宿主有界截取诊断且保留原始字节。
extern "C" int SolveThrowingInputStringRef(const std::string& input, std::string& /*output*/)
{
    throw std::runtime_error(input);
}

/// cstr：成功返回空结果，验证适配层不会伪装为有效 JSON。
extern "C" int SolveNullCstr(const char* /*input*/, char** output)
{
    *output = nullptr;
    return 0;
}

/// cstr：错误返回码携带诊断，内存仍归调用方释放。
extern "C" int SolveErrorCstr(const char* /*input*/, char** output)
{
    *output = ::strdup("{\"diagnostic\":\"test\"}");
    return 17;
}

extern "C" int SolveLargeCstr(const char* /*input*/, char** output)
{
    *output = ::strdup(std::string(128, 'x').c_str());
    return 0;
}

/// 模拟已经写出结果指针后抛异常的 C++ 算法，供泄漏检查使用。
extern "C" int SolveAllocatedThrowingCstr(const char* /*input*/, char** output)
{
    *output = ::strdup("{\"diagnostic\":\"allocated\"}");
    throw std::runtime_error("分配输出后抛出异常");
}

/// 失败时原样输出输入，验证标准错误说明及不合法诊断的回退。
extern "C" int SolveDetailedErrorStringRef(const std::string& input, std::string& output)
{
    output = input;
    return 17;
}

extern "C" int SolveDetailedErrorCstr(const char* input, char** output)
{
    *output = ::strdup(input);
    return 17;
}
