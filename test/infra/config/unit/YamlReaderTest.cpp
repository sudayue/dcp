/**
 * @file YamlReaderTest.cpp
 * @brief YAML 基础读取器测试
 */

#include <array>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "infra/config/YamlReader.h"

namespace dcp {
namespace {

TEST(ConfigPathTest, UsesFirstExactPrefixAndPreservesDefaultForUnrelatedArguments)
{
    std::array<std::string, 4> arguments{"platform", "--conf", "--config=first.yaml", "--config=second.yaml"};
    std::array argv{arguments[0].data(), arguments[1].data(), arguments[2].data(), arguments[3].data()};
    EXPECT_EQ(ParseConfigPath(static_cast<int>(argv.size()), argv.data(), "default.yaml"), "first.yaml");
    EXPECT_EQ(ParseConfigPath(2, argv.data(), "default.yaml"), "default.yaml");
    EXPECT_EQ(ParseConfigPath(0, argv.data(), "default.yaml"), "default.yaml");
}

TEST(ConfigPathTest, EmptyFirstValueIsNotReplacedByDefaultOrLaterArgument)
{
    std::array<std::string, 3> arguments{"platform", "--config=", "--config=later.yaml"};
    std::array argv{arguments[0].data(), arguments[1].data(), arguments[2].data()};
    EXPECT_TRUE(ParseConfigPath(static_cast<int>(argv.size()), argv.data(), "default.yaml").empty());
}
class YamlReaderTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_directory = std::filesystem::temp_directory_path() / "dcp_yaml_reader_test";
        std::filesystem::create_directories(m_directory);
    }

    void TearDown() override { std::filesystem::remove_all(m_directory); }

    std::filesystem::path WriteYaml(const std::string& content)
    {
        const std::filesystem::path path = m_directory / "config.yaml";
        std::ofstream output(path);
        output << content;
        return path;
    }

    std::filesystem::path m_directory;
};

TEST_F(YamlReaderTest, ReadsNestedValuesAndSequences)
{
    const YamlReader reader(WriteYaml(R"(
worker:
  endpoint: "127.0.0.1:8720"
  max_tasks: 8
  removed_key: null
  hosts: ["plugin-a", "plugin-b"]
)"));

    EXPECT_TRUE(reader.Has("worker.endpoint"));
    EXPECT_TRUE(reader.Contains("worker.removed_key"));
    EXPECT_FALSE(reader.Has("worker.removed_key"));
    EXPECT_FALSE(reader.Contains("worker.missing"));
    EXPECT_FALSE(reader.Has("worker.missing"));
    EXPECT_EQ(reader.Get<std::string>("worker.endpoint"), "127.0.0.1:8720");
    EXPECT_EQ(reader.Get<int>("worker.max_tasks"), 8);
    EXPECT_EQ(reader.Get<std::vector<std::string>>("worker.hosts"), (std::vector<std::string>{"plugin-a", "plugin-b"}));
}

TEST_F(YamlReaderTest, UsesDefaultOnlyWhenPathIsMissing)
{
    const YamlReader reader(WriteYaml("worker:\n  max_tasks: 8\n  label: invalid\n"));

    EXPECT_EQ(reader.GetOr<int>("worker.max_tasks", 4), 8);
    EXPECT_EQ(reader.GetOr<int>("worker.missing", 4), 4);
    EXPECT_THROW(reader.GetOr<int>("worker.label", 4), std::runtime_error);
}

TEST_F(YamlReaderTest, MissingLookupsDoNotInsertConfigurationNodes)
{
    const YamlReader reader(WriteYaml("worker:\n  max_tasks: 8\n  optional: null\n  invalid: text\n"));
    auto worker = reader.Get<YAML::Node>("worker");

    EXPECT_FALSE(reader.Contains("worker.missing_contains"));
    EXPECT_FALSE(worker.remove("missing_contains"));
    EXPECT_FALSE(reader.Has("worker.missing_has"));
    EXPECT_FALSE(worker.remove("missing_has"));
    EXPECT_THROW(reader.Get<int>("worker.missing_get"), std::runtime_error);
    EXPECT_FALSE(worker.remove("missing_get"));
    EXPECT_EQ(reader.GetOr<int>("worker.missing_default", 4), 4);
    EXPECT_FALSE(worker.remove("missing_default"));
    int tasks = 4;
    reader.Fill("worker.missing_fill", tasks);
    EXPECT_EQ(tasks, 4);
    EXPECT_FALSE(worker.remove("missing_fill"));

    EXPECT_TRUE(reader.Contains("worker.optional"));
    EXPECT_FALSE(reader.Has("worker.optional"));
    EXPECT_THROW(reader.Get<int>("worker.optional"), std::runtime_error);
    EXPECT_EQ(reader.GetOr<int>("worker.optional", tasks), 4);
    reader.Fill("worker.optional", tasks);
    EXPECT_EQ(tasks, 4);
    EXPECT_THROW(reader.Get<int>("worker.invalid"), std::runtime_error);
    EXPECT_THROW(reader.GetOr<int>("worker.invalid", 4), std::runtime_error);
    EXPECT_THROW(reader.Fill("worker.invalid", tasks), std::runtime_error);
    EXPECT_EQ(tasks, 4);
    EXPECT_EQ(reader.Get<int>("worker.max_tasks"), 8);
    EXPECT_TRUE(reader.Contains("worker.optional"));
    EXPECT_EQ(worker.size(), 3U);
}

TEST_F(YamlReaderTest, ReportsMissingAndInvalidValues)
{
    const YamlReader reader(WriteYaml("worker:\n  max_tasks: invalid\n"));

    EXPECT_THROW(reader.Get<int>("worker.missing"), std::runtime_error);
    EXPECT_THROW(reader.Get<int>("worker.max_tasks"), std::runtime_error);
}

TEST_F(YamlReaderTest, FillPreservesDefaultsForMissingNullAndFailedConversion)
{
    const YamlReader reader(WriteYaml("worker:\n  max_tasks: 8\n  optional: null\n  invalid: text\n"));
    int tasks = 4;
    reader.Fill("worker.missing", tasks);
    EXPECT_EQ(tasks, 4);
    reader.Fill("worker.optional", tasks);
    EXPECT_EQ(tasks, 4);
    EXPECT_EQ(reader.GetOr<int>("worker.optional", tasks), 4);
    EXPECT_THROW(reader.Fill("worker.invalid", tasks), std::runtime_error);
    EXPECT_EQ(tasks, 4);
    reader.Fill("worker.max_tasks", tasks);
    EXPECT_EQ(tasks, 8);
    EXPECT_EQ(reader.Get<int>("worker.max_tasks"), 8);
}

TEST_F(YamlReaderTest, RejectsMissingFileAndNonMapRoot)
{
    EXPECT_THROW(YamlReader(m_directory / "missing.yaml"), std::runtime_error);
    EXPECT_THROW(YamlReader(WriteYaml("- item\n")), std::runtime_error);
}

}  // namespace
}  // namespace dcp
