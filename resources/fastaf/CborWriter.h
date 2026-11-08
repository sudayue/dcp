#ifndef DCP_FAST_ACOUSTIC_CBOR_WRITER_H
#define DCP_FAST_ACOUSTIC_CBOR_WRITER_H

#include <algorithm>
#include <array>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include <tinycbor/cbor.h>

#include "FastAcousticOutput.h"

namespace fast_acoustic_result {
/** @brief 借用检查点与原核载荷，同步写入唯一最终正文；异常不跨越C回调。 */
class CborWriter final
{
public:
    explicit CborWriter(const FastAcousticOutputOptions& options)
        : m_options(options)
    {
        m_bytes.reserve(std::min<std::size_t>(4096, Limit()));
        cbor_encoder_init_writer(&root, Append, this);
    }
    CborEncoder Map(CborEncoder& parent, std::size_t size)
    {
        CborEncoder child;
        Call(cbor_encoder_create_map(&parent, &child, size));
        return child;
    }
    CborEncoder Array(CborEncoder& parent, std::size_t size)
    {
        CborEncoder child;
        Call(cbor_encoder_create_array(&parent, &child, size));
        return child;
    }
    void End(CborEncoder& parent, CborEncoder& child) { Call(cbor_encoder_close_container_checked(&parent, &child)); }
    void Text(CborEncoder& parent, std::string_view value)
    {
        Call(cbor_encode_text_string(&parent, value.data(), value.size()));
    }
    void UInt(CborEncoder& parent, std::uint64_t value) { Call(cbor_encode_uint(&parent, value)); }
    void Boolean(CborEncoder& parent, bool value) { Call(cbor_encode_boolean(&parent, value)); }
    /** @brief 按本段载荷提示预留，并为后续小段保留至多6.25%、64KiB余量。
     * 避免大数组后的少量元数据触发整正文扩容；不维护独立精确计长，实际追加仍检查额度。
     */
    void ReserveAdditional(std::size_t bytes)
    {
        const auto remaining = Limit() - m_bytes.size();
        const auto payload = std::min(bytes, remaining);
        const auto padding = std::min({std::size_t{64 * 1024}, bytes / 16, remaining - payload});
        m_bytes.reserve(m_bytes.size() + payload + padding);
    }
    template <typename TValue>
    void Typed(CborEncoder& parent, const TValue* values, std::size_t count)
    {
        constexpr auto tag = TypedTag<TValue>();
        Call(cbor_encode_tag(&parent, tag));
        m_swapWidth = sizeof(TValue);
        try {
            Call(cbor_encode_byte_string(&parent, reinterpret_cast<const std::uint8_t*>(values), count * sizeof(TValue))
            );
        } catch (...) {
            ResetPayload();
            throw;
        }
        ResetPayload();
    }
    /** @brief 多频原场保持各段借用，只在最终正文连续写出一次，不分配全量平铺数组。
     * @note 固定TinyCBOR 0.6公开writer模式仅将data/length交给回调；nullptr为占位而非跨段指针。
     * 回调不解引用占位，逐段追加实际原核缓冲。仅在同步库调用期间启用段模式。
     */
    void ComplexGroups(CborEncoder& parent, const std::vector<std::vector<std::complex<float>>>& groups)
    {
        std::size_t bytes = 0;
        for (const auto& group : groups) {
            const auto size = group.size() * sizeof(std::complex<float>);
            if (size > Limit() - bytes)
                throw std::length_error("声学完整结果超过额度");
            bytes += size;
        }
        Call(cbor_encode_tag(&parent, TypedTag<float>()));
        m_complexGroups = &groups;
        m_swapWidth = sizeof(float);
        try {
            Call(cbor_encode_byte_string(&parent, nullptr, bytes));
        } catch (...) {
            ResetPayload();
            throw;
        }
        ResetPayload();
    }
    std::string Finish()
    {
        if (m_error)
            std::rethrow_exception(m_error);
        Checkpoint();
        return std::move(m_bytes);
    }
    CborEncoder root;

private:
    template <typename TValue>
    static constexpr CborTag TypedTag()
    {
        if constexpr (std::is_same_v<TValue, std::uint8_t>)
            return 64;
        else if constexpr (std::is_same_v<TValue, std::uint32_t>)
            return 70;
        else if constexpr (std::is_same_v<TValue, std::int32_t>)
            return 78;
        else if constexpr (std::is_same_v<TValue, float>)
            return 85;
        else {
            static_assert(std::is_same_v<TValue, double>);
            return 86;
        }
    }
    std::size_t Limit() const { return std::min(m_options.maxResultBytes, kMaxResultBytes); }
    void Checkpoint() const
    {
        if (m_options.checkpoint)
            m_options.checkpoint();
    }
    void ResetPayload()
    {
        m_complexGroups = nullptr;
        m_swapWidth = 0;
    }
    void Call(CborError error)
    {
        if (m_error)
            std::rethrow_exception(m_error);
        if (error)
            throw std::runtime_error(std::string("CBOR编码失败：") + cbor_error_string(error));
    }
    void AppendBytes(const void* data, std::size_t bytes, bool payload)
    {
        if (!bytes) {
            Checkpoint();
            return;
        }
        const auto* source = static_cast<const char*>(data);
        const auto chunkBytes = payload ? std::size_t{4096 * sizeof(double)} : bytes;
        const std::uint16_t marker = 1;
        const bool littleEndian = *reinterpret_cast<const std::uint8_t*>(&marker) == 1;
        for (std::size_t offset = 0; offset < bytes; offset += chunkBytes) {
            Checkpoint();
            const auto count = std::min(chunkBytes, bytes - offset);
            if (count > Limit() - m_bytes.size())
                throw std::length_error("声学完整结果超过额度");
            const auto start = m_bytes.size();
            m_bytes.append(source + offset, count);
            if (payload && !littleEndian && m_swapWidth > 1) {
                for (auto i = start; i < m_bytes.size(); i += m_swapWidth)
                    std::reverse(m_bytes.begin() + i, m_bytes.begin() + i + m_swapWidth);
            }
        }
    }
    static CborError Append(void* opaque, const void* data, std::size_t bytes, CborEncoderAppendType type) noexcept
    {
        auto& self = *static_cast<CborWriter*>(opaque);
        if (self.m_error)
            return CborErrorOutOfMemory;
        try {
            const bool payload = type == CborEncoderAppendStringData;
            if (payload && self.m_complexGroups) {
                for (const auto& group : *self.m_complexGroups) {
                    constexpr std::size_t kChunk = 4096;
                    for (std::size_t offset = 0; offset < group.size(); offset += kChunk) {
                        const auto count = std::min(kChunk, group.size() - offset);
                        self.AppendBytes(group.data() + offset, count * sizeof(std::complex<float>), true);
                    }
                }
            } else {
                self.AppendBytes(data, bytes, payload);
            }
            return CborNoError;
        } catch (...) {
            self.m_error = std::current_exception();
            return CborErrorOutOfMemory;
        }
    }
    const FastAcousticOutputOptions& m_options;
    std::string m_bytes;
    std::exception_ptr m_error;
    std::size_t m_swapWidth = 0;
    const std::vector<std::vector<std::complex<float>>>* m_complexGroups = nullptr;
};
}  // namespace fast_acoustic_result
#endif
