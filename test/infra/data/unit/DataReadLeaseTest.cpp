#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>
#include <variant>

#include <gtest/gtest.h>

#include "infra/data/DataDigest.h"
#include "infra/data/DataOptions.h"
#include "infra/data/DataReadLease.h"
#include "infra/identity/Uuid.h"

namespace dcp::data {
namespace {
DataReference Reference(const std::string& bytes)
{
    return {
        GenerateUuidV4(),
        GenerateUuidV4(),
        GenerateUuidV4(),
        "test.data",
        1,
        execution_contract::PayloadEncoding::kProtobuf,
        bytes.size(),
        DataDigest::Sha256(bytes)
    };
}

TEST(DataReadLeaseTest, ChunkedOwnedBytesKeepLeaseUntilConsumerReleasesIt)
{
    const std::string bytes(2 * kChunkBytes + 3, '\0');
    std::weak_ptr<int> lifetime;
    std::size_t calls = 0;
    {
        auto permit = std::make_shared<int>(1);
        lifetime = permit;
        DataReadLease lease(
            Reference(bytes),
            [permit, &bytes,
             &calls](std::size_t offset, char* buffer, std::size_t length, std::size_t& read, std::string&) {
                EXPECT_LE(length, kChunkBytes);
                std::memcpy(buffer, bytes.data() + offset, length);
                read = length;
                ++calls;
                return true;
            }
        );
        permit.reset();
        auto result = lease.ReadAll();
        ASSERT_TRUE(std::holds_alternative<std::string>(result));
        EXPECT_EQ(std::get<std::string>(result), bytes);
        EXPECT_EQ(calls, 3U);
        EXPECT_FALSE(lifetime.expired());
    }
    EXPECT_TRUE(lifetime.expired());
}

TEST(DataReadLeaseTest, TruncatedCorruptedAndThrowingReadersCannotProduceOwnedSuccess)
{
    const auto reference = Reference("data");
    DataReadLease truncated(reference, [](std::size_t, char*, std::size_t, std::size_t& read, std::string&) {
        read = 1;
        return true;
    });
    EXPECT_TRUE(std::holds_alternative<DataFailure>(truncated.ReadAll()));
    DataReadLease corrupted(
        reference,
        [](std::size_t, char* buffer, std::size_t length, std::size_t& read, std::string&) {
            std::memset(buffer, 'x', length);
            read = length;
            return true;
        }
    );
    EXPECT_TRUE(std::holds_alternative<DataFailure>(corrupted.ReadAll()));
    DataReadLease throwing(reference, [](std::size_t, char*, std::size_t, std::size_t&, std::string&) -> bool {
        throw std::runtime_error("测试读取异常");
    });
    EXPECT_TRUE(std::holds_alternative<DataFailure>(throwing.ReadAll()));
}

TEST(DataReadLeaseTest, EmptyAndInvalidReadNeverCrossTheReadPort)
{
    bool called = false;
    DataReadLease lease(Reference("data"), [&](std::size_t, char*, std::size_t, std::size_t&, std::string&) {
        called = true;
        return false;
    });
    std::size_t read = 9;
    std::string error;
    EXPECT_TRUE(lease.Read(0, nullptr, 0, read, error));
    EXPECT_EQ(read, 0U);
    EXPECT_FALSE(lease.Read(5, nullptr, 0, read, error));
    EXPECT_FALSE(lease.Read(0, nullptr, 1, read, error));
    EXPECT_FALSE(called);
}
}  // namespace
}  // namespace dcp::data
