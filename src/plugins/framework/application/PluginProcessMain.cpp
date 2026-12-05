#include "PluginProcessMain.h"

#include <chrono>
#include <exception>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <utility>

#include <brpc/server.h>
#include <gflags/gflags.h>
#include <nlohmann/json.hpp>

#include "HostProcessExitGuard.h"
#include "PluginHostApp.h"
#include "PluginIdentityResolver.h"
#include "PluginInstanceSetup.h"
#include "infra/config/RuntimeCompatibility.h"
#include "infra/log/Log.h"
#include "infra/log/LogConfig.h"
#include "infra/process/ManagedProcess.h"
#include "transport/RpcLimits.h"

DEFINE_string(config, "", "实例 YAML 文件；路径相对安装根工作目录");
DEFINE_bool(inspect, false, "输出插件发布或包元数据");
DEFINE_bool(describe_config, false, "校验实例配置并输出运维描述，随后退出");
DEFINE_bool(verify, false, "核验插件配置与业务资源，随后退出");

namespace brpc {
DECLARE_bool(graceful_quit_on_sigterm);
}

namespace dcp::plugin {
struct PluginCommand::Session
{
    explicit Session(const std::string& config)
        : managed(config)
    {
    }
    process::ManagedProcess managed;
};

void PluginCommand::TrackIdentityInput()
{
    descriptionInputs.push_back(std::filesystem::absolute(DefaultPluginIdentityPath()).lexically_normal().string());
}

std::optional<std::string> FindBuiltinDisplayName(std::string_view pluginId, std::string& error)
{
    auto result = ResolvePluginIdentity(pluginId);
    if (!result.identity) {
        error = std::move(result.message);
        return std::nullopt;
    }
    if (!result.identity->adapter.empty()) {
        error = "内置插件的加载适配器不匹配";
        return std::nullopt;
    }
    return std::move(result.identity->displayName);
}

std::optional<PluginIdentity> FindModelIdentity(
    std::string_view functionType, std::string_view externalName, std::string& error
)
{
    auto result = ResolveModelIdentity({std::string(functionType), std::string(externalName)});
    if (!result.identity) {
        error = std::move(result.message);
        return std::nullopt;
    }
    auto& identity = *result.identity;
    return PluginIdentity{
        std::move(identity.pluginId), std::move(identity.displayName), std::move(identity.functionType),
        std::move(identity.modelId)
    };
}

void AddPluginRuntimeCompatibility(nlohmann::json& description)
{
    description["runtime_compatibility"] = DescribeRuntimeCompatibility();
}

int RunPluginMain(int argc, char** argv, std::string_view component, const std::function<int(PluginCommand&)>& handler)
{
    gflags::ParseCommandLineFlags(&argc, &argv, true);
    PluginCommand command;
    command.config = FLAGS_config;
    std::unique_ptr<PluginCommand::Session> session;
    const auto printInputs = [&command] {
        if (command.mode == PluginCommandMode::kDescribeConfig) {
            std::cerr << "DCP_DESCRIPTION_INPUTS=" << nlohmann::json(command.descriptionInputs).dump() << '\n';
        }
    };
    try {
        const auto inspectionModes =
            static_cast<int>(FLAGS_describe_config) + static_cast<int>(FLAGS_inspect) + static_cast<int>(FLAGS_verify);
        if (inspectionModes > 1) {
            throw std::invalid_argument("describe_config、inspect 与 verify 不能同时启用");
        }
        if (FLAGS_inspect) {
            command.mode = PluginCommandMode::kInspect;
        } else if (FLAGS_describe_config) {
            command.mode = PluginCommandMode::kDescribeConfig;
        } else if (FLAGS_verify) {
            command.mode = PluginCommandMode::kVerify;
        } else {
            session = std::make_unique<PluginCommand::Session>(command.config);
            command.m_session = session.get();
        }
        const auto code = handler(command);
        if (code != 0) {
            printInputs();
        }
        if (session) {
            session->managed.Finish(code);
        }
        return code;
    } catch (const std::exception& error) {
        std::cerr << component << " 进程失败：" << error.what() << '\n';
        printInputs();
        if (session) {
            session->managed.Finish(1);
        }
        log::Shutdown();
        return 1;
    }
}

PluginExecutionConfig PreparePluginExecution(const Plugin& plugin, const PluginLaunchOptions& options)
{
    return PreparePluginInstance(plugin, MakePluginProcessOptions(options), "").execution.author;
}

nlohmann::json DescribePluginConfiguration(
    const Plugin& plugin, const PluginLaunchOptions& launch, PluginInstanceFields fields
)
{
    const auto options = MakePluginProcessOptions(launch);
    if (fields == PluginInstanceFields::kRequired) {
        ValidatePluginProcessOptions(options);
    }
    const auto configuration = PreparePluginInstance(plugin, options, "");
    return DescribePluginInstance(plugin, options, configuration);
}

struct PluginProcessAccess
{
    static process::ManagedProcess* Management(const PluginCommand* command)
    {
        return command && command->m_session ? &command->m_session->managed : nullptr;
    }
};

int RunPluginProcess(PluginLaunchOptions launch, PluginCreator creator, const PluginCommand* command)
{
    return RunConfiguredPluginProcess(
        MakePluginProcessOptions(launch), [&](auto&) { return std::move(creator); }, command
    );
}

int RunConfiguredPluginProcess(
    PluginProcessOptions options, const std::function<PluginCreator(PluginProcessOptions&)>& configure,
    const PluginCommand* command
)
{
    brpc::FLAGS_graceful_quit_on_sigterm = true;
    // brpc 首次查询时才注册信号；装配前安装，启动期间的退出请求也由同一机制保留。
    static_cast<void>(brpc::IsAskedToQuit());
    brpc::FLAGS_max_body_size = kMaxRpcMessageBodyBytes;
    log::InitStartup(options.logging);
    auto creator = configure(options);
    ValidatePluginProcessOptions(options);
    log::Init(options.logging, options.logFile);
    int exitCode = 0;
    {
        PluginHostApp app(std::move(options), std::move(creator), PluginProcessAccess::Management(command));
        // 初始加载失败也可能产生在途借用，启动之前即挂接独立退出保障。
        HostProcessExitGuard exitGuard(app.ShutdownSignal());
        try {
            std::string error;
            if (!app.Start(error)) {
                ERRLOG("插件启动失败：%s", error.c_str());
                exitCode = 1;
            } else {
                const auto status = app.Status();
                if (status) {
                    INFOLOG(
                        "插件已启动：plugin_id=%s version=%s instance_id=%s",
                        status->advertisement.contract.release.pluginId.c_str(),
                        status->advertisement.contract.release.version.c_str(), status->instanceId.c_str()
                    );
                }
                if (!app.RunUntilAskedToQuit()) {
                    exitCode = 2;
                }
            }
        } catch (const std::exception& error) {
            ERRLOG("插件启动观察或运行异常：%s", error.what());
            exitCode = 1;
        } catch (...) {
            ERRLOG("插件启动观察或运行发生未知异常");
            exitCode = 1;
        }
        // 即使装配回滚未排空，也在独立退出保障仍有效时完成停止。
        if (!app.Stop()) {
            HostProcessExitGuard::Fail();
        }
    }
    log::Shutdown();
    return exitCode;
}
}  // namespace dcp::plugin
