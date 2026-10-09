#include "DataReadLease.h"

#include <algorithm>
#include <exception>
#include <stdexcept>
#include <utility>

#include "DataDigest.h"
#include "DataOptions.h"

namespace dcp::data {
DataReadLease::DataReadLease(DataReference reference, ReadPort read)
    : m_reference(std::move(reference))
    , m_read(std::move(read))
{
    if (!m_read || ValidateReference(m_reference)) {
        throw std::invalid_argument("数据读取租约必须包含有效身份与读取端口");
    }
}

const DataReference& DataReadLease::Reference() const
{
    return m_reference;
}

bool DataReadLease::Read(std::size_t offset, char* buffer, std::size_t length, std::size_t& read, std::string& error)
    const
{
    read = 0;
    if (!m_read || length > kChunkBytes || (length != 0 && !buffer) || offset > m_reference.length ||
        length > m_reference.length - offset) {
        error = "数据读取参数非法";
        return false;
    }
    if (length == 0) {
        return true;
    }
    try {
        return m_read(offset, buffer, length, read, error);
    } catch (const std::exception& exception) {
        error = "数据读取异常：" + std::string(exception.what());
    } catch (...) {
        error = "数据读取发生未知异常";
    }
    return false;
}

std::variant<std::string, DataFailure> DataReadLease::ReadAll() const
{
    try {
        std::string bytes(m_reference.length, '\0');
        DataDigest digest;
        std::size_t offset = 0;
        std::string error;
        while (offset < bytes.size()) {
            std::size_t read = 0;
            const auto length = std::min(kChunkBytes, bytes.size() - offset);
            if (!Read(offset, bytes.data() + offset, length, read, error) || read != length) {
                return DataFailure{"数据获取未完成：" + error};
            }
            digest.Update(bytes.data() + offset, read);
            offset += read;
        }
        if (digest.Finish() != m_reference.sha256) {
            return DataFailure{"数据SHA-256校验失败"};
        }
        return bytes;
    } catch (const std::exception& exception) {
        return DataFailure{"数据获取异常：" + std::string(exception.what())};
    } catch (...) {
        return DataFailure{"数据获取发生未知异常"};
    }
}
}  // namespace dcp::data
