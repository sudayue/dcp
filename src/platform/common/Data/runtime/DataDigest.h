/** @brief 同步流式SHA-256；只有完整输入的摘要可以结束成功。 */
#ifndef DCP_COMMON_DATA_RUNTIME_DATA_DIGEST_H
#define DCP_COMMON_DATA_RUNTIME_DATA_DIGEST_H

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>

namespace dcp::data {
class DataDigest final
{
public:
    DataDigest();
    ~DataDigest();
    DataDigest(const DataDigest&) = delete;
    DataDigest& operator=(const DataDigest&) = delete;
    void Update(const char* bytes, std::size_t length);
    std::string Finish();
    static std::string Sha256(std::string_view bytes);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
}  // namespace dcp::data
#endif