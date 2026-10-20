#include <filesystem>
#include <memory>
#include <stdexcept>

#include <gtest/gtest.h>

#include "application/ControlRuntime.h"
#include "infra/identity/Uuid.h"
#include "infra/storage/FileStore.h"

namespace dcp {
namespace {
class ControlRuntimeTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_directory = std::filesystem::temp_directory_path() / ("dcp-control-runtime-" + GenerateUuidV4());
        m_options.role = PlatformRole::kControl;
        m_options.projection.dbPath = m_directory / "projection.db";
        m_options.results.directory = m_directory / "results";
        m_options.results.minFreeSize = 0;
        storage::FileStoreOptions files;
        files.directory = m_directory / "payload";
        files.minFreeSize = 0;
        m_files = std::make_shared<storage::FileStore>(files);
    }

    void TearDown() override
    {
        m_files.reset();
        std::filesystem::remove_all(m_directory);
    }

    std::filesystem::path m_directory;
    PlatformOptions m_options;
    std::shared_ptr<storage::FileStore> m_files;
};

TEST_F(ControlRuntimeTest, ControlOnlyRejectsLocalPortsBeforeReturningCallbacks)
{
    ControlRuntime control(m_options, GenerateUuidV4(), m_files, {}, std::nullopt);
    EXPECT_THROW(control.MakeLocalExecutionPorts(), std::logic_error);
    EXPECT_EQ(control.LocalDispatchCount(), 0U);
}

TEST_F(ControlRuntimeTest, FailedTaskConstructionReleasesProjectionOwnerBeforeRetry)
{
    auto invalid = m_options;
    invalid.taskLimits.maxRootTrees = 0;
    EXPECT_THROW((ControlRuntime(invalid, GenerateUuidV4(), m_files, {}, std::nullopt)), std::invalid_argument);
    // 若前一次部分构造保留owner，第二次正常构造会因目录冲突失败。
    EXPECT_NO_THROW((ControlRuntime(m_options, GenerateUuidV4(), m_files, {}, std::nullopt)));
}
}  // namespace
}  // namespace dcp
