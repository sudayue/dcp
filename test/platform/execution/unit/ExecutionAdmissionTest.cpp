/** @brief 任务准入、停止与排空规则 */
#include <stdexcept>

#include <gtest/gtest.h>

#include "execution/ExecutionAdmission.h"
#include "execution/ExecutionTypes.h"

namespace dcp {
namespace {
TEST(ExecutionAdmissionTest, CapacityAndStop)
{
    ExecutionAdmission admission(1);
    EXPECT_FALSE(admission.TryAcquire());
    ASSERT_TRUE(admission.Start());
    ASSERT_TRUE(admission.TryAcquire());
    EXPECT_FALSE(admission.TryAcquire());
    admission.Release();
    ASSERT_TRUE(admission.TryAcquire());
    admission.BeginStop();
    EXPECT_FALSE(admission.TryAcquire());
    EXPECT_FALSE(admission.IsDrained());
    admission.FinishStop();
    EXPECT_EQ(NodeExecutionState::kStopping, admission.State());
    admission.Release();
    EXPECT_TRUE(admission.IsDrained());
    admission.FinishStop();
    EXPECT_EQ(NodeExecutionState::kStopped, admission.State());
    EXPECT_FALSE(admission.Start());
}
TEST(ExecutionAdmissionTest, ZeroCapacityIsConfigurationError)
{
    EXPECT_THROW({ ExecutionAdmission admission(0); }, std::invalid_argument);
}
}  // namespace
}  // namespace dcp
