#include <stdexcept>
#include <string>

#include <gtest/gtest.h>

#include "infra/crypto/Sha256.h"

namespace dcp::crypto {
namespace {
TEST(Sha256Test, StandardVectorsAndBinaryChunks)
{
    EXPECT_EQ(Sha256::Calculate(""), "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    EXPECT_EQ(Sha256::Calculate("abc"), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    const std::string bytes("a\0b", 3);
    Sha256 digest;
    digest.Update(bytes.data(), 1);
    digest.Update(bytes.data() + 1, 2);
    EXPECT_EQ(digest.Finish(), Sha256::Calculate(bytes));
    EXPECT_NE(Sha256::Calculate(bytes), Sha256::Calculate("a"));
}

TEST(Sha256Test, FinishOnlySucceedsOnceAndUpdateAfterFinishFails)
{
    Sha256 digest;
    EXPECT_THROW(digest.Update(nullptr, 1), std::invalid_argument);
    digest.Update(nullptr, 0);
    EXPECT_EQ(digest.Finish(), Sha256::Calculate(""));
    EXPECT_THROW(digest.Finish(), std::runtime_error);
    EXPECT_THROW(digest.Update("abc", 3), std::runtime_error);
}
}  // namespace
}  // namespace dcp::crypto
