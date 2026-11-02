#ifndef DCP_FAST_ACOUSTIC_RESULT_FORMAT_H
#define DCP_FAST_ACOUSTIC_RESULT_FORMAT_H

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace dcp::fast_acoustic_result {
inline constexpr std::size_t kMaxResultBytes = 256 * 1024 * 1024;
enum class ResultKind : std::uint16_t
{
    kTl = 1,
    kSourceFields = 2,
    kArrayField = 3,
    kRays = 4,
    kEigenRays = 5,
    kArrivals = 6,
    kEvents = 7,
    kBroadbandIntensity = 8,
    kArrayWeights = 9,
    kCollisions = 10,
    kCoordinates = 11,
};

enum class RunMode : std::uint32_t
{
    kCoherent = 1,
    kIncoherent = 2,
    kSemiCoherent = 3,
    kCoherentReverb = 4,
    kIncoherentReverb = 5,
    kSemiCoherentReverb = 6,
    kRay = 7,
    kLightRay = 8,
    kReverbRay = 9,
    kHfmReverb = 10,
    kArrivals = 11,
    kEigenRay = 12,
    kEigenArrivals = 13,
};

enum class ResultStatus : std::uint8_t
{
    kAvailable = 0,
    kNotComputed = 1,
    kNotRetained = 2
};

/** @brief 由实际请求建立的离线解释上下文；不写入结果正文，也不复制原核自动估算。 */
struct RequestContext
{
    RunMode mode = RunMode::kCoherent;
    std::uint32_t frequencyCount = 1;
    std::uint32_t depthCount = 11;
    std::uint32_t rangeCount = 10;
    std::vector<ResultKind> parts{ResultKind::kTl};
};

// 所有记录只有一份字段顺序，同时供const编码、可变解码和具名JSON使用。
struct RayDescriptorRecord
{
    std::int32_t sourceIndex = -1;
    std::int32_t angleIndex = -1;
    double launchAngleDeg = 0;
    template <typename TSelf, typename TVisitor>
    static constexpr void Visit(TSelf& value, TVisitor&& visitor)
    {
        visitor("sourceIndex", value.sourceIndex);
        visitor("angleIndex", value.angleIndex);
        visitor("launchAngleDeg", value.launchAngleDeg);
    }
};

struct RayPointRecord
{
    std::int32_t numTopBnc = 0;
    std::int32_t numBotBnc = 0;
    double xR = 0;
    double xZ = 0;
    double tR = 0;
    double tZ = 0;
    double pR = 0;
    double pZ = 0;
    double qR = 0;
    double qZ = 0;
    double c = 0;
    double amp = 0;
    double phase = 0;
    double tauReal = 0;
    double tauImag = 0;
    template <typename TSelf, typename TVisitor>
    static constexpr void Visit(TSelf& value, TVisitor&& visitor)
    {
        visitor("numTopBnc", value.numTopBnc);
        visitor("numBotBnc", value.numBotBnc);
        visitor("xR", value.xR);
        visitor("xZ", value.xZ);
        visitor("tR", value.tR);
        visitor("tZ", value.tZ);
        visitor("pR", value.pR);
        visitor("pZ", value.pZ);
        visitor("qR", value.qR);
        visitor("qZ", value.qZ);
        visitor("c", value.c);
        visitor("amp", value.amp);
        visitor("phase", value.phase);
        visitor("tauReal", value.tauReal);
        visitor("tauImag", value.tauImag);
    }
};

struct ArrivalRecord
{
    std::int32_t numTopBnc = 0;
    std::int32_t numBotBnc = 0;
    float srcDeclAngle = 0;
    float srcAzimAngle = 0;
    float rcvrDeclAngle = 0;
    float rcvrAzimAngle = 0;
    float amplitude = 0;
    float phase = 0;
    double delayReal = 0;
    double delayImag = 0;
    template <typename TSelf, typename TVisitor>
    static constexpr void Visit(TSelf& value, TVisitor&& visitor)
    {
        visitor("numTopBnc", value.numTopBnc);
        visitor("numBotBnc", value.numBotBnc);
        visitor("srcDeclAngle", value.srcDeclAngle);
        visitor("srcAzimAngle", value.srcAzimAngle);
        visitor("rcvrDeclAngle", value.rcvrDeclAngle);
        visitor("rcvrAzimAngle", value.rcvrAzimAngle);
        visitor("amplitude", value.amplitude);
        visitor("phase", value.phase);
        visitor("delayReal", value.delayReal);
        visitor("delayImag", value.delayImag);
    }
};

struct EventRecord
{
    std::int32_t rayId = 0;
    std::int32_t eventIndex = 0;
    std::int32_t sourceIndex = -1;
    std::int32_t frequencyIndex = -1;
    std::int32_t numTopBncBefore = 0;
    std::int32_t numBotBncBefore = 0;
    std::int32_t numTopBncAfter = 0;
    std::int32_t numBotBncAfter = 0;
    std::uint8_t boundaryType = 0;
    std::int32_t source = 0;
    double frequencyHz = 0;
    double launchAngleDeg = 0;
    double rangeM = 0;
    double depthM = 0;
    double travelTimeS = 0;
    double pathLengthM = 0;
    double grazingAngleDeg = 0;
    double ampBefore = 0;
    double ampAfter = 0;
    double oneWayTLDb = 0;
    double reflectionLossDb = 0;
    double phaseBeforeRad = 0;
    double phaseAfterRad = 0;
    double incidentDirR = 0;
    double incidentDirZ = 0;
    double normalR = 0;
    double normalZ = 0;
    double tangentR = 0;
    double tangentZ = 0;
    double cLocalMps = 0;
    std::uint8_t boundaryMediumValid = 0;
    double boundaryCpMps = 0;
    double boundaryCsMps = 0;
    double boundaryRho = 0;
    double rayPNorm = 0;
    double rayQNorm = 0;
    double rayP1 = 0;
    double rayP2 = 0;
    double rayQ1 = 0;
    double rayQ2 = 0;
    template <typename TSelf, typename TVisitor>
    static constexpr void Visit(TSelf& value, TVisitor&& visitor)
    {
        visitor("rayId", value.rayId);
        visitor("eventIndex", value.eventIndex);
        visitor("sourceIndex", value.sourceIndex);
        visitor("frequencyIndex", value.frequencyIndex);
        visitor("numTopBncBefore", value.numTopBncBefore);
        visitor("numBotBncBefore", value.numBotBncBefore);
        visitor("numTopBncAfter", value.numTopBncAfter);
        visitor("numBotBncAfter", value.numBotBncAfter);
        visitor("boundaryType", value.boundaryType);
        visitor("source", value.source);
        visitor("frequencyHz", value.frequencyHz);
        visitor("launchAngleDeg", value.launchAngleDeg);
        visitor("rangeM", value.rangeM);
        visitor("depthM", value.depthM);
        visitor("travelTimeS", value.travelTimeS);
        visitor("pathLengthM", value.pathLengthM);
        visitor("grazingAngleDeg", value.grazingAngleDeg);
        visitor("ampBefore", value.ampBefore);
        visitor("ampAfter", value.ampAfter);
        visitor("oneWayTLDb", value.oneWayTLDb);
        visitor("reflectionLossDb", value.reflectionLossDb);
        visitor("phaseBeforeRad", value.phaseBeforeRad);
        visitor("phaseAfterRad", value.phaseAfterRad);
        visitor("incidentDirR", value.incidentDirR);
        visitor("incidentDirZ", value.incidentDirZ);
        visitor("normalR", value.normalR);
        visitor("normalZ", value.normalZ);
        visitor("tangentR", value.tangentR);
        visitor("tangentZ", value.tangentZ);
        visitor("cLocalMps", value.cLocalMps);
        visitor("boundaryMediumValid", value.boundaryMediumValid);
        visitor("boundaryCpMps", value.boundaryCpMps);
        visitor("boundaryCsMps", value.boundaryCsMps);
        visitor("boundaryRho", value.boundaryRho);
        visitor("rayPNorm", value.rayPNorm);
        visitor("rayQNorm", value.rayQNorm);
        visitor("rayP1", value.rayP1);
        visitor("rayP2", value.rayP2);
        visitor("rayQ1", value.rayQ1);
        visitor("rayQ2", value.rayQ2);
    }
};

struct ArrayWeightRecord
{
    double depth = 0;
    double amplitude = 0;
    double phaseRad = 0;
    double soundSpeed = 0;
    double weightReal = 0;
    double weightImag = 0;
    template <typename TSelf, typename TVisitor>
    static constexpr void Visit(TSelf& value, TVisitor&& visitor)
    {
        visitor("depth", value.depth);
        visitor("amplitude", value.amplitude);
        visitor("phaseRad", value.phaseRad);
        visitor("soundSpeed", value.soundSpeed);
        visitor("weightReal", value.weightReal);
        visitor("weightImag", value.weightImag);
    }
};

struct CollisionRecord
{
    std::int32_t numBotBnc = 0;
    double x1 = 0;
    double z1 = 0;
    double x2 = 0;
    double z2 = 0;
    template <typename TSelf, typename TVisitor>
    static constexpr void Visit(TSelf& value, TVisitor&& visitor)
    {
        visitor("numBotBnc", value.numBotBnc);
        visitor("x1", value.x1);
        visitor("z1", value.z1);
        visitor("x2", value.x2);
        visitor("z2", value.z2);
    }
};

/** @brief 访问固定科学记录的唯一字段顺序，保留字段的const属性。 */
template <typename TRecord, typename TVisitor>
constexpr void VisitRecordFields(TRecord& record, TVisitor&& visitor)
{
    std::remove_cv_t<TRecord>::Visit(record, std::forward<TVisitor>(visitor));
}
template <typename TRecord>
consteval std::size_t RecordBytes()
{
    TRecord value;
    std::size_t bytes = 0;
    VisitRecordFields(value, [&](std::string_view, const auto& field) { bytes += sizeof(field); });
    return bytes;
}
inline constexpr std::size_t kRayDescriptorBytes = RecordBytes<RayDescriptorRecord>();
static_assert(kRayDescriptorBytes == 16);
inline constexpr std::size_t kRayPointBytes = RecordBytes<RayPointRecord>();
static_assert(kRayPointBytes == 112);
inline constexpr std::size_t kArrivalBytes = RecordBytes<ArrivalRecord>();
static_assert(kArrivalBytes == 48);
inline constexpr std::size_t kEventBytes = RecordBytes<EventRecord>();
static_assert(kEventBytes == 270);
inline constexpr std::size_t kArrayWeightBytes = RecordBytes<ArrayWeightRecord>();
static_assert(kArrayWeightBytes == 48);
inline constexpr std::size_t kCollisionBytes = RecordBytes<CollisionRecord>();
static_assert(kCollisionBytes == 36);

}  // namespace dcp::fast_acoustic_result
#endif
