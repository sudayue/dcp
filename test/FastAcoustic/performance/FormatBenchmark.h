#ifndef DCP_FAST_ACOUSTIC_PERFORMANCE_FORMAT_BENCHMARK_H
#define DCP_FAST_ACOUSTIC_PERFORMANCE_FORMAT_BENCHMARK_H

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <sys/resource.h>

namespace format_benchmark {
struct Data
{
    std::uint32_t depthCount = 3;
    std::uint32_t rangeCount = 5;
    bool multiple = false;
    std::vector<double> tl;
    std::vector<float> field;
    std::vector<double> sourceDepths{50};
    std::vector<double> depths;
    std::vector<double> ranges;
    std::vector<double> angles{30};
    std::vector<double> frequencies{1000};
    std::vector<double> weights{1};
};
struct Output
{
    std::vector<double> tl;
    std::vector<float> field;
};
inline Data MakeData(std::string_view name)
{
    Data data;
    if (name == "large" || name == "multiple") {
        data.depthCount = 512;
        data.rangeCount = 512;
    } else if (name != "small") {
        throw std::invalid_argument("需要 small、large 或 multiple 场景");
    }
    data.multiple = name == "multiple";
    const auto cells = static_cast<std::size_t>(data.depthCount) * data.rangeCount;
    data.tl.resize(cells);
    for (std::size_t i = 0; i < cells; ++i) {
        data.tl[i] = 80.0 + static_cast<double>(i % 1000) / 1000.0;
    }
    data.depths.resize(data.depthCount);
    data.ranges.resize(data.rangeCount);
    for (std::size_t i = 0; i < data.depths.size(); ++i)
        data.depths[i] = 10.0 + i;
    for (std::size_t i = 0; i < data.ranges.size(); ++i)
        data.ranges[i] = 100.0 + i;
    if (data.multiple) {
        data.field.resize(cells * 2);
        for (std::size_t i = 0; i < data.field.size(); ++i)
            data.field[i] = static_cast<float>(i % 100) / 100.0f;
    }
    return data;
}
inline std::string ContextJson(const Data& data)
{
    return "{\"RunType\":\"Coherent\",\"freq\":1000,\"RecvDepth\":{\"NRz\":" + std::to_string(data.depthCount) +
           "},\"RecvRange\":{\"NRr\":" + std::to_string(data.rangeCount) +
           "},\"ResultParts\":" + (data.multiple ? "[\"tl\",\"source_fields\",\"coordinates\"]}" : "[\"tl\"]}");
}
inline void KeepMemory(const void* address)
{
    // 阻止优化器消除最终载荷或回填；不把哈希扫描混入计时。
    asm volatile("" : : "g"(address) : "memory");
}
inline std::uint64_t Nanoseconds(std::chrono::steady_clock::time_point start)
{
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count()
    );
}
inline long PeakRssKiB()
{
    // VmHWM 属于当前 exec 后的地址空间，避免 fork 继承的 launcher 峰值污染小样本。
    std::ifstream status("/proc/self/status");
    std::string key;
    while (status >> key) {
        if (key == "VmHWM:") {
            long value = 0;
            status >> value;
            return value;
        }
        std::string remainder;
        std::getline(status, remainder);
    }
    throw std::runtime_error("无法读取当前进程 VmHWM");
}
inline void WriteSamples(const std::vector<std::uint64_t>& samples)
{
    std::cout << '[';
    bool first = true;
    for (const auto value : samples) {
        if (!first)
            std::cout << ',';
        first = false;
        std::cout << value;
    }
    std::cout << ']';
}
/** @brief 同一逻辑数值、检查及回填目标；构造数据在计时外，编码与解码分别记录。 */
template <typename TEncode, typename TDecode, typename TContext>
int Run(const Data& data, TEncode encode, TDecode decode, std::size_t iterations, TContext prepareContext)
{
    Output output;
    const auto cells = static_cast<std::size_t>(data.depthCount) * data.rangeCount;
    output.tl.resize(cells);
    output.field.resize(data.multiple ? cells * 2 : 0);
    prepareContext();
    auto bytes = encode();
    decode(bytes, output);
    for (std::size_t i = 0; i < output.tl.size(); ++i) {
        if (output.tl[i] != 80.0 + static_cast<double>(i % 1000) / 1000.0) {
            throw std::runtime_error("基准回填的TL数值不一致");
        }
    }
    for (std::size_t i = 0; i < output.field.size(); ++i) {
        if (output.field[i] != static_cast<float>(i % 100) / 100.0f) {
            throw std::runtime_error("基准回填的源场数值不一致");
        }
    }
    for (std::size_t i = 0; i < 16; ++i) {
        prepareContext();
        bytes = encode();
        decode(bytes, output);
    }
    std::vector<std::uint64_t> contextSamples, encodeSamples, decodeSamples, totalSamples;
    contextSamples.reserve(iterations);
    encodeSamples.reserve(iterations);
    decodeSamples.reserve(iterations);
    totalSamples.reserve(iterations);
    for (std::size_t i = 0; i < iterations; ++i) {
        const auto totalStarted = std::chrono::steady_clock::now();
        prepareContext();
        contextSamples.push_back(Nanoseconds(totalStarted));
        const auto encodeStarted = std::chrono::steady_clock::now();
        bytes = encode();
        KeepMemory(bytes.data());
        encodeSamples.push_back(Nanoseconds(encodeStarted));
        const auto decodeStarted = std::chrono::steady_clock::now();
        decode(bytes, output);
        KeepMemory(output.tl.data());
        KeepMemory(output.field.data());
        decodeSamples.push_back(Nanoseconds(decodeStarted));
        totalSamples.push_back(Nanoseconds(totalStarted));
    }
    rusage usage{};
    if (getrusage(RUSAGE_SELF, &usage) != 0)
        throw std::runtime_error("无法读取基准峰值 RSS");
    std::cout << "{\"bytes\":" << bytes.size() << ",\"logical_tl_bytes\":" << cells * sizeof(double)
              << ",\"logical_field_bytes\":" << output.field.size() * sizeof(float)
              << ",\"peak_rss_kib\":" << PeakRssKiB() << ",\"getrusage_peak_rss_kib\":" << usage.ru_maxrss
              << ",\"context_ns\":";
    WriteSamples(contextSamples);
    std::cout << ",\"encode_ns\":";
    WriteSamples(encodeSamples);
    std::cout << ",\"decode_ns\":";
    WriteSamples(decodeSamples);
    std::cout << ",\"total_ns\":";
    WriteSamples(totalSamples);
    std::cout << "}\n";
    return 0;
}
/** @brief 仅测多结果整理：旧数组复制为通用列，对照新固定目录与借用视图。 */
template <typename TPrepare, typename TInspect>
int RunPreparation(const Data& data, TPrepare prepare, TInspect inspect, std::size_t iterations)
{
    std::size_t bytes = 0;
    {
        const auto example = prepare();
        bytes = inspect(example);
    }
    for (std::size_t i = 0; i < 16; ++i) {
        const auto example = prepare();
        KeepMemory(&example);
    }
    std::vector<std::uint64_t> samples;
    samples.reserve(iterations);
    for (std::size_t i = 0; i < iterations; ++i) {
        const auto start = std::chrono::steady_clock::now();
        const auto result = prepare();
        KeepMemory(&result);
        samples.push_back(Nanoseconds(start));
    }
    const auto cells = static_cast<std::size_t>(data.depthCount) * data.rangeCount;
    std::cout << "{\"bytes\":" << bytes << ",\"logical_tl_bytes\":" << cells * sizeof(double)
              << ",\"logical_field_bytes\":" << cells * 2 * sizeof(float) << ",\"peak_rss_kib\":" << PeakRssKiB()
              << ",\"prepare_ns\":";
    WriteSamples(samples);
    std::cout << "}\n";
    return 0;
}
}  // namespace format_benchmark
#endif
