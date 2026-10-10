#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>

#include <gtest/gtest.h>

#include "contracts/PayloadContract.h"

namespace {
TEST(PayloadContractTest, PayloadTransitionsKeepOneSchemaAndRejectMismatchedReferenceOrBytes)
{
    using dcp::execution_contract::ExecutionPayload;
    using dcp::execution_contract::PayloadEncoding;
    const dcp::PayloadSchema schema{"test.data", 2, PayloadEncoding::kProtobuf};
    ExecutionPayload payload(schema, "abc");
    dcp::data::DataReference reference{
        "11111111-1111-4111-8111-111111111111",
        "22222222-2222-4222-8222-222222222222",
        "33333333-3333-4333-8333-333333333333",
        schema,
        3,
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"
    };
    auto mismatched = reference;
    ++mismatched.schema.version;
    EXPECT_THROW(payload.Externalize(mismatched), std::invalid_argument);
    EXPECT_EQ(payload.InlineData(), "abc");
    mismatched = reference;
    ++mismatched.length;
    EXPECT_THROW(payload.Externalize(mismatched), std::invalid_argument);
    payload.Externalize(reference);
    EXPECT_FALSE(payload.IsInline());
    EXPECT_EQ(payload.Schema(), schema);
    EXPECT_EQ(payload.ByteSize(), 3U);
    ASSERT_NE(payload.Reference(), nullptr);
    EXPECT_EQ(*payload.Reference(), reference);
    EXPECT_THROW(payload.SetInlineSchema({"other.data", 1}), std::bad_variant_access);
    EXPECT_THROW(payload.Materialize("ab"), std::invalid_argument);
    EXPECT_FALSE(payload.IsInline());
    payload.Materialize("abc");
    EXPECT_EQ(payload.Schema(), schema);
    const auto* inlinePayload = payload.Inline();
    ASSERT_NE(inlinePayload, nullptr);
    EXPECT_EQ(std::move(payload).TakeInlineData(), "abc");
    EXPECT_TRUE(inlinePayload->bytes.empty());
    EXPECT_EQ(inlinePayload->schema, schema);
}

TEST(PayloadContractTest, ConsumptionTransferPreservesReferenceAndRequiresExplicitMaterialization)
{
    using dcp::execution_contract::ExecutionPayload;
    using dcp::execution_contract::PayloadEncoding;
    static_assert(!std::is_copy_constructible_v<ExecutionPayload>);
    static_assert(!std::is_copy_assignable_v<ExecutionPayload>);
    const dcp::PayloadSchema schema{"test.data", 2, PayloadEncoding::kProtobuf};
    const dcp::data::DataReference reference{
        "11111111-1111-4111-8111-111111111111",
        "22222222-2222-4222-8222-222222222222",
        "33333333-3333-4333-8333-333333333333",
        schema,
        3,
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"
    };
    const std::string token(64, 'b');
    ExecutionPayload payload(schema, "abc");
    EXPECT_EQ(payload.Reference(), nullptr);
    EXPECT_EQ(payload.ConsumptionToken(), nullptr);
    EXPECT_FALSE(payload.TakeConsumption());
    EXPECT_THROW(payload.MakeReadOnlyReference(), std::invalid_argument);
    EXPECT_THROW(payload.Materialize("abc"), std::bad_variant_access);

    const std::array<dcp::PayloadSchema, 3> mismatchedSchemas{
        dcp::PayloadSchema{"other.data", 2, PayloadEncoding::kProtobuf},
        dcp::PayloadSchema{"test.data", 3, PayloadEncoding::kProtobuf},
        dcp::PayloadSchema{"test.data", 2, PayloadEncoding::kJson}
    };
    for (const auto& mismatchedSchema : mismatchedSchemas) {
        auto mismatched = reference;
        mismatched.schema = mismatchedSchema;
        EXPECT_THROW(payload.Externalize(dcp::data::DataConsumption{mismatched, token}), std::invalid_argument);
        EXPECT_EQ(payload.Schema(), schema);
        EXPECT_EQ(payload.InlineData(), "abc");
    }
    auto wrongLength = reference;
    ++wrongLength.length;
    EXPECT_THROW(payload.Externalize(dcp::data::DataConsumption{wrongLength, token}), std::invalid_argument);
    EXPECT_TRUE(payload.IsInline());

    payload.Externalize(dcp::data::DataConsumption{reference, token});
    ExecutionPayload moved(std::move(payload));
    ASSERT_NE(moved.Reference(), nullptr);
    EXPECT_EQ(&moved.Schema(), &moved.Reference()->schema);
    EXPECT_EQ(moved.ByteSize(), 3U);
    ASSERT_NE(moved.ConsumptionToken(), nullptr);
    EXPECT_EQ(*moved.ConsumptionToken(), token);
    EXPECT_THROW(moved.Materialize("abc"), std::invalid_argument);
    auto readonly = moved.MakeReadOnlyReference();
    EXPECT_EQ(*readonly.Reference(), reference);
    EXPECT_EQ(readonly.ConsumptionToken(), nullptr);

    auto consumption = moved.TakeConsumption();
    ASSERT_TRUE(consumption);
    if (!consumption) {
        return;
    }
    EXPECT_EQ(consumption->reference, reference);
    EXPECT_EQ(consumption->token, token);
    EXPECT_EQ(*moved.Reference(), reference);
    EXPECT_EQ(moved.Schema(), schema);
    EXPECT_EQ(moved.ConsumptionToken(), nullptr);
    EXPECT_FALSE(moved.TakeConsumption());
    moved.Materialize("abc");
    ASSERT_NE(moved.Inline(), nullptr);
    EXPECT_EQ(&moved.Schema(), &moved.Inline()->schema);
    EXPECT_EQ(moved.InlineData(), "abc");
    EXPECT_EQ(moved.Reference(), nullptr);
}

}  // namespace
