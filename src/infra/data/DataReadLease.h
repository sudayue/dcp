/** @brief 不依赖传输协议的拥有型数据读取租约。 */
#ifndef DCP_INFRA_DATA_DATA_READ_LEASE_H
#define DCP_INFRA_DATA_DATA_READ_LEASE_H

#include <chrono>
#include <functional>
#include <string>
#include <variant>

#include "contracts/DataReference.h"

namespace dcp::data {
struct DataFailure
{
    std::string message;
};

/** @brief 读取端口捕获实际租约所有者，覆盖分块读取、释放及客户端许可归还的整个尾部。 */
class DataReadLease final
{
public:
    using ReadPort = std::function<bool(std::size_t, char*, std::size_t, std::size_t&, std::string&)>;
    /** @brief reference 必须有效且 read 非空；失败抛出 std::invalid_argument。 */
    DataReadLease(DataReference reference, ReadPort read);
    DataReadLease(DataReadLease&&) noexcept = default;
    DataReadLease& operator=(DataReadLease&&) noexcept = default;
    DataReadLease(const DataReadLease&) = delete;
    DataReadLease& operator=(const DataReadLease&) = delete;
    const DataReference& Reference() const;
    /** @brief 有界读取；输入非法、端口失败或异常返回 false 并填充 error，零长度无需发起读取。 */
    bool Read(std::size_t offset, char* buffer, std::size_t length, std::size_t& read, std::string& error) const;
    /** @brief 分块取得完整拥有字节并核对长度和 SHA-256；失败返回 DataFailure，不交付部分成功。 */
    std::variant<std::string, DataFailure> ReadAll() const;

private:
    DataReference m_reference;
    ReadPort m_read;
};
using DataReadResult = std::variant<DataReadLease, DataFailure>;
/** @brief 数据读取能力返回拥有型租约，端口捕获实际通信或存储所有者。 */
using DataReadPort = std::function<
    DataReadResult(const DataReference&, const std::string&, std::chrono::steady_clock::time_point, std::function<bool()>)>;
}  // namespace dcp::data

#endif
