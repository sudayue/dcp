#include "DataReadLease.h"

#include <algorithm>
#include <exception>
#include <stdexcept>
#include <utility>

#include "DataDigest.h"
#include "DataOptions.h"

namespace dcp::data {
DataReadLease::DataReadLease(DataReference reference, ReadPort read, ConsumePort consume)
    : m_reference(std::move(reference))
    , m_read(std::move(read))
    , m_consume(std::move(consume))
{
    if (!m_read || ValidateReference(m_reference)) {
        throw std::invalid_argument("数据读取租约必须包含有效身份与读取端口");
    }
}

const DataReference& DataReadLease::Reference() const
{
    return m_reference;
}

std::optional<DataFailure> DataReadLease::Read(std::size_t offset, char* buffer, std::size_t length, std::size_t& read)
    const
{
    read = 0;
    if (!m_read || length > kChunkBytes || (length != 0 && !buffer) || offset > m_reference.length ||
        length > m_reference.length - offset) {
        return DataFailure{DataCode::kInvalidArgument, "数据读取参数非法"};
    }
    if (length == 0) {
        return std::nullopt;
    }
    try {
        auto failure = m_read(offset, buffer, length, read);
        if (!failure && read != length) {
            return DataFailure{DataCode::kIntegrityFailure, "数据获取未完成：分块长度不一致"};
        }
        return failure;
    } catch (const std::exception& exception) {
        return DataFailure{DataCode::kStorageFailure, "数据读取异常：" + std::string(exception.what())};
    } catch (...) {
        return DataFailure{DataCode::kStorageFailure, "数据读取发生未知异常"};
    }
}
std::optional<DataFailure> DataReadLease::ConfirmConsumption(DataConsumption consumption) const
{
    if (consumption.reference != m_reference || !m_consume) {
        return DataFailure{DataCode::kUnauthorized, "数据读取能力不拥有本次消费确认端口"};
    }
    try {
        return m_consume(std::move(consumption));
    } catch (const std::exception& exception) {
        return DataFailure{DataCode::kTransportFailure, "消费确认异常：" + std::string(exception.what())};
    } catch (...) {
        return DataFailure{DataCode::kTransportFailure, "消费确认发生未知异常"};
    }
}
std::variant<std::string, DataFailure> DataReadLease::ReadAll() const
{
    try {
        std::string bytes(m_reference.length, '\0');
        DataDigest digest;
        std::size_t offset = 0;
        while (offset < bytes.size()) {
            std::size_t read = 0;
            const auto length = std::min(kChunkBytes, bytes.size() - offset);
            if (auto failure = Read(offset, bytes.data() + offset, length, read)) {
                return std::move(*failure);
            }
            digest.Update(bytes.data() + offset, read);
            offset += read;
        }
        if (digest.Finish() != m_reference.sha256) {
            return DataFailure{DataCode::kIntegrityFailure, "数据SHA-256校验失败"};
        }
        return bytes;
    } catch (const std::exception& exception) {
        return DataFailure{DataCode::kStorageFailure, "数据获取异常：" + std::string(exception.what())};
    } catch (...) {
        return DataFailure{DataCode::kStorageFailure, "数据获取发生未知异常"};
    }
}
}  // namespace dcp::data
