#include <array>
#include <cerrno>
#include <utility>

#include <fcntl.h>
#include <gtest/gtest.h>
#include <unistd.h>

#include "infra/file/UniqueFileDescriptor.h"

namespace dcp::file {
namespace {
TEST(UniqueFileDescriptorTest, DefaultAndRepeatedCloseAreHarmless)
{
    UniqueFileDescriptor descriptor;
    EXPECT_EQ(descriptor.Get(), -1);
    EXPECT_TRUE(descriptor.Close());
    EXPECT_TRUE(descriptor.Close());
}

TEST(UniqueFileDescriptorTest, MoveTransfersOwnershipAndAssignmentReleasesPrevious)
{
    std::array<int, 2> descriptors{};
    ASSERT_EQ(::pipe(descriptors.data()), 0);
    UniqueFileDescriptor source(descriptors[0]);
    UniqueFileDescriptor destination(descriptors[1]);
    UniqueFileDescriptor moved(std::move(source));
    EXPECT_EQ(std::exchange(source, UniqueFileDescriptor{}).Get(), -1);
    EXPECT_EQ(moved.Get(), descriptors[0]);
    destination = std::move(moved);
    EXPECT_EQ(std::exchange(moved, UniqueFileDescriptor{}).Get(), -1);
    EXPECT_EQ(destination.Get(), descriptors[0]);
    EXPECT_EQ(::fcntl(descriptors[1], F_GETFD), -1);
    EXPECT_EQ(errno, EBADF);
    EXPECT_TRUE(destination.Close());
    EXPECT_EQ(::fcntl(descriptors[0], F_GETFD), -1);
}

TEST(UniqueFileDescriptorTest, DestructionClosesDescriptor)
{
    const int descriptor = ::open("/dev/null", O_RDONLY | O_CLOEXEC);
    ASSERT_GE(descriptor, 0);
    {
        const UniqueFileDescriptor owner(descriptor);
        EXPECT_NE(::fcntl(owner.Get(), F_GETFD), -1);
    }
    EXPECT_EQ(::fcntl(descriptor, F_GETFD), -1);
    EXPECT_EQ(errno, EBADF);
}

TEST(UniqueFileDescriptorTest, FailedCloseStillRevokesOwnership)
{
    const int descriptor = ::open("/dev/null", O_RDONLY | O_CLOEXEC);
    ASSERT_GE(descriptor, 0);
    UniqueFileDescriptor owner(descriptor);
    ASSERT_EQ(::close(descriptor), 0);
    EXPECT_FALSE(owner.Close());
    EXPECT_EQ(owner.Get(), -1);
    EXPECT_TRUE(owner.Close());
}
}  // namespace
}  // namespace dcp::file
