// 隔离性能对照：CBOR调用C++17生产输出，C++20消费者与冻结raw回填同一目标。
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <exception>
#include <fstream>
#include <functional>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include <nlohmann/json.hpp>

#include "AcousticResultCodec.h"
#include "AcousticResultRequest.h"
#include "FastAcoustic.h"
#include "FastAcousticInternal.h"
#include "ProductionBridge.h"
#include "ThreadPool.h"
#include "bhc_interface.h"
#include "src/algorithm/boundry.h"
namespace cbor_probe {
constexpr std::size_t kBlockSize = 4096;
inline void Require(bool value, const char* message)
{
    if (!value)
        throw std::invalid_argument(message);
}
template <class T>
T Load(std::string_view bytes, std::size_t offset)
{
    T value;
    std::memcpy(&value, bytes.data() + offset, sizeof(T));
    return value;
}
template <class T>
bool Same(T a, T b)
{
    if constexpr (std::is_floating_point_v<T>) {
        if (std::isnan(a) && std::isnan(b))
            return true;
        return a == b && std::signbit(a) == std::signbit(b);
    } else
        return a == b;
}
#include "EventFields.h"
std::string EncodeCbor(const bhc_interface& native, const FastAcousticOutputOptions& options)
{
    return EncodeProductionEvent(native, options.maxResultBytes, options.checkpoint);
}
EventView DecodeCbor(std::string_view bytes)
{
    return DecodeProductionEvent(bytes);
}
struct FullResult
{
    std::vector<EventRow> rows;
    std::vector<std::uint32_t> ends;
};
FullResult MaterializeCbor(const EventView& view)
{
    FullResult result;
    result.rows.resize(view.count);
    std::size_t offset = 0;
    for (const auto& block : view.blocks)
        for (std::size_t i = 0; i < block.count; ++i)
            result.rows[offset++] = ColumnRow(block.columns, i);
    for (auto chunk : view.ends)
        for (std::size_t i = 0; i < chunk.size(); i += 4)
            result.ends.push_back(Load<std::uint32_t>(chunk, i));
    return result;
}
FullResult MaterializeRaw(const fast_acoustic_result::ResultView& view)
{
    const auto* part = view.Find(fast_acoustic_result::ResultKind::kEvents);
    Require(part, "raw事件结果缺失");
    FullResult result;
    result.rows.resize(part->count);
    for (std::size_t i = 0; i < part->count; ++i)
        result.rows[i] = RawRow(part->values, i);
    for (std::size_t i = 0; i < part->ends.size(); i += 4)
        result.ends.push_back(Load<std::uint32_t>(part->ends, i));
    return result;
}
void Equal(const FullResult& a, const FullResult& b)
{
    Require(a.ends == b.ends && a.rows.size() == b.rows.size(), "回填分组或记录数不同");
    for (std::size_t i = 0; i < a.rows.size(); ++i)
        Require(EqualRows(a.rows[i], b.rows[i]), "回填科学值不同");
}
using Clock = std::chrono::steady_clock;
}  // namespace cbor_probe

namespace cbor_probe {
[[gnu::noinline]] void Keep(const void* data)
{
    asm volatile("" : : "g"(data) : "memory");
}
std::uint64_t PeakRss()
{
    std::ifstream status("/proc/self/status");
    std::string line;
    while (std::getline(status, line))
        if (line.find("VmHWM:") == 0)
            return std::stoull(line.substr(6));
    throw std::runtime_error("无法读取VmHWM");
}
void Prepare(bhc_interface& native, std::size_t count)
{
    auto& groups = native.getOutput().allReverbEventsFromTL;
    groups.resize(129);
    std::size_t global = 0;
    for (std::size_t group = 1; group < 128; ++group) {
        const auto n = count / 127 + (group <= count % 127 ? 1 : 0);
        groups[group].resize(n);
        for (auto& event : groups[group]) {
            SeedEvent(event, global++);
            event.rayId = group;
            event.sourceIndex = 0;
        }
    }
}
void CheckFailures(const bhc_interface& native, const std::string& body)
{
    for (auto damaged : {body.substr(0, body.size() - 1), body + std::string(1, '\0')}) {
        bool rejected = false;
        try {
            DecodeCbor(damaged);
        } catch (const std::exception&) {
            rejected = true;
        }
        Require(rejected, "CBOR损坏正文未拒绝");
    }
    auto bad = body;
    bad[bad.find("acoustic_cbor_v1")] = 'X';
    bool rejected = false;
    try {
        DecodeCbor(bad);
    } catch (const std::exception&) {
        rejected = true;
    }
    Require(rejected, "CBOR错误profile未拒绝");
    auto view = DecodeCbor(body);
    if (!view.blocks.empty()) {
        bad = body;
        const auto key = bad.find("rayId");
        Require(key != std::string::npos, "测试列不存在");
        bad[key + 6] = 70;
        rejected = false;
        try {
            DecodeCbor(bad);
        } catch (const std::exception&) {
            rejected = true;
        }
        Require(rejected, "CBOR错误列标签未拒绝");
    }
    FastAcousticOutputOptions limit;
    limit.maxResultBytes = body.size();
    Require(EncodeCbor(native, limit) == body, "精确额度编码失败");
    --limit.maxResultBytes;
    rejected = false;
    try {
        EncodeCbor(native, limit);
    } catch (const std::length_error&) {
        rejected = true;
    }
    Require(rejected, "少一字节额度未拒绝");
    struct Stop
    {
    };
    for (int stopAt : {1, 30, 100}) {
        int checkpoints = 0;
        FastAcousticOutputOptions options;
        options.checkpoint = [&] {
            if (++checkpoints == stopAt)
                throw Stop{};
        };
        rejected = false;
        try {
            EncodeCbor(native, options);
        } catch (const Stop&) {
            rejected = true;
        }
        if (checkpoints >= stopAt)
            Require(rejected, "CBOR回调异常未原样传播");
    }
    Require(EncodeCbor(native, {}) == body, "CBOR编码失败后未恢复");
}
}  // namespace cbor_probe
int main(int argc, char** argv)
{
    using namespace cbor_probe;
    try {
        Require(argc == 9, "参数：raw或cbor 操作 记录数 采样数 预热数 输出前缀 raw参考 CBOR参考");
        const std::string backend = argv[1], operation = argv[2], prefix = argv[6];
        const auto count = std::stoull(argv[3]);
        const int samples = std::stoi(argv[4]), warmup = std::stoi(argv[5]);
        Require(backend == "raw" || backend == "cbor", "编码器名称错误");
        Require(
            operation == "fixture" || operation == "encode" || operation == "view" || operation == "full" ||
                operation == "decode",
            "操作名称错误"
        );
        Require(samples > 0 && warmup >= 0 && count <= 256 * 1024 * 1024 / 270, "探针参数超出范围");
        std::ifstream inputFile("test/FastAcoustic/reference/Request.json");
        auto input = nlohmann::json::parse(inputFile);
        input["RunType"] = "CoherentReverb";
        input["NumThreads"] = 1;
        input["Angles"]["NumRays"] = 129;
        input["RecvDepth"] = {{"Start", 50}, {"End", 50}, {"NRz", 1}};
        input["RecvRange"] = {{"Start", 500}, {"End", 500}, {"NRr", 1}};
        input["ResultParts"] = {"events"};
        auto context = fast_acoustic_result::ReadRequestContext(input);
        ThreadPool pool(1);
        std::unique_ptr<bhc_interface> native;
        if (operation != "decode") {
            native = std::make_unique<bhc_interface>(pool);
            native->from_json_value(input);
            Prepare(*native, count);
        }
        std::vector<double> tl;
        FastAcousticOutputOptions options;
        options.checkpoint = [] {};
        auto encode = [&] {
            if (backend == "cbor")
                return EncodeCbor(*native, options);
            return EncodeFastAcousticResult(*native, context, tl, options);
        };
        const std::string referencePath = argv[7];
        if (operation == "fixture") {
            auto bytes = EncodeFastAcousticResult(*native, context, tl, options);
            std::ofstream f(referencePath, std::ios::binary);
            f.write(bytes.data(), bytes.size());
            auto cbor = EncodeCbor(*native, options);
            Equal(MaterializeRaw(fast_acoustic_result::Decode(bytes, context)), MaterializeCbor(DecodeCbor(cbor)));
            CheckFailures(*native, cbor);
            std::ofstream c(prefix + ".cbor", std::ios::binary);
            c.write(cbor.data(), cbor.size());
            std::cout << nlohmann::json({{"records", count},
                                         {"raw_bytes", bytes.size()},
                                         {"cbor_bytes", cbor.size()},
                                         {"science_equal", true}}
                         ).dump()
                      << '\n';
            return 0;
        }
        std::ifstream referenceFile(referencePath, std::ios::binary);
        Require(bool(referenceFile), "基线正文不存在");
        const std::string reference((std::istreambuf_iterator<char>(referenceFile)), {});
        auto expected = MaterializeRaw(fast_acoustic_result::Decode(reference, context));
        std::string encoded;
        if (operation == "decode") {
            std::ifstream bodyFile(backend == "raw" ? argv[7] : argv[8], std::ios::binary);
            Require(bool(bodyFile), "待解码参考正文不存在");
            encoded.assign(std::istreambuf_iterator<char>(bodyFile), {});
        } else {
            encoded = encode();
        }
        if (backend == "cbor")
            Equal(expected, MaterializeCbor(DecodeCbor(encoded)));
        else
            Equal(expected, MaterializeRaw(fast_acoustic_result::Decode(encoded, context)));
        Require(expected.rows.size() == count, "基线记录数量不匹配");
        std::vector<double> timings;
        timings.reserve(samples);
        for (int i = -warmup; i < samples; ++i) {
            const auto start = Clock::now();
            auto body = operation == "decode" ? std::string() : encode();
            const auto& bytes = operation == "decode" ? encoded : body;
            FullResult full;
            if (operation != "encode") {
                if (backend == "cbor") {
                    auto view = DecodeCbor(bytes);
                    if (operation != "view")
                        full = MaterializeCbor(view);
                    Keep(&view);
                } else {
                    auto view = fast_acoustic_result::Decode(bytes, context);
                    if (operation != "view")
                        full = MaterializeRaw(view);
                    Keep(&view);
                }
            }
            Keep(bytes.data());
            Keep(full.rows.data());
            Keep(full.ends.data());
            const auto end = Clock::now();
            if (i >= 0)
                timings.push_back(std::chrono::duration<double, std::micro>(end - start).count());
        }
        auto ordered = timings;
        std::sort(ordered.begin(), ordered.end());
        nlohmann::json report = {
            {"backend", backend},
            {"operation", operation},
            {"records", count},
            {"body_bytes", encoded.size()},
            {"event_row_bytes", sizeof(EventRow)},
            {"p50_us", ordered[ordered.size() / 2]},
            {"p95_us", ordered[(ordered.size() * 95 + 99) / 100 - 1]},
            {"vmhwm_kib", PeakRss()},
            {"samples_us", timings}
        };
        std::ofstream output(prefix + ".json");
        output << report.dump(2) << '\n';
        std::cout << report.dump() << '\n';
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
