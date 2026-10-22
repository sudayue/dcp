#include <stdexcept>
#include <string>

#include <gtest/gtest.h>
#include <unistd.h>

#include "infra/process/ProcessIdentity.h"

namespace dcp::process {
namespace {
std::string Stat(const std::string& ticks)
{
    std::string stat = "123 (名称 ) 含空格\n及括号)) S";
    for (int field = 4; field < 22; ++field) {
        stat += " 0";
    }
    return stat + " " + ticks + " 0 0";
}
TEST(ProcessIdentityTest, PreservesRawTicksAndHandlesCommDelimiters)
{
    EXPECT_EQ(ParseProcessStartTicks(Stat("1234567890123")), 1234567890123ULL);
}
TEST(ProcessIdentityTest, RejectsMissingMalformedAndOverflowedTicks)
{
    EXPECT_THROW(ParseProcessStartTicks("invalid"), std::invalid_argument);
    EXPECT_THROW(ParseProcessStartTicks("123 (name) S 0"), std::invalid_argument);
    for (const auto* ticks : {"0", "-1", "12abc", "18446744073709551616"}) {
        EXPECT_THROW(ParseProcessStartTicks(Stat(ticks)), std::invalid_argument);
    }
}
TEST(ProcessIdentityTest, SamplesActualProcessWithoutInventingIdentity)
{
    const auto first = ReadCurrentProcessIdentity();
    const auto second = ReadCurrentProcessIdentity();
    EXPECT_EQ(first.pid, getpid());
    EXPECT_GT(first.startTicks, 0U);
    EXPECT_EQ(first.startTicks, second.startTicks);
}
}  // namespace
}  // namespace dcp::process
