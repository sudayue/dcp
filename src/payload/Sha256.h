/** @brief 同步流式SHA-256；只有完整输入的摘要可以结束成功。 */
#ifndef DCP_PAYLOAD_SHA256_H
#define DCP_PAYLOAD_SHA256_H

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>

namespace dcp::payload {
class Sha256 final
{
public:
    Sha256();
    ~Sha256();
    Sha256(const Sha256&) = delete;
    Sha256& operator=(const Sha256&) = delete;
    void Update(const char* bytes, std::size_t length);
    std::string Finish();
    static std::string Calculate(std::string_view bytes);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
}  // namespace dcp::payload
#endif