#include "PlatformConfigCommand.h"

#include <charconv>
#include <chrono>
#include <fstream>
#include <iterator>
#include <ostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include <nlohmann/json.hpp>
#include <yaml-cpp/yaml.h>

#include "PlatformOptions.h"
#include "infra/config/YamlReader.h"
#include "infra/net/Endpoint.h"

namespace dcp {
namespace {
std::string RoleName(PlatformRole role)
{
    switch (role) {
        case PlatformRole::kCombined:
            return "combined";
        case PlatformRole::kControl:
            return "control";
        case PlatformRole::kExecution:
            return "execution";
    }
    throw std::invalid_argument("Platform 角色无效");
}

void SelectMode(PlatformConfigCommand& command, PlatformCommandMode mode)
{
    if (command.mode != PlatformCommandMode::kRun) {
        throw std::invalid_argument("配置检查、描述和候选生成模式不能混用或重复");
    }
    command.mode = mode;
}

std::string ArgumentValue(std::string_view argument)
{
    const auto separator = argument.find('=');
    if (separator == std::string_view::npos || separator + 1 == argument.size()) {
        throw std::invalid_argument("配置参数必须使用 --名称=非空值");
    }
    return std::string(argument.substr(separator + 1));
}

void SetEndpoint(std::optional<std::string>& target, std::string value)
{
    if (target) {
        throw std::invalid_argument("配置端点覆盖参数重复");
    }
    net::RequireFixed("候选端点", value);
    target = std::move(value);
}
}  // namespace

PlatformConfigCommand ParsePlatformConfigCommand(int argc, char* argv[])
{
    PlatformConfigCommand command;
    bool configuredPath = false;
    for (int index = 1; index < argc; ++index) {
        const std::string_view argument(argv[index]);
        const auto name = argument.substr(0, argument.find('='));
        if (name == "--config") {
            if (configuredPath) {
                throw std::invalid_argument("--config 参数重复");
            }
            command.configPath = ArgumentValue(argument);
            configuredPath = true;
        } else if (argument == "--describe_config") {
            SelectMode(command, PlatformCommandMode::kDescribe);
        } else if (argument == "--check_config") {
            SelectMode(command, PlatformCommandMode::kCheck);
        } else if (name == "--configure_role") {
            SelectMode(command, PlatformCommandMode::kConfigureRole);
            command.role = ArgumentValue(argument);
            if (command.role != "combined" && command.role != "control" && command.role != "execution") {
                throw std::invalid_argument("--configure_role 必须为 combined/control/execution");
            }
        } else if (name == "--configure_plugin_endpoint") {
            SelectMode(command, PlatformCommandMode::kConfigurePluginEndpoint);
            command.pluginEndpoint = ArgumentValue(argument);
            net::RequireFixed("插件候选 platform_endpoint", command.pluginEndpoint);
        } else if (name == "--expected_plugin_endpoint") {
            SetEndpoint(command.expectedPluginEndpoint, ArgumentValue(argument));
        } else if (name == "--rpc_endpoint") {
            SetEndpoint(command.rpcEndpoint, ArgumentValue(argument));
        } else if (name == "--control_endpoint") {
            SetEndpoint(command.controlEndpoint, ArgumentValue(argument));
        } else if (name == "--http_port") {
            const auto value = ArgumentValue(argument);
            int port = 0;
            const auto parsed = std::from_chars(value.data(), value.data() + value.size(), port);
            if (command.httpPort || parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() ||
                port <= 0 || port > 65535) {
                throw std::invalid_argument("--http_port 必须是唯一的 1 至 65535 整数");
            }
            command.httpPort = port;
        } else {
            throw std::invalid_argument("未知 Platform 参数：" + std::string(argument));
        }
    }
    if ((command.rpcEndpoint || command.controlEndpoint || command.httpPort) &&
        command.mode != PlatformCommandMode::kConfigureRole) {
        throw std::invalid_argument("端点和端口覆盖只用于 --configure_role 候选生成");
    }
    if (command.expectedPluginEndpoint && command.mode != PlatformCommandMode::kConfigurePluginEndpoint) {
        throw std::invalid_argument("--expected_plugin_endpoint 只用于插件绑定候选生成");
    }
    return command;
}

nlohmann::json DescribePlatformOptions(const PlatformOptions& options)
{
    return nlohmann::json{
        {"role", RoleName(options.role)},
        {"rpc_endpoint", options.rpcEndpoint},
        {"projection_path", std::filesystem::absolute(options.projection.dbPath).lexically_normal().string()},
        {"http_port", options.httpPort},
        {"control_endpoint", options.controlEndpoint},
        {"invocation_timeout", std::chrono::duration_cast<std::chrono::seconds>(options.invocationTimeout).count()}
    };
}

bool RunPlatformConfigCommand(const PlatformConfigCommand& command, std::ostream& output)
{
    if (command.mode == PlatformCommandMode::kRun) {
        return false;
    }
    if (command.mode == PlatformCommandMode::kCheck || command.mode == PlatformCommandMode::kDescribe) {
        const auto options = LoadPlatformOptions(command.configPath);
        ValidatePlatformOptions(options);
        if (command.mode == PlatformCommandMode::kDescribe) {
            output << DescribePlatformOptions(options).dump() << '\n';
        }
        return true;
    }
    std::ifstream input(command.configPath, std::ios::binary);
    if (!input) {
        throw std::runtime_error("无法读取候选 YAML 文件：" + command.configPath.string());
    }
    const std::string source{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    if (input.bad()) {
        throw std::runtime_error("候选 YAML 文件读取失败：" + command.configPath.string());
    }
    auto root = YAML::Load(source);
    if (!root.IsMap()) {
        throw std::invalid_argument("候选 YAML 根节点必须是映射");
    }
    if (command.mode == PlatformCommandMode::kConfigurePluginEndpoint) {
        net::RequireFixed("插件候选 platform_endpoint", command.pluginEndpoint);
        if (command.expectedPluginEndpoint) {
            net::RequireFixed("插件原 platform_endpoint", *command.expectedPluginEndpoint);
            const auto& original = root;
            const auto binding = original["platform_endpoint"];
            if (!binding.IsDefined() || binding.IsNull()) {
                output << source;
                return true;
            }
            if (!binding.IsScalar()) {
                throw std::invalid_argument("插件 platform_endpoint 必须为标量字符串或空值");
            }
            const auto endpoint = binding.as<std::string>();
            if (!endpoint.empty()) {
                net::RequireFixed("插件原 platform_endpoint", endpoint);
            }
            if (endpoint != *command.expectedPluginEndpoint || endpoint == command.pluginEndpoint) {
                // 未迁移的合法外部/独立绑定保持原始正文，避免部署端误把重新序列化识别为地址变更。
                output << source;
                return true;
            }
        }
        root["platform_endpoint"] = command.pluginEndpoint;
    } else {
        if (!root["platform"].IsMap()) {
            throw std::invalid_argument("候选配置必须包含 platform 映射");
        }
        auto platform = root["platform"];
        platform["role"] = command.role;
        if (command.rpcEndpoint) {
            platform["rpc_endpoint"] = *command.rpcEndpoint;
        }
        if (command.controlEndpoint) {
            platform["control_endpoint"] = *command.controlEndpoint;
        }
        if (command.httpPort) {
            platform["http_port"] = *command.httpPort;
        }
        ValidatePlatformOptions(LoadPlatformOptions(YamlReader::FromNode(root)));
    }
    output << YAML::Dump(root) << '\n';
    return true;
}
}  // namespace dcp
