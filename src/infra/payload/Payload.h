/** @brief 本地任务载荷；内存字节与文件读取权互斥，移动后不复制正文。 */
#ifndef DCP_INFRA_PAYLOAD_PAYLOAD_H
#define DCP_INFRA_PAYLOAD_PAYLOAD_H

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

#include "infra/memory/MemoryBudget.h"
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
    Payload() = default;
    explicit Payload(std::string bytes, memory::MemoryLease memory = {});
    explicit Payload(storage::FileLease file);
    Payload(Payload&&) noexcept = default;
    Payload& operator=(Payload&& other) noexcept;
    Payload(const Payload&) = delete;
    Payload& operator=(const Payload&) = delete;

    std::size_t ByteSize() const noexcept;
    bool IsMemory() const noexcept;
    std::optional<std::string> PublishedToken(const storage::FileStore& store, const std::string& objectId) const;
    /** @brief 为正在使用或即将使用的正文取得内存，成功才释放临时文件；失败保留原载荷。 */
    std::optional<storage::FileFailure> MakeHot(
        const std::shared_ptr<memory::MemoryBudget>& budget,
        memory::MemoryPriority priority = memory::MemoryPriority::kNormal
    );
    /** @brief 冷正文完整提交临时文件后才释放内存及其租约；失败保持内存正文。 */
    std::optional<storage::FileFailure> Spill(storage::FileStore& store);
    const std::string& MemoryBytes() const;
    memory::MemoryLease TakeMemoryLease() noexcept;
    void Release() noexcept;
    /** @brief 按偏移读取至已知边界；借用缓冲仅持续到返回，失败不返回截断成功。 */
    bool Read(std::size_t offset, char* buffer, std::size_t length, std::size_t& bytesRead, std::string& error) const;
    /** @brief 在调用方已取得内存预算后转为算法字节；超限或读取失败不交付部分结果。
     * 内存分支直接移动；文件分支分块读取，完整成功后立即释放原文件读取权。
     */
    std::variant<std::string, storage::FileFailure> TakeBytes(std::size_t maxBytes) &&;

private:
    // 正文先析构，之后才归还其内存；移动时租约随正文转交。
    memory::MemoryLease m_memory;
    std::variant<std::string, storage::FileLease> m_body;
};

/** @brief 逐块接收一个本地载荷，完整校验前不向任务交付正文。
 * 调用方须先预留任务和内存预算；本对象额外预留文件预算，不承担任务接纳。
 * Write/Finish 由调用方串行调用，未完成即销毁时自动回滚。
 */
class PayloadReceiver final
{
public:
    /** @brief 热载荷先申请统一内存预算，失败退到文件；冷载荷直接写文件，空载荷不创建文件。
     * 文件写入者拥有 Store 的必要资源，Begin 返回后可独立于 Store 存活。
     */
    static std::variant<PayloadReceiver, storage::FileFailure> Begin(
        std::size_t length, std::size_t maxBytes, storage::FileStore& store,
        const std::shared_ptr<memory::MemoryBudget>& budget = {}, PayloadResidence residence = PayloadResidence::kHot
    );
    /** @brief 直接写入调用方已预留的最终对象；提交后保留登记，由业务保留期管理。
     * 小结果也直接写文件，避免缓存文件与最终文件重复写入；失败不发布完整结果。
     */
    static std::variant<PayloadReceiver, storage::FileFailure> BeginReserved(
        std::size_t length, storage::FileStore& store, const std::string& objectId, std::string_view expectedToken = {}
    );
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
    enum class FileRetention
    {
        kTemporary,
        kRetained
    };
    PayloadReceiver(std::size_t length, FileRetention retention);
    storage::FileFailure Fail(storage::FileFailure failure);

    std::size_t m_length;
    std::size_t m_received = 0;
    FileRetention m_retention;
    memory::MemoryLease m_memory;
    // string/FileWriter 表示接收中；FileFailure 表示失败；monostate 表示已转交或已移动。
    std::variant<std::string, storage::FileWriter, storage::FileFailure, std::monostate> m_body;
};
}  // namespace dcp::payload

#endif
