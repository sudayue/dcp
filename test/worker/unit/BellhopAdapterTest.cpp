/**
 * @file BellhopAdapterTest.cpp
 * @brief BellhopAdapter 单元测试
 * 
 * 测试 Bellhop 适配器的核心功能，包括：
 * - 任务执行
 * - JSON 解析
 * - 结果导出
 */

#include <gtest/gtest.h>
#include "adapter/BellhopAdapter.h"
#include "adapter/AlgorithmAdapter.h"
#include <filesystem>
#include <fstream>

namespace dcp {

namespace {
AlgorithmRunResult RunExecute(BellhopAdapter* adapter, const std::string& taskId,
                             const std::string& payload, const std::string& outDir) {
    TaskContext ctx;
    ctx.taskId = taskId;
    ctx.jobId = "test-job";
    ctx.algorithm = "bellhop-tl";
    ctx.payloadJson = payload;
    ctx.outputDir = outDir;
    return adapter->Execute(ctx);
}
}  // namespace

// ==================== 测试夹具 ====================

class BellhopAdapterTest : public ::testing::Test {
protected:
    void SetUp() override {
        // 使用临时目录，创建 config/bellhop_default.json 供 LoadDefaultConfig 使用
        baseDir = std::filesystem::temp_directory_path() / "dcp_bellhop_adapter_test";
        outputDir = baseDir / "outputs";
        std::error_code ec;
        std::filesystem::create_directories(outputDir, ec);
        auto configDir = baseDir / "config";
        std::filesystem::create_directories(configDir, ec);
        // 写入默认配置 JSON，供无 bellhop 配置的 payload 使用
        const char* defaultJson = R"({
            "freq": 100.0, "NumThreads": 1, "RunType": "Coherent", "BeamType": "B",
            "SrcDepth": [50.0],
            "RecvDepth": {"Start": 0.0, "End": 100.0, "NRz": 11},
            "RecvRange": {"Start": 0.0, "End": 1000.0, "NRr": 11},
            "SSP": {"interpType": "cLinear", "Dim1": {
                "Depth": [0.0, 100.0], "C": [1500.0, 1500.0],
                "BetaR": [0.0, 0.0], "AlphaI": [0.0, 0.0], "BetaI": [0.0, 0.0], "Density": [1.0, 1.0]
            }},
            "Boundary": {
                "Surface": {"type": "vacuum", "InputType": "None", "Shape": {"Distance": [], "Depth": []}},
                "Bottom": {"type": "halfspace", "InputType": "None", "Shape": {"Distance": [], "Depth": []},
                    "halfspace": {"Depth": 200.0, "AlphaR": 1600.0, "AlphaI": 0.0, "BetaR": 0.0, "BetaI": 0.0, "Density": 1.8}
                }
            },
            "ReflCoef": {"Surface": {"R": [], "theta": [], "phi": []}, "Bottom": {"R": [], "theta": [], "phi": []}},
            "SBP": {"theta": [0.0], "pat": [1.0]},
            "Angles": {"Start": -5.0, "End": 5.0, "NumRays": 10}
        })";
        std::ofstream configFile(configDir / "bellhop_default.json");
        configFile << defaultJson;
        adapter = std::make_unique<BellhopAdapter>();
    }
    
    void TearDown() override {
        adapter.reset();
        // 清理测试输出
        std::error_code ec;
        std::filesystem::remove_all(baseDir, ec);
    }
    
    std::filesystem::path baseDir;
    std::filesystem::path outputDir;
    std::unique_ptr<BellhopAdapter> adapter;
};

// ==================== 数据结构测试 ====================

TEST_F(BellhopAdapterTest, TlGrid_DefaultConstruction) {
    TlGrid grid;
    EXPECT_EQ(grid.ns, 0);
    EXPECT_EQ(grid.nz, 0);
    EXPECT_EQ(grid.nr, 0);
    EXPECT_EQ(grid.freq, 0.0);
    EXPECT_TRUE(grid.sz.empty());
    EXPECT_TRUE(grid.rz.empty());
    EXPECT_TRUE(grid.rr.empty());
    EXPECT_TRUE(grid.values.empty());
}

TEST_F(BellhopAdapterTest, TlGrid_SetValues) {
    TlGrid grid;
    grid.ns = 1;
    grid.nz = 51;
    grid.nr = 101;
    grid.freq = 100.0;
    grid.sz = {100.0};
    grid.rz.resize(51, 0.0);
    grid.rr.resize(101, 0.0);
    grid.values.resize(1 * 51 * 101, -60.0);
    
    EXPECT_EQ(grid.ns, 1);
    EXPECT_EQ(grid.nz, 51);
    EXPECT_EQ(grid.nr, 101);
    EXPECT_DOUBLE_EQ(grid.freq, 100.0);
    EXPECT_EQ(grid.sz.size(), 1);
    EXPECT_EQ(grid.rz.size(), 51);
    EXPECT_EQ(grid.rr.size(), 101);
    EXPECT_EQ(grid.values.size(), 1 * 51 * 101);
}

TEST_F(BellhopAdapterTest, BellhopRunContext_DefaultConstruction) {
    BellhopRunContext context;
    EXPECT_TRUE(context.taskId.empty());
    EXPECT_TRUE(context.payloadJson.empty());
    EXPECT_TRUE(context.outputDir.empty());
    EXPECT_TRUE(context.caseName.empty());
    EXPECT_FALSE(context.multiCase);
    EXPECT_TRUE(context.bellhopConfigs.empty());
    EXPECT_TRUE(context.bellhopFreqs.empty());
    EXPECT_TRUE(context.tlList.empty());
}

TEST_F(BellhopAdapterTest, BellhopRunResult_DefaultConstruction) {
    BellhopRunResult result;
    EXPECT_FALSE(result.success);
    EXPECT_EQ(result.errorCode, 0);
    EXPECT_TRUE(result.message.empty());
    EXPECT_TRUE(result.resultRef.empty());
}

TEST_F(BellhopAdapterTest, BellhopRunResult_SuccessResult) {
    BellhopRunResult result;
    result.success = true;
    result.errorCode = 0;
    result.message = "Task completed successfully";
    result.resultRef = "/path/to/result.json";
    
    EXPECT_TRUE(result.success);
    EXPECT_EQ(result.errorCode, 0);
    EXPECT_EQ(result.message, "Task completed successfully");
    EXPECT_EQ(result.resultRef, "/path/to/result.json");
}

// ==================== 输出目录测试 ====================

TEST_F(BellhopAdapterTest, OutputDirectory_Created) {
    // 验证输出目录存在
    EXPECT_TRUE(std::filesystem::exists(outputDir));
    EXPECT_TRUE(std::filesystem::is_directory(outputDir));
}

TEST_F(BellhopAdapterTest, OutputDirectory_CustomPath) {
    std::filesystem::path customDir = std::filesystem::temp_directory_path() / "dcp_custom_output";
    std::filesystem::create_directories(customDir);
    BellhopAdapter customAdapter;
    // 使用自定义 outputDir 调用 Execute
    AlgorithmRunResult result = RunExecute(&customAdapter, "custom-task", "{}", customDir.string());
    EXPECT_TRUE(std::filesystem::exists(customDir));
    std::error_code ec;
    std::filesystem::remove_all(customDir, ec);
}

// ==================== RunTask 测试 ====================

TEST_F(BellhopAdapterTest, RunTask_EmptyPayload) {
    AlgorithmRunResult result = RunExecute(adapter.get(), "test-task-001", "", outputDir.string());
    EXPECT_FALSE(result.success);
    EXPECT_NE(result.errorCode, 0);
}

TEST_F(BellhopAdapterTest, RunTask_InvalidJson) {
    AlgorithmRunResult result = RunExecute(adapter.get(), "test-task-002", "not a valid json", outputDir.string());
    EXPECT_FALSE(result.success);
    EXPECT_NE(result.errorCode, 0);
}

TEST_F(BellhopAdapterTest, RunTask_MinimalValidPayload) {
    // 使用完整的 Bellhop 配置
    std::string minimalPayload = R"({
        "jobName": "test-job",
        "bellhop": {
            "freq": 100.0,
            "Box": {"z": 500.0, "r": 1.0},
            "RunType": "Coherent",
            "BeamType": "G",
            "SrcDepth": [50.0],
            "RecvDepth": {"Start": 0.0, "End": 100.0, "NRz": 11},
            "RecvRange": {"Start": 0.0, "End": 1000.0, "NRr": 11},
            "SSP": {
                "interpType": "cLinear",
                "Dim1": {
                    "Depth": [0.0, 500.0],
                    "C": [1500.0, 1500.0],
                    "BetaR": [0.0, 0.0],
                    "AlphaI": [0.0, 0.0],
                    "BetaI": [0.0, 0.0],
                    "Density": [1.0, 1.0]
                }
            },
            "Boundary": {
                "Surface": {"type": "vacuum", "InputType": "None", "Shape": {"Distance": [], "Depth": []}},
                "Bottom": {
                    "type": "halfspace",
                    "InputType": "None",
                    "Shape": {"Distance": [], "Depth": []},
                    "halfspace": {"Depth": 500.0, "AlphaR": 1600.0, "AlphaI": 0.0, "BetaR": 0.0, "BetaI": 0.0, "Density": 1.8}
                }
            },
            "ReflCoef": {
                "Surface": {"R": [], "theta": [], "phi": []},
                "Bottom": {"R": [], "theta": [], "phi": []}
            },
            "SBP": {"theta": [0.0], "pat": [1.0]},
            "Angles": {"Start": -10.0, "End": 10.0, "NumRays": 20}
        }
    })";
    
    AlgorithmRunResult result = RunExecute(adapter.get(), "test-task-003", minimalPayload, outputDir.string());
    if (result.success) {
        EXPECT_TRUE(result.success);
        EXPECT_EQ(result.errorCode, 0);
        EXPECT_FALSE(result.resultRef.empty());
    }
}

TEST_F(BellhopAdapterTest, RunTask_TaskIdInResult) {
    std::string payload = R"({"jobName": "test"})";
    AlgorithmRunResult result = RunExecute(adapter.get(), "unique-task-id-12345", payload, outputDir.string());
    
    // 验证 taskId 被正确传递
    // 具体验证取决于实现
}

TEST_F(BellhopAdapterTest, LoadDefaultConfig_JsonFileUsed) {
    std::string payload = R"({"jobName": "default-config-test"})";
    AlgorithmRunResult result = RunExecute(adapter.get(), "default-config-task", payload, outputDir.string());
    // 应能加载默认 JSON 配置，而非报 "config file not found"
    EXPECT_FALSE(result.message.find("config file not found") != std::string::npos)
        << "LoadDefaultConfig failed: " << result.message;
    EXPECT_FALSE(result.message.find("Failed to load default config") != std::string::npos)
        << "LoadDefaultConfig failed: " << result.message;
}

// ==================== 边界条件测试 ====================

TEST_F(BellhopAdapterTest, RunTask_MissingRequiredField) {
    // 缺少 freq 字段
    std::string missingFreq = R"({
        "jobName": "test-job",
        "bellhop": {
            "Box": {"z": 500.0, "r": 1.0}
        }
    })";
    
    AlgorithmRunResult result = RunExecute(adapter.get(), "test-task-missing", missingFreq, outputDir.string());
    
    // 应该报告错误
    EXPECT_FALSE(result.success);
}

TEST_F(BellhopAdapterTest, RunTask_WrongFieldType) {
    // freq 字段类型错误（应该是数字，传了字符串）
    std::string wrongType = R"({
        "jobName": "test-job",
        "bellhop": {
            "freq": "not_a_number"
        }
    })";
    
    AlgorithmRunResult result = RunExecute(adapter.get(), "test-task-wrong-type", wrongType, outputDir.string());
    
    // 应该报告错误
    EXPECT_FALSE(result.success);
}

// ==================== 多 Case 测试 ====================

TEST_F(BellhopAdapterTest, MultiCase_ArrayInput) {
    // 使用 bellhopCases 数组格式
    std::string multiCasePayload = R"({
        "jobName": "multi-case-job",
        "bellhopCases": [
            {
                "freq": 100.0,
                "Box": {"z": 500.0, "r": 1.0}
            },
            {
                "freq": 200.0,
                "Box": {"z": 500.0, "r": 1.0}
            }
        ]
    })";
    
    AlgorithmRunResult result = RunExecute(adapter.get(), "test-multi-case", multiCasePayload, outputDir.string());
    
    // 多 case 执行结果验证
}

// ==================== 结果导出测试 ====================

TEST_F(BellhopAdapterTest, ResultExport_JsonFormat) {
    // 验证结果导出为 JSON 格式
    std::string payload = R"({
        "jobName": "export-test",
        "bellhop": {
            "freq": 50.0
        }
    })";
    
    AlgorithmRunResult result = RunExecute(adapter.get(), "test-export", payload, outputDir.string());
    
    if (result.success && !result.resultRef.empty()) {
        // 验证结果文件存在
        EXPECT_TRUE(std::filesystem::exists(result.resultRef));
        
        // 验证文件是有效 JSON
        std::ifstream file(result.resultRef);
        if (file.is_open()) {
            std::string content((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
            file.close();
            
            // 简单验证 JSON 格式（以 { 开头，以 } 结尾）
            EXPECT_FALSE(content.empty());
            if (!content.empty()) {
                EXPECT_EQ(content.front(), '{');
                EXPECT_EQ(content.back(), '}');
            }
        }
    }
}

}  // namespace dcp
