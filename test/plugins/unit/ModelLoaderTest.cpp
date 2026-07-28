/**
 * @file ModelLoaderTest.cpp
 * @brief dcp_model_loader 单元测试
 *
 * 直接编译 ModelLoader.cpp 进测试二进制，以极小 libtest_algo.so 作 fixture，
 * 覆盖：算法名原样、modelName=name 规范化 + metadata_digest 哈希、Execute(string_ref/cstr)、
 *       负例（缺 name / malformed JSON / 缺 .so 不崩溃）、function[] 回退。
 */

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

#include <gtest/gtest.h>
#include <unistd.h>

#include "plugins/ModelHost/Loader/ModelLoader.h"

namespace fs = std::filesystem;

namespace {

#ifndef DCP_TEST_ALGO_SO_PATH
#error "DCP_TEST_ALGO_SO_PATH must be defined by CMake"
#endif

/// bellhop 风格合法 model_info.json（string_ref 约定）
constexpr const char* kBellhopJson = R"({
    "name": "Bellhop_kylin_lib_SYSU",
    "version": "V1.1",
    "dynamic_link_lib_name": "libtest_algo.so",
    "calc_function_name": "SolveTestStringRef",
    "function": ["PROPOGATION_TL"]
})";

/// 创建临时模型目录，写入 model_info.json，并按需把测试 .so 拷到 lib/
fs::path MakeModelDir(const std::string& jsonContent, bool copySo)
{
    static int counter = 0;
    fs::path dir = fs::temp_directory_path() /
                   ("dcp_model_loader_test_" + std::to_string(::getpid()) + "_" + std::to_string(++counter));
    fs::create_directories(dir);
    {
        std::ofstream f(dir / "model_info.json");
        f << jsonContent;
    }
    if (copySo) {
        fs::create_directories(dir / "lib");
        fs::copy_file(DCP_TEST_ALGO_SO_PATH, dir / "lib" / "libtest_algo.so", fs::copy_options::overwrite_existing);
    }
    return dir;
}

/// RAII：测试结束清理临时目录
struct TempDirCleaner
{
    fs::path dir;
    ~TempDirCleaner()
    {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
};

bool IsLowerHex(const std::string& value)
{
    return !value.empty() && std::all_of(value.begin(), value.end(), [](char character) {
        return (character >= '0' && character <= '9') || (character >= 'a' && character <= 'f');
    });
}

}  // namespace

// ===== 算法名原样（验证简化：不再构造 bellhop_kylin_lib_sysu-tl） =====
TEST(ModelLoaderTest, AlgorithmsAreVerbatimFromFunctionArray)
{
    auto dir = MakeModelDir(kBellhopJson, true);
    TempDirCleaner clean{dir};

    auto loader = dcp::ModelLoader::Load(dir.string());
    ASSERT_NE(loader, nullptr);

    const auto& algorithms = loader->GetAlgorithms();
    ASSERT_EQ(algorithms.size(), 1u);
    EXPECT_EQ(algorithms[0], "PROPOGATION_TL");
}

// ===== modelName = name 规范化（小写、_ 分隔），metadata_digest 为 32 hex 且与之不同 =====
TEST(ModelLoaderTest, ModelNameIsNormalizedNameAndDigestIsHash)
{
    auto dir = MakeModelDir(kBellhopJson, true);
    TempDirCleaner clean{dir};

    auto loader = dcp::ModelLoader::Load(dir.string());
    ASSERT_NE(loader, nullptr);

    const std::string modelName = loader->GetModelName();
    EXPECT_EQ(modelName, "bellhop_kylin_lib_sysu");
    const std::string digest = loader->GetMetadataDigest();
    EXPECT_EQ(digest.size(), 32u);
    EXPECT_TRUE(IsLowerHex(digest)) << "metadataDigest=" << digest;
    EXPECT_NE(digest, modelName);
}

// ===== modelName 与 metadata_digest 对原始空白不敏感（规范化输入） =====
TEST(ModelLoaderTest, ModelNameInsensitiveToWhitespace)
{
    const std::string compact = R"({"name":"X","version":"1","dynamic_link_lib_name":"libtest_algo.so",)"
                                R"("calc_function_name":"SolveTestStringRef","function":["F1"]})";
    const std::string pretty = R"({
        "name": "X",
        "version": "1",
        "dynamic_link_lib_name": "libtest_algo.so",
        "calc_function_name": "SolveTestStringRef",
        "function": ["F1"]
    })";

    auto dirA = MakeModelDir(compact, true);
    auto dirB = MakeModelDir(pretty, true);
    TempDirCleaner cleanerA{dirA};
    TempDirCleaner cleanerB{dirB};

    auto loaderA = dcp::ModelLoader::Load(dirA.string());
    auto loaderB = dcp::ModelLoader::Load(dirB.string());
    ASSERT_NE(loaderA, nullptr);
    ASSERT_NE(loaderB, nullptr);

    EXPECT_EQ(loaderA->GetModelName(), loaderB->GetModelName());
    EXPECT_EQ(loaderA->GetMetadataDigest(), loaderB->GetMetadataDigest());
}

// ===== modelName 跨版本稳定，metadata_digest 随元数据变化（身份与摘要分离） =====
TEST(ModelLoaderTest, ModelNameStableButDigestChangesWithMetadata)
{
    const std::string v1 = R"({"name":"SameName","version":"1","dynamic_link_lib_name":"libtest_algo.so",)"
                           R"("calc_function_name":"SolveTestStringRef","function":["F1"]})";
    const std::string v2 = R"({"name":"SameName","version":"2","dynamic_link_lib_name":"libtest_algo.so",)"
                           R"("calc_function_name":"SolveTestStringRef","function":["F1"]})";
    auto dirA = MakeModelDir(v1, true);
    auto dirB = MakeModelDir(v2, true);
    TempDirCleaner cleanerA{dirA};
    TempDirCleaner cleanerB{dirB};

    auto loaderA = dcp::ModelLoader::Load(dirA.string());
    auto loaderB = dcp::ModelLoader::Load(dirB.string());
    ASSERT_NE(loaderA, nullptr);
    ASSERT_NE(loaderB, nullptr);

    EXPECT_EQ(loaderA->GetModelName(), loaderB->GetModelName());
    EXPECT_NE(loaderA->GetMetadataDigest(), loaderB->GetMetadataDigest());
}

// ===== Execute（string_ref 约定） =====
TEST(ModelLoaderTest, ExecuteStringRef)
{
    auto dir = MakeModelDir(kBellhopJson, true);
    TempDirCleaner clean{dir};

    auto loader = dcp::ModelLoader::Load(dir.string());
    ASSERT_NE(loader, nullptr);

    const std::string input = R"({"freq":100})";
    std::string output;
    EXPECT_EQ(loader->Execute(input, output), 0);
    EXPECT_EQ(output, R"({"echo":{"freq":100}})");
}

// ===== Execute（cstr 约定） =====
TEST(ModelLoaderTest, ExecuteCstr)
{
    const std::string json = R"({
        "name": "CstrModel",
        "version": "1",
        "dynamic_link_lib_name": "libtest_algo.so",
        "calc_function_name": "SolveTestCstr",
        "calc_func_signature": "cstr",
        "function": ["CSTR_OP"]
    })";
    auto dir = MakeModelDir(json, true);
    TempDirCleaner clean{dir};

    auto loader = dcp::ModelLoader::Load(dir.string());
    ASSERT_NE(loader, nullptr);

    const std::string input = R"({"x":1})";
    std::string output;
    EXPECT_EQ(loader->Execute(input, output), 0);
    EXPECT_EQ(output, R"({"echo":{"x":1}})");
}

TEST(ModelLoaderTest, ExecuteStableCAbiV1)
{
    const std::string json = R"({
        "name": "CAbiModel",
        "version": "1",
        "dynamic_link_lib_name": "libtest_algo.so",
        "calc_function_name": "DcpGetModelApiV1",
        "calc_func_signature": "dcp_model_api_v1",
        "function": ["C_ABI_OP"]
    })";
    auto dir = MakeModelDir(json, true);
    TempDirCleaner clean{dir};
    auto loader = dcp::ModelLoader::Load(dir.string());
    ASSERT_NE(loader, nullptr);
    std::string output;
    EXPECT_EQ(loader->Execute(R"({"x":1})", output), 0);
    EXPECT_EQ(output, R"({"echo":{"x":1}})");
}

TEST(ModelLoaderTest, ContainsExceptionFromCAbiResultCleanup)
{
    const std::string json = R"({"name":"ThrowingFree","version":"1",)"
                             R"("dynamic_link_lib_name":"libtest_algo.so",)"
                             R"("calc_function_name":"GetThrowingFreeModelApi",)"
                             R"("calc_func_signature":"dcp_model_api_v1","function":["F"]})";
    auto modelDirectory = MakeModelDir(json, true);
    TempDirCleaner directoryCleaner{modelDirectory};
    auto loader = dcp::ModelLoader::Load(modelDirectory.string());
    ASSERT_NE(loader, nullptr);

    std::string output;
    EXPECT_NO_THROW({ EXPECT_EQ(loader->Execute("{}", output), 0); });
    EXPECT_EQ(output, R"({"echo":{}})");
}

TEST(ModelLoaderTest, RejectsUnsupportedOrIncompleteCAbi)
{
    for (const auto* getter : {"GetUnsupportedModelApi", "GetIncompleteModelApi"}) {
        const std::string json = std::string(R"({"name":"BadAbi","version":"1",)") +
                                 R"("dynamic_link_lib_name":"libtest_algo.so",)" +
                                 R"("calc_func_signature":"dcp_model_api_v1","function":["F"],)" +
                                 "\"calc_function_name\":\"" + getter + "\"}";
        auto dir = MakeModelDir(json, true);
        TempDirCleaner clean{dir};
        EXPECT_EQ(dcp::ModelLoader::Load(dir.string()), nullptr);
    }
}

TEST(ModelLoaderTest, RejectsUnknownAbiName)
{
    const std::string json = R"({"name":"UnknownAbi","version":"1",)"
                             R"("dynamic_link_lib_name":"libtest_algo.so",)"
                             R"("calc_function_name":"SolveTestStringRef",)"
                             R"("calc_func_signature":"invented_abi","function":["F"]})";
    auto dir = MakeModelDir(json, true);
    TempDirCleaner clean{dir};
    EXPECT_EQ(dcp::ModelLoader::Load(dir.string()), nullptr);
}

TEST(ModelLoaderTest, LegacyAbiExceptionIsContained)
{
    const std::string json = R"({"name":"Throwing","version":"1",)"
                             R"("dynamic_link_lib_name":"libtest_algo.so",)"
                             R"("calc_function_name":"SolveThrowingStringRef","function":["F"]})";
    auto dir = MakeModelDir(json, true);
    TempDirCleaner clean{dir};
    auto loader = dcp::ModelLoader::Load(dir.string());
    ASSERT_NE(loader, nullptr);
    std::string output;
    EXPECT_NE(loader->Execute("{}", output), 0);
    EXPECT_TRUE(output.empty());
}

TEST(ModelLoaderTest, EnforcesPayloadAndResultLimits)
{
    const std::string json = R"({"name":"Limited","version":"1",)"
                             R"("dynamic_link_lib_name":"libtest_algo.so",)"
                             R"("calc_function_name":"DcpGetModelApiV1",)"
                             R"("calc_func_signature":"dcp_model_api_v1","function":["F"],)"
                             R"("max_payload_bytes":2,"max_result_bytes":4})";
    auto dir = MakeModelDir(json, true);
    TempDirCleaner clean{dir};
    auto loader = dcp::ModelLoader::Load(dir.string());
    ASSERT_NE(loader, nullptr);
    std::string output;
    EXPECT_NE(loader->Execute("abc", output), 0);
    EXPECT_NE(loader->Execute("{}", output), 0);
    EXPECT_TRUE(output.empty());
}

TEST(ModelLoaderTest, DefaultConcurrencyIsSerialized)
{
    const std::string json = R"({"name":"Serialized","version":"1",)"
                             R"("dynamic_link_lib_name":"libtest_algo.so",)"
                             R"("calc_function_name":"GetTrackedModelApi",)"
                             R"("calc_func_signature":"dcp_model_api_v1","function":["F"]})";
    auto dir = MakeModelDir(json, true);
    TempDirCleaner clean{dir};
    auto loader = dcp::ModelLoader::Load(dir.string());
    ASSERT_NE(loader, nullptr);

    std::vector<std::thread> threads;
    std::vector<std::string> outputs(8);
    for (int i = 0; i < 8; ++i) {
        threads.emplace_back(
            [&loader, &outputs, i]() { EXPECT_EQ(loader->Execute("{}", outputs[static_cast<size_t>(i)]), 0); });
    }
    for (auto& thread : threads) {
        thread.join();
    }
    EXPECT_TRUE(std::all_of(outputs.begin(), outputs.end(), [](const std::string& output) { return output == "1"; }));
}

// ===== 负例：缺 name -> null =====
TEST(ModelLoaderTest, MissingNameFails)
{
    const std::string json = R"({"version":"1","dynamic_link_lib_name":"libtest_algo.so",)"
                             R"("calc_function_name":"SolveTestStringRef","function":["F"]})";
    auto dir = MakeModelDir(json, true);
    TempDirCleaner clean{dir};
    EXPECT_EQ(dcp::ModelLoader::Load(dir.string()), nullptr);
}

// ===== 负例：malformed JSON -> null 且不崩溃（验证 #2 异常捕获） =====
TEST(ModelLoaderTest, MalformedJsonFailsWithoutCrash)
{
    const std::string json = R"({ this is not valid json <<<)";
    auto dir = MakeModelDir(json, true);
    TempDirCleaner clean{dir};
    EXPECT_EQ(dcp::ModelLoader::Load(dir.string()), nullptr);
}

TEST(ModelLoaderTest, InvalidFieldTypeFailsWithoutException)
{
    const std::string json = R"({"name":["wrong-type"],"version":"1",)"
                             R"("dynamic_link_lib_name":"libtest_algo.so",)"
                             R"("calc_function_name":"SolveTestStringRef","function":["F"]})";
    auto dir = MakeModelDir(json, true);
    TempDirCleaner clean{dir};
    EXPECT_NO_THROW({ EXPECT_EQ(dcp::ModelLoader::Load(dir.string()), nullptr); });
}

// ===== 负例：缺 .so -> null =====
TEST(ModelLoaderTest, MissingLibraryFails)
{
    const std::string json = R"({"name":"X","version":"1","dynamic_link_lib_name":"libnonexistent.so",)"
                             R"("calc_function_name":"SolveTestStringRef","function":["F"]})";
    auto dir = MakeModelDir(json, false);
    TempDirCleaner clean{dir};
    EXPECT_EQ(dcp::ModelLoader::Load(dir.string()), nullptr);
}

TEST(ModelLoaderTest, RejectsAbsoluteDynamicLibraryPath)
{
    const std::string json = std::string(R"({"name":"Escape","version":"1",)") + "\"dynamic_link_lib_name\":\"" +
                             DCP_TEST_ALGO_SO_PATH + R"(","calc_function_name":"SolveTestStringRef","function":["F"]})";
    auto modelDirectory = MakeModelDir(json, false);
    TempDirCleaner directoryCleaner{modelDirectory};

    EXPECT_EQ(dcp::ModelLoader::Load(modelDirectory.string()), nullptr);
}

TEST(ModelLoaderTest, RejectsDynamicLibrarySymlinkOutsideModelPackage)
{
    const std::string json = R"({"name":"Escape","version":"1",)"
                             R"("dynamic_link_lib_name":"escape.so",)"
                             R"("calc_function_name":"SolveTestStringRef","function":["F"]})";
    auto modelDirectory = MakeModelDir(json, false);
    TempDirCleaner directoryCleaner{modelDirectory};
    fs::create_directories(modelDirectory / "lib");
    fs::create_symlink(DCP_TEST_ALGO_SO_PATH, modelDirectory / "lib" / "escape.so");

    EXPECT_EQ(dcp::ModelLoader::Load(modelDirectory.string()), nullptr);
}

TEST(ModelLoaderTest, RejectsParentDirectoryComponentEvenWhenTargetStaysInPackage)
{
    const std::string json = R"({"name":"Escape","version":"1",)"
                             R"("dynamic_link_lib_name":"nested/../libtest_algo.so",)"
                             R"("calc_function_name":"SolveTestStringRef","function":["F"]})";
    auto modelDirectory = MakeModelDir(json, true);
    TempDirCleaner directoryCleaner{modelDirectory};

    EXPECT_EQ(dcp::ModelLoader::Load(modelDirectory.string()), nullptr);
}

TEST(ModelLoaderTest, RejectsRuntimeDynamicLibrarySearchPath)
{
    const std::string json = R"({"name":"EnvModel","version":"1",)"
                             R"("dynamic_link_lib_name":"libtest_algo.so","ld_library_path":"lib",)"
                             R"("calc_function_name":"SolveTestStringRef","function":["F"]})";
    auto modelDirectory = MakeModelDir(json, true);
    TempDirCleaner directoryCleaner{modelDirectory};

    EXPECT_EQ(dcp::ModelLoader::Load(modelDirectory.string()), nullptr);
}

// ===== 回退：缺 function[] -> 算法名 == [name] =====
TEST(ModelLoaderTest, EmptyFunctionFallsBackToName)
{
    const std::string json = R"({"name":"NoFuncModel","version":"1","dynamic_link_lib_name":"libtest_algo.so",)"
                             R"("calc_function_name":"SolveTestStringRef"})";
    auto dir = MakeModelDir(json, true);
    TempDirCleaner clean{dir};

    auto loader = dcp::ModelLoader::Load(dir.string());
    ASSERT_NE(loader, nullptr);
    const auto& algorithms = loader->GetAlgorithms();
    ASSERT_EQ(algorithms.size(), 1u);
    EXPECT_EQ(algorithms[0], "NoFuncModel");
}
