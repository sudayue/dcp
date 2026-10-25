/**
 * @file YamlReaderTest.cpp
 * @brief YAML 基础读取器测试
 */

#include <array>
#include <filesystem>
#include <fstream>
#include <limits>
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

TEST_F(YamlReaderTest, ConvertsIntegerMiBAndPreservesLegacyBytesWithoutRounding)
{
    const YamlReader reader(WriteYaml("resources:\n  limit_mib: 3\n  legacy_bytes: 3145729\n  zero_mib: 0\n"));
    EXPECT_EQ(reader.GetBytes("resources.limit_mib", "resources.limit_bytes", 42), 3U * 1024 * 1024);
    EXPECT_EQ(reader.GetBytes("resources.legacy_mib", "resources.legacy_bytes", 42), 3145729U);
    EXPECT_EQ(reader.GetBytes("resources.zero_mib", "resources.zero_bytes", 42), 0U);
}

TEST_F(YamlReaderTest, UsesCallerByteDefaultOnlyWhenBothMemoryKeysAreMissing)
{
    const YamlReader reader(WriteYaml("resources: {}\n"));
    EXPECT_EQ(reader.GetBytes("resources.limit_mib", "resources.limit_bytes", 3145729), 3145729U);
    EXPECT_EQ(reader.GetBytes("resources.limit_mib", "resources.limit_bytes", 0), 0U);
    EXPECT_FALSE(reader.Contains("resources.limit_mib"));
    EXPECT_FALSE(reader.Contains("resources.limit_bytes"));
}

TEST_F(YamlReaderTest, RejectsBothMemoryUnitKeysIncludingEqualValuesAndNull)
{
    for (const auto* values :
         {"limit_mib: 2\nlimit_bytes: 2097152\n", "limit_mib: null\nlimit_bytes: 2097152\n",
          "limit_mib: 2\nlimit_bytes: null\n", "limit_mib: null\nlimit_bytes: null\n"}) {
        SCOPED_TRACE(values);
        const YamlReader reader(WriteYaml(values));
        try {
            (void)reader.GetBytes("limit_mib", "limit_bytes", 42);
            FAIL() << "同一额度同时配置两种单位必须明确拒绝";
        } catch (const std::runtime_error& error) {
            const std::string message(error.what());
            EXPECT_NE(message.find("不能同时出现"), std::string::npos);
            EXPECT_NE(message.find("limit_mib"), std::string::npos);
            EXPECT_NE(message.find("limit_bytes"), std::string::npos);
        }
    }
}

TEST_F(YamlReaderTest, RejectsNegativeFractionalAndNullValuesForEitherMemoryUnit)
{
    for (const auto* key : {"limit_mib", "limit_bytes"}) {
        for (const auto* value : {"-1", "1.5", "null", "true", "[2]"}) {
            SCOPED_TRACE(std::string(key) + ": " + value);
            const YamlReader reader(WriteYaml(std::string(key) + ": " + value + "\n"));
            EXPECT_THROW(reader.GetBytes("limit_mib", "limit_bytes", 42), std::runtime_error);
        }
    }
}

TEST_F(YamlReaderTest, AcceptsLargestRepresentableMemoryValuesAndRejectsMiBOverflow)
{
    constexpr std::size_t kBytesPerMiB = 1024 * 1024;
    constexpr auto kMaxBytes = std::numeric_limits<std::size_t>::max();
    constexpr auto kMaxMiB = kMaxBytes / kBytesPerMiB;
    const YamlReader reader(WriteYaml(
        "maximum_mib: " + std::to_string(kMaxMiB) + "\nmaximum_bytes: " + std::to_string(kMaxBytes) +
        "\noverflow_mib: " + std::to_string(kMaxMiB + 1) + "\noverflow_bytes: " + std::to_string(kMaxBytes) + "0\n"
    ));
    EXPECT_EQ(reader.GetBytes("maximum_mib", "missing_bytes", 42), kMaxMiB * kBytesPerMiB);
    EXPECT_EQ(reader.GetBytes("missing_mib", "maximum_bytes", 42), kMaxBytes);
    EXPECT_THROW(reader.GetBytes("overflow_mib", "missing_bytes", 42), std::runtime_error);
    EXPECT_THROW(reader.GetBytes("missing_mib", "overflow_bytes", 42), std::runtime_error);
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
