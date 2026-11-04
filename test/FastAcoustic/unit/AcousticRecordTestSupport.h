#ifndef DCP_FAST_ACOUSTIC_RECORD_TEST_SUPPORT_H
#define DCP_FAST_ACOUSTIC_RECORD_TEST_SUPPORT_H

#include <cstddef>
#include <cstdint>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

#include "AcousticResultCodec.h"

namespace dcp::fast_acoustic_test {
using RecordFields = std::map<std::string, double>;

/** @brief 按独立夹具的字段表读取测试值；i32、u8和float均可由double精确表示。 */
inline RecordFields ReadRecordFields(const nlohmann::json& layout, std::string_view bytes, std::size_t offset)
{
    const auto& format = layout.at("format").get_ref<const std::string&>();
    const auto& fields = layout.at("fields");
    if (format.size() != fields.size() + 1 || format.front() != '<')
        throw std::runtime_error("独立记录夹具格式无效");
    const auto begin = offset;
    RecordFields result;
    for (std::size_t i = 0; i < fields.size(); ++i) {
        double value;
        switch (format[i + 1]) {
            case 'i':
                value = fast_acoustic_result::ReadScalar<std::int32_t>(bytes, offset);
                offset += sizeof(std::int32_t);
                break;
            case 'B':
                value = fast_acoustic_result::ReadScalar<std::uint8_t>(bytes, offset);
                offset += sizeof(std::uint8_t);
                break;
            case 'f':
                value = fast_acoustic_result::ReadScalar<float>(bytes, offset);
                offset += sizeof(float);
                break;
            case 'd':
                value = fast_acoustic_result::ReadScalar<double>(bytes, offset);
                offset += sizeof(double);
                break;
            default:
                throw std::runtime_error("独立记录夹具含未知标量类型");
        }
        result.emplace(fields[i].get<std::string>(), value);
    }
    if (offset - begin != layout.at("size").get<std::size_t>())
        throw std::runtime_error("独立记录夹具长度不一致");
    return result;
}
}  // namespace dcp::fast_acoustic_test
#endif
