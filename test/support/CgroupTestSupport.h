#ifndef DCP_TEST_SUPPORT_CGROUP_TEST_SUPPORT_H
#define DCP_TEST_SUPPORT_CGROUP_TEST_SUPPORT_H

#include <cstdlib>
#include <filesystem>
#include <iterator>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace dcp::test {

/// 正式进程集成测试只在外层提供独立委派子树时运行；错误的显式子树仍须作为失败报告。
inline bool HasCgroupDelegation()
{
    const auto* root = std::getenv("DCP_TEST_CGROUP_ROOT");
    return root != nullptr && *root != '\0';
}

/// 复用部署启动器，读取正式配置并先入受限叶；不在 C++ 测试中复制 cgroup 文件操作。
inline std::vector<std::string> WithProcessBoundary(std::vector<std::string> command)
{
    const auto* root = std::getenv("DCP_TEST_CGROUP_ROOT");
    if (root == nullptr || *root == '\0') {
        throw std::runtime_error("正式进程测试缺少 DCP_TEST_CGROUP_ROOT 委派根");
    }
    const auto sourceRoot = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path();
    std::vector<std::string> wrapped{
        "/usr/bin/python3",
        "-B",
        (sourceRoot / "scripts/deploy/resource_control.py").string(),
        "--run-configured",
        "--cgroup-root",
        root,
        "--"
    };
    wrapped.insert(wrapped.end(), std::make_move_iterator(command.begin()), std::make_move_iterator(command.end()));
    return wrapped;
}

}  // namespace dcp::test

#endif  // DCP_TEST_SUPPORT_CGROUP_TEST_SUPPORT_H
