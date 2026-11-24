#ifndef DCP_INFRA_PROCESS_MANAGED_PROCESS_H
#define DCP_INFRA_PROCESS_MANAGED_PROCESS_H

#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

namespace dcp::process {
/** @brief 当前原生进程的受管运行上下文；未设置启动记录环境变量时不改变前台运行行为。
 * 构造在业务初始化前完成身份登记、console 和控制端口，等待看门狗授权；失败抛异常。
 * 对象须覆盖业务资源的整个生命周期；析构关闭管理线程和 console，不代替业务停止。
 */
class ManagedProcess final
{
public:
    using CommandHandler = std::function<bool(std::string_view, const nlohmann::json&)>;
    explicit ManagedProcess(const std::filesystem::path& configPath);
    ~ManagedProcess();
    ManagedProcess(const ManagedProcess&) = delete;
    ManagedProcess& operator=(const ManagedProcess&) = delete;
    /** @brief 发布本次真实解析的描述；不含源 YAML 或管理凭据，解析后、加载业务资源前调用。
     * declaredName 非空时须与启动记录名称一致；名称语义由调用者确定，不解释描述内的业务字段。
     */
    void Describe(nlohmann::json description, std::optional<std::string_view> declaredName = std::nullopt);
    /** @brief 在任何外部业务接纳前持久化本代实例标识，供退出监督使用。 */
    void PublishInstanceId(std::string_view instanceId);
    /** @brief 安装受管扩展命令；锁外同步执行，回调捕获须覆盖在途调用。 */
    void SetCommandHandler(CommandHandler handler);
    /** @brief 业务初始化已完成；登记仍由 Platform 目录独立确认。 */
    void Running(std::string instanceId);
    /** @brief 正常边界记录实际返回码；SIGKILL 等无法执行本方法的退出保持未知。 */
    void Finish(int exitCode) noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
}  // namespace dcp::process
#endif
