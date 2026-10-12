#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>

#include <gtest/gtest.h>
#include <spdlog/sinks/ostream_sink.h>
#include <spdlog/sinks/rotating_file_sink.h>
#include <unistd.h>

#include "infra/log/Log.h"
#include "infra/log/LogConfig.h"

namespace dcp::log {
namespace {
class LogMacroTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_previous = spdlog::default_logger();
        m_logger =
            std::make_shared<spdlog::logger>("macro-test", std::make_shared<spdlog::sinks::ostream_sink_mt>(m_output));
        m_logger->set_pattern("%s:%# %v");
        spdlog::set_default_logger(m_logger);
    }
    void TearDown() override { spdlog::set_default_logger(m_previous); }
    std::ostringstream m_output;
    std::shared_ptr<spdlog::logger> m_previous;
    std::shared_ptr<spdlog::logger> m_logger;
};

TEST_F(LogMacroTest, DisabledMessagesDoNotEvaluateArguments)
{
    m_logger->set_level(spdlog::level::off);
    int evaluations = 0;
    INFOLOG("%d", ++evaluations);
    WARNLOG("%d", ++evaluations);
    ERRLOG("%d", ++evaluations);
    EXPECT_EQ(evaluations, 0);
    EXPECT_TRUE(m_output.str().empty());
}

TEST_F(LogMacroTest, BacktracePreservesDisabledMessageAndSource)
{
    m_logger->set_level(spdlog::level::err);
    m_logger->enable_backtrace(4);
    int evaluations = 0;
    INFOLOG("backtrace=%d", ++evaluations);
    EXPECT_EQ(evaluations, 1);
    EXPECT_TRUE(m_output.str().empty());
    m_logger->dump_backtrace();
    EXPECT_NE(m_output.str().find("LogMacroTest.cpp:"), std::string::npos);
    EXPECT_NE(m_output.str().find("backtrace=1"), std::string::npos);
}

TEST_F(LogMacroTest, DebugArgumentsFollowBuildMode)
{
    m_logger->set_level(spdlog::level::debug);
    int evaluations = 0;
    DBGLOG("debug=%d", ++evaluations);
#ifdef NDEBUG
    EXPECT_EQ(evaluations, 0);
#else
    EXPECT_EQ(evaluations, 1);
#endif
}

TEST_F(LogMacroTest, FileOpeningFailureCanBeRetriedAndMissingParentIsCreated)
{
    const LogConfig config;
    EXPECT_THROW(Init(config, "/dev/null/dcp.log"), spdlog::spdlog_ex);
    const auto directory = std::filesystem::temp_directory_path() / ("dcp-log-sink-" + std::to_string(::getpid()));
    const auto path = directory / "missing" / "service.log";
    Init(config, path.string());
    INFOLOG("file-message=%d", 7);
    spdlog::default_logger()->flush();
    std::ifstream input(path);
    const std::string text((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    EXPECT_NE(text.find("file-message=7"), std::string::npos);
    EXPECT_NE(text.find("LogMacroTest.cpp:"), std::string::npos);
    std::filesystem::remove_all(directory);
}
}  // namespace
}  // namespace dcp::log
