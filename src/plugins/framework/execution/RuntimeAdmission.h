/** @brief 同一插件实例的逻辑会话与实际持有输入总账；不拥有任何Runtime。 */
#ifndef DCP_PLUGINS_FRAMEWORK_EXECUTION_RUNTIME_ADMISSION_H
#define DCP_PLUGINS_FRAMEWORK_EXECUTION_RUNTIME_ADMISSION_H

#include <cstddef>
#include <memory>

namespace dcp::plugin {
class RuntimeAdmissionLease;
struct RuntimeAdmissionSnapshot
{
    std::size_t sessions = 0;
    std::size_t inputSize = 0;  ///< 仍持有的输入逻辑长度，文件与内存只计一份，不表示驻留内存。
    bool stopping = false;
};
class RuntimeAdmission final
{
public:
    RuntimeAdmission(std::size_t maxSessions, std::size_t maxInputSize);
    std::shared_ptr<RuntimeAdmissionLease> AcquireSession(std::size_t bytes);
    std::shared_ptr<RuntimeAdmissionLease> AcquireInputs(std::size_t bytes);
    void Close();
    RuntimeAdmissionSnapshot Snapshot() const;
    /** @brief 冻结的会话容量，供正式运行机制与广告一致性校验。 */
    std::size_t MaxSessions() const noexcept;

private:
    friend class RuntimeAdmissionLease;
    struct State;
    std::shared_ptr<State> m_state;
};
/** @brief 预留持续到实际业务、通知捕获和传输借用释放；逻辑回包不会主动撤销。 */
class RuntimeAdmissionLease final
{
public:
    ~RuntimeAdmissionLease();
    RuntimeAdmissionLease(const RuntimeAdmissionLease&) = delete;
    RuntimeAdmissionLease& operator=(const RuntimeAdmissionLease&) = delete;
    /** @brief 转交部分输入长度准入，不改变总占用；会话名额仍归原租约。 */
    std::shared_ptr<RuntimeAdmissionLease> SplitInputs(std::size_t bytes);

private:
    friend class RuntimeAdmission;
    RuntimeAdmissionLease(std::shared_ptr<RuntimeAdmission::State> state, std::size_t bytes, bool session);
    std::shared_ptr<RuntimeAdmission::State> m_state;
    std::size_t m_size;  ///< 本租约持有的输入容量，单位字节。
    bool m_session;
    bool m_reserved = false;
};
}  // namespace dcp::plugin
#endif
