
#include "Sha256.h"

#include <array>
#include <stdexcept>

#include <openssl/evp.h>

namespace dcp::crypto {
struct Sha256::Impl
{
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> context{EVP_MD_CTX_new(), &EVP_MD_CTX_free};
    bool finished = false;
};
Sha256::Sha256()
    : m_impl(std::make_unique<Impl>())
{
    if (!m_impl->context || EVP_DigestInit_ex(m_impl->context.get(), EVP_sha256(), nullptr) != 1) {
        throw std::runtime_error("无法初始化数据SHA-256");
    }
}
Sha256::~Sha256() = default;
void Sha256::Update(const void* bytes, std::size_t length)
{
    if (length != 0 && !bytes) {
        throw std::invalid_argument("SHA-256 非空正文缺少字节指针");
    }
    if (m_impl->finished || EVP_DigestUpdate(m_impl->context.get(), bytes, length) != 1) {
        throw std::runtime_error("数据SHA-256更新失败或已结束");
    }
}
std::string Sha256::Finish()
{
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned int length = 0;
    if (m_impl->finished || EVP_DigestFinal_ex(m_impl->context.get(), digest.data(), &length) != 1 || length != 32) {
        throw std::runtime_error("完成数据SHA-256失败或已结束");
    }
    m_impl->finished = true;
    constexpr std::string_view kHex = "0123456789abcdef";
    std::string hash;
    hash.reserve(64);
    for (unsigned int index = 0; index < length; ++index) {
        hash.push_back(kHex[digest[index] >> 4]);
        hash.push_back(kHex[digest[index] & 15]);
    }
    return hash;
}
std::string Sha256::Calculate(std::string_view bytes)
{
    Sha256 digest;
    digest.Update(bytes.data(), bytes.size());
    return digest.Finish();
}
}  // namespace dcp::crypto
