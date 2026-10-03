#include <cstdio>
#include <exception>
#include <filesystem>

#include "support/EnvironmentFixture.h"

/** @brief 为外部 SDK 消费者导出同一合成夹具，输出目录由调用测试的临时目录拥有。 */
int main(int argc, char** argv)
{
    if (argc != 2) {
        std::fputs("用法：dcp_environment_fixture_tool <临时输出目录>\n", stderr);
        return 1;
    }
    try {
        const std::filesystem::path output(argv[1]);
        std::filesystem::create_directories(output);
        const dcp::test::NetcdfFixture sound(
            dcp::environment::DatasetLayout::kDirectSoundSpeed, 0.0, false, dcp::test::FixtureGrid::kAcoustic
        );
        const dcp::test::NetcdfFixture bottom(
            dcp::environment::DatasetLayout::kGebco, 0.0, false, dcp::test::FixtureGrid::kAcoustic
        );
        std::filesystem::copy_file(sound.Path(), output / "sp_1.nc");
        std::filesystem::copy_file(bottom.Path(), output / "GEBCO_2026.nc");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "合成环境导出失败：%s\n", error.what());
        return 1;
    }
}
