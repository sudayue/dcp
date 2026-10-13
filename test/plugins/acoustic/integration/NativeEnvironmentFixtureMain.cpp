#include <exception>
#include <filesystem>
#include <iostream>

#include "plugins/acoustic/NativeEnvironmentFixture.h"

/** @brief 导出正式HTTP消费者使用的完整原格式测试资源，不实现读取或科学参考算法。 */
int main(int argc, char** argv)
{
    try {
        if (argc != 2) {
            std::cerr << "用法：dcp_acoustic_native_fixture_tool <临时输出目录>\n";
            return 1;
        }
        const dcp::test::NativeAcousticEnvironmentFixture fixture;
        fixture.ExportTo(std::filesystem::path(argv[1]));
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
