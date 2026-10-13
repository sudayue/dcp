#ifndef DCP_PREPARED_FIELD_FIELD_WIRE_FORMAT_H
#define DCP_PREPARED_FIELD_FIELD_WIRE_FORMAT_H

#include <cstddef>
#include <string>
#include <string_view>
#include <variant>

#include "FastAcousticResult.h"

namespace dcp::prepared_field {

inline constexpr std::size_t kFieldHeaderSize = 32;
inline constexpr std::size_t kMaxFieldResultBytes = 32 * 1024 * 1024;
inline constexpr std::size_t kMaxFieldCells = 4000000;

enum class FieldWireFailureCode
{
    kInvalidArgument,
    kCapacity,
};

struct FieldWireFailure
{
    FieldWireFailureCode code;
    std::string message;
};

/** @brief BTL1 固定头与连续 double64 场的无状态、有界编解码；不依赖 JSON、protobuf 或传输实现。 */
class FieldWireFormat
{
public:
    /** @brief 编码完整场，所有整数及 IEEE754 binary64 均按小端写入。
     * @param result 维度和线程数必须为正，TLout 必须完整且有限。
     * @param maxBytes 包含 32 字节头的调用方结果上限，不能放宽协议硬上限。
     * @return 正文字节或输入/容量诊断；标准库分配异常由调用边界处理。
     */
    static std::variant<std::string, FieldWireFailure> Encode(
        const FastAcousticResult& result, std::size_t maxBytes = kMaxFieldResultBytes
    );
    /** @brief 解码并建立有效完整场；先校验头、尺寸和容量，再分配 TLout。
     * @param bytes 借用完整结果正文，仅在调用期间使用。
     * @param maxBytes 包含头的调用方结果上限，不能放宽协议硬上限。
     * @return 场值或格式/容量诊断；标准库分配异常由调用边界处理。
     */
    static std::variant<FastAcousticResult, FieldWireFailure> Decode(
        std::string_view bytes, std::size_t maxBytes = kMaxFieldResultBytes
    );
};

}  // namespace dcp::prepared_field
#endif  // DCP_PREPARED_FIELD_FIELD_WIRE_FORMAT_H
