#include "ProcessMemoryBoundary.h"

#include <algorithm>
#include <charconv>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace dcp::memory {
namespace {
enum class CgroupVersion
{
    kV1,
    kV2
};

struct Membership
{
    CgroupVersion version;
    std::filesystem::path path;
};

struct MemoryMount
{
    std::filesystem::path root;
    std::filesystem::path point;
    std::filesystem::path leaf;
};

std::ifstream OpenControl(const std::filesystem::path& path)
{
    std::ifstream input(path);
    if (!input.is_open()) {
        throw std::runtime_error("无法读取 cgroup 内存边界：" + path.string());
    }
    return input;
}

std::string ReadControl(const std::filesystem::path& path)
{
    auto input = OpenControl(path);
    std::string value;
    if (!(input >> value)) {
        throw std::runtime_error("cgroup 内存边界内容为空：" + path.string());
    }
    return value;
}

std::size_t ParseBytes(std::string_view value, const std::filesystem::path& path)
{
    std::size_t bytes = 0;
    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), bytes);
    if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size()) {
        throw std::runtime_error("cgroup 内存边界必须是有限字节数：" + path.string());
    }
    return bytes;
}

std::size_t ReadBytes(const std::filesystem::path& path)
{
    return ParseBytes(ReadControl(path), path);
}

bool ContainsController(std::string_view controllers, std::string_view controller)
{
    std::size_t start = 0;
    while (start <= controllers.size()) {
        const auto end = controllers.find(',', start);
        if (controllers.substr(start, end - start) == controller) {
            return true;
        }
        if (end == std::string_view::npos) {
            break;
        }
        start = end + 1;
    }
    return false;
}

std::filesystem::path ValidatePath(std::string_view value)
{
    if (value.find('\0') != std::string_view::npos) {
        throw std::runtime_error("cgroup 路径不能包含空字节");
    }
    const std::filesystem::path path(value);
    if (!path.is_absolute()) {
        throw std::runtime_error("cgroup 路径必须是绝对路径");
    }
    for (const auto& component : path) {
        if (component == "..") {
            throw std::runtime_error("cgroup 成员或挂载路径不可见，无法兑现系统内存边界");
        }
    }
    return path.lexically_normal();
}

std::filesystem::path DecodeMountPath(std::string_view value)
{
    std::string decoded;
    for (std::size_t index = 0; index < value.size(); ++index) {
        char character = value[index];
        if (character == '\\') {
            if (value.size() - index < 4) {
                throw std::runtime_error("cgroup 路径的八进制转义不完整");
            }
            unsigned int byte = 0;
            for (std::size_t digit = 1; digit <= 3; ++digit) {
                const char octal = value[index + digit];
                if (octal < '0' || octal > '7') {
                    throw std::runtime_error("cgroup 路径包含无效转义");
                }
                byte = byte * 8 + static_cast<unsigned int>(octal - '0');
            }
            if (byte == 0 || byte > 255) {
                throw std::runtime_error("cgroup 路径转义超出有效字节范围");
            }
            character = static_cast<char>(byte);
            index += 3;
        }
        decoded.push_back(character);
    }
    return ValidatePath(decoded);
}

Membership ReadMembership(const std::filesystem::path& source)
{
    auto input = OpenControl(source);
    std::optional<std::string> legacy;
    std::optional<std::string> unified;
    std::string line;
    while (std::getline(input, line)) {
        const auto first = line.find(':');
        const auto second = line.find(':', first + 1);
        if (first == std::string::npos || second == std::string::npos) {
            throw std::runtime_error("cgroup 成员记录格式非法：" + source.string());
        }
        const auto controllers = std::string_view(line).substr(first + 1, second - first - 1);
        if (ContainsController(controllers, "memory")) {
            if (legacy) {
                throw std::runtime_error("cgroup memory 成员记录不唯一");
            }
            legacy = line.substr(second + 1);
        } else if (line.compare(0, second + 1, "0::") == 0) {
            if (unified) {
                throw std::runtime_error("cgroup unified 成员记录不唯一");
            }
            unified = line.substr(second + 1);
        }
    }
    // 混合挂载时，memory 已绑定 v1 就不能拿空的 v2 层级替代实际内存控制器。
    if (legacy) {
        return {CgroupVersion::kV1, ValidatePath(*legacy)};
    }
    if (unified) {
        return {CgroupVersion::kV2, ValidatePath(*unified)};
    }
    throw std::runtime_error("当前进程没有可识别的 cgroup memory 成员记录");
}

bool IsWithin(const std::filesystem::path& path, const std::filesystem::path& root)
{
    return std::mismatch(root.begin(), root.end(), path.begin(), path.end()).first == root.end();
}

std::optional<MemoryMount> ParseMount(std::string_view line, const Membership& membership)
{
    const auto separator = line.find(" - ");
    if (separator == std::string_view::npos) {
        throw std::runtime_error("cgroup 挂载记录缺少文件系统分隔符");
    }
    std::istringstream right{std::string(line.substr(separator + 3))};
    std::string type;
    std::string ignored;
    std::string superOptions;
    if (!(right >> type >> ignored >> superOptions)) {
        throw std::runtime_error("cgroup 挂载记录格式非法");
    }
    if ((membership.version == CgroupVersion::kV1 && type != "cgroup") ||
        (membership.version == CgroupVersion::kV2 && type != "cgroup2")) {
        return std::nullopt;
    }
    std::istringstream left{std::string(line.substr(0, separator))};
    std::string rootValue;
    std::string pointValue;
    std::string mountOptions;
    if (!(left >> ignored >> ignored >> ignored >> rootValue >> pointValue >> mountOptions)) {
        throw std::runtime_error("cgroup 挂载路径记录格式非法");
    }
    if (membership.version == CgroupVersion::kV1 && !ContainsController(superOptions, "memory") &&
        !ContainsController(mountOptions, "memory")) {
        return std::nullopt;
    }
    const auto root = DecodeMountPath(rootValue);
    if (!IsWithin(membership.path, root)) {
        return std::nullopt;
    }
    const auto point = DecodeMountPath(pointValue);
    const auto leaf = (point / membership.path.lexically_relative(root)).lexically_normal();
    if (!std::filesystem::is_directory(leaf)) {
        return std::nullopt;
    }
    if (!IsWithin(std::filesystem::weakly_canonical(leaf), std::filesystem::weakly_canonical(point))) {
        throw std::runtime_error("cgroup 成员路径经过挂载点外的符号链接");
    }
    return MemoryMount{root, point, leaf};
}

MemoryMount ReadMount(const std::filesystem::path& source, const Membership& membership)
{
    auto input = OpenControl(source);
    std::optional<MemoryMount> selected;
    std::string line;
    while (std::getline(input, line)) {
        const auto candidate = ParseMount(line, membership);
        if (!candidate) {
            continue;
        }
        if (!selected) {
            selected = candidate;
            continue;
        }
        // 完整视图可核对全部祖先；只剩局部挂载时，选覆盖本成员的最具体视图。
        const bool completeView = candidate->root == "/";
        const bool moreSpecificView = std::distance(candidate->root.begin(), candidate->root.end()) >
                                      std::distance(selected->root.begin(), selected->root.end());
        if (selected->root != "/" && (completeView || moreSpecificView)) {
            selected = candidate;
        }
    }
    if (!selected) {
        throw std::runtime_error("当前进程的 cgroup memory 挂载不可见");
    }
    return *selected;
}

std::map<std::string, std::string> ReadStatistics(const std::filesystem::path& path)
{
    auto input = OpenControl(path);
    std::map<std::string, std::string> values;
    std::string name;
    std::string value;
    while (input >> name) {
        if (!(input >> value)) {
            throw std::runtime_error("cgroup 控制统计字段缺少数值：" + path.string());
        }
        if (!values.emplace(name, value).second) {
            throw std::runtime_error("cgroup 控制统计字段重复：" + path.string());
        }
    }
    if (!input.eof()) {
        throw std::runtime_error("cgroup 控制统计格式非法：" + path.string());
    }
    return values;
}

bool HasSystemSwap(const std::filesystem::path& source)
{
    auto input = OpenControl(source);
    std::string header;
    std::string line;
    if (!std::getline(input, line) || !(std::istringstream(line) >> header) || header != "Filename") {
        throw std::runtime_error("无法确认系统 swap 状态：" + source.string());
    }
    while (std::getline(input, line)) {
        if (line.find_first_not_of(" \t\r") != std::string::npos) {
            return true;
        }
    }
    return false;
}

void VerifyV2(std::size_t hardLimit, const MemoryMount& mount)
{
    if (mount.root != "/") {
        throw std::runtime_error("cgroup v2 祖先边界不可见，需要可见完整 memory 挂载视图");
    }
    if (ReadBytes(mount.leaf / "memory.max") != hardLimit || ReadControl(mount.leaf / "memory.swap.max") != "0" ||
        ReadControl(mount.leaf / "memory.oom.group") != "1") {
        throw std::runtime_error("实例 cgroup 的 memory.max、memory.swap.max 或 memory.oom.group 与配置不一致");
    }
    for (auto ancestor = mount.leaf.parent_path(); IsWithin(ancestor, mount.point); ancestor = ancestor.parent_path()) {
        const auto limit = ancestor / "memory.max";
        if (std::filesystem::exists(limit) && ReadControl(limit) != "max" && ReadBytes(limit) < hardLimit) {
            throw std::runtime_error("祖先 cgroup 的内存上限更紧，无法兑现实例配置");
        }
        if (ancestor == mount.point) {
            break;
        }
    }
}

void VerifyV1(std::size_t hardLimit, const MemoryMount& mount, const std::filesystem::path& swaps)
{
    if (ReadBytes(mount.leaf / "memory.limit_in_bytes") != hardLimit ||
        ReadControl(mount.leaf / "memory.swappiness") != "0" ||
        ReadControl(mount.leaf / "memory.use_hierarchy") != "1") {
        throw std::runtime_error("实例 cgroup v1 的内存上限、swappiness 或层级计费与配置不一致");
    }
    const auto memsw = mount.leaf / "memory.memsw.limit_in_bytes";
    const bool hasMemsw = std::filesystem::exists(memsw);
    if (hasMemsw && ReadBytes(memsw) != hardLimit) {
        throw std::runtime_error("实例 cgroup v1 的 memory.memsw 上限与配置不一致");
    }
    if (!hasMemsw && HasSystemSwap(swaps)) {
        throw std::runtime_error("cgroup v1 系统已启用 swap，必须提供与内存 H 相同的 memory.memsw 上限");
    }
    const auto oom = ReadStatistics(mount.leaf / "memory.oom_control");
    const auto disabled = oom.find("oom_kill_disable");
    if (disabled == oom.end() || disabled->second != "0") {
        throw std::runtime_error("实例 cgroup v1 必须启用内核 OOM 处理");
    }
    const auto statistics = ReadStatistics(mount.leaf / "memory.stat");
    if (mount.root != "/" && (statistics.count("hierarchical_memory_limit") == 0 ||
                              (hasMemsw && statistics.count("hierarchical_memsw_limit") == 0))) {
        throw std::runtime_error("cgroup v1 祖先边界不可见，缺少完整层级有效上限统计");
    }
    for (const auto* field : {"hierarchical_memory_limit", "hierarchical_memsw_limit"}) {
        const auto value = statistics.find(field);
        if (value != statistics.end() && ParseBytes(value->second, mount.leaf / "memory.stat") < hardLimit) {
            throw std::runtime_error("cgroup v1 层级有效上限不足以兑现实例配置");
        }
    }
    for (auto ancestor = mount.leaf.parent_path(); IsWithin(ancestor, mount.point); ancestor = ancestor.parent_path()) {
        if (ReadControl(ancestor / "memory.use_hierarchy") == "1") {
            for (const auto* filename : {"memory.limit_in_bytes", "memory.memsw.limit_in_bytes"}) {
                const auto limit = ancestor / filename;
                if (std::filesystem::exists(limit) && ReadBytes(limit) < hardLimit) {
                    throw std::runtime_error("祖先 cgroup v1 的内存上限更紧，无法兑现实例配置");
                }
            }
        }
        if (ancestor == mount.point) {
            break;
        }
    }
}
}  // namespace

void VerifyProcessMemoryBoundary(std::size_t hardLimit)
{
    VerifyProcessMemoryBoundary(hardLimit, ProcessMemorySources{});
}

void VerifyProcessMemoryBoundary(std::size_t hardLimit, const ProcessMemorySources& sources)
{
    if (hardLimit == 0) {
        throw std::invalid_argument("进程系统内存上限必须显式配置且大于零");
    }
    const auto membership = ReadMembership(sources.membership);
    const auto mount = ReadMount(sources.mounts, membership);
    // launcher 已在 exec 前设置边界；原生入口再次检查，覆盖直接绕过宿主的启动。
    if (membership.version == CgroupVersion::kV1) {
        VerifyV1(hardLimit, mount, sources.swaps);
    } else {
        VerifyV2(hardLimit, mount);
    }
}
}  // namespace dcp::memory
