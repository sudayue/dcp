/**
 * @file TestAlgo.cpp
 * @brief 测试用极小算法 .so：实现 ModelExecutor 正式支持的 string_ref / cstr 调用约定
 *
 * 构建为 libtest_algo.so，供 ModelExecutor 与 ModelHost 测试加载。
 */

#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>

/// string_ref：int(const std::string&, std::string&)
extern "C" int SolveTestStringRef(const std::string& input, std::string& output)
{
    output = "{\"echo\":" + input + "}";
    return 0;
}

/// 用于验证 calc_function_name 确实按模型配置动态解析。
extern "C" int SolveAlternateStringRef(const std::string& input, std::string& output)
{
    output = "{\"alternate\":" + input + "}";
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
