/** @file RegistrationSession.h
 * @brief 不依赖 RPC 的主动注册、续租与重建会话。
 */
#ifndef DCP_PLUGINS_FRAMEWORK_REGISTRATION_REGISTRATION_SESSION_H
#define DCP_PLUGINS_FRAMEWORK_REGISTRATION_REGISTRATION_SESSION_H

#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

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
    /** @brief 回调由会话拥有，须有界返回；回调可查询状态，不得等待自身会话停止或登记就绪。 */
    RegistrationSession(RegistrationSessionOptions options, RegistrationTransport transport);
    ~RegistrationSession();

    RegistrationSession(const RegistrationSession&) = delete;
    RegistrationSession& operator=(const RegistrationSession&) = delete;
    RegistrationSession(RegistrationSession&&) = delete;
    RegistrationSession& operator=(RegistrationSession&&) = delete;

    /** @brief 完成首次登记尝试后启动维护线程；true 表示已启动，登记事实通过 IsRegistered 查询。
     * 并发启动等待同一启动代次；停止期间的启动等待该次停止完成，不跨代领取旧结果。
     */
    bool Start();
    /** @brief 串行停止并排空在途控制面调用；并发调用等待同一停止代次，重复调用幂等。
     * 不得从登记/续租回调等待自身；外围宿主以独立收尾线程约束整代停止期限。
     */
    void Stop();
    bool IsRegistered() const;
    /** @brief 有界等待当前启动代次登记成功；停止、代次更换、期限或中断返回 false。
     * 中断查询须有界返回，在内部锁外调用，不得等待自身会话停止；查询间隔最多 50ms。
     */
    bool WaitUntilRegistered(std::chrono::steady_clock::time_point deadline, std::function<bool()> interrupted = {});

private:
    enum class State
    {
        kStopped,
        kStarting,
        kRunning,
        kStopping,
    };

    // 每个等待者保留所属启动/停止代次，避免重启后观察到下一代完成。
    struct Transition
    {
        bool completed = false;
        bool succeeded = false;
    };

    bool IsStopping() const;
    bool WaitFor(std::chrono::milliseconds duration);
    bool RegisterOnce();
    void Run();

    RegistrationSessionOptions m_options;
    RegistrationTransport m_transport;
    mutable std::mutex m_mutex;
    std::condition_variable m_condition;
    State m_state = State::kStopped;
    bool m_registered = false;
    std::thread m_thread;
    std::shared_ptr<Transition> m_transition;
    std::shared_ptr<Transition> m_stopTransition;
};

}  // namespace dcp
#endif  // DCP_PLUGINS_FRAMEWORK_REGISTRATION_REGISTRATION_SESSION_H
