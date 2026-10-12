#include <chrono>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "acoustic/codec/SectionCodec.h"
#include "acoustic_calculation_v1.pb.h"
#include "plugins/acoustic/AcousticExecutor.h"
#include "plugins/acoustic/AcousticWorkflow.h"
#include "support/ExecutionResultTestSupport.h"
#include "support/acoustic/EnvironmentTestSupport.h"

namespace dcp::plugin {
using dcp::execution_contract::ExecutionFailure;
using dcp::execution_contract::ExecutionSuccess;
namespace {
using namespace execution_contract;
using Json = nlohmann::json;
const PluginRelease kTarget{"dcp.acoustic", "3.0.0", std::string(64, 'a')};
Json Request(const acoustic::EnvironmentOptions& options)
{
    return {
        {"longitude_deg", 150.0},
        {"latitude_deg", 30.0},
        {"frequency_hz", 500.0},
        {"bearings_deg", {90.0, 0.0, 90.0}},
        {"sources", {{"mode", "Single"}, {"source_depth_m", 100.0}}},
        {"max_range_m", 5000.0},
        {"range_step_m", 500.0},
        {"depth_step_m", 200.0},
        {"solver", {{"ray_count", 31}}},
        {"environment",
         {{"sound_speed", {{"dataset_id", options.soundSpeed.datasetId}}},
          {"bathymetry", {{"dataset_id", options.bathymetry.datasetId}}},
          {"bottom_range_m", Json::array()},
          {"bottom_materials",
           {{{"compressional_speed_mps", 1600.0},
             {"compressional_attenuation_db_per_wavelength", 0.5},
             {"shear_speed_mps", 0.0},
             {"shear_attenuation_db_per_wavelength", 0.0},
             {"density_g_per_cm3", 1.8}}}}}}
    };
}
acoustic::AcousticDataCatalog Catalog(const acoustic::EnvironmentOptions& options)
{
    return acoustic::AcousticDataCatalog(
        {std::get<environment::DatasetSpec>(
             environment::MakeDatasetSpec(environment::DatasetLayout::kDirectSoundSpeed, options.soundSpeed)
         ),
         std::get<environment::DatasetSpec>(
             environment::MakeDatasetSpec(environment::DatasetLayout::kGebco, options.bathymetry)
         )}
    );
}
/** 公共Call端口的同步测试驱动；真实窗口、线程/进程与晚回调由Runtime及M2系统回归覆盖。 */
struct CallDriver
{
    std::size_t prepared = 0;
    std::size_t dispatched = 0;
    std::function<void(std::size_t, ExecutionOutcome&)> beforeConsume;
    std::function<void(std::size_t)> afterConsume;
    std::function<void(const WorkflowProgress&)> onProgress;
    std::vector<WorkflowProgress> progress;

    WorkflowContext Context(std::size_t resultLimit = 8 * 1024 * 1024)
    {
        return WorkflowContext(
            [](std::vector<ExecutionCall>, CallOptions, WorkflowContext::CallObserver) {
                return std::vector<ExecutionOutcome>{};
            },
            [] { return false; },
            [this](WorkflowProgress update) {
                if (onProgress) {
                    onProgress(update);
                }
                progress.push_back(std::move(update));
            },
            [this](
                std::size_t count, WorkflowContext::InputPreparer prepare, CallOptions options,
                WorkflowContext::CallObserver consume
            ) {
                std::vector<CallItemSummary> outcomes;
                outcomes.reserve(count);
                for (std::size_t index = 0; index < count; ++index) {
                    outcomes.emplace_back(CallNotDispatched{});
                }
                std::size_t next = 0;
                bool stopped = false;
                while (next < count && !stopped) {
                    const auto begin = next;
                    std::vector<ExecutionCall> inputs;
                    for (; next < std::min(count, begin + options.maxInFlight); ++next) {
                        ++prepared;
                        auto value = prepare(next);
                        if (auto* failure = std::get_if<CallFailure>(&value)) {
                            outcomes[next] = *failure;
                            stopped = true;
                            break;
                        }
                        inputs.push_back(std::get<ExecutionCall>(std::move(value)));
                    }
                    if (stopped) {
                        break;
                    }
                    AcousticSectionExecutor solver;
                    for (std::size_t index = 0; index < inputs.size(); ++index) {
                        const auto original = begin + index;
                        ++dispatched;
                        PluginExecutionContext budget;
                        budget.maxResultBytes = inputs[index].maxResultBytes;
                        // 作者只交付原始字节；测试驱动模拟控制端对冻结操作的编码选择。
                        inputs[index].request.input = ExecutionPayload(
                            PayloadEncoding::kProtobuf, std::move(inputs[index].request.input).TakeBytes()
                        );
                        auto result = test::CompleteExecutorResult(
                            solver.Execute(inputs[index].request, budget), {kTarget, "solve_section"},
                            PayloadEncoding::kProtobuf, "f5062d40-b8fd-4c99-a86f-c0d20764c36e"
                        );
                        if (beforeConsume) {
                            beforeConsume(original, result);
                        }
                        const auto code = result.Code();
                        const auto message = result.message;
                        const bool accepted = consume(original, result);
                        if (result.IsSucceeded()) {
                            outcomes[original] = std::get<ExecutionSuccess>(result.value).receipt;
                        } else {
                            outcomes[original] = CallFailure{code, message, {}};
                        }
                        if (afterConsume) {
                            afterConsume(original);
                        }
                        if (!accepted) {
                            stopped = true;
                            break;
                        }
                    }
                }
                return outcomes;
            },
            resultLimit
        );
    }
};
ExecutorOutcome Calculate(
    const acoustic::EnvironmentOptions& environment, const Json& json, CallDriver& driver,
    AcousticWorkflowOptions options = {}, std::size_t resultLimit = 8 * 1024 * 1024
)
{
    AcousticWorkflow workflow(kTarget, Catalog(environment), options);
    const auto context = driver.Context(resultLimit);
    return workflow.ExecuteWorkflow({"calculation", "calculate", {PayloadEncoding::kJson, json.dump()}}, context);
}
TEST(AcousticWorkflowTest, KeepsRepeatedOriginalSlotsAndEachActualChildReceipt)
{
    test::AcousticEnvironmentFixture fixture;
    const auto environment = fixture.Options();
    CallDriver driver;
    const auto result = Calculate(environment, Request(environment), driver);
    ASSERT_TRUE(result.IsSucceeded()) << result.message;
    EXPECT_EQ(driver.dispatched, 3U);
    acoustic::v1::CalculationResult decoded;
    ASSERT_TRUE(decoded.ParseFromString(std::get<ExecutorSuccess>(result.value).result));
    ASSERT_EQ(decoded.sections_size(), 3);
    ASSERT_EQ(decoded.executions_size(), 3);
    EXPECT_EQ(decoded.sections(0).bearing_deg(), 90.0);
    EXPECT_EQ(decoded.sections(1).bearing_deg(), 0.0);
    EXPECT_EQ(decoded.sections(2).bearing_deg(), 90.0);
    EXPECT_EQ(decoded.executions(2).task_id(), "calculation-2");
    EXPECT_EQ(decoded.executions(2).plugin_instance_id(), "f5062d40-b8fd-4c99-a86f-c0d20764c36e");
    EXPECT_EQ(driver.progress.back().stage, "Encoding");
    for (const auto& progress : driver.progress) {
        EXPECT_NE(progress.stage, "Complete");
    }
}
TEST(AcousticWorkflowTest, InvalidReceiveRoleRejectsBothInputsBeforeFirstDispatch)
{
    test::AcousticEnvironmentFixture fixture;
    const auto environment = fixture.Options();
    auto request = Request(environment);
    request["sources"] = {{"mode", "ACT"}, {"transmit_depth_m", 100.0}, {"receive_depth_m", 99999.0}};
    CallDriver driver;
    const auto result = Calculate(environment, request, driver);
    EXPECT_EQ(result.Code(), ExecutionCode::kInvalidArgument);
    EXPECT_EQ(driver.dispatched, 0U);
    EXPECT_FALSE(result.IsSucceeded());
}

TEST(AcousticWorkflowTest, RejectsChildReceiptFromDifferentReleaseOperationOrMissingInstance)
{
    test::AcousticEnvironmentFixture fixture;
    const auto environment = fixture.Options();
    const std::string instanceId = "f5062d40-b8fd-4c99-a86f-c0d20764c36e";
    const std::vector<ExecutionReceipt> mismatches{
        {{"other.acoustic", kTarget.version, kTarget.packageDigest}, "solve_section", instanceId},
        {{kTarget.pluginId, "4.0.0", kTarget.packageDigest}, "solve_section", instanceId},
        {{kTarget.pluginId, kTarget.version, std::string(64, 'b')}, "solve_section", instanceId},
        {kTarget, "calculate", instanceId},
        {kTarget, "solve_section", {}}
    };
    for (const auto& receipt : mismatches) {
        SCOPED_TRACE(
            receipt.target.pluginId + "/" + receipt.target.version + "/" + receipt.target.packageDigest + "/" +
            receipt.operation + "/" + receipt.pluginInstanceId
        );
        CallDriver driver;
        driver.beforeConsume = [&receipt](std::size_t, ExecutionOutcome& result) {
            ASSERT_TRUE(result.IsSucceeded()) << result.message;
            std::get<ExecutionSuccess>(result.value).receipt = receipt;
        };
        AcousticWorkflowOptions options;
        options.maxCallWindow = 1;
        const auto result = Calculate(environment, Request(environment), driver, options);
        EXPECT_EQ(result.Code(), ExecutionCode::kInstanceMismatch);
        EXPECT_EQ(driver.dispatched, 1U);
        EXPECT_FALSE(result.IsSucceeded());
    }
}
TEST(AcousticWorkflowTest, RejectsInputAndFinalBudgetBeforePreparingOrDispatchingRoles)
{
    test::AcousticEnvironmentFixture fixture;
    const auto environment = fixture.Options();
    CallDriver finalDriver;
    auto result = Calculate(environment, Request(environment), finalDriver, {}, 1);
    EXPECT_EQ(result.Code(), ExecutionCode::kUnavailable);
    EXPECT_EQ(finalDriver.prepared, 0U);
    EXPECT_EQ(finalDriver.dispatched, 0U);
    AcousticWorkflowOptions options;
    options.maxInputMemoryBytes = 128;
    CallDriver inputDriver;
    result = Calculate(environment, Request(environment), inputDriver, options);
    EXPECT_EQ(result.Code(), ExecutionCode::kUnavailable);
    EXPECT_EQ(inputDriver.prepared, 0U);
}
TEST(AcousticWorkflowTest, FileChangeBetweenBearingsDiscardsEarlierSuccess)
{
    test::AcousticEnvironmentFixture fixture;
    const auto environment = fixture.Options();
    CallDriver driver;
    driver.afterConsume = [&](std::size_t index) {
        if (index == 0) {
            const auto path = std::filesystem::path(environment.soundSpeed.path);
            std::filesystem::last_write_time(path, std::filesystem::last_write_time(path) + std::chrono::seconds(1));
        }
    };
    AcousticWorkflowOptions options;
    options.maxCallWindow = 1;
    const auto result = Calculate(environment, Request(environment), driver, options);
    EXPECT_EQ(result.Code(), ExecutionCode::kExecutionFailed);
    EXPECT_EQ(driver.dispatched, 1U);
    EXPECT_FALSE(result.IsSucceeded());
}
TEST(AcousticWorkflowTest, FileChangeBeforeConsumingACompletedChildRejectsItsResult)
{
    test::AcousticEnvironmentFixture fixture;
    const auto environment = fixture.Options();
    CallDriver driver;
    driver.beforeConsume = [&](std::size_t index, ExecutionOutcome& result) {
        ASSERT_TRUE(result.IsSucceeded()) << result.message;
        if (index == 0) {
            const auto path = std::filesystem::path(environment.bathymetry.path);
            std::filesystem::last_write_time(path, std::filesystem::last_write_time(path) + std::chrono::seconds(1));
        }
    };
    const auto result = Calculate(environment, Request(environment), driver);
    EXPECT_EQ(result.Code(), ExecutionCode::kExecutionFailed);
    EXPECT_EQ(driver.dispatched, 1U);
    EXPECT_FALSE(result.IsSucceeded());
}
TEST(AcousticWorkflowTest, FileChangeAfterAllChildrenOrDuringFinalEncodingDiscardsCompleteField)
{
    for (const bool changeDuringEncoding : {false, true}) {
        SCOPED_TRACE(changeDuringEncoding ? "最终编码" : "全部子结果完成");
        test::AcousticEnvironmentFixture fixture;
        const auto environment = fixture.Options();
        CallDriver driver;
        const auto changeFile = [&] {
            const auto path = std::filesystem::path(environment.soundSpeed.path);
            std::filesystem::last_write_time(path, std::filesystem::last_write_time(path) + std::chrono::seconds(1));
        };
        if (changeDuringEncoding) {
            driver.onProgress = [&](const WorkflowProgress& progress) {
                if (progress.stage == "Encoding") {
                    changeFile();
                }
            };
        } else {
            driver.afterConsume = [&](std::size_t index) {
                if (index == 2) {
                    changeFile();
                }
            };
        }
        const auto result = Calculate(environment, Request(environment), driver);
        EXPECT_EQ(result.Code(), ExecutionCode::kExecutionFailed);
        EXPECT_EQ(driver.dispatched, 3U);
        EXPECT_FALSE(result.IsSucceeded());
    }
}
TEST(AcousticWorkflowTest, PhysicalFirstErrorStopsNewWindowAndDoesNotReturnPartialSuccess)
{
    test::AcousticEnvironmentFixture fixture;
    const auto environment = fixture.Options();
    auto request = Request(environment);
    request["bearings_deg"] = {90.0, 0.0, 90.0, 0.0, 90.0};
    CallDriver driver;
    driver.beforeConsume = [](std::size_t index, ExecutionOutcome& outcome) {
        if (index == 0 && outcome.IsSucceeded()) {
            auto result = std::get<acoustic::SectionResultMessage>(
                acoustic::SectionCodec::DecodeResult(std::get<ExecutionSuccess>(outcome.value).result.Bytes())
            );
            result.output.frequencyHz += 1.0;
            auto encoded = std::get<std::string>(acoustic::SectionCodec::EncodeResult(result));
            outcome = ExecutionOutcome::Succeeded(
                {PayloadEncoding::kProtobuf, std::move(encoded)}, "",
                ExecutionReceipt{kTarget, "solve_section", "f5062d40-b8fd-4c99-a86f-c0d20764c36e"}
            );
        }
    };
    const auto result = Calculate(environment, request, driver);
    EXPECT_EQ(result.Code(), ExecutionCode::kExecutionFailed);
    EXPECT_EQ(driver.prepared, 4U);
    EXPECT_FALSE(result.IsSucceeded());
}
TEST(AcousticWorkflowTest, PreservesChildFailureDiagnosticsAndUnknownExecutionFact)
{
    test::AcousticEnvironmentFixture fixture;
    const auto environment = fixture.Options();
    CallDriver driver;
    driver.beforeConsume = [](std::size_t, ExecutionOutcome& result) {
        result = ExecutionOutcome::Failed(ExecutionCode::kTimeout, "远端执行未退出", "准确尾部事实", 17, true);
    };
    const auto result = Calculate(environment, Request(environment), driver);
    EXPECT_EQ(result.Code(), ExecutionCode::kTimeout);
    EXPECT_EQ(std::get<ExecutionFailure>(result.value).diagnostics, "准确尾部事实");
    EXPECT_EQ(std::get<ExecutionFailure>(result.value).externalCode, 17);
    EXPECT_TRUE(result.ExecutionMayContinue());
    EXPECT_FALSE(result.IsSucceeded());
}
}  // namespace
}  // namespace dcp::plugin
