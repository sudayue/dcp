#include "CalculationCodec.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

#include <google/protobuf/io/coded_stream.h>
#include <google/protobuf/io/zero_copy_stream_impl_lite.h>

#include "SectionWireFields.h"
#include "acoustic_calculation_v1.pb.h"

namespace dcp::acoustic {
namespace {
constexpr std::size_t kMaxAxisPoints = 65536;
constexpr std::size_t kMaxCells = 2097152;
constexpr std::size_t kMaxSectionMetadataBytes = 32768;

void CheckText(std::string_view value, std::size_t maximum, bool required = true)
{
    if (value.size() > maximum || (required && value.empty())) {
        throw std::invalid_argument("完整声学结果的文本字段缺失或超限");
    }
}
void CheckFinite(const std::vector<double>& values)
{
    for (const auto value : values) {
        if (!std::isfinite(value)) {
            throw std::invalid_argument("完整声学结果包含非有限值");
        }
    }
}
void CheckAxis(const std::vector<double>& axis)
{
    if (axis.empty() || axis.size() > kMaxAxisPoints ||
        std::adjacent_find(axis.begin(), axis.end(), [](double left, double right) { return left >= right; }) !=
            axis.end()) {
        throw std::invalid_argument("完整声学结果的实际轴为空、无序或超限");
    }
    CheckFinite(axis);
}
std::uint32_t ModeValue(CalculationMode mode)
{
    switch (mode) {
        case CalculationMode::kSingle:
            return 0;
        case CalculationMode::kAct:
            return 1;
        case CalculationMode::kMix:
            return 2;
    }
    throw std::invalid_argument("完整声学结果的计算模式无效");
}
std::uint32_t RoleValue(SourceRole role)
{
    switch (role) {
        case SourceRole::kSingle:
            return 0;
        case SourceRole::kTransmit:
            return 1;
        case SourceRole::kReceive:
            return 2;
    }
    throw std::invalid_argument("完整声学结果的声源角色无效");
}
void WriteImplementation(const ImplementationInfo& input, v1::CalculationImplementation* output)
{
    CheckText(input.pluginId, 128);
    CheckText(input.version, 128);
    CheckText(input.packageDigest, 64);
    output->set_plugin_id(input.pluginId);
    output->set_version(input.version);
    output->set_package_digest(input.packageDigest);
}
v1::CalculationSection SectionMetadata(const TlSection& input, std::size_t roles)
{
    CheckAxis(input.rangeM);
    CheckAxis(input.depthM);
    if (input.depthM.size() > kMaxCells / input.rangeM.size() ||
        input.tlDb.size() != input.depthM.size() * input.rangeM.size() || input.sourceDepthsM.size() != roles ||
        input.effectiveParameters.size() != roles || !std::isfinite(input.bearingDeg) ||
        !std::isfinite(input.frequencyHz) || input.frequencyHz <= 0 || !std::isfinite(input.minTlDb) ||
        !std::isfinite(input.displayMinTlDb) || input.warnings.size() > 128) {
        throw std::invalid_argument("完整声学结果的维度、角色或物理标量无效");
    }
    CheckFinite(input.tlDb);
    CheckFinite(input.sourceDepthsM);
    CheckText(input.preparationRule, 256, false);
    v1::CalculationSection output;
    output.set_bearing_deg(input.bearingDeg);
    output.set_frequency_hz(input.frequencyHz);
    output.mutable_source_depths_m()->Add(input.sourceDepthsM.begin(), input.sourceDepthsM.end());
    output.set_min_tl_db(input.minTlDb);
    output.set_display_min_tl_db(input.displayMinTlDb);
    for (const auto& solver : input.effectiveParameters) {
        wire_fields::EncodeSolver(solver, output.add_effective_parameters());
    }
    wire_fields::EncodeProvenance(input.provenance, output.mutable_provenance());
    output.set_preparation_rule(input.preparationRule);
    for (const auto& warning : input.warnings) {
        CheckText(warning, 1024);
        output.add_warnings(warning);
    }
    if (output.ByteSizeLong() > kMaxSectionMetadataBytes) {
        throw std::invalid_argument("完整声学结果的断面元数据超限");
    }
    return output;
}
std::size_t PackedSize(const std::vector<double>& values)
{
    if (values.empty()) {
        return 0;
    }
    const auto bytes = static_cast<std::uint32_t>(values.size() * sizeof(double));
    return 1 + google::protobuf::io::CodedOutputStream::VarintSize32(bytes) + bytes;
}
void WritePacked(
    std::uint32_t field, const std::vector<double>& values, google::protobuf::io::CodedOutputStream& stream
)
{
    if (values.empty()) {
        return;
    }
    stream.WriteTag((field << 3) | 2);
    stream.WriteVarint32(static_cast<std::uint32_t>(values.size() * sizeof(double)));
    for (const auto value : values) {
        std::uint64_t bits = 0;
        static_assert(sizeof(bits) == sizeof(value), "protobuf double必须为64位");
        std::memcpy(&bits, &value, sizeof(bits));
        stream.WriteLittleEndian64(bits);
    }
}
}  // namespace

std::variant<std::string, CalculationCodecFailure> EncodeCalculationResult(
    const TlResult& result, std::size_t maximumBytes
)
{
    try {
        if (maximumBytes == 0 || maximumBytes > kMaxCalculationResultBytes || result.sections.empty() ||
            result.sections.size() > 1023) {
            throw std::invalid_argument("完整声学结果数量或发布预算无效");
        }
        CheckText(result.calculationId, 128);
        const auto mode = ModeValue(result.mode);
        const std::size_t roles = mode == 0 ? 1 : 2;
        if (result.executions.size() != result.sections.size() * roles || result.executions.size() > 1023) {
            throw std::invalid_argument("完整声学结果缺少逐角色实际执行回执");
        }
        v1::CalculationResult header;
        header.set_protocol_version(1);
        header.set_calculation_id(result.calculationId);
        header.set_mode(mode);
        WriteImplementation(result.implementation, header.mutable_implementation());
        for (std::size_t index = 0; index < result.executions.size(); ++index) {
            const auto& actual = result.executions[index];
            auto expectedRole = SourceRole::kSingle;
            if (roles == 2) {
                expectedRole = index % roles == 0 ? SourceRole::kTransmit : SourceRole::kReceive;
            }
            if (actual.sectionIndex != index / roles || actual.sourceRole != expectedRole) {
                throw std::invalid_argument("完整声学结果的实际回执与原索引不一致");
            }
            CheckText(actual.taskId, 256);
            CheckText(actual.operation, 128);
            CheckText(actual.pluginInstanceId, 128);
            auto* output = header.add_executions();
            output->set_section_index(actual.sectionIndex);
            output->set_source_role(RoleValue(actual.sourceRole));
            output->set_task_id(actual.taskId);
            WriteImplementation(actual.implementation, output->mutable_implementation());
            output->set_operation(actual.operation);
            output->set_plugin_instance_id(actual.pluginInstanceId);
        }
        std::vector<v1::CalculationSection> metadata;
        metadata.reserve(result.sections.size());
        std::vector<std::uint32_t> lengths;
        lengths.reserve(result.sections.size());
        auto total = header.ByteSizeLong();
        for (const auto& section : result.sections) {
            metadata.push_back(SectionMetadata(section, roles));
            const auto length = metadata.back().ByteSizeLong() + PackedSize(section.rangeM) +
                                PackedSize(section.depthM) + PackedSize(section.tlDb);
            // 单断面最多2M网格，length可安全表示为uint32；总额在每次增长前核对。
            const auto encodedLength = static_cast<std::uint32_t>(length);
            const auto framed = 1 + google::protobuf::io::CodedOutputStream::VarintSize32(encodedLength) + length;
            if (total > maximumBytes || framed > maximumBytes - total) {
                throw std::invalid_argument("完整声学结果超过发布字节预算");
            }
            total += framed;
            lengths.push_back(encodedLength);
        }
        std::string bytes(total, '\0');
        google::protobuf::io::ArrayOutputStream output(bytes.data(), static_cast<int>(bytes.size()));
        google::protobuf::io::CodedOutputStream stream(&output);
        if (!header.SerializeToCodedStream(&stream)) {
            throw std::runtime_error("完整声学结果头部编码失败");
        }
        for (std::size_t index = 0; index < result.sections.size(); ++index) {
            stream.WriteTag((5U << 3) | 2);
            stream.WriteVarint32(lengths[index]);
            if (!metadata[index].SerializeToCodedStream(&stream)) {
                throw std::runtime_error("完整声学结果元数据编码失败");
            }
            const auto& section = result.sections[index];
            WritePacked(4, section.rangeM, stream);
            WritePacked(5, section.depthM, stream);
            WritePacked(6, section.tlDb, stream);
        }
        stream.Trim();
        if (stream.HadError() || static_cast<std::size_t>(stream.ByteCount()) != bytes.size()) {
            throw std::runtime_error("完整声学结果写入长度不一致");
        }
        return bytes;
    } catch (const std::invalid_argument& failure) {
        return CalculationCodecFailure{failure.what()};
    } catch (const std::runtime_error& failure) {
        return CalculationCodecFailure{failure.what()};
    }
}
}  // namespace dcp::acoustic
