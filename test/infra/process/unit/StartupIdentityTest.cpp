#include <cstdlib>
#include <stdexcept>

#include <gtest/gtest.h>

#include "infra/process/StartupIdentity.h"

namespace dcp::process {
TEST(StartupIdentityTest, MissingIdentityUsesAppGeneration)
{
    unsetenv("DCP_INSTANCE_ID");
    EXPECT_FALSE(TakeInitialInstanceId());
}
TEST(StartupIdentityTest, ValidIdentityIsConsumedAndNotInherited)
{
    const std::string identity = "12345678-1234-4567-89ab-123456789abc";
    setenv("DCP_INSTANCE_ID", identity.c_str(), 1);
    EXPECT_EQ(TakeInitialInstanceId(), identity);
    EXPECT_EQ(std::getenv("DCP_INSTANCE_ID"), nullptr);
    EXPECT_FALSE(TakeInitialInstanceId());
}
TEST(StartupIdentityTest, RejectsEmptyMalformedAndNonCanonicalIdentity)
{
    for (const char* value :
         {"", "abc", "12345678-1234-1567-89ab-123456789abc", "12345678-1234-4567-89AB-123456789ABC"}) {
        setenv("DCP_INSTANCE_ID", value, 1);
        EXPECT_THROW(TakeInitialInstanceId(), std::invalid_argument);
        EXPECT_EQ(std::getenv("DCP_INSTANCE_ID"), nullptr);
    }
}
}  // namespace dcp::process
