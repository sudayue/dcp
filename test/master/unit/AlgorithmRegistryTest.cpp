/**
 * @file AlgorithmRegistryTest.cpp
 * @brief AlgorithmRegistry 单元测试
 *
 * 验证算法元数据注册表的注册、查询、默认值和重复注册行为。
 */

#include <gtest/gtest.h>

#include "registry/AlgorithmRegistry.h"
#include "policy/MergePolicy.h"

namespace dcp {

TEST(AlgorithmRegistryTest, Has_ReturnsFalseWhenEmpty) {
    AlgorithmRegistry reg;
    EXPECT_FALSE(reg.Has("bellhop-tl"));
    EXPECT_FALSE(reg.Has(""));
}

TEST(AlgorithmRegistryTest, Register_ThenHas) {
    AlgorithmRegistry reg;
    AlgorithmMeta meta;
    meta.name = "bellhop-tl";
    meta.mergePolicy = MergePolicy::CONCAT;
    meta.resultExtension = "_tlt.txt";
    reg.Register(meta);
    EXPECT_TRUE(reg.Has("bellhop-tl"));
}

TEST(AlgorithmRegistryTest, Get_RegisteredAlgorithm) {
    AlgorithmRegistry reg;
    AlgorithmMeta meta;
    meta.name = "bellhop-tl";
    meta.mergePolicy = MergePolicy::CONCAT;
    meta.resultExtension = "_tlt.txt";
    reg.Register(meta);

    auto result = reg.Get("bellhop-tl");
    EXPECT_EQ(result.name, "bellhop-tl");
    EXPECT_EQ(result.mergePolicy, MergePolicy::CONCAT);
    EXPECT_EQ(result.resultExtension, "_tlt.txt");
}

TEST(AlgorithmRegistryTest, Get_UnregisteredAlgorithm_ReturnsDefaults) {
    AlgorithmRegistry reg;
    auto result = reg.Get("unknown-algo");
    EXPECT_EQ(result.name, "unknown-algo");
    EXPECT_EQ(result.mergePolicy, MergePolicy::JSON_ARRAY);
    EXPECT_EQ(result.resultExtension, ".json");
}

TEST(AlgorithmRegistryTest, Register_Duplicate_OverwritesWithLatest) {
    AlgorithmRegistry reg;

    AlgorithmMeta meta1;
    meta1.name = "my-algo";
    meta1.mergePolicy = MergePolicy::CONCAT;
    meta1.resultExtension = "_tlt.txt";
    reg.Register(meta1);

    AlgorithmMeta meta2;
    meta2.name = "my-algo";
    meta2.mergePolicy = MergePolicy::JSON_ARRAY;
    meta2.resultExtension = ".json";
    reg.Register(meta2);

    auto result = reg.Get("my-algo");
    EXPECT_EQ(result.mergePolicy, MergePolicy::JSON_ARRAY);
    EXPECT_EQ(result.resultExtension, ".json");
}

TEST(AlgorithmRegistryTest, Register_MultipleAlgorithms) {
    AlgorithmRegistry reg;

    AlgorithmMeta meta1;
    meta1.name = "bellhop-tl";
    meta1.mergePolicy = MergePolicy::CONCAT;
    meta1.resultExtension = "_tlt.txt";
    reg.Register(meta1);

    AlgorithmMeta meta2;
    meta2.name = "other-algo";
    meta2.mergePolicy = MergePolicy::JSON_MERGE;
    meta2.resultExtension = ".json";
    reg.Register(meta2);

    EXPECT_TRUE(reg.Has("bellhop-tl"));
    EXPECT_TRUE(reg.Has("other-algo"));
    EXPECT_FALSE(reg.Has("nonexistent"));

    EXPECT_EQ(reg.Get("bellhop-tl").mergePolicy, MergePolicy::CONCAT);
    EXPECT_EQ(reg.Get("other-algo").mergePolicy, MergePolicy::JSON_MERGE);
}

TEST(AlgorithmRegistryTest, DefaultMeta_HasJsonArrayPolicy) {
    AlgorithmMeta defaultMeta;
    EXPECT_EQ(defaultMeta.mergePolicy, MergePolicy::JSON_ARRAY);
    EXPECT_EQ(defaultMeta.resultExtension, ".json");
}

}  // namespace dcp
