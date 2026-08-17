/**
 * @file PluginTypesTest.cpp
 * @brief Plugin Process 内 PluginTypes 与 PluginExecutor 类型测试
 */

#include <gtest/gtest.h>

#include "plugins/Core/PluginExecutor.h"
#include "plugins/Core/PluginTypes.h"

namespace {

using namespace dcp::plugin;

TEST(PluginCoreTypes, PluginIdentityDefaults)
{
    PluginIdentity identity;
    EXPECT_EQ(identity.key.id, 0);
    EXPECT_EQ(identity.key.type, PluginKind::kModel);
    EXPECT_TRUE(identity.key.subtype.empty());
    EXPECT_TRUE(identity.name.empty());
}

TEST(PluginCoreTypes, PluginExecuteResultDefaults)
{
    PluginExecuteResult result;
    EXPECT_FALSE(result.success);
    EXPECT_TRUE(result.resultJson.empty());
    EXPECT_TRUE(result.errorMessage.empty());
}

class MockExecutor final : public PluginExecutor
{
public:
    const PluginIdentity& Identity() const noexcept override { return m_identity; }

    PluginExecuteResult Execute(std::string_view payloadJson) override
    {
        PluginExecuteResult result;
        result.success = !payloadJson.empty();
        result.resultJson = R"({"echo":true})";
        return result;
    }

    bool Healthy(std::string& errorMessage) const override
    {
        errorMessage.clear();
        return true;
    }

private:
    PluginIdentity m_identity;
};

TEST(PluginExecutor, InterfaceContract)
{
    MockExecutor executor;

    const auto& identity = executor.Identity();
    EXPECT_EQ(identity.key.id, 0);

    auto result = executor.Execute(R"({"input":1})");
    EXPECT_TRUE(result.success);
    EXPECT_EQ(result.resultJson, R"({"echo":true})");

    auto emptyResult = executor.Execute("");
    EXPECT_FALSE(emptyResult.success);

    std::string error;
    EXPECT_TRUE(executor.Healthy(error));
    EXPECT_TRUE(error.empty());
}

TEST(PluginExecutor, PolymorphicUsage)
{
    auto executor = std::make_unique<MockExecutor>();
    PluginExecutor* base = executor.get();

    auto result = base->Execute(R"({"data":42})");
    EXPECT_TRUE(result.success);
}

}  // namespace
