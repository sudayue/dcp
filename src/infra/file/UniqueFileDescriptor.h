/** @brief 独占文件描述符；锁及读写策略由使用者维护。 */
#ifndef DCP_INFRA_FILE_UNIQUE_FILE_DESCRIPTOR_H
#define DCP_INFRA_FILE_UNIQUE_FILE_DESCRIPTOR_H

#include <utility>

#include <unistd.h>

namespace dcp::file {
class UniqueFileDescriptor final
{
public:
    explicit UniqueFileDescriptor(int descriptor = -1) noexcept
        : m_descriptor(descriptor)
    {
    }
    ~UniqueFileDescriptor() { Close(); }
    UniqueFileDescriptor(const UniqueFileDescriptor&) = delete;
    UniqueFileDescriptor& operator=(const UniqueFileDescriptor&) = delete;
    UniqueFileDescriptor(UniqueFileDescriptor&& other) noexcept
        : m_descriptor(std::exchange(other.m_descriptor, -1))
    {
    }
    UniqueFileDescriptor& operator=(UniqueFileDescriptor&& other) noexcept
    {
        if (this != &other) {
            Close();
            m_descriptor = std::exchange(other.m_descriptor, -1);
        }
        return *this;
    }
    /** @brief 借用描述符；默认值与移动后的对象返回 -1。 */
    int Get() const noexcept { return m_descriptor; }
    /** @brief 撤销所有权并关闭；失败也不重试，防止关闭被系统复用的描述符。 */
    bool Close() noexcept
    {
        const int descriptor = std::exchange(m_descriptor, -1);
        return descriptor < 0 || ::close(descriptor) == 0;
    }

private:
    int m_descriptor;
};
}  // namespace dcp::file

#endif  // DCP_INFRA_FILE_UNIQUE_FILE_DESCRIPTOR_H
