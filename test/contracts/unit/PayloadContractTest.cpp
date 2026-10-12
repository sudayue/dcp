#include <string>
#include <type_traits>
#include <utility>

#include <gtest/gtest.h>

#include "contracts/PayloadContract.h"

namespace {
using dcp::execution_contract::ExecutionPayload;
TEST(PayloadContractTest, OwnedBytesMoveWithEncodingAndPreserveEmbeddedZero)
{
    static_assert(!std::is_copy_constructible_v<ExecutionPayload>);
    static_assert(std::is_nothrow_move_constructible_v<ExecutionPayload>);
    const auto encoding = dcp::PayloadEncoding::kProtobuf;
    ExecutionPayload payload(encoding, std::string("a\0b", 3));
    ExecutionPayload moved(std::move(payload));
    EXPECT_EQ(moved.Encoding(), encoding);
    EXPECT_EQ(moved.ByteSize(), 3U);
    EXPECT_EQ(moved.Bytes(), std::string("a\0b", 3));
    EXPECT_EQ(std::move(moved).TakeBytes(), std::string("a\0b", 3));
    EXPECT_EQ(moved.ByteSize(), 0U);
    EXPECT_EQ(moved.Encoding(), encoding);
}
TEST(PayloadContractTest, UnknownAndUnspecifiedEncodingsAreRejected)
{
    ExecutionPayload payload;
    payload.Bytes() = "bytes";
    EXPECT_TRUE(dcp::ValidatePayloadEncoding(payload.Encoding()));
    EXPECT_FALSE(dcp::ValidatePayloadEncoding(dcp::PayloadEncoding::kJson));
    EXPECT_FALSE(dcp::ValidatePayloadEncoding(dcp::PayloadEncoding::kProtobuf));
    // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
    EXPECT_TRUE(dcp::ValidatePayloadEncoding(static_cast<dcp::PayloadEncoding>(77)));
    EXPECT_EQ(payload.ByteSize(), 5U);
    EXPECT_EQ(payload.Encoding(), dcp::PayloadEncoding::kUnspecified);
}
}  // namespace
