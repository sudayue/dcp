/** @brief 本地任务载荷；内存字节与文件读取权互斥，移动后不复制正文。 */
#ifndef DCP_INFRA_PAYLOAD_PAYLOAD_H
#define DCP_INFRA_PAYLOAD_PAYLOAD_H

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

#include "infra/storage/FileStore.h"

namespace dcp::payload {
inline constexpr std::size_t kChunkBytes = 1024 * 1024;
enum class PayloadResidence
{
    kHot,
    kCold
};
/** @brief 已完整接收的本地载荷，不包含远端端点、消费凭证或任务状态。 */
class Payload final
{
public:
    using MemoryOwner = std::unique_ptr<void, void (*)(void*) noexcept>;

    Payload() = default;
    explicit Payload(std::string bytes);
    explicit Payload(storage::FileLease file);
    /** @brief 接管外部分配的完整内存正文。owner 必须保持 bytes 有效，释放动作可能在其他线程执行。 */
    static Payload AdoptMemory(std::string_view bytes, MemoryOwner owner);
    /** @brief 仅当拥有者由指定释放函数管理时借用其上下文。 */
    void* BorrowOwner(void (*release)(void*) noexcept) const noexcept;
    bool IsAdoptedMemory() const noexcept;
    Payload(Payload&&) noexcept = default;
    Payload& operator=(Payload&& other) noexcept;
    Payload(const Payload&) = delete;
    Payload& operator=(const Payload&) = delete;

    std::size_t ByteSize() const noexcept;
    bool IsMemory() const noexcept;
    /** @brief 完整读入文件正文后才释放临时文件；失败保留原载荷。 */
    std::optional<storage::FileFailure> MakeHot();
    /** @brief 冷正文完整提交临时文件后才销毁内存正文；失败保持内存正文。 */
    std::optional<storage::FileFailure> Spill(storage::FileStore& store);
    /** @brief 借用内存正文，直到载荷被移动、替换或释放。文件正文应通过 Read 读取。 */
    std::string_view MemoryBytes() const;
    void Release() noexcept;
    /** @brief 按偏移读取至已知边界；借用缓冲仅持续到返回，失败不返回截断成功。 */
    bool Read(std::size_t offset, char* buffer, std::size_t length, std::size_t& bytesRead, std::string& error) const;
    /** @brief 将完整载荷转为算法字节；超限或读取失败不交付部分结果。
     * 字符串直接移动；外部缓冲按需转换为字符串；文件分块读取。完整成功后释放原资源。
     */
    std::variant<std::string, storage::FileFailure> TakeBytes(std::size_t maxBytes) &&;

private:
    struct AdoptedMemory
    {
        std::string_view bytes;
        MemoryOwner owner;
    };
    std::variant<std::string, storage::FileLease, AdoptedMemory> m_body;
};

/** @brief 逐块接收一个本地载荷，完整校验前不向任务交付正文。
 * 调用方须先预留任务名额；本对象额外预留文件预算，不承担任务接纳。
 * Write/Finish 由调用方串行调用，未完成即销毁时自动回滚。
 */
class PayloadReceiver final
{
public:
    struct ExternalBuffer
    {
        Payload::MemoryOwner owner;
        bool (*append)(void*, std::string_view);
        std::string_view (*view)(void*);
    };
    /** @brief 将已预算的接收写入外部内存；只有完整接收成功才移交该内存。 */
    static PayloadReceiver BeginExternal(std::size_t length, ExternalBuffer buffer);
    /** @brief 热载荷在内存中接收；冷载荷直接写文件，空载荷不创建文件。
     * 文件写入者拥有 Store 的必要资源，Begin 返回后可独立于 Store 存活。
     */
    static std::variant<PayloadReceiver, storage::FileFailure> Begin(
        std::size_t length, std::size_t maxBytes, storage::FileStore& store,
        PayloadResidence residence = PayloadResidence::kHot
    );
    /** @brief 只在内存中完整接收；超长或分配失败明确返回错误，不回退文件。
     * 完整正文通过 Finish 移交，失败或销毁时释放。
     */
    static std::variant<PayloadReceiver, storage::FileFailure> BeginMemory(std::size_t length, std::size_t maxBytes);
    /** @brief 转交接收责任；移后对象的 Write/Finish 返回 kNotReady，赋值回滚原有未完成正文。 */
    PayloadReceiver(PayloadReceiver&&) noexcept;
    PayloadReceiver& operator=(PayloadReceiver&&) noexcept;
    ~PayloadReceiver();
    PayloadReceiver(const PayloadReceiver&) = delete;
    PayloadReceiver& operator=(const PayloadReceiver&) = delete;
    std::optional<storage::FileFailure> Write(std::string_view bytes);
    /** @brief 只交付一次完整拥有载荷；短输入、校验或写入失败均不交付部分结果。 */
    std::variant<Payload, storage::FileFailure> Finish();

private:
    explicit PayloadReceiver(std::size_t length);
    storage::FileFailure Fail(storage::FileFailure failure);

    std::size_t m_length;
    std::size_t m_received = 0;
    // string/FileWriter 表示接收中；FileFailure 表示失败；monostate 表示已转交或已移动。
    std::variant<std::string, storage::FileWriter, storage::FileFailure, std::monostate, ExternalBuffer> m_body;
};
}  // namespace dcp::payload

#endif
