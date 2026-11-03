// 合成原核快照的生产编码探针；只比较编码，不代表物理求解或 HTTP 端到端性能。
#include <algorithm>
#include <chrono>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "AcousticResultCodec.h"
#include "AcousticResultRequest.h"
#include "AcousticResultSerialization.h"
#include "FastAcoustic.h"
#include "ThreadPool.h"
#include "bhc_interface.h"

namespace {
namespace codec = dcp::fast_acoustic_result;
namespace acoustic = dcp::fast_acoustic_plugin;
using Clock = std::chrono::steady_clock;

nlohmann::json Input(const std::string& scenario)
{
    std::ifstream stream("test/FastAcoustic/reference/Request.json");
    if (!stream)
        throw std::runtime_error("无法打开声学请求夹具");
    auto input = nlohmann::json::parse(stream);
    const bool events = scenario == "events";
    input["RunType"] = events ? "CoherentReverb" : "Coherent";
    input["Angles"] = {{"Start", -45}, {"End", 45}, {"NumRays", 9}};
    input["RecvDepth"] = {{"Start", 20}, {"End", 80}, {"NRz", events ? 1 : 1024}};
    input["RecvRange"] = {{"Start", 100}, {"End", 900}, {"NRr", events ? 1 : 1024}};
    if (events)
        input["ResultParts"] = {"events"};
    else if (scenario == "multiple")
        input["ResultParts"] = {"tl", "source_fields", "coordinates"};
    else if (scenario == "tl")
        input["ResultParts"] = {"tl"};
    else
        throw std::invalid_argument("场景必须为 tl、events 或 multiple");
    return input;
}

void Prepare(bhc_interface& native, FastAcousticLocalResult& tl, const std::string& scenario)
{
    auto& params = native.getParams();
    auto& output = native.getOutput();
    const auto cells = static_cast<std::size_t>(params.Pos->NRr) * params.Pos->Rz.size();
    tl.NRr = static_cast<std::uint32_t>(params.Pos->NRr);
    tl.NRz = static_cast<std::uint32_t>(params.Pos->Rz.size());
    tl.NumThreads = 1;
    tl.TLout.resize(cells);
    for (std::size_t i = 0; i < cells; ++i)
        tl.TLout[i] = 40.0 + static_cast<double>(i % 1000) * .01;
    if (scenario == "multiple") {
        if (output.u_AllSources)
            throw std::runtime_error("合成快照预期源场尚未分配");
        // 原核析构负责释放；同一实际网格的连续源场，覆盖生产借用写出路径。
        output.u_AllSources = new std::complex<float>[cells];
        for (std::size_t i = 0; i < cells; ++i)
            output.u_AllSources[i] = {static_cast<float>(i % 100) * .01F, -.125F};
    }
    if (scenario == "events") {
        constexpr std::size_t kGroupCount = 128;
        constexpr std::size_t kRecordsPerGroup = 1024;
        output.allReverbEventsFromTL.resize(kGroupCount);
        for (std::size_t group = 0; group < kGroupCount; ++group) {
            auto& rows = output.allReverbEventsFromTL[group];
            rows.resize(kRecordsPerGroup);
            for (std::size_t i = 0; i < rows.size(); ++i) {
                auto& event = rows[i];
                event.rayId = static_cast<int>(group);
                event.eventIndex = static_cast<int>(i);
                event.frequencyHz = 1000;
                event.rangeM = static_cast<double>(i);
                event.depthM = 50;
                event.travelTimeS = static_cast<double>(i) * .001;
                event.source = ReverbEventSource::MODE_TL;
                event.ampBefore = .5;
                event.ampAfter = .25;
                event.cLocalMps = 1500;
            }
        }
    }
}
}  // namespace

int main(int argc, char** argv)
{
    try {
        if (argc != 4)
            throw std::invalid_argument("用法：EncodingBenchmark <tl|events|multiple> <迭代数> <首次正文输出路径>");
        const std::string scenario(argv[1]);
        const auto iterations = std::stoi(argv[2]);
        if (iterations < 20)
            throw std::invalid_argument("迭代数不得少于 20");
        ThreadPool pool(1);
        bhc_interface native(pool);
        const auto input = Input(scenario);
        native.from_json_value(input);
        const auto context = codec::ReadRequestContext(input);
        FastAcousticLocalResult tl;
        Prepare(native, tl, scenario);
        acoustic::AcousticExecutionOptions options;
        const auto encode = [&] { return acoustic::EncodeAcousticResult(native, context, &tl, options); };
        const auto expected = encode();
        static_cast<void>(codec::Decode(expected, context));
        {
            std::ofstream stream(argv[3], std::ios::binary);
            stream.write(expected.data(), static_cast<std::streamsize>(expected.size()));
            if (!stream)
                throw std::runtime_error("无法保存性能校核正文");
        }
        for (int i = 0; i < 12; ++i) {
            if (encode() != expected)
                throw std::runtime_error("预热编码正文发生变化");
        }
        std::vector<std::int64_t> samples;
        samples.reserve(iterations);
        for (int i = 0; i < iterations; ++i) {
            const auto begin = Clock::now();
            const auto bytes = encode();
            const auto end = Clock::now();
            samples.push_back(std::chrono::duration_cast<std::chrono::nanoseconds>(end - begin).count());
            if (bytes != expected)
                throw std::runtime_error("采样编码正文发生变化");
        }
        // VmHWM 只属于 exec 后的当前地址空间，避免 getrusage 继承启动器曾经使用的内存峰值。
        std::ifstream status("/proc/self/status");
        std::string line;
        std::uint64_t peakRssKib = 0;
        while (std::getline(status, line)) {
            if (line.starts_with("VmHWM:"))
                peakRssKib = std::stoull(line.substr(6));
        }
        if (peakRssKib == 0)
            throw std::runtime_error("无法读取当前地址空间的峰值常驻内存");
        auto ordered = samples;
        std::sort(ordered.begin(), ordered.end());
        std::cout << nlohmann::json{{"scenario", scenario},
                                   {"bytes", expected.size()},
                                   {"iterations", iterations},
                                   {"p50_ns", ordered[ordered.size() / 2]},
                                   {"p95_ns", ordered[ordered.size() * 95 / 100]},
                                   {"peak_rss_kib", peakRssKib},
                                   {"samples_ns", samples}}
                         .dump()
                  << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
