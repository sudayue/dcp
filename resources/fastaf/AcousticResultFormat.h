#ifndef DCP_FAST_ACOUSTIC_RESULT_FORMAT_H
#define DCP_FAST_ACOUSTIC_RESULT_FORMAT_H

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace fast_acoustic_result {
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

/** @brief 判断模式、频率数量和结果类型是否构成可交付组合。 */
bool SupportsResult(RunMode mode, std::uint32_t frequencyCount, ResultKind kind) noexcept;
/** @brief 解析原核模式名及既有别名；未知名称抛 invalid_argument。 */
RunMode ReadMode(std::string_view name);
/** @brief 返回规范模式名；未知模式抛 invalid_argument。 */
std::string_view ModeName(RunMode mode);
/** @brief 解析结果名称；未知名称抛 invalid_argument。 */
ResultKind ReadKind(std::string_view name);
/** @brief 返回结果名称；未知类型抛 invalid_argument。 */
std::string_view KindName(ResultKind kind);
/** @brief 返回该模式的默认主要结果；未知模式抛 invalid_argument。 */
std::vector<ResultKind> DefaultParts(RunMode mode, std::uint32_t frequencyCount);
/** @brief 校验正维度与有序、不重复、受支持的结果集合；非法上下文抛 invalid_argument。 */
void ValidateContext(const RequestContext& context);

// acoustic_raw_v1固定记录宽度；字段顺序见声学结果协议，编码不复制原核结构体padding。
static_assert(sizeof(float) == 4 && sizeof(double) == 8);
inline constexpr std::size_t kRayDescriptorBytes = 16;
inline constexpr std::size_t kRayPointBytes = 112;
inline constexpr std::size_t kArrivalBytes = 48;
inline constexpr std::size_t kEventBytes = 270;
inline constexpr std::size_t kArrayWeightBytes = 48;
inline constexpr std::size_t kCollisionBytes = 36;

}  // namespace fast_acoustic_result
#endif
