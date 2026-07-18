/**
 * @file OperationStatusTest.cpp
 * @brief 公共操作状态协议测试
 */

#include <gtest/gtest.h>

#include "operation_status.pb.h"

namespace dcp {
namespace {

TEST(OperationStatusTest, DefaultStatusIsNotSuccessful)
{
    dcp::v1::OperationStatus status;

    EXPECT_EQ(status.code(), dcp::v1::OPERATION_CODE_UNSPECIFIED);
    EXPECT_NE(status.code(), dcp::v1::OPERATION_CODE_OK);
}

TEST(OperationStatusTest, ProvidesStableCrossModuleCodes)
{
    EXPECT_EQ(dcp::v1::OPERATION_CODE_OK, 1);
    EXPECT_EQ(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, 2);
    EXPECT_EQ(dcp::v1::OPERATION_CODE_NOT_FOUND, 3);
    EXPECT_EQ(dcp::v1::OPERATION_CODE_ALREADY_EXISTS, 4);
    EXPECT_EQ(dcp::v1::OPERATION_CODE_UNAVAILABLE, 5);
    EXPECT_EQ(dcp::v1::OPERATION_CODE_TIMEOUT, 6);
    EXPECT_EQ(dcp::v1::OPERATION_CODE_INTERNAL_ERROR, 7);
    EXPECT_EQ(dcp::v1::OPERATION_CODE_NOT_SUPPORTED, 8);
}

}  // namespace
}  // namespace dcp
