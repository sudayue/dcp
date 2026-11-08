// 冻结raw与当前生产CBOR的连续场/记录性能对照；不维护第二个CBOR编码器。
#include <utility>

#include "OtherSupport.h"

namespace cbor_probe {
inline std::size_t Width(std::uint64_t tag)
{
    return tag == 86 ? 8 : 4;
}
std::string EncodeOther(
    const bhc_interface& native, const std::vector<double>& tl, const std::string& scenario,
    const FastAcousticOutputOptions& options
)
{
    return EncodeProductionOther(native, tl, scenario, options.maxResultBytes, options.checkpoint);
}
View DecodeOther(std::string_view bytes, const std::string& scenario)
{
    return DecodeProductionOther(bytes, scenario);
}
struct Full
{
    std::vector<double> values;
    std::vector<std::uint32_t> meta;
};
inline double Number(const Numeric& v, std::size_t i)
{
    if (v.tag == 78)
        return Load<std::int32_t>(v.bytes, i * 4);
    if (v.tag == 85)
        return Load<float>(v.bytes, i * 4);
    return Load<double>(v.bytes, i * 8);
}
// 两侧连续数组使用同一局部视图、长度与初始化顺序，不让测试回填实现掩盖格式差异。
void AppendNumeric(std::vector<double>& values, Numeric number)
{
    const auto count = number.bytes.size() / Width(number.tag);
    const auto offset = values.size();
    values.resize(offset + count);
    for (std::size_t i = 0; i < count; ++i)
        values[offset + i] = Number(number, i);
}
template <std::size_t Index, bool ArrivalRecord>
double FixedColumn(const Block& block, std::size_t row)
{
    if constexpr (Index < 2)
        return Load<std::int32_t>(block.columns[Index].bytes, row * 4);
    else if constexpr (ArrivalRecord && Index < 8)
        return Load<float>(block.columns[Index].bytes, row * 4);
    else
        return Load<double>(block.columns[Index].bytes, row * 8);
}
template <bool ArrivalRecord, std::size_t... Index>
void CopyColumns(const Block& block, std::size_t row, double* destination, std::index_sequence<Index...>)
{
    ((destination[Index] = FixedColumn<Index, ArrivalRecord>(block, row)), ...);
}
Full Materialize(const View& view)
{
    Full full;
    full.meta = view.meta;
    std::size_t count = 0;
    for (const auto& a : view.arrays)
        count += a.bytes.size() / Width(a.tag);
    for (const auto& b : view.descriptors)
        count += b.count * b.columns.size();
    for (const auto& b : view.blocks)
        count += b.count * b.columns.size();
    full.values.reserve(count);
    for (const auto& array : view.arrays)
        AppendNumeric(full.values, array);
    std::size_t at = full.values.size();
    full.values.resize(count);
    for (const auto* blocks : {&view.descriptors, &view.blocks})
        for (const auto& b : *blocks)
            for (std::size_t i = 0; i < b.count; ++i) {
                if (b.columns.size() == 3)
                    CopyColumns<false>(b, i, full.values.data() + at, std::make_index_sequence<3>{});
                else if (b.columns.size() == 10)
                    CopyColumns<true>(b, i, full.values.data() + at, std::make_index_sequence<10>{});
                else
                    CopyColumns<false>(b, i, full.values.data() + at, std::make_index_sequence<15>{});
                at += b.columns.size();
            }
    for (auto ends : view.ends)
        for (std::size_t i = 0; i < ends.size(); i += 4)
            full.meta.push_back(Load<std::uint32_t>(ends, i));
    return full;
}
Full MaterializeRaw(const fast_acoustic_result::ResultView& view)
{
    using fast_acoustic_result::ResultKind;
    Full full;
    // 两侧都先统计目标数值总量，避免raw逐part扩容造成额外整向量复制。
    std::size_t values = 0;
    for (const auto& part : view.parts) {
        if (part.kind == ResultKind::kTl || part.kind == ResultKind::kSourceFields ||
            part.kind == ResultKind::kCoordinates) {
            values += part.values.size() / (part.kind == ResultKind::kSourceFields ? 4 : 8);
        } else {
            const bool arrival = part.kind == ResultKind::kArrivals;
            values += part.count * (arrival ? 10 : 15);
            if (!arrival)
                values += part.groupCount * 3;
        }
    }
    full.values.reserve(values);
    for (const auto& part : view.parts) {
        if (part.kind == ResultKind::kTl || part.kind == ResultKind::kSourceFields ||
            part.kind == ResultKind::kCoordinates) {
            if (part.kind == ResultKind::kTl) {
                full.meta.push_back(view.context.depthCount);
                full.meta.push_back(view.context.rangeCount);
            }
            if (part.kind == ResultKind::kSourceFields)
                full.meta.insert(
                    full.meta.end(),
                    {part.frequencyCount, part.sourceCount, view.context.depthCount, view.context.rangeCount, 2}
                );
            if (part.kind == ResultKind::kCoordinates)
                full.meta.insert(full.meta.end(), part.coordinateCounts.begin(), part.coordinateCounts.end());
            AppendNumeric(full.values, {part.kind == ResultKind::kSourceFields ? 85U : 86U, part.values});
        } else {
            bool arrival = part.kind == ResultKind::kArrivals;
            full.meta.push_back(part.sourceCount);
            if (arrival) {
                full.meta.push_back(view.context.depthCount);
                full.meta.push_back(view.context.rangeCount);
            } else {
                full.meta.push_back(part.groupCount);
                for (std::size_t i = 0; i < part.groupCount; ++i) {
                    full.values.push_back(Load<std::int32_t>(part.descriptors, i * 16));
                    full.values.push_back(Load<std::int32_t>(part.descriptors, i * 16 + 4));
                    full.values.push_back(Load<double>(part.descriptors, i * 16 + 8));
                }
            }
            auto old = full.values.size();
            auto fields = arrival ? 10 : 15;
            full.values.resize(old + part.count * fields);
            for (std::size_t i = 0; i < part.count; ++i)
                for (int j = 0; j < fields; ++j) {
                    std::size_t base = i * (arrival ? 48 : 112);
                    double value;
                    if (j < 2)
                        value = Load<std::int32_t>(part.values, base + j * 4);
                    else if (arrival && j < 8)
                        value = Load<float>(part.values, base + 8 + (j - 2) * 4);
                    else
                        value = Load<double>(part.values, base + (arrival ? 32 : 8) + (j - (arrival ? 8 : 2)) * 8);
                    full.values[old + i * fields + j] = value;
                }
            for (std::size_t i = 0; i < part.ends.size(); i += 4)
                full.meta.push_back(Load<std::uint32_t>(part.ends, i));
        }
    }
    return full;
}
void Equal(const Full& a, const Full& b)
{
    Require(a.meta == b.meta && a.values.size() == b.values.size(), "回填维度/分组/数值数量不一致");
    for (std::size_t i = 0; i < a.values.size(); ++i)
        Require(Same(a.values[i], b.values[i]), "回填科学值不一致");
}
}  // namespace cbor_probe

namespace cbor_probe {
using Clock = std::chrono::steady_clock;
[[gnu::noinline]] void Keep(const void* p)
{
    asm volatile("" : : "g"(p) : "memory");
}
std::uint64_t Peak()
{
    std::ifstream f("/proc/self/status");
    std::string s;
    while (std::getline(f, s))
        if (s.find("VmHWM:") == 0)
            return std::stoull(s.substr(6));
    throw std::runtime_error("无法读取VmHWM");
}
nlohmann::json Request(const std::string& scenario, std::size_t count)
{
    std::ifstream f("test/FastAcoustic/reference/Request.json");
    auto input = nlohmann::json::parse(f);
    input["NumThreads"] = 1;
    input["RunType"] = scenario == "rays" ? "Ray" : (scenario == "arrivals" ? "Arrivals" : "Coherent");
    std::uint32_t depth = 1, range = 129;
    if (scenario == "tl" || scenario == "multiple") {
        depth = count == 15 ? 3 : (count >= 1024 * 1024 ? 1024 : 1);
        Require(count > 0 && count % depth == 0, "连续场大小不支持");
        range = count / depth;
    }
    input["RecvDepth"] = {{"Start", 20}, {"End", 80}, {"NRz", depth}};
    input["RecvRange"] = {{"Start", 100}, {"End", 100 + range * 10}, {"NRr", range}};
    input["Angles"] = {{"Start", -20}, {"End", 20}, {"NumRays", 129}};
    if (scenario == "multiple")
        input["ResultParts"] = {"tl", "source_fields", "coordinates"};
    else
        input["ResultParts"] = {scenario};
    return input;
}
void Prepare(bhc_interface& n, std::vector<double>& tl, const std::string& scenario, std::size_t count)
{
    auto& o = n.getOutput();
    if (scenario == "tl" || scenario == "multiple") {
        tl.resize(count);
        for (std::size_t i = 0; i < count; ++i)
            tl[i] = i % 97 == 0 ? -0.0 : 40.0 + static_cast<double>(i % 1000) * .03125;
        if (scenario == "multiple") {
            o.u_AllSources = new std::complex<float>[count];
            for (std::size_t i = 0; i < count; ++i)
                o.u_AllSources[i] = {static_cast<float>(i % 71) * .03125F, -.125F};
        }
    } else if (scenario == "rays") {
        auto& info = o.rayInfo;
        info.NRays = 129;
        info.RayPointCount = count;
        info.MaxPointsPerRay = (count + 126) / 127;
        info.rayResult = new RayResult[129];
        info.RayMem = new Ray2DPoint[count];
        std::size_t offset = 0;
        for (int group = 0; group < 129; ++group) {
            auto k =
                group == 0 || group == 128 ? 0 : count / 127 + (static_cast<std::size_t>(group) <= count % 127 ? 1 : 0);
            info.rayResult[group].Nsteps = k;
            info.rayResult[group].Ray = info.RayMem + offset;
            info.rayResult[group].SrcDeclAngle = -20. + group * .25;
            for (std::size_t j = 0; j < k; ++j) {
                auto i = offset + j;
                auto& v = info.RayMem[i];
                v.NumTopBnc = i % 5;
                v.NumBotBnc = i % 7;
                v.x = {static_cast<double>(i), 50.};
                v.t = {.001, -.0001};
                v.p = {.5, .75};
                v.q = {-0.0, -.25};
                v.c = 1500.;
                v.Amp = .5;
                v.Phase = .125;
                v.tau = {i * .001, -.0};
            }
            offset += k;
        }
    } else {
        auto& info = o.arrInfo;
        info.NArr = VectorXi::Zero(129);
        info.MaxNArr = std::max<std::size_t>(1, (count + 126) / 127);
        info.MaxNPerSource = VectorXi::Constant(1, info.MaxNArr);
        info.Arr = new Arrival[static_cast<std::size_t>(129) * info.MaxNArr];
        std::size_t offset = 0;
        for (int group = 1; group < 128; ++group) {
            auto k = count / 127 + (static_cast<std::size_t>(group) <= count % 127 ? 1 : 0);
            info.NArr(group) = k;
            for (std::size_t j = 0; j < k; ++j) {
                auto& a = info.Arr[static_cast<std::size_t>(group) * info.MaxNArr + j];
                auto i = offset + j;
                a.NTopBnc = i % 5;
                a.NBotBnc = i % 7;
                a.SrcDeclAngle = -20.F + static_cast<float>(i % 53) * .125F;
                a.SrcAzimAngle = -.0F;
                a.RcvrDeclAngle = -15.F + static_cast<float>(i % 47) * .125F;
                a.RcvrAzimAngle = .0F;
                a.A = .5F;
                a.Phase = .125F;
                a.delay = {i * .001, i % 71 == 0 ? -0.0 : -.125};
            }
            offset += k;
        }
    }
}
std::string ReadFile(const char* name)
{
    std::ifstream f(name, std::ios::binary);
    Require(bool(f), "缺少参考正文");
    return {std::istreambuf_iterator<char>(f), {}};
}
void FailureCases(
    const bhc_interface& native, const std::vector<double>& tl, const std::string& scenario, const std::string& body
)
{
    for (auto bad : {body.substr(0, body.size() - 1), body + std::string(1, '\0')}) {
        bool failed = false;
        try {
            DecodeOther(bad, scenario);
        } catch (const std::exception&) {
            failed = true;
        }
        Require(failed, "损坏CBOR未拒绝");
    }
    FastAcousticOutputOptions option;
    option.maxResultBytes = body.size();
    Require(EncodeOther(native, tl, scenario, option) == body, "精确额度失败");
    --option.maxResultBytes;
    bool failed = false;
    try {
        EncodeOther(native, tl, scenario, option);
    } catch (const std::length_error&) {
        failed = true;
    }
    Require(failed, "少一字节额度未拒绝");
    struct Stop
    {
    };
    for (int at : {1, 10, 30}) {
        int calls = 0;
        option = {};
        option.checkpoint = [&] {
            if (++calls == at)
                throw Stop{};
        };
        failed = false;
        try {
            EncodeOther(native, tl, scenario, option);
        } catch (const Stop&) {
            failed = true;
        }
        if (calls >= at)
            Require(failed, "停止异常未原样重抛");
    }
    Require(EncodeOther(native, tl, scenario, {}) == body, "停止后恢复失败");
}
}  // namespace cbor_probe
int main(int argc, char** argv)
{
    using namespace cbor_probe;
    try {
        Require(argc == 10, "参数：场景 raw或cbor 操作 规模 样本数 预热数 输出前缀 raw参考 CBOR参考");
        const std::string scenario = argv[1], backend = argv[2], operation = argv[3], prefix = argv[7];
        auto count = std::stoull(argv[4]);
        const auto samples = std::stoi(argv[5]), warmup = std::stoi(argv[6]);
        Require(scenario == "tl" || scenario == "multiple" || scenario == "rays" || scenario == "arrivals", "场景错误");
        Require(backend == "raw" || backend == "cbor", "编码器错误");
        Require(
            operation == "fixture" || operation == "encode" || operation == "view" || operation == "full" ||
                operation == "decode",
            "操作错误"
        );
        Require(samples > 0 && warmup >= 0 && count <= 4 * 1024 * 1024, "参数范围错误");
        auto input = Request(scenario, count);
        auto context = fast_acoustic_result::ReadRequestContext(input);
        ThreadPool pool(1);
        std::unique_ptr<bhc_interface> native;
        std::vector<double> tl;
        if (operation != "decode") {
            native = std::make_unique<bhc_interface>(pool);
            native->from_json_value(input);
            Prepare(*native, tl, scenario, count);
        }
        FastAcousticOutputOptions options;
        options.checkpoint = [] {};
        auto encode = [&] {
            if (backend == "cbor")
                return EncodeOther(*native, tl, scenario, options);
            return EncodeFastAcousticResult(*native, context, tl, options);
        };
        if (operation == "fixture") {
            auto raw = EncodeFastAcousticResult(*native, context, tl, options),
                 cbor = EncodeOther(*native, tl, scenario, options);
            Equal(MaterializeRaw(fast_acoustic_result::Decode(raw, context)), Materialize(DecodeOther(cbor, scenario)));
            const auto actualCount = fast_acoustic_result::Decode(raw, context).parts.front().count;
            Require(actualCount == count, "实际结果规模与请求不一致");
            FailureCases(*native, tl, scenario, cbor);
            std::ofstream f(argv[8], std::ios::binary);
            f.write(raw.data(), raw.size());
            std::ofstream c(argv[9], std::ios::binary);
            c.write(cbor.data(), cbor.size());
            std::cout << nlohmann::json({{"scenario", scenario},
                                         {"size", count},
                                         {"raw_bytes", raw.size()},
                                         {"cbor_bytes", cbor.size()},
                                         {"science_equal", true},
                                         {"actual_count", actualCount}}
                         ).dump()
                      << '\n';
            return 0;
        }
        const auto reference = ReadFile(argv[8]);
        const auto actualCount = fast_acoustic_result::Decode(reference, context).parts.front().count;
        Require(actualCount == count, "参考正文实际规模与请求不一致");
        auto expected = MaterializeRaw(fast_acoustic_result::Decode(reference, context));
        auto encoded = operation == "decode" ? ReadFile(backend == "raw" ? argv[8] : argv[9]) : encode();
        if (backend == "cbor")
            Equal(expected, Materialize(DecodeOther(encoded, scenario)));
        else
            Equal(expected, MaterializeRaw(fast_acoustic_result::Decode(encoded, context)));
        std::vector<double> timings;
        timings.reserve(samples);
        for (int i = -warmup; i < samples; ++i) {
            auto begin = Clock::now();
            auto owned = operation == "decode" ? std::string() : encode();
            const auto& bytes = operation == "decode" ? encoded : owned;
            Full full;
            if (operation != "encode") {
                if (backend == "cbor") {
                    auto view = DecodeOther(bytes, scenario);
                    if (operation != "view")
                        full = Materialize(view);
                    Keep(&view);
                } else {
                    auto view = fast_acoustic_result::Decode(bytes, context);
                    if (operation != "view")
                        full = MaterializeRaw(view);
                    Keep(&view);
                }
            }
            Keep(bytes.data());
            Keep(full.values.data());
            Keep(full.meta.data());
            auto end = Clock::now();
            if (i >= 0)
                timings.push_back(std::chrono::duration<double, std::micro>(end - begin).count());
        }
        auto sorted = timings;
        std::sort(sorted.begin(), sorted.end());
        auto report = nlohmann::json{
            {"scenario", scenario},
            {"size", count},
            {"actual_count", actualCount},
            {"backend", backend},
            {"operation", operation},
            {"body_bytes", encoded.size()},
            {"p50_us", sorted[sorted.size() / 2]},
            {"p95_us", sorted[(sorted.size() * 95 + 99) / 100 - 1]},
            {"vmhwm_kib", Peak()},
            {"samples_us", timings}
        };
        std::ofstream f(prefix + ".json");
        f << report.dump(2) << '\n';
        std::cout << report.dump() << '\n';
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
