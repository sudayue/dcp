/**
 * @file ModelLoaderTest.cpp
 * @brief dcp_model_loader 单元测试
 *
 * 直接编译 ModelLoader.cpp 进测试二进制，以极小 libtest_algo.so 作 fixture，
 * 覆盖：算法名原样、pluginId 32hex + 规范化确定性、Execute(string_ref/cstr)、
 *       负例（缺 name / malformed JSON / 缺 .so 不崩溃）、function[] 回退。
 */

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

#include <gtest/gtest.h>

#include "ModelLoader.h"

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
                   ("dcp_model_loader_test_" + std::to_string(::getpid()) + "_" +
                    std::to_string(++counter));
    fs::create_directories(dir);
    {
        std::ofstream f(dir / "model_info.json");
        f << jsonContent;
    }
    if (copySo) {
        fs::create_directories(dir / "lib");
        fs::copy_file(DCP_TEST_ALGO_SO_PATH, dir / "lib" / "libtest_algo.so",
                      fs::copy_options::overwrite_existing);
    }
    return dir;
}

/// RAII：测试结束清理临时目录
struct TempDirCleaner {
    fs::path dir;
    ~TempDirCleaner() { std::error_code ec; fs::remove_all(dir, ec); }
};

bool IsLowerHex(const std::string& s)
{
    return !s.empty() &&
           std::all_of(s.begin(), s.end(), [](char c) {
               return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
           });
}

}  // namespace

// ===== 算法名原样（验证简化：不再构造 bellhop_kylin_lib_sysu-tl） =====
TEST(ModelLoaderTest, AlgorithmsAreVerbatimFromFunctionArray)
{
    auto dir = MakeModelDir(kBellhopJson, true);
    TempDirCleaner clean{dir};

    auto loader = dcp::ModelLoader::Load(dir.string(), "");
    ASSERT_NE(loader, nullptr);

    const auto& algos = loader->GetAlgorithms();
    ASSERT_EQ(algos.size(), 1u);
    EXPECT_EQ(algos[0], "PROPOGATION_TL");
}

// ===== pluginId = 32 hex（16 字节） =====
TEST(ModelLoaderTest, PluginIdIs32HexChars)
{
    auto dir = MakeModelDir(kBellhopJson, true);
    TempDirCleaner clean{dir};

    auto loader = dcp::ModelLoader::Load(dir.string(), "");
    ASSERT_NE(loader, nullptr);

    const std::string pid = loader->GetPluginId();
    EXPECT_EQ(pid.size(), 32u);
    EXPECT_TRUE(IsLowerHex(pid)) << "pluginId=" << pid;
}

// ===== pluginId 对原始空白不敏感（规范化输入） =====
TEST(ModelLoaderTest, PluginIdInsensitiveToWhitespace)
{
    const std::string compact =
        R"({"name":"X","version":"1","dynamic_link_lib_name":"libtest_algo.so",)"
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
    TempDirCleaner ca{dirA};
    TempDirCleaner cb{dirB};

    auto loaderA = dcp::ModelLoader::Load(dirA.string(), "");
    auto loaderB = dcp::ModelLoader::Load(dirB.string(), "");
    ASSERT_NE(loaderA, nullptr);
    ASSERT_NE(loaderB, nullptr);

    EXPECT_EQ(loaderA->GetPluginId(), loaderB->GetPluginId());
}

// ===== Execute（string_ref 约定） =====
TEST(ModelLoaderTest, ExecuteStringRef)
{
    auto dir = MakeModelDir(kBellhopJson, true);
    TempDirCleaner clean{dir};

    auto loader = dcp::ModelLoader::Load(dir.string(), "");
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

    auto loader = dcp::ModelLoader::Load(dir.string(), "");
    ASSERT_NE(loader, nullptr);

    const std::string input = R"({"x":1})";
    std::string output;
    EXPECT_EQ(loader->Execute(input, output), 0);
    EXPECT_EQ(output, R"({"echo":{"x":1}})");
}

// ===== 负例：缺 name -> null =====
TEST(ModelLoaderTest, MissingNameFails)
{
    const std::string json =
        R"({"version":"1","dynamic_link_lib_name":"libtest_algo.so",)"
        R"("calc_function_name":"SolveTestStringRef","function":["F"]})";
    auto dir = MakeModelDir(json, true);
    TempDirCleaner clean{dir};
    EXPECT_EQ(dcp::ModelLoader::Load(dir.string(), ""), nullptr);
}

// ===== 负例：malformed JSON -> null 且不崩溃（验证 #2 异常捕获） =====
TEST(ModelLoaderTest, MalformedJsonFailsWithoutCrash)
{
    const std::string json = R"({ this is not valid json <<<)";
    auto dir = MakeModelDir(json, true);
    TempDirCleaner clean{dir};
    EXPECT_EQ(dcp::ModelLoader::Load(dir.string(), ""), nullptr);
}

// ===== 负例：缺 .so -> null =====
TEST(ModelLoaderTest, MissingLibraryFails)
{
    const std::string json =
        R"({"name":"X","version":"1","dynamic_link_lib_name":"libnonexistent.so",)"
        R"("calc_function_name":"SolveTestStringRef","function":["F"]})";
    auto dir = MakeModelDir(json, false);
    TempDirCleaner clean{dir};
    EXPECT_EQ(dcp::ModelLoader::Load(dir.string(), ""), nullptr);
}

// ===== 回退：缺 function[] -> 算法名 == [name] =====
TEST(ModelLoaderTest, EmptyFunctionFallsBackToName)
{
    const std::string json =
        R"({"name":"NoFuncModel","version":"1","dynamic_link_lib_name":"libtest_algo.so",)"
        R"("calc_function_name":"SolveTestStringRef"})";
    auto dir = MakeModelDir(json, true);
    TempDirCleaner clean{dir};

    auto loader = dcp::ModelLoader::Load(dir.string(), "");
    ASSERT_NE(loader, nullptr);
    const auto& algos = loader->GetAlgorithms();
    ASSERT_EQ(algos.size(), 1u);
    EXPECT_EQ(algos[0], "NoFuncModel");
}
