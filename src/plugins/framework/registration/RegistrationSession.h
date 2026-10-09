/** @file RegistrationSession.h
 * @brief 不依赖 RPC 的主动注册、续租与重建会话。
 */
#ifndef DCP_PLUGINS_FRAMEWORK_REGISTRATION_REGISTRATION_SESSION_H
#define DCP_PLUGINS_FRAMEWORK_REGISTRATION_REGISTRATION_SESSION_H

#include <chrono>
#include <functional>
#include <memory>
#include <string>

namespace dcp {

/** @brief 一次控制面交互的事实；接收响应与登记被接受分别表达。 */
struct RegistrationAttempt
{
    bool transportSucceeded = false;
    bool accepted = false;
    std::string message;
};

/** @brief 拥有完整请求的传输回调；外围注入 RPC，Runtime 不依赖生成协议或 Channel。 */
struct RegistrationTransport
{
    std::function<RegistrationAttempt()> registerPlugin;
    std::function<RegistrationAttempt()> heartbeat;
};

struct RegistrationSessionOptions
{
    std::chrono::milliseconds heartbeatInterval{5000};
    std::chrono::milliseconds initialRetryBackoff{1000};
};

class RegistrationSession final
{
public:
    /** @brief 回调由会话拥有，须有界返回；回调可查询状态，不得等待自身会话停止。 */
    RegistrationSession(RegistrationSessionOptions options, RegistrationTransport transport);
    ~RegistrationSession();

    RegistrationSession(const RegistrationSession&) = delete;
    RegistrationSession& operator=(const RegistrationSession&) = delete;

    /** @brief 完成首次登记尝试后启动维护线程；true 表示已启动，登记事实通过 IsRegistered 查询。 */
    bool Start();
    /** @brief 串行停止并排空在途控制面调用；重复调用幂等。 */
    void Stop();
    bool IsRegistered() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

}  // namespace dcp
#endif  // DCP_PLUGINS_FRAMEWORK_REGISTRATION_REGISTRATION_SESSION_H
