/**
 * @file CallbackTest.cpp
 * @brief InvokeCallbackNoThrow 异常安全与参数转发测试
 */

#include <functional>
#include <stdexcept>
#include <string>

#include <gtest/gtest.h>

#include "Util/Callback.h"

namespace dcp {
namespace {

TEST(InvokeCallbackNoThrowTest, InvokesCallableWithForwardedArguments)
{
    int capturedInt = 0;
    std::string capturedStr;
    InvokeCallbackNoThrow("test", [&](int value, const std::string& text) {
        capturedInt = value;
        capturedStr = text;
    }, 42, "hello");
    EXPECT_EQ(capturedInt, 42);
    EXPECT_EQ(capturedStr, "hello");
}

TEST(InvokeCallbackNoThrowTest, SkipsEmptyStdFunctionWithoutThrowing)
{
    std::function<void(int)> empty;
    EXPECT_NO_THROW(InvokeCallbackNoThrow("test", empty, 42));
}

TEST(InvokeCallbackNoThrowTest, SwallowsStdException)
{
    EXPECT_NO_THROW(InvokeCallbackNoThrow("test", []() { throw std::runtime_error("boom"); }));
}

TEST(InvokeCallbackNoThrowTest, SwallowsUnknownException)
{
    EXPECT_NO_THROW(InvokeCallbackNoThrow("test", []() { throw 42; }));
}

TEST(InvokeCallbackNoThrowTest, CallerFlowContinuesAfterException)
{
    bool reachedAfter = false;
    InvokeCallbackNoThrow("test", []() { throw std::logic_error("oops"); });
    reachedAfter = true;
    EXPECT_TRUE(reachedAfter);
}

}  // namespace
}  // namespace dcp
