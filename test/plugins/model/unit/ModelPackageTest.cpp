/**
 * @file ModelPackageTest.cpp
 * @brief 外部 Model 包、内容摘要与实际函数 ABI 的消费者测试。
 */

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "plugins/model/ModelLibrary.h"
#include "plugins/model/ModelPackage.h"

namespace dcp::plugin {
using dcp::execution_contract::ExecutionFailure;
using ExecutionSuccess = dcp::plugin::ExecutorSuccess;
namespace {

namespace fs = std::filesystem;
using execution_contract::ExecutionCode;

class ModelPackageTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        m_directory = fs::temp_directory_path() / ("dcp-model-package-" + std::to_string(stamp));
        fs::create_directories(m_directory / "lib");
        fs::copy_file(DCP_TEST_ALGO_SO_PATH, m_directory / "lib/libtest_algo.so");
        m_metadata = {
            {"name", "测试模型"},
            {"function_type", "PROPOGATION"},
            {"model_version", "V1.5"},
            {"version", "v1.1"},
            {"dynamic_link_lib_name", "libtest_algo.so"},
            {"calc_function_name", "SolveTestStringRef"}
        };
        WriteMetadata();
    }

    void TearDown() override
    {
        std::error_code error;
        fs::remove_all(m_directory, error);
    }

    void WriteMetadata() { std::ofstream(m_directory / "model_info.json") << m_metadata.dump(); }

    std::unique_ptr<ModelLibrary> LoadLibrary(const std::string& function, ModelAbi abi)
    {
        m_metadata["calc_function_name"] = function;
        if (abi == ModelAbi::kCstr) {
            m_metadata["calc_func_signature"] = "cstr";
        } else {
            m_metadata["calc_func_signature"] = "string_ref";
        }
        WriteMetadata();
        std::string error;
        const auto package = ModelPackage::Read(m_directory, error);
        EXPECT_TRUE(package.has_value()) << error;
        if (!package) {
            return nullptr;
        }
        auto library = ModelLibrary::Load(*package, error);
        EXPECT_NE(library, nullptr) << error;
        return library;
    }

    fs::path m_directory;
    nlohmann::json m_metadata;
};

TEST_F(ModelPackageTest, PreservesExternalNameAndNormalizesActualVersions)
{
    m_metadata["model_version"] = {"V1.5", "V1.6"};
    m_metadata["max_queue_depth"] = 0;
    WriteMetadata();
    std::string error = "旧错误";
    const auto package = ModelPackage::Read(m_directory, error);
    if (!package) {
        ADD_FAILURE() << error;
        return;
    }
    EXPECT_TRUE(error.empty());
    EXPECT_EQ(package->externalName, "测试模型");
    EXPECT_EQ(package->modelVersion, "1.5");
    EXPECT_EQ(package->runtimeVersion, "1.1");
    EXPECT_EQ(package->functionType, "propogation");
    EXPECT_FALSE(package->declaredIdentity);
    EXPECT_EQ(package->maxQueued, 0U);
}

TEST_F(ModelPackageTest, MissingModelVersionUsesOnePointZeroWithoutRuntimeVersionFallback)
{
    m_metadata.erase("model_version");
    m_metadata["version"] = "V9.4";
    WriteMetadata();
    std::string error;
    auto package = ModelPackage::Read(m_directory, error);
    ASSERT_TRUE(package) << error;
    EXPECT_EQ(package->modelVersion, "1.0");
    EXPECT_EQ(package->runtimeVersion, "9.4");

    m_metadata.erase("version");
    WriteMetadata();
    package = ModelPackage::Read(m_directory, error);
    ASSERT_TRUE(package) << error;
    EXPECT_EQ(package->modelVersion, "1.0");
    EXPECT_EQ(package->runtimeVersion, "1.0");
}

TEST_F(ModelPackageTest, ExplicitEmptyOrInvalidModelVersionDoesNotUseDefault)
{
    for (const auto& value : nlohmann::json::array({nullptr, "", "V", 1, nlohmann::json::array(), "invalid"})) {
        m_metadata["model_version"] = value;
        WriteMetadata();
        std::string error;
        EXPECT_FALSE(ModelPackage::Read(m_directory, error)) << value;
        EXPECT_FALSE(error.empty());
    }
}

TEST_F(ModelPackageTest, DefaultssuccessCodeToZeroAndAcceptsIntBounds)
{
    std::string error;
    const auto package = ModelPackage::Read(m_directory, error);
    if (!package) {
        FAIL() << "模型包读取失败：" << error;
    }
    EXPECT_EQ(package->successCode, 0);
    for (const auto code : {0, 200, -1, std::numeric_limits<int>::min(), std::numeric_limits<int>::max()}) {
        SCOPED_TRACE(code);
        m_metadata["success_return_codes"] = code;
        WriteMetadata();
        const auto configured = ModelPackage::Read(m_directory, error);
        if (!configured) {
            FAIL() << "配置成功码后的模型包读取失败：" << error;
        }
        EXPECT_EQ(configured->successCode, code);
    }
}

TEST_F(ModelPackageTest, RejectsNonIntegerAndOutOfRangesuccessCodes)
{
    const std::vector<nlohmann::json> invalidCodes{
        nullptr,
        true,
        200.0,
        "200",
        nlohmann::json::array({200}),
        nlohmann::json::object(),
        static_cast<std::int64_t>(std::numeric_limits<int>::max()) + 1,
        static_cast<std::int64_t>(std::numeric_limits<int>::min()) - 1,
        std::numeric_limits<std::uint64_t>::max()
    };
    for (const auto& code : invalidCodes) {
        SCOPED_TRACE(code.dump());
        m_metadata["success_return_codes"] = code;
        WriteMetadata();
        std::string error;
        EXPECT_FALSE(ModelPackage::Read(m_directory, error));
        EXPECT_NE(error.find("success_return_codes"), std::string::npos);
    }
}

TEST_F(ModelPackageTest, BothAbisUseOnlyTheConfiguredsuccessCode)
{
    for (const auto abi : {ModelAbi::kStringRef, ModelAbi::kCstr}) {
        const auto function = abi == ModelAbi::kStringRef ? "SolveNonzeroSuccessStringRef" : "SolveNonzeroSuccessCstr";
        SCOPED_TRACE(function);
        m_metadata.erase("success_return_codes");
        auto library = LoadLibrary(function, abi);
        ASSERT_NE(library, nullptr);
        const auto rejected = library->Invoke(R"({"value":47})", 1024);
        ASSERT_FALSE(rejected.IsSucceeded());
        EXPECT_EQ(std::get<ExecutionFailure>(rejected.value).externalCode, 200);
        EXPECT_EQ(std::get<ExecutionFailure>(rejected.value).diagnostics, R"({"echo":{"value":47}})");

        m_metadata["success_return_codes"] = 200;
        library = LoadLibrary(function, abi);
        ASSERT_NE(library, nullptr);
        const auto accepted = library->Invoke(R"({"value":47})", 1024);
        ASSERT_TRUE(accepted.IsSucceeded()) << accepted.message;
        EXPECT_EQ(std::get<ExecutionSuccess>(accepted.value).result, R"({"echo":{"value":47}})");

        const auto zeroFunction = abi == ModelAbi::kStringRef ? "SolveTestStringRef" : "SolveTestCstr";
        library = LoadLibrary(zeroFunction, abi);
        ASSERT_NE(library, nullptr);
        const auto zero = library->Invoke("{}", 1024);
        ASSERT_FALSE(zero.IsSucceeded());
        EXPECT_EQ(std::get<ExecutionFailure>(zero.value).externalCode, 0);
        EXPECT_EQ(zero.message, "算法返回错误码 0");
    }
}

TEST_F(ModelPackageTest, ConfiguredSuccessCodeStillEnforcesOutputLimitsAndNonemptyResult)
{
    m_metadata["success_return_codes"] = 200;
    auto library = LoadLibrary("SolveNonzeroSuccessCstr", ModelAbi::kCstr);
    ASSERT_NE(library, nullptr);
    const auto oversized = library->Invoke("{}", 1);
    EXPECT_FALSE(oversized.IsSucceeded());
    EXPECT_EQ(oversized.message, "模型结果超过大小限制");

    m_metadata["success_return_codes"] = 17;
    library = LoadLibrary("SolveErrorStringRef", ModelAbi::kStringRef);
    ASSERT_NE(library, nullptr);
    const auto empty = library->Invoke("{}", 1024);
    EXPECT_FALSE(empty.IsSucceeded());
    EXPECT_EQ(empty.message, "模型返回空结果");
}

TEST_F(ModelPackageTest, RequiresValidFunctionTypeWithoutPackageId)
{
    m_metadata.erase("function_type");
    WriteMetadata();
    std::string error;
    EXPECT_FALSE(ModelPackage::Read(m_directory, error));
    EXPECT_NE(error.find("function_type"), std::string::npos);
    for (const nlohmann::json& type :
         {nlohmann::json(""), nlohmann::json(1), nlohmann::json("OTHER/TYPE"), nlohmann::json("9type")}) {
        m_metadata["function_type"] = type;
        WriteMetadata();
        EXPECT_FALSE(ModelPackage::Read(m_directory, error));
        EXPECT_NE(error.find("function_type"), std::string::npos);
    }
}

TEST_F(ModelPackageTest, OptionalPackageIdOnlyDeclaresCombinationForDirectoryCrossCheck)
{
    m_metadata["id"] = "0001";
    WriteMetadata();
    std::string error;
    const auto package = ModelPackage::Read(m_directory, error);
    if (!package) {
        FAIL() << "模型包读取失败：" << error;
    }
    EXPECT_EQ(package->declaredIdentity, "model.propogation.1");
    m_metadata["id"] = 0;
    WriteMetadata();
    EXPECT_FALSE(ModelPackage::Read(m_directory, error));
    EXPECT_NE(error.find("组合身份"), std::string::npos);
}

TEST_F(ModelPackageTest, ParsedMetadataOwnsNameVersionAndCapacity)
{
    m_metadata["name"] = "test_model";
    m_metadata["max_payload_bytes"] = 16U * 1024U * 1024U;
    m_metadata["max_result_bytes"] = 32U * 1024U * 1024U;
    m_metadata["max_concurrency"] = 1;
    m_metadata["max_queue_depth"] = 64;
    WriteMetadata();
    std::string error;
    const auto package = ModelPackage::Read(m_directory, error);
    if (!package) {
        FAIL() << error;
        return;
    }
    EXPECT_EQ(package->runtimeVersion, "1.1");
    EXPECT_EQ(package->maxPayloadSize, 16U * 1024U * 1024U);
    EXPECT_EQ(package->maxResultSize, 32U * 1024U * 1024U);
    EXPECT_EQ(package->maxRunning, 1U);
    EXPECT_EQ(package->maxQueued, 64U);
}

TEST_F(ModelPackageTest, DependencyContentDoesNotChangeReleaseVersion)
{
    std::string error;
    const auto first = ModelPackage::Read(m_directory, error);
    if (!first) {
        FAIL() << "首次模型包读取失败：" << error;
    }
    std::ofstream(m_directory / "lib/dependency.dat") << "new-content";
    const auto changed = ModelPackage::Read(m_directory, error);
    if (!changed) {
        FAIL() << "依赖内容变化后的模型包读取失败：" << error;
    }
    EXPECT_EQ(first->modelVersion, changed->modelVersion);
    EXPECT_EQ(first->libraryPath, changed->libraryPath);
}

TEST_F(ModelPackageTest, RejectsMalformedModelVersionBeforePublication)
{
    for (const auto* version : {"not-a-version", "V1.2/3", "1.5 bad"}) {
        m_metadata["model_version"] = version;
        WriteMetadata();
        std::string error;
        EXPECT_FALSE(ModelPackage::Read(m_directory, error));
        EXPECT_NE(error.find("模型版本"), std::string::npos);
    }
}

TEST_F(ModelPackageTest, RejectsParentLibraryPath)
{
    m_metadata["dynamic_link_lib_name"] = "../lib/libtest_algo.so";
    WriteMetadata();
    std::string error;
    EXPECT_FALSE(ModelPackage::Read(m_directory, error));
    EXPECT_NE(error.find("父目录"), std::string::npos);
}

TEST_F(ModelPackageTest, RejectsLibrarySymlinkOutsidePackage)
{
    fs::remove(m_directory / "lib/libtest_algo.so");
    fs::create_symlink(DCP_TEST_ALGO_SO_PATH, m_directory / "lib/libtest_algo.so");
    std::string error;
    EXPECT_FALSE(ModelPackage::Read(m_directory, error));
    EXPECT_NE(error.find("越界"), std::string::npos);
}

TEST_F(ModelPackageTest, RejectsLibraryRootSymlinkToPackageParent)
{
    // 库根跳到包的父目录，即使最终文件仍落回包内也必须拒绝。
    fs::rename(m_directory / "lib", m_directory / "original-lib");
    fs::create_directory_symlink(m_directory.parent_path(), m_directory / "lib");
    m_metadata["dynamic_link_lib_name"] = (m_directory.filename() / "original-lib/libtest_algo.so").generic_string();
    WriteMetadata();
    std::string error;
    EXPECT_FALSE(ModelPackage::Read(m_directory, error));
    EXPECT_NE(error.find("越界"), std::string::npos);
}

TEST_F(ModelPackageTest, RejectsLibrarySymlinkToSiblingWithSameTextPrefix)
{
    const auto sibling = m_directory / "lib-extra";
    fs::create_directory(sibling);
    fs::rename(m_directory / "lib/libtest_algo.so", sibling / "libtest_algo.so");
    fs::create_symlink(sibling / "libtest_algo.so", m_directory / "lib/libtest_algo.so");
    std::string error;
    EXPECT_FALSE(ModelPackage::Read(m_directory, error));
    EXPECT_NE(error.find("越界"), std::string::npos);
}

TEST_F(ModelPackageTest, AcceptsNestedLibraryInsideDeclaredRoot)
{
    fs::create_directory(m_directory / "lib/nested");
    fs::rename(m_directory / "lib/libtest_algo.so", m_directory / "lib/nested/libtest_algo.so");
    m_metadata["dynamic_link_lib_name"] = "nested/libtest_algo.so";
    WriteMetadata();
    std::string error;
    const auto package = ModelPackage::Read(m_directory, error);
    if (!package) {
        FAIL() << "合法嵌套库路径读取失败：" << error;
        return;
    }
    EXPECT_EQ(package->libraryPath, fs::canonical(m_directory / "lib/nested/libtest_algo.so"));
}

TEST_F(ModelPackageTest, RejectsFractionalAndOverflowingCapacities)
{
    for (const nlohmann::json& value :
         {nlohmann::json(1.5), nlohmann::json(-1), nlohmann::json(std::numeric_limits<std::uint64_t>::max())}) {
        m_metadata["max_result_bytes"] = value;
        WriteMetadata();
        std::string error;
        EXPECT_FALSE(ModelPackage::Read(m_directory, error));
        EXPECT_FALSE(error.empty());
    }
}

TEST_F(ModelPackageTest, RejectsMetadataAboveLimit)
{
    std::ofstream(m_directory / "model_info.json") << std::string(1024 * 1024 + 1, ' ');
    std::string error;
    EXPECT_FALSE(ModelPackage::Read(m_directory, error));
    EXPECT_NE(error.find("大小"), std::string::npos);
}

TEST_F(ModelPackageTest, CallsBothActualAbis)
{
    for (const auto abi : {ModelAbi::kStringRef, ModelAbi::kCstr}) {
        std::string function;
        if (abi == ModelAbi::kCstr) {
            function = "SolveTestCstr";
        } else {
            function = "SolveTestStringRef";
        }
        auto library = LoadLibrary(function, abi);
        ASSERT_NE(library, nullptr);
        const auto result = library->Invoke(R"({"value":42})", 1024);
        ASSERT_TRUE(result.IsSucceeded()) << result.message;
        EXPECT_EQ(std::get<ExecutionSuccess>(result.value).result, R"({"echo":{"value":42}})");
    }
}

TEST_F(ModelPackageTest, CstrRejectsEmbeddedNulWithoutTruncatingInput)
{
    auto library = LoadLibrary("SolveTestCstr", ModelAbi::kCstr);
    ASSERT_NE(library, nullptr);
    const auto result = library->Invoke(std::string("{}\0{}", 5), 1024);
    EXPECT_EQ(result.Code(), ExecutionCode::kInvalidArgument);
}

TEST_F(ModelPackageTest, PreservesAlgorithmReturnCodeAndDiagnostic)
{
    auto library = LoadLibrary("SolveErrorCstr", ModelAbi::kCstr);
    ASSERT_NE(library, nullptr);
    const auto result = library->Invoke("{}", 1024);
    EXPECT_FALSE(result.IsSucceeded());
    EXPECT_EQ(std::get<ExecutionFailure>(result.value).externalCode, 17);
    EXPECT_FALSE(result.IsSucceeded());
    EXPECT_EQ(std::get<ExecutionFailure>(result.value).diagnostics, R"({"diagnostic":"test"})");
}

TEST_F(ModelPackageTest, RejectsEmptySuccessfulOutput)
{
    auto library = LoadLibrary("SolveNullCstr", ModelAbi::kCstr);
    ASSERT_NE(library, nullptr);
    const auto result = library->Invoke("{}", 1024);
    EXPECT_EQ(result.Code(), ExecutionCode::kExecutionFailed);
    EXPECT_NE(result.message.find("空结果"), std::string::npos);
}

TEST_F(ModelPackageTest, CstrOutputBoundaryAndExceededSize)
{
    auto library = LoadLibrary("SolveLargeCstr", ModelAbi::kCstr);
    ASSERT_NE(library, nullptr);
    EXPECT_TRUE(library->Invoke("{}", 128).IsSucceeded());
    EXPECT_FALSE(library->Invoke("{}", 127).IsSucceeded());
    EXPECT_FALSE(library->Invoke("{}", std::numeric_limits<std::size_t>::max()).IsSucceeded());
}

TEST_F(ModelPackageTest, IsolatesExceptionAfterCstrOutputAllocation)
{
    auto library = LoadLibrary("SolveAllocatedThrowingCstr", ModelAbi::kCstr);
    ASSERT_NE(library, nullptr);
    for (int call = 0; call < 3; ++call) {
        const auto result = library->Invoke("{}", 1024);
        EXPECT_EQ(result.Code(), ExecutionCode::kExecutionFailed);
        EXPECT_EQ(result.message, "模型执行异常");
    }
}

TEST_F(ModelPackageTest, RejectsWrongElfArchitectureBeforeDlopen)
{
    std::string error;
    auto package = ModelPackage::Read(m_directory, error);
    if (!package) {
        ADD_FAILURE() << error;
        return;
    }
    {
        std::fstream library(package->libraryPath, std::ios::binary | std::ios::in | std::ios::out);
        library.seekp(18);
        library.put('\0');
        library.put('\0');
    }
    EXPECT_EQ(ModelLibrary::Load(*package, error), nullptr);
    EXPECT_NE(error.find("架构不兼容"), std::string::npos);
}

}  // namespace
}  // namespace dcp::plugin
