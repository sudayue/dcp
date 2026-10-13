#include <new>
#include <stdexcept>

#include "CodecValues.h"
#include "acoustic_protocol/AcousticProtocol.h"

namespace dcp::acoustic {
std::variant<std::string, CalculationCodecFailure> EncodeCalculationResult(
    const CalculationResult& value, std::size_t maximumSize
)
{
    try {
        codec_detail::RequireCapacity(
            maximumSize > 0 && maximumSize <= kMaxCalculationResultBytes, "声学 v2 完整结果发布预算无效"
        );
        codec_detail::CheckCalculation(value);
        return codec_detail::Encode(maximumSize, [&](codec_detail::WireWriter& output) {
            output.UInt(1, 2);
            output.Message(12, [&](codec_detail::WireWriter& result) {
                codec_detail::WriteCalculation(result, value);
            });
        });
    } catch (const codec_detail::CapacityFailure& failure) {
        return CalculationCodecFailure{failure.what(), CodecFailureCode::kCapacity};
    } catch (const std::length_error& failure) {
        return CalculationCodecFailure{failure.what(), CodecFailureCode::kCapacity};
    } catch (const std::bad_alloc&) {
        return CalculationCodecFailure{"内存不足", CodecFailureCode::kCapacity};
    } catch (const std::invalid_argument& failure) {
        return CalculationCodecFailure{failure.what()};
    } catch (const std::runtime_error& failure) {
        return CalculationCodecFailure{failure.what()};
    }
}

std::variant<CalculationResult, CalculationCodecFailure> DecodeCalculationResult(
    std::string_view bytes, const DecodeOptions& requested
)
{
    try {
        const auto options =
            codec_detail::ResolveOptions(requested, kMaxCalculationResultBytes, kMaxCalculationDecodePeakBytes);
        const auto receiveSize = options.receivedCapacity == 0 ? bytes.size() : options.receivedCapacity;
        const auto body = codec_detail::Preflight(bytes, 12, options, sizeof(CalculationResult));
        auto value = codec_detail::ReadCalculation(body);
        codec_detail::CheckCalculation(value);
        codec_detail::CheckPeak(receiveSize, codec_detail::CalculationCapacity(value), options.memoryLimit);
        return value;
    } catch (const codec_detail::CapacityFailure& failure) {
        return CalculationCodecFailure{failure.what(), CodecFailureCode::kCapacity};
    } catch (const std::length_error& failure) {
        return CalculationCodecFailure{failure.what(), CodecFailureCode::kCapacity};
    } catch (const std::bad_alloc&) {
        return CalculationCodecFailure{"内存不足", CodecFailureCode::kCapacity};
    } catch (const std::invalid_argument& failure) {
        return CalculationCodecFailure{failure.what()};
    } catch (const std::runtime_error& failure) {
        return CalculationCodecFailure{failure.what()};
    }
}
}  // namespace dcp::acoustic
