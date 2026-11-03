#include <chrono>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <yaml-cpp/yaml.h>

#include "application/PlatformConfigCommand.h"
#include "application/PlatformOptions.h"
#include "infra/config/YamlReader.h"
#include "infra/identity/Uuid.h"

namespace dcp {
namespace {
PlatformConfigCommand Parse(std::initializer_list<std::string> arguments)
{
    std::vector<std::string> values{"dcp_platform"};
    values.insert(values.end(), arguments.begin(), arguments.end());
    std::vector<char*> argv;
    for (auto& value : values) {
        argv.push_back(value.data());
    }
    return ParsePlatformConfigCommand(static_cast<int>(argv.size()), argv.data());
}

class PlatformConfigCommandTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_original =
            "platform:\n  role: combined\n  rpc_endpoint: 127.0.0.1:8720\n"
            ""
            "  http_port: 8710\n"
            "logging:\n  level: warn\n";
        Write(m_original);
    }
    void TearDown() override { std::filesystem::remove(m_path); }
    void Write(const std::string& content) { std::ofstream(m_path) << content; }
    std::string Read() const
    {
        std::ifstream input(m_path);
        return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    }
    std::string Run(std::initializer_list<std::string> arguments)
    {
        auto command = Parse(arguments);
        command.configPath = m_path;
        std::ostringstream output;
        EXPECT_TRUE(RunPlatformConfigCommand(command, output));
        return output.str();
    }
    std::filesystem::path m_path =
        std::filesystem::temp_directory_path() / ("dcp-config-command-" + GenerateUuidV4() + ".yaml");
    std::string m_original;
};

TEST_F(PlatformConfigCommandTest, DescribeAndCheckUseOfficialValidationWithoutChangingSource)
{
    auto description = nlohmann::json::parse(Run({"--describe_config"}));
    const auto compatibility = description.at("runtime_compatibility");
    ASSERT_EQ(compatibility.size(), 4U);
    EXPECT_TRUE(compatibility.at("dcp_version").is_string());
    EXPECT_FALSE(compatibility.at("dcp_version").get<std::string>().empty());
    EXPECT_TRUE(compatibility.at("rpc_version").is_number_unsigned());
    EXPECT_GT(compatibility.at("rpc_version").get<unsigned int>(), 0U);
    EXPECT_EQ(compatibility.at("system"), "Linux");
    EXPECT_TRUE(compatibility.at("arch") == "x86_64" || compatibility.at("arch") == "aarch64");
    description.erase("runtime_compatibility");
    EXPECT_EQ(
        description,
        (nlohmann::json{
            {"role", "combined"},
            {"rpc_endpoint", "127.0.0.1:8720"},
            {"projection_path", std::filesystem::absolute(kDefaultRuntimeDbPath).lexically_normal().string()},
            {"http_port", 8710},
            {"control_endpoint", ""},
            {"invocation_timeout", 1800},
        })
    );
    EXPECT_TRUE(Run({"--check_config"}).empty());
    EXPECT_EQ(Read(), m_original);
    Write("platform: {role: execution, control_endpoint: '127.0.0.1:8720'}\n");
    EXPECT_THROW(Run({"--check_config"}), std::invalid_argument);
    Write("platform: malformed\n");
    EXPECT_THROW(Run({"--describe_config"}), std::invalid_argument);
}

TEST_F(PlatformConfigCommandTest, DescribesTimeoutInSecondsAndPreservesItWhenChangingRole)
{
    Write("platform: {invocation_timeout: 5400}\n");
    EXPECT_EQ(nlohmann::json::parse(Run({"--describe_config"})).at("invocation_timeout"), 5400);
    const auto candidate = YAML::Load(Run({"--configure_role=execution", "--control_endpoint=127.0.0.1:8721"}));
    EXPECT_EQ(candidate["platform"]["invocation_timeout"].as<int>(), 5400);
    EXPECT_EQ(LoadPlatformOptions(YamlReader::FromNode(candidate)).invocationTimeout, std::chrono::seconds(5400));
    EXPECT_EQ(Read(), "platform: {invocation_timeout: 5400}\n");
}

TEST_F(PlatformConfigCommandTest, InvalidTimeoutDoesNotEmitDescriptionOrCandidate)
{
    Write("platform: {invocation_timeout: 0}\n");
    for (const auto* argument : {"--describe_config", "--check_config", "--configure_role=combined"}) {
        auto command = Parse({argument});
        command.configPath = m_path;
        std::ostringstream output;
        EXPECT_THROW(RunPlatformConfigCommand(command, output), std::invalid_argument);
        EXPECT_TRUE(output.str().empty());
        EXPECT_EQ(Read(), "platform: {invocation_timeout: 0}\n");
    }
}

TEST_F(PlatformConfigCommandTest, UnknownFieldsAllowCandidateWithoutChangingSource)
{
    for (const auto* extra : {"custom: {value: retained}\n", "logging: {leve: DEBUG}\n"}) {
        const auto original = m_original + extra;
        Write(original);
        auto command = Parse({"--configure_role=combined"});
        command.configPath = m_path;
        std::ostringstream output;
        EXPECT_TRUE(RunPlatformConfigCommand(command, output));
        const auto candidate = YAML::Load(output.str());
        EXPECT_EQ(candidate["platform"]["role"].as<std::string>(), "combined");
        EXPECT_EQ(Read(), original);
    }
}

TEST_F(PlatformConfigCommandTest, ConfigureRoleReturnsValidatedCompleteCandidate)
{
    for (const auto* role : {"combined", "control", "execution"}) {
        const auto candidate = YAML::Load(Run(
            {std::string("--configure_role=") + role, "--rpc_endpoint=127.0.0.1:9920",
             "--control_endpoint=127.0.0.1:9921", "--http_port=9910"}
        ));
        const auto options = LoadPlatformOptions(YamlReader::FromNode(candidate));
        EXPECT_EQ(options.rpcEndpoint, "127.0.0.1:9920");
        EXPECT_EQ(options.controlEndpoint, "127.0.0.1:9921");
        EXPECT_EQ(options.httpPort, 9910);
        EXPECT_EQ(candidate["platform"]["role"].as<std::string>(), role);
        EXPECT_EQ(candidate["logging"]["level"].as<std::string>(), "warn");
        EXPECT_EQ(Read(), m_original);
    }
}

TEST_F(PlatformConfigCommandTest, ConfigureRoleValidatesTheFinalCandidateAfterOverrides)
{
    Write("platform: {role: execution, rpc_endpoint: '127.0.0.1:0'}\n");
    const auto candidate =
        YAML::Load(Run({"--configure_role=combined", "--rpc_endpoint=127.0.0.1:9920", "--http_port=9910"}));
    const auto options = LoadPlatformOptions(YamlReader::FromNode(candidate));
    EXPECT_NO_THROW(ValidatePlatformOptions(options));
    EXPECT_EQ(options.role, PlatformRole::kCombined);
    EXPECT_EQ(options.rpcEndpoint, "127.0.0.1:9920");
}

TEST_F(PlatformConfigCommandTest, InvalidCandidateDoesNotEmitYamlOrModifyInput)
{
    for (const auto arguments :
         {std::initializer_list<std::string>{"--configure_role=execution"},
          {"--configure_role=execution", "--control_endpoint=127.0.0.1:8720"},
          {"--configure_role=combined", "--http_port=8720"}}) {
        auto command = Parse(arguments);
        command.configPath = m_path;
        std::ostringstream output;
        EXPECT_THROW(RunPlatformConfigCommand(command, output), std::exception);
        EXPECT_TRUE(output.str().empty());
        EXPECT_EQ(Read(), m_original);
    }
}

TEST_F(PlatformConfigCommandTest, PluginEndpointCandidateChangesOnlyItsBinding)
{
    m_original =
        "instance_name: acoustic\nplatform_endpoint: 127.0.0.1:8720\n"
        "endpoint: 127.0.0.1:8730\ncustom: {threads: 2}\n";
    Write(m_original);
    const auto candidate = YAML::Load(Run({"--configure_plugin_endpoint=127.0.0.1:9920"}));
    EXPECT_EQ(candidate["platform_endpoint"].as<std::string>(), "127.0.0.1:9920");
    EXPECT_EQ(candidate["instance_name"].as<std::string>(), "acoustic");
    EXPECT_EQ(candidate["endpoint"].as<std::string>(), "127.0.0.1:8730");
    EXPECT_EQ(candidate["custom"]["threads"].as<int>(), 2);
    EXPECT_EQ(Read(), m_original);
}

TEST_F(PlatformConfigCommandTest, ExpectedPluginEndpointMigratesOnlyMatchingBindingWithoutPluginExecutable)
{
    m_original =
        "instance_name: model_node01\nplatform_endpoint: 127.0.0.1:8720\n"
        "model_dir: models/saved-model\nexecution_timeout: 3600\ncustom: {threads: 2}\n";
    Write(m_original);
    const auto candidate =
        YAML::Load(Run({"--configure_plugin_endpoint=127.0.0.1:9920", "--expected_plugin_endpoint=127.0.0.1:8720"}));
    EXPECT_EQ(candidate["platform_endpoint"].as<std::string>(), "127.0.0.1:9920");
    EXPECT_EQ(candidate["instance_name"].as<std::string>(), "model_node01");
    EXPECT_EQ(candidate["model_dir"].as<std::string>(), "models/saved-model");
    EXPECT_EQ(candidate["execution_timeout"].as<int>(), 3600);
    EXPECT_EQ(candidate["custom"]["threads"].as<int>(), 2);
    EXPECT_EQ(Read(), m_original);
}

TEST_F(PlatformConfigCommandTest, ExpectedPluginEndpointPreservesIndependentOrExternalSourceBytes)
{
    for (const auto* binding :
         {"", "platform_endpoint: null\n", "platform_endpoint: ''\n", "platform_endpoint: 127.0.0.1:8820\n"}) {
        m_original =
            "# 用户格式和其他节点绑定\r\ninstance_name: model_node01\n" + std::string(binding) + "custom: {threads: 2}";
        Write(m_original);
        EXPECT_EQ(
            Run({"--configure_plugin_endpoint=127.0.0.1:9920", "--expected_plugin_endpoint=127.0.0.1:8720"}), m_original
        );
        EXPECT_EQ(Read(), m_original);
    }
    Write("platform_endpoint: 127.0.0.1:8720\n");
    EXPECT_EQ(Run({"--configure_plugin_endpoint=127.0.0.1:8720", "--expected_plugin_endpoint=127.0.0.1:8720"}), Read());
}

TEST_F(PlatformConfigCommandTest, ExpectedPluginEndpointRejectsInvalidYamlOrBindingWithoutPartialOutput)
{
    for (const auto* source :
         {"[wrong, root]\n", "platform_endpoint: [wrong, binding]\n", "platform_endpoint: {host: invalid}\n",
          "platform_endpoint: 127.0.0.1:0\n", "platform_endpoint: 1234\n"}) {
        Write(source);
        auto command =
            Parse({"--configure_plugin_endpoint=127.0.0.1:9920", "--expected_plugin_endpoint=127.0.0.1:8720"});
        command.configPath = m_path;
        std::ostringstream output;
        EXPECT_THROW(RunPlatformConfigCommand(command, output), std::exception);
        EXPECT_TRUE(output.str().empty());
        EXPECT_EQ(Read(), source);
    }
}

TEST(PlatformConfigCommandParseTest, DefaultsRemainOrdinaryStartup)
{
    const auto command = Parse({});
    EXPECT_EQ(command.mode, PlatformCommandMode::kRun);
    EXPECT_EQ(command.configPath, "conf/platform.yaml");
    std::ostringstream output;
    EXPECT_FALSE(RunPlatformConfigCommand(command, output));
    EXPECT_TRUE(output.str().empty());
    EXPECT_EQ(Parse({"--config=conf/platform.yaml"}).configPath, "conf/platform.yaml");
}

TEST(PlatformConfigCommandParseTest, CandidateReaderOwnsAnIndependentYamlSnapshot)
{
    auto source = YAML::Load("platform: {role: control, rpc_endpoint: '127.0.0.1:9920', http_port: 9910}\n");
    const auto reader = YamlReader::FromNode(source);
    source["platform"]["role"] = "execution";
    source["platform"]["rpc_endpoint"] = "127.0.0.1:0";
    const auto options = LoadPlatformOptions(reader);
    EXPECT_EQ(options.role, PlatformRole::kControl);
    EXPECT_EQ(options.rpcEndpoint, "127.0.0.1:9920");
    EXPECT_THROW(YamlReader::FromNode(YAML::Load("[wrong, root]")), std::runtime_error);
}

TEST(PlatformConfigCommandParseTest, RejectsConflictingUnknownRepeatedOrMisplacedOptions)
{
    for (const auto arguments :
         {std::initializer_list<std::string>{"--describe_config", "--check_config"},
          {"--describe_config", "--describe_config"},
          {"--configure_role=unknown"},
          {"--configure_role="},
          {"--config=a", "--config=b"},
          {"--config"},
          {"--rpc_endpoint=127.0.0.1:9000"},
          {"--configure_role=combined", "--http_port=0"},
          {"--configure_role=combined", "--http_port=65536"},
          {"--configure_role=combined", "--http_port=1x"},
          {"--configure_role=combined", "--http_port=9000", "--http_port=9001"},
          {"--configure_role=combined", "--rpc_endpoint=127.0.0.1:9000", "--rpc_endpoint=127.0.0.1:9001"},
          {"--configure_role=combined", "--control_endpoint=0.0.0.0:9000"},
          {"--configure_plugin_endpoint=127.0.0.1:0"},
          {"--configure_plugin_endpoint=127.0.0.1:9000", "--http_port=9001"},
          {"--expected_plugin_endpoint=127.0.0.1:8720"},
          {"--configure_role=combined", "--expected_plugin_endpoint=127.0.0.1:8720"},
          {"--configure_plugin_endpoint=127.0.0.1:9000", "--expected_plugin_endpoint=127.0.0.1:0"},
          {"--configure_plugin_endpoint=127.0.0.1:9000", "--expected_plugin_endpoint=127.0.0.1:8720",
           "--expected_plugin_endpoint=127.0.0.1:8820"},
          {"--unknown"}}) {
        EXPECT_THROW(Parse(arguments), std::exception);
    }
}
}  // namespace
}  // namespace dcp
