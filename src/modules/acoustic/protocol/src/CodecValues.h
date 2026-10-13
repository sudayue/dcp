#ifndef DCP_ACOUSTIC_PROTOCOL_CODEC_VALUES_H
#define DCP_ACOUSTIC_PROTOCOL_CODEC_VALUES_H

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string_view>

#include "CodecWire.h"
#include "acoustic_protocol/AcousticProtocol.h"

namespace dcp::acoustic::codec_detail {
class CapacityFailure final : public std::runtime_error
{
public:
    explicit CapacityFailure(const char* message)
        : std::runtime_error(message)
    {
    }
};
inline constexpr std::size_t kMaxAxisPoints = 65536;
inline constexpr std::size_t kMaxSources = 3;
inline constexpr std::size_t kMaxCases = 1023;
inline constexpr std::size_t kMaxExecutions = 1023;
inline constexpr std::size_t kMaxWarnings = 128;
inline constexpr std::size_t kMaxProvenance = 64;

void Require(bool condition, const char* message);
void RequireCapacity(bool condition, const char* message);
void CheckText(std::string_view value, std::size_t maximum, bool required = true);
void CheckAxis(const std::vector<double>& values, bool allowEmpty = false);
void CheckKey(const SectionKey& key);
void CheckSource(const Source& source);
void CheckSource(double frequency, double depth, const VerticalArray* actualArray);
void CheckSolver(const SolverSettings& value);
void CheckGridSpecification(const ReceiverGrid& value);
void CheckPreparation(const PreparationRecord& value);
void CheckField(const FieldResult& value);
void CheckCalculation(const CalculationResult& value);

void WriteKey(WireWriter& output, const SectionKey& value);
SectionKey ReadKey(std::string_view bytes);
void WriteSource(WireWriter& output, const Source& value);
void WriteSource(WireWriter& output, double frequency, double depth, const VerticalArray* actualArray);
Source ReadSource(std::string_view bytes);
void WriteSolver(WireWriter& output, const SolverSettings& value);
SolverSettings ReadSolver(std::string_view bytes);
void WriteGridSpecification(WireWriter& output, const ReceiverGrid& value);
ReceiverGrid ReadGridSpecification(std::string_view bytes);
void WritePreparation(WireWriter& output, const PreparationRecord& value);
PreparationRecord ReadPreparation(std::string_view bytes);
void WriteField(WireWriter& output, const FieldResult& value);
FieldResult ReadField(std::string_view bytes);
void WriteCalculation(WireWriter& output, const CalculationResult& value);
CalculationResult ReadCalculation(std::string_view bytes);

std::size_t SourceCapacity(const Source& value);
std::size_t PreparationCapacity(const PreparationRecord& value);
std::size_t FieldCapacity(const FieldResult& value);
std::size_t CalculationCapacity(const CalculationResult& value);

/** @brief 无消息分配地检查真实 schema、累计容量、presence 与数组形状，返回借用的指定 body。 */
std::string_view Preflight(
    std::string_view bytes, std::uint32_t expectedBody, const DecodeOptions& options, std::size_t rootStorage
);
void CheckPeak(std::size_t payload, std::size_t owned, std::size_t maximum);
DecodeOptions ResolveOptions(const DecodeOptions& requested, std::size_t frameLimit, std::size_t defaultMemory);
}  // namespace dcp::acoustic::codec_detail

#endif  // DCP_ACOUSTIC_PROTOCOL_CODEC_VALUES_H
