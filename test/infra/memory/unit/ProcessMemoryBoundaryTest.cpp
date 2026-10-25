#include <atomic>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>

#include <gtest/gtest.h>
#include <unistd.h>

#include "infra/memory/ProcessMemoryBoundary.h"

namespace dcp::memory {
namespace {
constexpr std::size_t kHardLimit = 4096;

class ProcessMemoryBoundaryTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        static std::atomic<unsigned int> sequence{0};
        m_directory = std::filesystem::temp_directory_path() /
                      ("dcp-memory-boundary-" + std::to_string(getpid()) + "-" + std::to_string(sequence.fetch_add(1)));
        ASSERT_TRUE(std::filesystem::create_directory(m_directory));
        m_sources = {m_directory / "membership", m_directory / "mountinfo", m_directory / "swaps"};
        m_mount = m_directory / "memory";
        m_leaf = m_mount / "service/instance";
        std::filesystem::create_directories(m_leaf);
        Write(m_sources.swaps, "Filename\tType\tSize\tUsed\tPriority\n");
    }

    void TearDown() override { std::filesystem::remove_all(m_directory); }

    static void Write(const std::filesystem::path& path, const std::string& value)
    {
        std::filesystem::create_directories(path.parent_path());
        std::ofstream(path) << value;
    }

    static std::string Encode(const std::filesystem::path& path)
    {
        std::string value;
        for (const char character : path.string()) {
            if (character == ' ') {
                value += "\\040";
            } else if (character == '\\') {
                value += "\\134";
            } else {
                value.push_back(character);
            }
        }
        return value;
    }

    std::string MountLine(const std::string& type, const std::string& root = "/") const
    {
        return "35 24 0:31 " + root + " " + Encode(m_mount) + " rw,nosuid,nodev,noexec shared:10 - " + type +
               " cgroup rw,memory\n";
    }

    void PrepareV2()
    {
        Write(m_sources.membership, "0::/service/instance\n");
        Write(m_sources.mounts, MountLine("cgroup2"));
        Write(m_leaf / "memory.max", std::to_string(kHardLimit));
        Write(m_leaf / "memory.swap.max", "0");
        Write(m_leaf / "memory.oom.group", "1");
        Write(m_leaf.parent_path() / "memory.max", "max");
    }

    void PrepareV1()
    {
        Write(m_sources.membership, "6:cpu,cpuacct:/unrelated\n7:memory:/service/instance\n");
        Write(m_sources.mounts, MountLine("cgroup"));
        Write(m_leaf / "memory.limit_in_bytes", std::to_string(kHardLimit));
        Write(m_leaf / "memory.memsw.limit_in_bytes", std::to_string(kHardLimit));
        Write(m_leaf / "memory.swappiness", "0");
        Write(m_leaf / "memory.use_hierarchy", "1");
        Write(m_leaf / "memory.oom_control", "oom_kill_disable 0\nunder_oom 0\noom_kill 0\n");
        Write(m_leaf / "memory.stat", "hierarchical_memory_limit 4096\nhierarchical_memsw_limit 4096\n");
        for (auto ancestor = m_leaf.parent_path(); ancestor != m_mount.parent_path();
             ancestor = ancestor.parent_path()) {
            Write(ancestor / "memory.use_hierarchy", "1");
            Write(ancestor / "memory.limit_in_bytes", "9223372036854771712");
            Write(ancestor / "memory.memsw.limit_in_bytes", "9223372036854771712");
        }
    }

    std::filesystem::path m_directory;
    std::filesystem::path m_mount;
    std::filesystem::path m_leaf;
    ProcessMemorySources m_sources;
};

TEST_F(ProcessMemoryBoundaryTest, V2PreservesHardLimitSwapAndOomGroupChecks)
{
    PrepareV2();
    EXPECT_NO_THROW(VerifyProcessMemoryBoundary(kHardLimit, m_sources));
    Write(m_leaf / "memory.swap.max", "1");
    EXPECT_THROW(VerifyProcessMemoryBoundary(kHardLimit, m_sources), std::runtime_error);
    Write(m_leaf / "memory.swap.max", "0");
    Write(m_leaf / "memory.oom.group", "0");
    EXPECT_THROW(VerifyProcessMemoryBoundary(kHardLimit, m_sources), std::runtime_error);
    Write(m_leaf / "memory.oom.group", "1");
    Write(m_leaf / "memory.max", "max");
    EXPECT_THROW(VerifyProcessMemoryBoundary(kHardLimit, m_sources), std::runtime_error);
}

TEST_F(ProcessMemoryBoundaryTest, V2RejectsTighterVisibleAncestorLimit)
{
    PrepareV2();
    Write(m_leaf.parent_path() / "memory.max", "2048");
    EXPECT_THROW(VerifyProcessMemoryBoundary(kHardLimit, m_sources), std::runtime_error);
}

TEST_F(ProcessMemoryBoundaryTest, V1AcceptsFiniteHierarchyWithoutSystemSwap)
{
    PrepareV1();
    EXPECT_NO_THROW(VerifyProcessMemoryBoundary(kHardLimit, m_sources));
    std::filesystem::remove(m_leaf / "memory.memsw.limit_in_bytes");
    EXPECT_NO_THROW(VerifyProcessMemoryBoundary(kHardLimit, m_sources));
}

TEST_F(ProcessMemoryBoundaryTest, KylinLegacyLayoutSelectsMemoryInsteadOfFreezerOrCombinedCpu)
{
    m_mount = m_directory / "sys/fs/cgroup/memory";
    m_leaf = m_mount / "user.slice/user-0.slice/session-77.scope";
    PrepareV1();
    Write(
        m_sources.membership,
        "9:perf_event:/\n8:devices:/user.slice/user-0.slice/session-77.scope\n"
        "7:memory:/user.slice/user-0.slice/session-77.scope\n6:freezer:/\n"
        "5:cpu,cpuacct:/user.slice/user-0.slice/session-77.scope\n1:name=systemd:/user.slice/user-0.slice/"
        "session-77.scope\n"
    );
    const auto controllers = m_mount.parent_path();
    Write(
        m_sources.mounts, "33 24 0:29 / " + (controllers / "freezer").string() + " rw - cgroup cgroup rw,freezer\n" +
                              "34 24 0:30 / " + (controllers / "cpu,cpuacct").string() +
                              " rw - cgroup cgroup rw,cpu,cpuacct\n" + MountLine("cgroup")
    );
    EXPECT_NO_THROW(VerifyProcessMemoryBoundary(kHardLimit, m_sources));
}

TEST_F(ProcessMemoryBoundaryTest, V1AllowsSystemSwapWithinTheExactCombinedMemoryBudget)
{
    PrepareV1();
    Write(m_sources.swaps, "Filename Type Size Used Priority\n/swapfile file 1024 0 -2\n");
    EXPECT_NO_THROW(VerifyProcessMemoryBoundary(kHardLimit, m_sources));
    Write(m_leaf / "memory.memsw.limit_in_bytes", "8192");
    EXPECT_THROW(VerifyProcessMemoryBoundary(kHardLimit, m_sources), std::runtime_error);
    Write(m_leaf / "memory.memsw.limit_in_bytes", std::to_string(kHardLimit));
    EXPECT_NO_THROW(VerifyProcessMemoryBoundary(kHardLimit, m_sources));
}

TEST_F(ProcessMemoryBoundaryTest, V1WithoutMemswRejectsEnabledOrUnknownSystemSwap)
{
    PrepareV1();
    std::filesystem::remove(m_leaf / "memory.memsw.limit_in_bytes");
    Write(m_sources.swaps, "Filename Type Size Used Priority\n/swapfile file 1024 0 -2\n");
    EXPECT_THROW(VerifyProcessMemoryBoundary(kHardLimit, m_sources), std::runtime_error);
    Write(m_sources.swaps, "");
    EXPECT_THROW(VerifyProcessMemoryBoundary(kHardLimit, m_sources), std::runtime_error);
    std::filesystem::remove(m_sources.swaps);
    EXPECT_THROW(VerifyProcessMemoryBoundary(kHardLimit, m_sources), std::runtime_error);
}

TEST_F(ProcessMemoryBoundaryTest, V1RejectsWrongLimitSwapPolicyAndDisabledHierarchy)
{
    PrepareV1();
    for (const auto& filename :
         {"memory.limit_in_bytes", "memory.memsw.limit_in_bytes", "memory.swappiness", "memory.use_hierarchy"}) {
        SCOPED_TRACE(filename);
        const auto path = m_leaf / filename;
        std::ifstream input(path);
        const std::string original{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
        Write(path, "2");
        EXPECT_THROW(VerifyProcessMemoryBoundary(kHardLimit, m_sources), std::runtime_error);
        Write(path, original);
    }
}

TEST_F(ProcessMemoryBoundaryTest, V1RejectsDisabledOomHandlerAndTighterEffectiveLimits)
{
    PrepareV1();
    Write(m_leaf / "memory.oom_control", "oom_kill_disable 1\nunder_oom 0\n");
    EXPECT_THROW(VerifyProcessMemoryBoundary(kHardLimit, m_sources), std::runtime_error);
    Write(m_leaf / "memory.oom_control", "oom_kill_disable 0\nunder_oom 0\n");
    Write(m_leaf / "memory.stat", "hierarchical_memory_limit 2048\n");
    EXPECT_THROW(VerifyProcessMemoryBoundary(kHardLimit, m_sources), std::runtime_error);
    Write(m_leaf / "memory.stat", "hierarchical_memory_limit 4096\n");
    Write(m_mount / "memory.limit_in_bytes", "2048");
    EXPECT_THROW(VerifyProcessMemoryBoundary(kHardLimit, m_sources), std::runtime_error);
}

TEST_F(ProcessMemoryBoundaryTest, HybridUsesTheActualV1MemoryController)
{
    PrepareV1();
    Write(m_sources.membership, "0::/unified/instance\n7:cpu,memory:/service/instance\n");
    const auto unified = m_directory / "unified";
    Write(m_sources.mounts, "34 24 0:30 / " + unified.string() + " rw - cgroup2 cgroup rw\n" + MountLine("cgroup"));
    EXPECT_NO_THROW(VerifyProcessMemoryBoundary(kHardLimit, m_sources));
    Write(m_sources.membership, "0::/../unified-hidden\n7:memory:/service/instance\n");
    EXPECT_NO_THROW(VerifyProcessMemoryBoundary(kHardLimit, m_sources));
    Write(m_sources.mounts, "34 24 0:30 / " + unified.string() + " rw - cgroup2 cgroup rw\n");
    EXPECT_THROW(VerifyProcessMemoryBoundary(kHardLimit, m_sources), std::runtime_error);
}

TEST_F(ProcessMemoryBoundaryTest, EscapedMountPointResolvesTheVisibleLeaf)
{
    m_mount = m_directory / "memory mount";
    m_leaf = m_mount / "service/instance";
    PrepareV2();
    EXPECT_NO_THROW(VerifyProcessMemoryBoundary(kHardLimit, m_sources));
}

TEST_F(ProcessMemoryBoundaryTest, MembershipPathsKeepLiteralBackslashSequences)
{
    m_leaf = m_mount / "service/instance\\040literal";
    PrepareV2();
    Write(m_sources.membership, "0::/service/instance\\040literal\n");
    EXPECT_NO_THROW(VerifyProcessMemoryBoundary(kHardLimit, m_sources));
}

TEST_F(ProcessMemoryBoundaryTest, V2RejectsHiddenAncestorsAndPrefersACompleteMountView)
{
    PrepareV2();
    Write(m_sources.membership, "0::/delegated/service/instance\n");
    const auto boundMount = MountLine("cgroup2", "/delegated");
    Write(m_sources.mounts, boundMount);
    EXPECT_THROW(VerifyProcessMemoryBoundary(kHardLimit, m_sources), std::runtime_error);
    Write(m_leaf / "memory.max", "1");
    m_mount = m_directory / "complete";
    m_leaf = m_mount / "delegated/service/instance";
    Write(m_leaf / "memory.max", std::to_string(kHardLimit));
    Write(m_leaf / "memory.swap.max", "0");
    Write(m_leaf / "memory.oom.group", "1");
    Write(m_leaf.parent_path() / "memory.max", "max");
    Write(m_sources.mounts, boundMount + MountLine("cgroup2"));
    EXPECT_NO_THROW(VerifyProcessMemoryBoundary(kHardLimit, m_sources));
    Write(m_sources.mounts, MountLine("cgroup2", "/another"));
    EXPECT_THROW(VerifyProcessMemoryBoundary(kHardLimit, m_sources), std::runtime_error);
}

TEST_F(ProcessMemoryBoundaryTest, V1BindMountRequiresStatisticsCoveringHiddenAncestors)
{
    PrepareV1();
    Write(m_sources.membership, "7:memory:/delegated/service/instance\n");
    Write(m_sources.mounts, MountLine("cgroup", "/delegated"));
    EXPECT_NO_THROW(VerifyProcessMemoryBoundary(kHardLimit, m_sources));
    Write(m_leaf / "memory.stat", "hierarchical_memory_limit 4096\n");
    EXPECT_THROW(VerifyProcessMemoryBoundary(kHardLimit, m_sources), std::runtime_error);
    std::filesystem::remove(m_leaf / "memory.memsw.limit_in_bytes");
    EXPECT_NO_THROW(VerifyProcessMemoryBoundary(kHardLimit, m_sources));
    Write(m_leaf / "memory.stat", "rss 0\n");
    EXPECT_THROW(VerifyProcessMemoryBoundary(kHardLimit, m_sources), std::runtime_error);
}

TEST_F(ProcessMemoryBoundaryTest, InvisibleCompleteMountDoesNotHideAVisibleV1View)
{
    PrepareV1();
    Write(m_sources.membership, "7:memory:/delegated/service/instance\n");
    const auto inaccessible = m_directory / "invisible-mount";
    Write(
        m_sources.mounts,
        "34 24 0:30 / " + inaccessible.string() + " rw - cgroup cgroup rw,memory\n" + MountLine("cgroup", "/delegated")
    );
    EXPECT_NO_THROW(VerifyProcessMemoryBoundary(kHardLimit, m_sources));
}

TEST_F(ProcessMemoryBoundaryTest, MembershipEscapesAndInvisibleNamespacePathsAreRejected)
{
    PrepareV2();
    for (const auto* member : {"0::/../outside\n", "0::relative\n", "0::/service/../../outside\n"}) {
        SCOPED_TRACE(member);
        Write(m_sources.membership, member);
        EXPECT_THROW(VerifyProcessMemoryBoundary(kHardLimit, m_sources), std::runtime_error);
    }
}

TEST_F(ProcessMemoryBoundaryTest, SymlinkCannotRedirectAMemberOutsideTheMount)
{
    PrepareV2();
    std::filesystem::remove_all(m_leaf.parent_path());
    const auto outside = m_directory / "outside";
    Write(outside / "instance/memory.max", std::to_string(kHardLimit));
    Write(outside / "instance/memory.swap.max", "0");
    Write(outside / "instance/memory.oom.group", "1");
    std::filesystem::create_directory_symlink(outside, m_mount / "service");
    EXPECT_THROW(VerifyProcessMemoryBoundary(kHardLimit, m_sources), std::runtime_error);
}

TEST_F(ProcessMemoryBoundaryTest, MalformedControlsAndAmbiguousMembershipFailClosed)
{
    PrepareV1();
    Write(m_leaf / "memory.stat", "hierarchical_memory_limit\n");
    EXPECT_THROW(VerifyProcessMemoryBoundary(kHardLimit, m_sources), std::runtime_error);
    Write(m_leaf / "memory.stat", "hierarchical_memory_limit 4096\n");
    Write(m_sources.membership, "7:memory:/service/instance\n8:memory:/other\n");
    EXPECT_THROW(VerifyProcessMemoryBoundary(kHardLimit, m_sources), std::runtime_error);
    Write(m_sources.membership, "7:memory:/service/instance\n");
    Write(m_sources.mounts, "malformed mount\n");
    EXPECT_THROW(VerifyProcessMemoryBoundary(kHardLimit, m_sources), std::runtime_error);
    EXPECT_THROW(VerifyProcessMemoryBoundary(0, m_sources), std::invalid_argument);
    EXPECT_THROW(VerifyProcessMemoryBoundary(0), std::invalid_argument);
}
}  // namespace
}  // namespace dcp::memory
