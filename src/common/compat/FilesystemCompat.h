/**
 * @file compat/FilesystemCompat.h
 * @brief 文件系统命名空间 — POSIX 实现，不依赖 std::experimental
 *
 * C++11 环境下，std::experimental::filesystem 在 ARM64 GCC 7.3.0 存在兼容性问题。
 * 此头文件基于 POSIX 系统调用提供等效实现，通过 dcp::fs 命名空间暴露，
 * 使所有模块统一使用 fs:: 前缀，无需修改调用点代码。
 *
 * 覆盖的 API 子集（仅项目实际调用的部分）：
 *   path 类、directory_entry、directory_iterator、
 *   exists / is_directory / is_regular_file、
 *   canonical / absolute / create_directories、
 *   temp_directory_path / remove_all
 */

#ifndef DCP_COMMON_COMPAT_FILESYSTEM_COMPAT_H
#define DCP_COMMON_COMPAT_FILESYSTEM_COMPAT_H

#include <cerrno>
#include <cstdint>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <system_error>
#include <vector>

#include <dirent.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

// 同步引入 C++14 std::make_unique polyfill，减少各文件的兼容性 include
#include "compat/MemoryCompat.h"

namespace dcp {
namespace fs {

// =====================================================================
// path — 文件路径表示
// =====================================================================
class path {
public:
    path() = default;

    // 允许从 std::string 和 const char* 隐式构造，与 std::filesystem::path 行为一致
    /*implicit*/ path(const char* s) : m_path(s) {}
    /*implicit*/ path(std::string s) : m_path(std::move(s)) {}

    /// 路径拼接：a / "b"  → a/b
    /// 若 rhs 为绝对路径（以 '/' 开头），则替换 lhs（符合 std::filesystem 语义）
    path operator/(const char* rhs) const {
        if (rhs && rhs[0] == '/') return path(rhs);
        if (m_path.empty()) return path(rhs);
        if (m_path.back() == '/') return path(m_path + rhs);
        return path(m_path + "/" + rhs);
    }
    path operator/(const path& rhs) const {
        if (!rhs.m_path.empty() && rhs.m_path[0] == '/') return rhs;
        return *this / rhs.m_path.c_str();
    }

    /// 返回内部路径字符串
    const std::string& string() const noexcept { return m_path; }

    /// 隐式转换为 std::string（兼容测试与现有调用点）
    operator std::string() const { return m_path; }

    /// 扩展名（如 ".zip", ".so" ，不含扩展名时为空）
    path extension() const {
        size_t nameStart = filenameStart();
        size_t dot = m_path.rfind('.');
        if (dot == std::string::npos || dot < nameStart || dot == nameStart) return path();
        return path(m_path.substr(dot));
    }

    /// 文件名（路径最后一个 '/' 之后的部分）
    path filename() const {
        return path(m_path.substr(filenameStart()));
    }

    /// 文件名不含扩展名
    path stem() const {
        path fn = filename();
        const std::string& s = fn.m_path;
        size_t dot = s.rfind('.');
        if (dot == std::string::npos || dot == 0) return fn;
        return path(s.substr(0, dot));
    }

    /// 父目录路径
    path parent_path() const {
        size_t pos = m_path.rfind('/');
        if (pos == std::string::npos) return path();
        if (pos == 0) return path("/");
        return path(m_path.substr(0, pos));
    }

    bool empty() const noexcept { return m_path.empty(); }

    // 容器支持（std::vector<path> 需要）
    bool operator<(const path& other) const { return m_path < other.m_path; }
    bool operator==(const path& other) const { return m_path == other.m_path; }

private:
    size_t filenameStart() const {
        size_t pos = m_path.rfind('/');
        if (pos == std::string::npos) return 0;
        // 尾随 '/' 的情况：去掉末尾斜杠后再找
        if (pos == m_path.size() - 1) {
            size_t prev = m_path.rfind('/', pos - 1);
            return (prev == std::string::npos) ? 0 : prev + 1;
        }
        return pos + 1;
    }

    std::string m_path;
};

// =====================================================================
// directory_entry — 目录项
// =====================================================================
class directory_entry {
public:
    directory_entry() = default;
    explicit directory_entry(const path& p) : m_path(p) {}

    // 使用后置返回类型避免 GCC -Wchanges-meaning（方法名 path 与类名 path 冲突）
    auto path() const noexcept -> const fs::path& { return m_path; }

private:
    fs::path m_path;
};

// =====================================================================
// directory_iterator — 目录迭代器
//
// 构造时读取全部条目到内部 vector，迭代过程中不再依赖 opendir 状态，
// 避免跨平台 DIR* 生命周期管理问题。
// =====================================================================
class directory_iterator {
public:
    /// 构造 end 迭代器
    directory_iterator() noexcept : m_impl(nullptr), m_index(0) {}

    /// 构造目录迭代器并读取全部条目
    directory_iterator(const path& p, std::error_code& ec) : m_impl(nullptr), m_index(0) {
        ec.clear();
        DIR* dir = ::opendir(p.string().c_str());
        if (!dir) {
            ec = std::error_code(errno, std::generic_category());
            return;
        }

        m_impl.reset(new Impl());
        m_impl->dirPath = p.string();

        struct dirent* ent;
        while ((ent = ::readdir(dir)) != nullptr) {
            std::string name(ent->d_name);
            if (name != "." && name != "..") {
                m_impl->entries.emplace_back(p / name);
            }
        }
        ::closedir(dir);
    }

    const directory_entry& operator*() const { return m_impl->entries[m_index]; }
    const directory_entry* operator->() const { return &m_impl->entries[m_index]; }

    directory_iterator& operator++() {
        ++m_index;
        return *this;
    }

    bool operator==(const directory_iterator& other) const {
        bool thisEnd = !m_impl || m_index >= m_impl->entries.size();
        bool otherEnd = !other.m_impl || other.m_index >= other.m_impl->entries.size();
        return thisEnd && otherEnd;
    }
    bool operator!=(const directory_iterator& other) const { return !(*this == other); }

private:
    struct Impl {
        std::vector<directory_entry> entries;
        std::string dirPath;
    };
    std::shared_ptr<Impl> m_impl;
    size_t m_index;
};

/// 支持 range-for（C++11 通过 ADL 查找）
inline directory_iterator begin(directory_iterator iter) { return iter; }
inline directory_iterator end(const directory_iterator&) { return directory_iterator(); }

// =====================================================================
// exists — 检查文件/目录是否存在
// =====================================================================
inline bool exists(const path& p, std::error_code& ec) {
    ec.clear();
    struct stat st;
    if (::stat(p.string().c_str(), &st) != 0) {
        if (errno != ENOENT) {
            ec = std::error_code(errno, std::generic_category());
        }
        return false;
    }
    return true;
}

inline bool exists(const path& p) {
    std::error_code ec;
    return exists(p, ec);
}

// =====================================================================
// is_directory — 检查是否为目录
// =====================================================================
inline bool is_directory(const path& p, std::error_code& ec) {
    ec.clear();
    struct stat st;
    if (::stat(p.string().c_str(), &st) != 0) {
        ec = std::error_code(errno, std::generic_category());
        return false;
    }
    return S_ISDIR(st.st_mode);
}

// =====================================================================
// is_regular_file — 检查是否为普通文件
// =====================================================================
inline bool is_regular_file(const path& p, std::error_code& ec) {
    ec.clear();
    struct stat st;
    if (::stat(p.string().c_str(), &st) != 0) {
        ec = std::error_code(errno, std::generic_category());
        return false;
    }
    return S_ISREG(st.st_mode);
}

// =====================================================================
// canonical — 规范化路径（解析符号链接，路径必须存在）
// =====================================================================
inline path canonical(const path& p, std::error_code& ec) {
    ec.clear();
    char resolved[PATH_MAX];
    if (::realpath(p.string().c_str(), resolved) == nullptr) {
        ec = std::error_code(errno, std::generic_category());
        return p;  // 失败时返回原路径，由调用者通过 ec 检测
    }
    return path(resolved);
}

// =====================================================================
// absolute — 转换为绝对路径（路径可以不存在）
// =====================================================================
inline path absolute(const path& p) {
    if (!p.empty() && p.string()[0] == '/') return p;
    char cwd[PATH_MAX];
    if (::getcwd(cwd, sizeof(cwd)) == nullptr) return path("/") / p;
    return path(cwd) / p;
}

// =====================================================================
// create_directories — 递归创建目录（等效 mkdir -p）
// =====================================================================
inline bool create_directories(const path& p, std::error_code& ec) {
    ec.clear();
    const std::string& s = p.string();
    if (s.empty()) return false;

    // 检查是否已存在
    struct stat st;
    if (::stat(s.c_str(), &st) == 0) {
        if (S_ISDIR(st.st_mode)) return false;  // 已存在且是目录 → 无需创建
        ec = std::error_code(ENOTDIR, std::generic_category());
        return false;
    }

    // 递归创建父目录
    path parent = p.parent_path();
    if (!parent.empty() && parent.string() != "/") {
        create_directories(parent, ec);
        if (ec) return false;
    }

    if (::mkdir(s.c_str(), 0755) != 0) {
        if (errno != EEXIST) {
            ec = std::error_code(errno, std::generic_category());
            return false;
        }
    }
    return true;
}

/// 抛出异常的版本（调用方使用 try/catch 捕获）
inline bool create_directories(const path& p) {
    std::error_code ec;
    bool result = create_directories(p, ec);
    if (ec) {
        throw std::system_error(ec, "create_directories: " + p.string());
    }
    return result;
}

// =====================================================================
// temp_directory_path — 返回系统临时目录
// =====================================================================
inline path temp_directory_path() {
    const char* tmp = std::getenv("TMPDIR");
    if (tmp && tmp[0] != '\0') {
        return path(tmp);
    }
    return path("/tmp");
}

// =====================================================================
// remove_all — 递归删除文件或目录
// =====================================================================
inline std::uintmax_t remove_all(const path& p, std::error_code& ec) {
    ec.clear();
    struct stat st;
    if (::stat(p.string().c_str(), &st) != 0) {
        if (errno == ENOENT) {
            return 0;
        }
        ec = std::error_code(errno, std::generic_category());
        return static_cast<std::uintmax_t>(-1);
    }

    if (!S_ISDIR(st.st_mode)) {
        if (::unlink(p.string().c_str()) != 0) {
            ec = std::error_code(errno, std::generic_category());
            return static_cast<std::uintmax_t>(-1);
        }
        return 1;
    }

    std::uintmax_t count = 0;
    directory_iterator iter(p, ec);
    if (ec) {
        return static_cast<std::uintmax_t>(-1);
    }
    for (; iter != directory_iterator(); ++iter) {
        count += remove_all(iter->path(), ec);
        if (ec) {
            return static_cast<std::uintmax_t>(-1);
        }
    }

    if (::rmdir(p.string().c_str()) != 0) {
        ec = std::error_code(errno, std::generic_category());
        return static_cast<std::uintmax_t>(-1);
    }
    return count + 1;
}

inline std::uintmax_t remove_all(const path& p) {
    std::error_code ec;
    auto result = remove_all(p, ec);
    if (ec) {
        throw std::system_error(ec, "remove_all: " + p.string());
    }
    return result;
}

// =====================================================================
// remove — 删除单个文件或空目录
// =====================================================================
inline bool remove(const path& p, std::error_code& ec) {
    ec.clear();
    struct stat st;
    if (::stat(p.string().c_str(), &st) != 0) {
        if (errno == ENOENT) {
            return false;
        }
        ec = std::error_code(errno, std::generic_category());
        return false;
    }

    if (S_ISDIR(st.st_mode)) {
        if (::rmdir(p.string().c_str()) != 0) {
            ec = std::error_code(errno, std::generic_category());
            return false;
        }
    } else {
        if (::unlink(p.string().c_str()) != 0) {
            ec = std::error_code(errno, std::generic_category());
            return false;
        }
    }
    return true;
}

inline bool remove(const path& p) {
    std::error_code ec;
    bool result = remove(p, ec);
    if (ec) {
        throw std::system_error(ec, "remove: " + p.string());
    }
    return result;
}

}  // namespace fs
}  // namespace dcp

#endif  // DCP_COMMON_COMPAT_FILESYSTEM_COMPAT_H
