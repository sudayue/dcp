#include <charconv>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>

#include "MemoryBudget.h"

namespace dcp::memory {
namespace {
std::string ReadControl(const std::filesystem::path& path)
{
    std::ifstream input(path);
    std::string value;
    if (!(input >> value)) {
        throw std::runtime_error("无法读取 cgroup 内存边界：" + path.string());
    }
    return value;
}
std::size_t ReadBytes(const std::filesystem::path& path)
{
    const auto value = ReadControl(path);
    std::size_t bytes = 0;
    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), bytes);
    if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size()) {
        throw std::runtime_error("cgroup 内存边界必须是有限字节数：" + path.string());
    }
    return bytes;
}
}  // namespace

void VerifyProcessMemoryBoundary(std::size_t hardLimit)
{
    if (hardLimit == 0) {
        throw std::invalid_argument("进程系统内存上限必须显式配置且大于零");
    }
    std::ifstream membership("/proc/self/cgroup");
    std::string line;
    std::string relative;
    while (std::getline(membership, line)) {
        if (line.compare(0, 3, "0::") == 0) {
            relative = line.substr(3);
            break;
        }
    }
    const std::filesystem::path root("/sys/fs/cgroup");
    if (relative.empty() || relative.front() != '/') {
        throw std::runtime_error("运行实例必须通过具有 memory controller 的 cgroup v2 委派根启动");
    }
    const std::filesystem::path memberPath(relative);
    for (const auto& component : memberPath) {
        if (component == "..") {
            throw std::runtime_error("cgroup v2 成员路径不可见，无法兑现系统内存边界");
        }
    }
    auto leaf = root / memberPath.relative_path();
    if (ReadBytes(leaf / "memory.max") != hardLimit || ReadControl(leaf / "memory.swap.max") != "0" ||
        ReadControl(leaf / "memory.oom.group") != "1") {
        throw std::runtime_error("实例 cgroup 的 memory.max、memory.swap.max 或 memory.oom.group 与配置不一致");
    }
    // launcher 已在 exec 前设置边界；正式程序再次核对以覆盖绕过宿主的直接启动入口。
    for (auto ancestor = leaf.parent_path(); ancestor != root.parent_path(); ancestor = ancestor.parent_path()) {
        const auto path = ancestor / "memory.max";
        if (std::filesystem::exists(path)) {
            const auto value = ReadControl(path);
            if (value != "max" && ReadBytes(path) < hardLimit) {
                throw std::runtime_error("祖先 cgroup 的内存上限更紧，无法兑现实例配置");
            }
        }
        if (ancestor == root) {
            break;
        }
    }
}
}  // namespace dcp::memory
