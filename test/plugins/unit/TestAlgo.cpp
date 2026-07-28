/**
 * @file TestAlgo.cpp
 * @brief 测试用极小算法 .so：实现 string_ref / cstr 两种调用约定的 calc 函数
 *
 * 仅供 dcp_model_loader_test 构建为 libtest_algo.so，作为 ModelLoader 加载的目标。
 */

#include <cstdlib>
#include <cstring>
#include <atomic>
#include <chrono>
#include <string>
#include <stdexcept>
#include <thread>

#include "plugins/sdk/DcpModelApi.h"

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

extern "C" int SolveThrowingStringRef(const std::string& /*input*/, std::string& /*output*/)
{
    throw std::runtime_error("测试算法异常");
}

namespace {

std::atomic<int> g_activeExecutions{0};
std::atomic<int> g_peakExecutions{0};

int ExecuteApiV1(const uint8_t* input, std::size_t inputSize, uint8_t** output, std::size_t* outputSize)
{
    const int active = g_activeExecutions.fetch_add(1) + 1;
    int peak = g_peakExecutions.load();
    while (active > peak && !g_peakExecutions.compare_exchange_weak(peak, active)) {
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    const std::string result = "{\"echo\":" + std::string(reinterpret_cast<const char*>(input), inputSize) + "}";
    auto* buffer = static_cast<uint8_t*>(std::malloc(result.size()));
    if (buffer == nullptr) {
        g_activeExecutions.fetch_sub(1);
        return -1;
    }
    std::memcpy(buffer, result.data(), result.size());
    *output = buffer;
    *outputSize = result.size();
    g_activeExecutions.fetch_sub(1);
    return 0;
}

void FreeApiV1Result(uint8_t* output, std::size_t /*outputSize*/)
{
    std::free(output);
}

void FreeThrowingApiV1Result(uint8_t* output, std::size_t /*outputSize*/)
{
    std::free(output);
    throw std::runtime_error("测试释放异常");
}

int HealthCheckApiV1()
{
    return 0;
}

const DcpModelApiV1 kValidApi = {DCP_MODEL_ABI_VERSION_1, sizeof(DcpModelApiV1), 0,
                                 &ExecuteApiV1,           &FreeApiV1Result,      &HealthCheckApiV1};
const DcpModelApiV1 kUnsupportedApi = {
    99, sizeof(DcpModelApiV1), 0, &ExecuteApiV1, &FreeApiV1Result, &HealthCheckApiV1};
const DcpModelApiV1 kIncompleteApi = {DCP_MODEL_ABI_VERSION_1, sizeof(DcpModelApiV1), 0, &ExecuteApiV1, nullptr,
                                      &HealthCheckApiV1};

int ExecuteTrackedApiV1(const uint8_t* /*input*/, std::size_t /*inputSize*/, uint8_t** output, std::size_t* outputSize)
{
    const int active = g_activeExecutions.fetch_add(1) + 1;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    const std::string result = std::to_string(active);
    auto* buffer = static_cast<uint8_t*>(std::malloc(result.size()));
    if (buffer == nullptr) {
        g_activeExecutions.fetch_sub(1);
        return -1;
    }
    std::memcpy(buffer, result.data(), result.size());
    *output = buffer;
    *outputSize = result.size();
    g_activeExecutions.fetch_sub(1);
    return 0;
}

const DcpModelApiV1 kTrackedApi = {DCP_MODEL_ABI_VERSION_1, sizeof(DcpModelApiV1), 0,
                                   &ExecuteTrackedApiV1,    &FreeApiV1Result,      &HealthCheckApiV1};
const DcpModelApiV1 kThrowingFreeApi = {DCP_MODEL_ABI_VERSION_1, sizeof(DcpModelApiV1),    0,
                                        &ExecuteApiV1,           &FreeThrowingApiV1Result, &HealthCheckApiV1};

}  // namespace

extern "C" const DcpModelApiV1* DcpGetModelApiV1()
{
    return &kValidApi;
}

extern "C" const DcpModelApiV1* GetUnsupportedModelApi()
{
    return &kUnsupportedApi;
}

extern "C" const DcpModelApiV1* GetIncompleteModelApi()
{
    return &kIncompleteApi;
}

extern "C" const DcpModelApiV1* GetTrackedModelApi()
{
    return &kTrackedApi;
}

extern "C" const DcpModelApiV1* GetThrowingFreeModelApi()
{
    return &kThrowingFreeApi;
}
