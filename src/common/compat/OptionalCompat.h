/**
 * @file compat/OptionalCompat.h
 * @brief C++11 兼容层 — 最小 Optional<T> 实现
 *
 * std::optional 是 C++17 引入的，std::experimental::optional 在 GCC 中需要 -std=c++14。
 * 本项目使用 C++11，因此提供最小化实现，仅覆盖项目实际使用的 API 子集。
 */

#ifndef DCP_COMMON_COMPAT_OPTIONAL_COMPAT_H
#define DCP_COMMON_COMPAT_OPTIONAL_COMPAT_H

#include <cassert>
#include <new>
#include <type_traits>
#include <utility>

namespace dcp {

/// std::nullopt_t 等价结构，用于表示"无值"状态
struct NulloptT {
    struct Init {};
    explicit constexpr NulloptT(Init) {}
};

/// 全局 nullopt 常量（等价于 std::nullopt）
constexpr NulloptT nullopt{NulloptT::Init{}};

/**
 * @brief C++11 最小 Optional<T> 实现
 *
 * 仅覆盖项目所需 API 子集：
 * - 默认构造（空值）
 * - 值构造
 * - has_value() / operator bool
 * - operator* / operator->
 * - value()
 * - 拷贝 / 移动构造
 *
 * @tparam T 存储的值的类型（不可为引用）
 */
template<typename T>
class Optional {
public:
    static_assert(!std::is_reference<T>::value, "Optional does not support reference types");

    Optional() : m_hasValue(false) {}

    Optional(NulloptT) : m_hasValue(false) {}

    Optional(const T& value) : m_hasValue(true) {
        new (&m_storage) T(value);
    }

    Optional(T&& value) : m_hasValue(true) {
        new (&m_storage) T(std::move(value));
    }

    Optional(const Optional& other) : m_hasValue(other.m_hasValue) {
        if (m_hasValue) {
            new (&m_storage) T(*other);
        }
    }

    Optional(Optional&& other) noexcept(std::is_nothrow_move_constructible<T>::value)
        : m_hasValue(other.m_hasValue) {
        if (m_hasValue) {
            new (&m_storage) T(std::move(*other));
            other.m_hasValue = false;
        }
    }

    ~Optional() { reset(); }

    Optional& operator=(NulloptT) {
        reset();
        return *this;
    }

    Optional& operator=(const Optional& other) {
        if (this != &other) {
            reset();
            if (other.m_hasValue) {
                new (&m_storage) T(*other);
                m_hasValue = true;
            }
        }
        return *this;
    }

    Optional& operator=(Optional&& other) noexcept(std::is_nothrow_move_constructible<T>::value) {
        if (this != &other) {
            reset();
            if (other.m_hasValue) {
                new (&m_storage) T(std::move(*other));
                m_hasValue = true;
                other.m_hasValue = false;
            }
        }
        return *this;
    }

    /// 是否有值
    bool has_value() const { return m_hasValue; }

    /// bool 转换（可用 if (opt) 判断）
    explicit operator bool() const { return m_hasValue; }

    /// 解引用访问
    T& operator*() {
        assert(m_hasValue && "dereferencing empty Optional");
        return *ptr();
    }

    const T& operator*() const {
        assert(m_hasValue && "dereferencing empty Optional");
        return *ptr();
    }

    /// 成员访问
    T* operator->() {
        assert(m_hasValue && "dereferencing empty Optional");
        return ptr();
    }

    const T* operator->() const {
        assert(m_hasValue && "dereferencing empty Optional");
        return ptr();
    }

    /// 获取值（带检查）
    T& value() {
        assert(m_hasValue && "calling value() on empty Optional");
        return *ptr();
    }

    const T& value() const {
        assert(m_hasValue && "calling value() on empty Optional");
        return *ptr();
    }

private:
    void reset() {
        if (m_hasValue) {
            ptr()->~T();
            m_hasValue = false;
        }
    }

    T* ptr() { return reinterpret_cast<T*>(&m_storage); }
    const T* ptr() const { return reinterpret_cast<const T*>(&m_storage); }

    bool m_hasValue;
    // aligned_storage 为 placement-new 提供合适的对齐和大小
    typename std::aligned_storage<sizeof(T), alignof(T)>::type m_storage;
};

}  // namespace dcp

#endif  // DCP_COMMON_COMPAT_OPTIONAL_COMPAT_H
