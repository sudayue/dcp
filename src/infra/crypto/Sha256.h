/** @brief 同步流式SHA-256；只有完整输入的摘要可以结束成功。 */
#ifndef DCP_INFRA_CRYPTO_SHA256_H
#define DCP_INFRA_CRYPTO_SHA256_H

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>

namespace dcp::crypto {
class Sha256 final
{
public:
    Sha256();
    ~Sha256();
    Sha256(const Sha256&) = delete;
    Sha256& operator=(const Sha256&) = delete;
    /** @brief 同步借用并追加 length 字节；零长度允许空指针。
     * @throws std::invalid_argument 非零长度没有正文；std::runtime_error 已结束或 OpenSSL 更新失败。
     */
    void Update(const void* bytes, std::size_t length);
    /** @brief 完成一次摘要，返回 64 字符小写十六进制；重复结束或 OpenSSL 失败抛异常。 */
    std::string Finish();
    /** @brief 同步计算完整字节串，错误使用与流式接口相同的异常约定。 */
    static std::string Calculate(std::string_view bytes);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
}  // namespace dcp::crypto
#endif
