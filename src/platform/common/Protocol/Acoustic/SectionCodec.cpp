#include "SectionCodec.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <new>
#include <stdexcept>
#include <utility>

#include <google/protobuf/descriptor.h>
#include <google/protobuf/io/coded_stream.h>
#include <google/protobuf/wire_format_lite.h>

#include "acoustic_section_v1.pb.h"

namespace dcp::acoustic {
namespace {
namespace wire = dcp::acoustic::v1;
constexpr std::size_t kMaxAxisPoints = 65536;
constexpr std::size_t kMaxProvenanceRecords = 64;
constexpr std::size_t kMaxWarnings = 16;

void CheckText(std::string_view value, std::size_t maximum, bool required = true)
{
    if ((required && value.empty()) || value.size() > maximum ||
        std::any_of(value.begin(), value.end(), [](unsigned char c) { return c < 32 || c == 127; })) {
        throw std::invalid_argument("声场业务文本为空、过长或包含控制字符");
    }
}
void CheckFinite(const std::vector<double>& values, std::size_t maximum)
{
    if (values.size() > maximum ||
        !std::all_of(values.begin(), values.end(), [](double value) { return std::isfinite(value); })) {
        throw std::invalid_argument("声场数组超限或包含非有限值");
    }
}
void CheckWarnings(const std::vector<std::string>& warnings)
{
    if (warnings.size() > kMaxWarnings) {
        throw std::invalid_argument("声场修正告警数量超限");
    }
    for (const auto& warning : warnings) {
        CheckText(warning, 256);
    }
}
std::vector<std::string> ReadWarnings(const google::protobuf::RepeatedPtrField<std::string>& input)
{
    if (static_cast<std::size_t>(input.size()) > kMaxWarnings) {
        throw std::invalid_argument("声场修正告警数量超限");
    }
    std::vector<std::string> warnings(input.begin(), input.end());
    CheckWarnings(warnings);
    return warnings;
}
std::size_t ReadSize(std::uint64_t value, std::size_t maximum)
{
    if (value > maximum) {
        throw std::invalid_argument("声场数量超出支持上限");
    }
    return static_cast<std::size_t>(value);
}
template <class TEnum>
TEnum ReadEnum(std::uint32_t value, std::uint32_t count)
{
    if (value >= count) {
        throw std::invalid_argument("声场枚举超出 v1 定义范围");
    }
    return static_cast<TEnum>(value);
}
void CheckIdentity(const SectionIdentity& value, double frequencyHz, double sourceDepthM)
{
    CheckText(value.calculationId, 128);
    CheckText(value.taskId, 128);
    ReadEnum<SourceRole>(static_cast<std::uint32_t>(value.sourceRole), 3);
    if (!std::isfinite(value.bearingDeg) || !std::isfinite(frequencyHz) || !std::isfinite(sourceDepthM) ||
        value.sectionIndex >= kMaxAxisPoints) {
        throw std::invalid_argument("断面关联字段或物理标量无效");
    }
}
void WriteIdentity(const SectionIdentity& value, double frequencyHz, double sourceDepthM, wire::SectionIdentity* output)
{
    CheckIdentity(value, frequencyHz, sourceDepthM);
    output->set_calculation_id(value.calculationId);
    output->set_task_id(value.taskId);
    output->set_section_index(value.sectionIndex);
    output->set_source_role(static_cast<std::uint32_t>(value.sourceRole));
    output->set_bearing_deg(value.bearingDeg);
    output->set_frequency_hz(frequencyHz);
    output->set_source_depth_m(sourceDepthM);
}
void ReadIdentity(const wire::SectionIdentity& input, SectionIdentity& value, double& frequencyHz, double& sourceDepthM)
{
    value.calculationId = input.calculation_id();
    value.taskId = input.task_id();
    value.sectionIndex = ReadSize(input.section_index(), kMaxAxisPoints - 1);
    value.sourceRole = ReadEnum<SourceRole>(input.source_role(), 3);
    value.bearingDeg = input.bearing_deg();
    frequencyHz = input.frequency_hz();
    sourceDepthM = input.source_depth_m();
    CheckIdentity(value, frequencyHz, sourceDepthM);
}
std::vector<double> ReadArray(
    const google::protobuf::RepeatedField<double>& input, std::size_t maximum = kMaxAxisPoints
)
{
    if (static_cast<std::size_t>(input.size()) > maximum) {
        throw std::invalid_argument("声场协议数组超限");
    }
    std::vector<double> value(input.begin(), input.end());
    CheckFinite(value, maximum);
    return value;
}
void WriteArray(
    const std::vector<double>& input, google::protobuf::RepeatedField<double>* output,
    std::size_t maximum = kMaxAxisPoints
)
{
    CheckFinite(input, maximum);
    output->Add(input.begin(), input.end());
}
void CheckSolver(const SolverParameters& value)
{
    ReadEnum<FieldMode>(static_cast<std::uint32_t>(value.fieldMode), 3);
    ReadEnum<BeamType>(static_cast<std::uint32_t>(value.beamType), 7);
    ReadEnum<BeamWidth>(static_cast<std::uint32_t>(value.beamWidth), 5);
    ReadEnum<BeamCurvature>(static_cast<std::uint32_t>(value.beamCurvature), 3);
    ReadEnum<SoundSpeedInterpolation>(static_cast<std::uint32_t>(value.soundSpeedInterpolation), 5);
    ReadEnum<SurfaceBoundary>(static_cast<std::uint32_t>(value.surfaceBoundary), 2);
    ReadEnum<AbsorptionModel>(static_cast<std::uint32_t>(value.absorptionModel), 3);
    ReadEnum<BottomBoundary>(static_cast<std::uint32_t>(value.bottomBoundary), 3);
    if (value.rayCount < 2 || value.rayCount > 100000 || !std::isfinite(value.minLaunchAngleDeg) ||
        !std::isfinite(value.maxLaunchAngleDeg) || value.minLaunchAngleDeg < -180.0 ||
        value.maxLaunchAngleDeg > 180.0 || value.maxLaunchAngleDeg <= value.minLaunchAngleDeg ||
        !std::isfinite(value.stepM) || value.stepM < 0.0 || !std::isfinite(value.boxRangeM) || value.boxRangeM < 0.0 ||
        !std::isfinite(value.boxDepthM) || value.boxDepthM < 0.0) {
        throw std::invalid_argument("求解参数含无效数量、坐标或角度");
    }
    const auto& array = value.verticalArray;
    if (!std::isfinite(array.elementSpacingM) || array.elementSpacingM <= 0.0 ||
        !std::isfinite(array.steeringAngleDeg) || array.elementCount > 64 ||
        (array.phaseSign != -1 && array.phaseSign != 1) ||
        (array.enabled && array.elementDepthsM.empty() && array.elementCount == 0)) {
        throw std::invalid_argument("垂直阵配置含无效标量");
    }
    CheckFinite(array.elementDepthsM, 64);
}
void WriteSolver(const SolverParameters& value, wire::SolverParameters* output)
{
    CheckSolver(value);
    output->set_absorption_model(static_cast<std::uint32_t>(value.absorptionModel));
    output->set_bottom_boundary(static_cast<std::uint32_t>(value.bottomBoundary));
    output->set_field_mode(static_cast<std::uint32_t>(value.fieldMode));
    output->set_beam_type(static_cast<std::uint32_t>(value.beamType));
    output->set_beam_width(static_cast<std::uint32_t>(value.beamWidth));
    output->set_beam_curvature(static_cast<std::uint32_t>(value.beamCurvature));
    output->set_beam_shift(value.beamShift);
    output->set_sound_speed_interpolation(static_cast<std::uint32_t>(value.soundSpeedInterpolation));
    output->set_surface_boundary(static_cast<std::uint32_t>(value.surfaceBoundary));
    output->set_ray_count(value.rayCount);
    output->set_min_launch_angle_deg(value.minLaunchAngleDeg);
    output->set_max_launch_angle_deg(value.maxLaunchAngleDeg);
    output->set_step_m(value.stepM);
    output->set_box_range_m(value.boxRangeM);
    output->set_box_depth_m(value.boxDepthM);
    const auto& array = value.verticalArray;
    auto* encoded = output->mutable_vertical_array();
    encoded->set_enabled(array.enabled);
    encoded->set_element_count(array.elementCount);
    encoded->set_element_spacing_m(array.elementSpacingM);
    encoded->mutable_element_depths_m()->Add(array.elementDepthsM.begin(), array.elementDepthsM.end());
    encoded->set_steering_angle_deg(array.steeringAngleDeg);
    encoded->set_normalize_power(array.normalizePower);
    encoded->set_phase_sign(array.phaseSign);
}
SolverParameters ReadSolver(const wire::SolverParameters& value)
{
    if (!value.has_vertical_array()) {
        throw std::invalid_argument("声场协议缺少垂直阵配置");
    }
    SolverParameters output;
    output.absorptionModel = ReadEnum<AbsorptionModel>(value.absorption_model(), 3);
    output.bottomBoundary = ReadEnum<BottomBoundary>(value.bottom_boundary(), 3);
    output.fieldMode = ReadEnum<FieldMode>(value.field_mode(), 3);
    output.beamType = ReadEnum<BeamType>(value.beam_type(), 7);
    output.beamWidth = ReadEnum<BeamWidth>(value.beam_width(), 5);
    output.beamCurvature = ReadEnum<BeamCurvature>(value.beam_curvature(), 3);
    output.beamShift = value.beam_shift();
    output.soundSpeedInterpolation = ReadEnum<SoundSpeedInterpolation>(value.sound_speed_interpolation(), 5);
    output.surfaceBoundary = ReadEnum<SurfaceBoundary>(value.surface_boundary(), 2);
    output.rayCount = ReadSize(value.ray_count(), 100000);
    output.minLaunchAngleDeg = value.min_launch_angle_deg();
    output.maxLaunchAngleDeg = value.max_launch_angle_deg();
    output.stepM = value.step_m();
    output.boxRangeM = value.box_range_m();
    output.boxDepthM = value.box_depth_m();
    const auto& array = value.vertical_array();
    output.verticalArray = {
        array.enabled(),
        ReadSize(array.element_count(), 64),
        array.element_spacing_m(),
        ReadArray(array.element_depths_m(), 64),
        array.steering_angle_deg(),
        array.normalize_power(),
        array.phase_sign()
    };
    CheckSolver(output);
    return output;
}
void WriteProvenance(
    const std::vector<DataSourceRecord>& value, google::protobuf::RepeatedPtrField<wire::DataSourceRecord>* output
)
{
    if (value.size() > kMaxProvenanceRecords) {
        throw std::invalid_argument("环境来源记录过多");
    }
    for (const auto& record : value) {
        CheckText(record.datasetId, 256);
        CheckText(record.quantity, 128);
        CheckText(record.fingerprint, 256);
        auto* encoded = output->Add();
        encoded->set_dataset_id(record.datasetId);
        encoded->set_quantity(record.quantity);
        encoded->set_fingerprint(record.fingerprint);
        encoded->set_time_index(record.timeIndex);
        encoded->set_observations_applied(record.observationsApplied);
    }
}
std::vector<DataSourceRecord> ReadProvenance(const google::protobuf::RepeatedPtrField<wire::DataSourceRecord>& value)
{
    if (static_cast<std::size_t>(value.size()) > kMaxProvenanceRecords) {
        throw std::invalid_argument("环境来源记录过多");
    }
    std::vector<DataSourceRecord> output;
    output.reserve(value.size());
    for (const auto& record : value) {
        CheckText(record.dataset_id(), 256);
        CheckText(record.quantity(), 128);
        CheckText(record.fingerprint(), 256);
        output.push_back(
            {record.dataset_id(), record.quantity(), record.fingerprint(),
             ReadSize(record.time_index(), std::numeric_limits<std::size_t>::max()), record.observations_applied()}
        );
    }
    return output;
}
void CheckTaskShape(const SectionInput& task, const PreparationRecord& preparation)
{
    const auto& grid = task.grid;
    if (grid.rangeCount == 0 || grid.depthCount == 0 || grid.rangeCount > kMaxAxisPoints ||
        grid.depthCount > kMaxAxisPoints || grid.rangeCount > kMaxSectionGridCells / grid.depthCount) {
        throw std::invalid_argument("接收网格为空或超出支持规模");
    }
    const auto& speed = task.medium.soundSpeed;
    const auto ranges = std::max<std::size_t>(1, speed.rangeM.size());
    if (speed.depthM.size() < 2 || speed.depthM.size() > kMaxAxisPoints || ranges > kMaxAxisPoints ||
        ranges > kMaxSectionGridCells / speed.depthM.size() || speed.speedMps.size() != speed.depthM.size() * ranges) {
        throw std::invalid_argument("声速矩阵维度不一致或超限");
    }
    const auto& bathymetry = task.medium.bathymetry;
    const auto bottomCount = task.medium.bottomMaterials.size();
    if (bathymetry.waterDepthM.size() != std::max<std::size_t>(1, bathymetry.rangeM.size()) ||
        bathymetry.rangeM.size() > kMaxAxisPoints || bottomCount == 0 || bottomCount > kMaxAxisPoints ||
        (task.medium.bottomRangeM.empty() && bottomCount != 1) ||
        (!task.medium.bottomRangeM.empty() &&
         (task.medium.bottomRangeM != bathymetry.rangeM || bottomCount != bathymetry.rangeM.size()))) {
        throw std::invalid_argument("地形或底质剖面维度不一致或超限");
    }
    CheckText(preparation.preparationRule, 128);
    CheckWarnings(preparation.warnings);
}
void CheckResult(const SectionField& result, const PreparationRecord& preparation)
{
    CheckFinite(result.rangeM, kMaxAxisPoints);
    CheckFinite(result.depthM, kMaxAxisPoints);
    CheckFinite(result.tlDb, kMaxSectionGridCells);
    if (result.rangeM.empty() || result.depthM.empty() ||
        result.rangeM.size() > kMaxSectionGridCells / result.depthM.size() ||
        result.tlDb.size() != result.rangeM.size() * result.depthM.size() ||
        std::adjacent_find(result.rangeM.begin(), result.rangeM.end(), std::greater_equal<double>()) !=
            result.rangeM.end() ||
        std::adjacent_find(result.depthM.begin(), result.depthM.end(), std::greater_equal<double>()) !=
            result.depthM.end() ||
        !std::isfinite(result.minTlDb) || !std::isfinite(result.displayMinTlDb) ||
        result.minTlDb != *std::min_element(result.tlDb.begin(), result.tlDb.end())) {
        throw std::invalid_argument("TL 结果的实际坐标、矩阵或统计值不一致");
    }
    CheckText(preparation.preparationRule, 128);
    CheckWarnings(preparation.warnings);
}
// 只扫描线格式，不创建消息或字符串；同类字段跨 singular 消息分片共用额度。
struct WireBudget
{
    std::array<std::array<std::size_t, 17>, 12> counts{};
    std::size_t decodedBytes = 0;
    std::size_t unknownBytes = 0;
    std::size_t unknownFields = 0;

    void Reserve(std::size_t count, std::size_t itemBytes)
    {
        constexpr std::size_t kMaxDecodedBytes = 128 * 1024 * 1024;
        if (count > (kMaxDecodedBytes - decodedBytes) / itemBytes) {
            throw std::invalid_argument("声场业务解码工作额度超限");
        }
        decodedBytes += count * itemBytes;
    }
    void Count(const google::protobuf::FieldDescriptor& field, std::size_t amount, std::size_t maximum)
    {
        const auto message = static_cast<std::size_t>(field.containing_type()->index());
        const auto index = static_cast<std::size_t>(field.index());
        if (message >= counts.size() || index >= counts.front().size()) {
            throw std::invalid_argument("声场 v1 字段不在预检合同中");
        }
        auto& count = counts[message][index];
        if (amount > maximum - count) {
            throw std::invalid_argument("声场线格式重复字段超限");
        }
        count += amount;
    }
};
std::size_t RepeatedLimit(const google::protobuf::FieldDescriptor& field)
{
    if (field.name() == "speed_mps" || field.name() == "tl_db") {
        return kMaxSectionGridCells;
    }
    if (field.name() == "element_depths_m" || field.name() == "provenance") {
        return kMaxProvenanceRecords;
    }
    if (field.name() == "warnings") {
        return kMaxWarnings;
    }
    return kMaxAxisPoints;
}
void CheckWireMessage(
    google::protobuf::io::CodedInputStream& input, const google::protobuf::Descriptor& descriptor, WireBudget& budget,
    unsigned depth
)
{
    using Field = google::protobuf::FieldDescriptor;
    using Wire = google::protobuf::internal::WireFormatLite;
    if (depth >= 32) {
        throw std::invalid_argument("声场业务消息嵌套超限");
    }
    while (input.BytesUntilLimit() > 0) {
        const auto before = input.CurrentPosition();
        const auto tag = input.ReadTag();
        if (tag == 0) {
            throw std::invalid_argument("声场业务消息标签截断或无效");
        }
        const auto* field = descriptor.FindFieldByNumber(static_cast<int>(Wire::GetTagFieldNumber(tag)));
        const auto type = Wire::GetTagWireType(tag);
        const bool packed = field && field->is_repeated() && field->type() == Field::TYPE_DOUBLE &&
                            type == Wire::WIRETYPE_LENGTH_DELIMITED;
        if (!field || (!packed && type != Wire::WireTypeForFieldType(static_cast<Wire::FieldType>(field->type())))) {
            input.SetRecursionLimit(static_cast<int>(32 - depth));
            if (!Wire::SkipField(&input, tag)) {
                throw std::invalid_argument("声场未知字段截断或线格式无效");
            }
            constexpr std::size_t kMaxUnknownBytes = 65536;
            constexpr std::size_t kMaxUnknownFields = 1024;
            const auto bytes = static_cast<std::size_t>(input.CurrentPosition() - before);
            if (++budget.unknownFields > kMaxUnknownFields || bytes > kMaxUnknownBytes - budget.unknownBytes) {
                throw std::invalid_argument("声场未知字段额度超限");
            }
            budget.unknownBytes += bytes;
            budget.Reserve(bytes, 3);
            continue;
        }
        if (type == Wire::WIRETYPE_LENGTH_DELIMITED) {
            std::uint64_t length = 0;
            if (!input.ReadVarint64(&length) || length > static_cast<std::uint64_t>(input.BytesUntilLimit())) {
                throw std::invalid_argument("声场业务字段长度截断或超限");
            }
            if (field->type() == Field::TYPE_MESSAGE) {
                if (field->is_repeated()) {
                    budget.Count(*field, 1, RepeatedLimit(*field));
                    budget.Reserve(1, 512);
                }
                const auto limit = input.PushLimit(static_cast<int>(length));
                CheckWireMessage(input, *field->message_type(), budget, depth + 1);
                input.PopLimit(limit);
            } else {
                if (packed) {
                    if (length % sizeof(double) != 0) {
                        throw std::invalid_argument("声场打包数组长度无效");
                    }
                    const auto count = length / sizeof(double);
                    budget.Count(*field, count, RepeatedLimit(*field));
                    // protobuf 扩容至多两份，加上返回的自有数组。
                    budget.Reserve(count, 3 * sizeof(double));
                } else {
                    const auto& name = field->name();
                    const std::size_t maximum = name == "calculation_id" || name == "task_id" ||
                                                        name == "preparation_rule" || name == "quantity"
                                                    ? 128
                                                    : 256;
                    if (length > maximum) {
                        throw std::invalid_argument("声场线格式文本超限");
                    }
                    if (field->is_repeated()) {
                        budget.Count(*field, 1, RepeatedLimit(*field));
                        budget.Reserve(1, 64);
                    }
                    budget.Reserve(length, 2);
                }
                if (!input.Skip(static_cast<int>(length))) {
                    throw std::invalid_argument("声场业务字段截断");
                }
            }
        } else {
            if (field->is_repeated()) {
                budget.Count(*field, 1, RepeatedLimit(*field));
                budget.Reserve(1, 3 * sizeof(double));
            }
            if (!Wire::SkipField(&input, tag)) {
                throw std::invalid_argument("声场标量字段截断");
            }
        }
    }
}
template <class TMessage>
TMessage Parse(std::string_view bytes)
{
    if (bytes.empty() || bytes.size() > kMaxSectionMessageBytes) {
        throw std::invalid_argument("声场业务消息为空或超过字节上限");
    }
    google::protobuf::io::CodedInputStream input(
        reinterpret_cast<const std::uint8_t*>(bytes.data()), static_cast<int>(bytes.size())
    );
    WireBudget budget;
    const auto limit = input.PushLimit(static_cast<int>(bytes.size()));
    CheckWireMessage(input, *TMessage::descriptor(), budget, 0);
    input.PopLimit(limit);
    google::protobuf::io::CodedInputStream decoded(
        reinterpret_cast<const std::uint8_t*>(bytes.data()), static_cast<int>(bytes.size())
    );
    decoded.SetTotalBytesLimit(static_cast<int>(kMaxSectionMessageBytes));
    decoded.SetRecursionLimit(32);
    TMessage message;
    if (!message.ParseFromCodedStream(&decoded) || !decoded.ConsumedEntireMessage() ||
        message.protocol_version() != kSectionProtocolVersion || !message.has_identity()) {
        throw std::invalid_argument("声场业务消息截断、版本不符或缺少断面关联");
    }
    return message;
}
template <class TMessage>
std::string Serialize(const TMessage& value)
{
    if (value.ByteSizeLong() > kMaxSectionMessageBytes) {
        throw std::invalid_argument("声场编码结果超过业务字节上限");
    }
    std::string bytes;
    if (!value.SerializeToString(&bytes)) {
        throw std::runtime_error("声场业务序列化失败");
    }
    return bytes;
}
}  // namespace

std::variant<std::string, SectionCodecFailure> SectionCodec::EncodeTask(
    const SectionIdentity& identity, const PreparationRecord& preparation, const SectionInput& input
)
{
    try {
        CheckTaskShape(input, preparation);
        wire::SectionTask output;
        output.set_protocol_version(kSectionProtocolVersion);
        WriteIdentity(identity, input.frequencyHz, input.sourceDepthM, output.mutable_identity());
        auto* grid = output.mutable_grid();
        grid->set_start_range_m(input.grid.startRangeM);
        grid->set_end_range_m(input.grid.endRangeM);
        grid->set_range_count(input.grid.rangeCount);
        grid->set_start_depth_m(input.grid.startDepthM);
        grid->set_end_depth_m(input.grid.endDepthM);
        grid->set_depth_count(input.grid.depthCount);
        WriteSolver(input.solver, output.mutable_solver());
        auto* environment = output.mutable_environment();
        auto* speed = environment->mutable_sound_speed();
        WriteArray(input.medium.soundSpeed.rangeM, speed->mutable_range_m());
        WriteArray(input.medium.soundSpeed.depthM, speed->mutable_depth_m());
        WriteArray(input.medium.soundSpeed.speedMps, speed->mutable_speed_mps(), kMaxSectionGridCells);
        auto* bathymetry = environment->mutable_bathymetry();
        WriteArray(input.medium.bathymetry.rangeM, bathymetry->mutable_range_m());
        WriteArray(input.medium.bathymetry.waterDepthM, bathymetry->mutable_water_depth_m());
        WriteArray(input.medium.bottomRangeM, environment->mutable_bottom_range_m());
        for (const auto& material : input.medium.bottomMaterials) {
            auto* bottom = environment->add_bottom_materials();
            bottom->set_compressional_speed_mps(material.compressionalSpeedMps);
            bottom->set_compressional_attenuation_db_per_wavelength(material.compressionalAttenuationDbPerWavelength);
            bottom->set_shear_speed_mps(material.shearSpeedMps);
            bottom->set_shear_attenuation_db_per_wavelength(material.shearAttenuationDbPerWavelength);
            bottom->set_density_g_per_cm3(material.densityGPerCm3);
        }
        WriteProvenance(preparation.provenance, environment->mutable_provenance());
        environment->set_preparation_rule(preparation.preparationRule);
        for (const auto& warning : preparation.warnings) {
            environment->add_warnings(warning);
        }
        return Serialize(output);
    } catch (const std::bad_alloc&) {
        throw;
    } catch (const std::exception& failure) {
        return SectionCodecFailure{failure.what()};
    }
}
std::variant<SectionTaskMessage, SectionCodecFailure> SectionCodec::DecodeTask(std::string_view bytes)
{
    try {
        const auto input = Parse<wire::SectionTask>(bytes);
        if (!input.has_grid() || !input.has_solver() || !input.has_environment() ||
            !input.environment().has_sound_speed() || !input.environment().has_bathymetry()) {
            throw std::invalid_argument("声场任务缺少网格、求解参数或环境");
        }
        SectionTaskMessage message;
        auto& task = message.input;
        auto& preparation = message.preparation;
        ReadIdentity(input.identity(), message.identity, task.frequencyHz, task.sourceDepthM);
        const auto& grid = input.grid();
        task.grid = {grid.start_range_m(), grid.end_range_m(), ReadSize(grid.range_count(), kMaxAxisPoints),
                     grid.start_depth_m(), grid.end_depth_m(), ReadSize(grid.depth_count(), kMaxAxisPoints)};
        task.solver = ReadSolver(input.solver());
        const auto& environment = input.environment();
        const auto& speed = environment.sound_speed();
        task.medium.soundSpeed = {
            ReadArray(speed.range_m()), ReadArray(speed.depth_m()), ReadArray(speed.speed_mps(), kMaxSectionGridCells)
        };
        const auto& bathymetry = environment.bathymetry();
        task.medium.bathymetry = {ReadArray(bathymetry.range_m()), ReadArray(bathymetry.water_depth_m())};
        task.medium.bottomRangeM = ReadArray(environment.bottom_range_m());
        if (static_cast<std::size_t>(environment.bottom_materials_size()) > kMaxAxisPoints) {
            throw std::invalid_argument("底质剖面超限");
        }
        task.medium.bottomMaterials.reserve(environment.bottom_materials_size());
        for (const auto& material : environment.bottom_materials()) {
            task.medium.bottomMaterials.push_back(
                {material.compressional_speed_mps(), material.compressional_attenuation_db_per_wavelength(),
                 material.shear_speed_mps(), material.shear_attenuation_db_per_wavelength(),
                 material.density_g_per_cm3()}
            );
        }
        preparation.provenance = ReadProvenance(environment.provenance());
        preparation.preparationRule = environment.preparation_rule();
        preparation.warnings = ReadWarnings(environment.warnings());
        CheckTaskShape(task, preparation);
        return message;
    } catch (const std::bad_alloc&) {
        throw;
    } catch (const std::exception& failure) {
        return SectionCodecFailure{failure.what()};
    }
}
std::variant<std::string, SectionCodecFailure> SectionCodec::EncodeResult(const SectionResultMessage& message)
{
    try {
        const auto& result = message.field;
        const auto& preparation = message.preparation;
        CheckResult(result, preparation);
        wire::SectionResult output;
        output.set_protocol_version(kSectionProtocolVersion);
        WriteIdentity(message.identity, message.frequencyHz, message.sourceDepthM, output.mutable_identity());
        WriteArray(result.rangeM, output.mutable_range_m());
        WriteArray(result.depthM, output.mutable_depth_m());
        WriteArray(result.tlDb, output.mutable_tl_db(), kMaxSectionGridCells);
        output.set_min_tl_db(result.minTlDb);
        output.set_display_min_tl_db(result.displayMinTlDb);
        WriteSolver(result.effectiveParameters, output.mutable_effective_parameters());
        WriteProvenance(preparation.provenance, output.mutable_provenance());
        output.set_preparation_rule(preparation.preparationRule);
        for (const auto& warning : preparation.warnings) {
            output.add_warnings(warning);
        }
        return Serialize(output);
    } catch (const std::bad_alloc&) {
        throw;
    } catch (const std::exception& failure) {
        return SectionCodecFailure{failure.what()};
    }
}
std::variant<SectionResultMessage, SectionCodecFailure> SectionCodec::DecodeResult(std::string_view bytes)
{
    try {
        const auto input = Parse<wire::SectionResult>(bytes);
        if (!input.has_effective_parameters()) {
            throw std::invalid_argument("声场结果缺少实际求解参数");
        }
        SectionResultMessage message;
        auto& result = message.field;
        auto& preparation = message.preparation;
        ReadIdentity(input.identity(), message.identity, message.frequencyHz, message.sourceDepthM);
        result.rangeM = ReadArray(input.range_m());
        result.depthM = ReadArray(input.depth_m());
        result.tlDb = ReadArray(input.tl_db(), kMaxSectionGridCells);
        result.minTlDb = input.min_tl_db();
        result.displayMinTlDb = input.display_min_tl_db();
        result.effectiveParameters = ReadSolver(input.effective_parameters());
        preparation.provenance = ReadProvenance(input.provenance());
        preparation.preparationRule = input.preparation_rule();
        preparation.warnings = ReadWarnings(input.warnings());
        CheckResult(result, preparation);
        return message;
    } catch (const std::bad_alloc&) {
        throw;
    } catch (const std::exception& failure) {
        return SectionCodecFailure{failure.what()};
    }
}
}  // namespace dcp::acoustic
