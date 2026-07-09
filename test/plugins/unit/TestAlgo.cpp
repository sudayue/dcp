/**
 * @file TestAlgo.cpp
 * @brief 测试用极小算法 .so：实现 string_ref / cstr 两种调用约定的 calc 函数
 *
 * 仅供 dcp_model_loader_test 构建为 libtest_algo.so，作为 ModelLoader 加载的目标。
 */

#include <cstdlib>
#include <cstring>
#include <string>

/// string_ref 约定（默认）：int(const std::string&, std::string&)
extern "C" int SolveTestStringRef(const std::string& input, std::string& output)
{
    output = "{\"echo\":" + input + "}";
    return 0;
}

/// cstr 约定：int(const char*, char**)，输出为 malloc 的 C 字符串（调用方 free）
extern "C" int SolveTestCstr(const char* input, char** output)
{
    std::string s = "{\"echo\":" + std::string(input ? input : "") + "}";
    char* buf = static_cast<char*>(std::malloc(s.size() + 1));
    if (buf == nullptr) {
        *output = nullptr;
        return -1;
    }
    std::memcpy(buf, s.data(), s.size());
    buf[s.size()] = '\0';
    *output = buf;
    return 0;
}
