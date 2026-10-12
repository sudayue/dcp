#include <string>
#include <type_traits>
#include <utility>

#include <gtest/gtest.h>

#include "contracts/PayloadContract.h"

namespace {
using dcp::execution_contract::ExecutionPayload;
TEST(PayloadContractTest, OwnedBytesMoveWithOneSchemaAndPreserveEmbeddedZero)
{
    static_assert(!std::is_copy_constructible_v<ExecutionPayload>);
    static_assert(std::is_nothrow_move_constructible_v<ExecutionPayload>);
    const dcp::PayloadSchema schema{"test.data", 1, dcp::execution_contract::PayloadEncoding::kProtobuf};
    ExecutionPayload payload(schema, std::string("a\0b", 3));
    ExecutionPayload moved(std::move(payload));
    EXPECT_EQ(moved.Schema(), schema);
    EXPECT_EQ(moved.ByteSize(), 3U);
    EXPECT_EQ(moved.Bytes(), std::string("a\0b", 3));
    EXPECT_EQ(std::move(moved).TakeBytes(), std::string("a\0b", 3));
    EXPECT_EQ(moved.ByteSize(), 0U);
    EXPECT_EQ(moved.Schema(), schema);
}
TEST(PayloadContractTest, CandidateSchemaCanBeEstablishedWithoutChangingOwnedBytes)
{
    ExecutionPayload payload;
    payload.Bytes() = "bytes";
    payload.SetSchema({"test.data", 2, dcp::execution_contract::PayloadEncoding::kJson});
    EXPECT_FALSE(dcp::ValidatePayloadSchema(payload.Schema()));
    EXPECT_EQ(payload.ByteSize(), 5U);
    EXPECT_EQ(payload.Schema().version, 2U);
}
}  // namespace
