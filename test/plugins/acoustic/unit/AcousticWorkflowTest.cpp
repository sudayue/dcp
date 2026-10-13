#include <array>
#include <chrono>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>
#include <netcdf.h>
#include <nlohmann/json.hpp>

#include "acoustic_calculation_v1.pb.h"
#include "acoustic_protocol/AcousticProtocol.h"
#include "calculation/AcousticWorkflow.h"
#include "execution/AcousticExecutor.h"
#include "plugins/acoustic/NativeEnvironmentFixture.h"
#include "support/ExecutionResultTestSupport.h"
#include "support/acoustic/EnvironmentTestSupport.h"

namespace {
std::map<std::string, std::size_t> nativeBodyReads;
bool countNativeBodyReads = false;
}  // namespace
extern "C" int __real_nc_get_vara_double(int, int, const std::size_t*, const std::size_t*, double*);
extern "C" int __wrap_nc_get_vara_double(
    int file, int variable, const std::size_t* start, const std::size_t* count, double* values
)
{
    if (countNativeBodyReads) {
        std::array<char, NC_MAX_NAME + 1> name{};
        if (nc_inq_varname(file, variable, name.data()) == NC_NOERR) {
            ++nativeBodyReads[name.data()];
        }
    }
    return __real_nc_get_vara_double(file, variable, start, count, values);
}

namespace dcp::plugin {
using dcp::execution_contract::ExecutionFailure;
using dcp::execution_contract::ExecutionSuccess;
namespace {
using namespace execution_contract;
using Json = nlohmann::json;
const PluginRelease kTarget{"dcp.acoustic", "3.0.0", std::string(64, 'a')};
Json Request(const acoustic_plugin::EnvironmentOptions& options)
{
    return {
        {"longitude", 150.0},
        {"latitude", 30.0},
        {"frequency", 500.0},
        {"bearings", {90.0, 0.0, 90.0}},
        {"sources", {{"mode", "Single"}, {"source_depth", 100.0}}},
        {"max_range", 5000.0},
        {"range_step", 500.0},
        {"depth_step", 200.0},
        {"solver", {{"ray_count", 31}}},
        {"environment",
         {{"sound_speed", {{"dataset_id", options.soundSpeed.datasetId}}},
          {"bathymetry", {{"dataset_id", options.bathymetry.datasetId}}},
          {"bottom_range", Json::array()},
          {"bottom_materials",
           {{{"compressional_speed", 1600.0},
             {"compressional_attenuation", 0.5},
             {"shear_speed", 0.0},
             {"shear_attenuation", 0.0},
             {"density", 1.8}}}}}}
    };
}
acoustic_plugin::AcousticDataCatalog Catalog(const acoustic_plugin::EnvironmentOptions& options)
{
    if (options.nativeResources) {
        acoustic_plugin::NativeDatasetRegistration sound;
        sound.selection = options.soundSpeed;
        sound.resources = *options.nativeResources;
        if (sound.resources.soundSpeedLayout == environment::SoundSpeedLayout::kRegionalDepthLatLon) {
            sound.kind = acoustic_plugin::NativeDatasetKind::kRegionalSoundSpeed;
        }
        acoustic_plugin::NativeDatasetRegistration bottom;
        bottom.selection = options.bathymetry;
        bottom.kind = acoustic_plugin::NativeDatasetKind::kBathymetry;
        return acoustic_plugin::AcousticDataCatalog({}, {std::move(sound), std::move(bottom)});
    }
    return acoustic_plugin::AcousticDataCatalog(
        {std::get<environment::DatasetSpec>(
             environment::MakeDatasetSpec(environment::DatasetLayout::kDirectSoundSpeed, options.soundSpeed)
         ),
         std::get<environment::DatasetSpec>(
             environment::MakeDatasetSpec(environment::DatasetLayout::kGebco, options.bathymetry)
         )}
    );
}
Json NativeRequest(const acoustic_plugin::EnvironmentOptions& options)
{
    auto request = Request(options);
    request["longitude"] = 120.5;
    request["latitude"] = 20.5;
    request["frequency"] = 1000.0;
    request["sources"] = {{"mode", "ACT"}, {"transmit_depth", 20.0}, {"receive_depth", 25.0}};
    return request;
}
class CountNativeReads final
{
public:
    CountNativeReads()
    {
        nativeBodyReads.clear();
        countNativeBodyReads = true;
    }
    ~CountNativeReads() { countNativeBodyReads = false; }
    CountNativeReads(const CountNativeReads&) = delete;
    CountNativeReads& operator=(const CountNativeReads&) = delete;
};
/** 公共Call端口的同步测试驱动；真实窗口、线程/进程与晚回调由Runtime及M2系统回归覆盖。 */
struct CallDriver
{
    std::size_t calls = 0;
    std::size_t prepared = 0;
    std::size_t dispatched = 0;
    std::function<void(std::size_t, ExecutionOutcome&)> beforeConsume;
    std::function<void(std::size_t)> afterConsume;
    std::function<void(const WorkflowProgress&)> onProgress;
    std::function<void(std::size_t)> afterPrepare;
    std::function<void(std::size_t, const ExecutionCall&)> inspectInput;
    bool stopped = false;
    std::vector<WorkflowProgress> progress;

    WorkflowContext Context(std::size_t resultLimit = 8 * 1024 * 1024)
    {
        return WorkflowContext(
            [](std::vector<ExecutionCall>, CallOptions, WorkflowContext::CallObserver) {
                return std::vector<ExecutionOutcome>{};
            },
            [this] { return stopped; },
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
                ++calls;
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
                        if (afterPrepare) {
                            afterPrepare(next);
                        }
                    }
                    if (stopped) {
                        break;
                    }
                    AcousticSectionExecutor solver;
                    for (std::size_t index = 0; index < inputs.size(); ++index) {
                        const auto original = begin + index;
                        ++dispatched;
                        PluginExecutionContext budget;
                        budget.maxResultSize = inputs[index].maxResultSize;
                        // 作者只交付原始字节；测试驱动模拟控制端对冻结操作的编码选择。
                        inputs[index].request.inputEncoding = PayloadEncoding::kProtobuf;
                        if (inspectInput) {
                            inspectInput(original, inputs[index]);
                        }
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
    const acoustic_plugin::EnvironmentOptions& environment, const Json& json, CallDriver& driver,
    AcousticWorkflowOptions options = {}, std::size_t resultLimit = 8 * 1024 * 1024
)
{
    AcousticWorkflow workflow(kTarget, Catalog(environment), options);
    const auto context = driver.Context(resultLimit);
    return workflow.ExecuteWorkflow({"calculation", "calculate", PayloadEncoding::kJson, json.dump()}, context);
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
    EXPECT_EQ(decoded.sections(0).bearing(), 90.0);
    EXPECT_EQ(decoded.sections(1).bearing(), 0.0);
    EXPECT_EQ(decoded.sections(2).bearing(), 90.0);
    EXPECT_EQ(decoded.executions(2).task_id(), "calculation-2");
    EXPECT_EQ(decoded.executions(2).plugin_instance_id(), "f5062d40-b8fd-4c99-a86f-c0d20764c36e");
    EXPECT_EQ(driver.progress.back().stage, "Encoding");
    for (const auto& progress : driver.progress) {
        EXPECT_NE(progress.stage, "Complete");
    }
}

TEST(AcousticWorkflowTest, NativeTwoRolesReadOneDirectionOnceAndKeepRepeatedSlotsIndependent)
{
    test::NativeAcousticEnvironmentFixture fixture;
    const auto environment = fixture.Options();
    CallDriver driver;
    std::vector<std::size_t> readCounts;
    std::size_t soundPoints = 0;
    std::size_t bottomPoints = 0;
    driver.inspectInput = [&](std::size_t index, const ExecutionCall& call) {
        auto decoded = acoustic::SectionCodec::DecodeTask(call.request.inputData);
        ASSERT_TRUE(std::holds_alternative<acoustic::SectionTaskMessage>(decoded));
        const auto& task = std::get<acoustic::SectionTaskMessage>(decoded);
        EXPECT_EQ(task.identity.sectionIndex, index / 2);
        EXPECT_EQ(task.identity.taskId, "calculation-" + std::to_string(index));
        const auto role = index % 2 == 0 ? acoustic::SourceRole::kTransmit : acoustic::SourceRole::kReceive;
        EXPECT_EQ(task.identity.sourceRole, role);
        ASSERT_EQ(task.preparation.provenance.size(), 5U);
        for (const auto& source : task.preparation.provenance) {
            EXPECT_NE(source.datasetId, "caller.bottom");
        }
        const auto& medium = task.input.medium;
        soundPoints = medium.soundSpeed.range.size() - 1;
        bottomPoints = medium.bathymetry.range.size();
        ASSERT_FALSE(medium.bottomMaterials.empty());
        EXPECT_LT(medium.bottomMaterials.front().compressionalSpeed, 1700.0);
        EXPECT_EQ(medium.bottomRange, medium.bathymetry.range);
        EXPECT_DOUBLE_EQ(medium.bottomMaterials.front().shearSpeed, 0.0);
        readCounts.push_back(nativeBodyReads["sp_array"]);
    };
    AcousticWorkflowOptions options;
    options.maxCallWindow = 1;
    CountNativeReads countReads;
    const auto result = Calculate(environment, NativeRequest(environment), driver, options);
    ASSERT_TRUE(result.IsSucceeded()) << result.message;
    EXPECT_EQ(driver.calls, 1U);
    EXPECT_EQ(driver.dispatched, 6U);
    ASSERT_EQ(readCounts.size(), 6U);
    EXPECT_EQ(readCounts[0], readCounts[1]);
    EXPECT_EQ(readCounts[2], readCounts[3]);
    EXPECT_EQ(readCounts[4], readCounts[5]);
    EXPECT_EQ(readCounts[2], 2 * readCounts[0]);
    EXPECT_EQ(readCounts[4], 3 * readCounts[0]);
    EXPECT_EQ(nativeBodyReads["sp_array"], 3 * soundPoints);
    for (const auto* variable : {"elevation", "SSS", "ALPHA", "SD"}) {
        EXPECT_EQ(nativeBodyReads[variable], 3 * bottomPoints) << variable;
    }
    acoustic::v1::CalculationResult decoded;
    ASSERT_TRUE(decoded.ParseFromString(std::get<ExecutorSuccess>(result.value).result));
    ASSERT_EQ(decoded.sections_size(), 3);
    EXPECT_EQ(decoded.sections(0).bearing(), decoded.sections(2).bearing());
    ASSERT_EQ(decoded.executions_size(), 6);
    EXPECT_EQ(decoded.executions(4).task_id(), "calculation-4");
}

TEST(AcousticWorkflowTest, NativeFullPreflightFailureAndPlanningBudgetRejectBeforeCallOrBodyRead)
{
    for (const std::string reason : {"material_missing", "sound_layout", "planning_budget"}) {
        SCOPED_TRACE(reason);
        test::NativeAcousticEnvironmentFixture fixture;
        auto environment = fixture.Options();
        test::AcousticEnvironmentFixture generic;
        if (reason == "material_missing") {
            ASSERT_TRUE(std::filesystem::remove(fixture.Path(test::NativeAcousticEnvironmentFixture::DensityPath())));
        } else if (reason == "sound_layout") {
            environment.soundSpeed.path = generic.Options().soundSpeed.path;
        }
        const auto request = NativeRequest(environment);
        AcousticWorkflowOptions options;
        if (reason == "planning_budget") {
            options.maxInputMemorySize = 2 * request.dump().size() + 512;
        }
        CallDriver driver;
        CountNativeReads countReads;
        const auto result = Calculate(environment, request, driver, options);
        EXPECT_FALSE(result.IsSucceeded());
        EXPECT_EQ(driver.calls, 0U);
        EXPECT_EQ(driver.prepared, 0U);
        EXPECT_EQ(driver.dispatched, 0U);
        EXPECT_TRUE(nativeBodyReads.empty());
        if (reason == "planning_budget") {
            EXPECT_EQ(result.Code(), ExecutionCode::kUnavailable);
        } else {
            EXPECT_EQ(result.Code(), ExecutionCode::kExecutionFailed);
        }
    }
}
TEST(AcousticWorkflowTest, NativeMaterialNaNIsNotSilentlyReplacedBeforeS7PhysicalAlignment)
{
    test::NativeAcousticEnvironmentFixture fixture;
    fixture.SetMaterialNaN(test::NativeAcousticEnvironmentFixture::AttenuationPath(), "ALPHA");
    const auto environment = fixture.Options();
    CallDriver driver;
    const auto result = Calculate(environment, NativeRequest(environment), driver);
    EXPECT_FALSE(result.IsSucceeded());
    EXPECT_EQ(result.Code(), ExecutionCode::kInvalidArgument);
    EXPECT_EQ(driver.dispatched, 0U);
}

TEST(AcousticWorkflowTest, NativeLateRegionalOutsideDirectionSelectsGlobalForEveryOriginalSlot)
{
    test::NativeAcousticEnvironmentFixture fixture;
    const auto regional = fixture.Options(true, true);
    auto request = NativeRequest(regional);
    request["latitude"] = 20.98;
    request["max_range"] = 4000.0;
    request["bearings"] = {90.0, 180.0, 270.0, 0.0, 90.0};
    // 全球文件先单独交付同工况，比较正式编码的实际来源身份；不能用请求的regional登记伪报来源。
    const auto global = fixture.Options();
    std::string globalFingerprint;
    CallDriver globalDriver;
    globalDriver.inspectInput = [&](std::size_t, const ExecutionCall& call) {
        auto decoded = acoustic::SectionCodec::DecodeTask(call.request.inputData);
        ASSERT_TRUE(std::holds_alternative<acoustic::SectionTaskMessage>(decoded));
        const auto& sources = std::get<acoustic::SectionTaskMessage>(decoded).preparation.provenance;
        ASSERT_FALSE(sources.empty());
        globalFingerprint = sources.front().fingerprint;
    };
    ASSERT_TRUE(Calculate(global, request, globalDriver).IsSucceeded());
    ASSERT_FALSE(globalFingerprint.empty());
    CallDriver regionalDriver;
    regionalDriver.inspectInput = [&](std::size_t index, const ExecutionCall& call) {
        auto decoded = acoustic::SectionCodec::DecodeTask(call.request.inputData);
        ASSERT_TRUE(std::holds_alternative<acoustic::SectionTaskMessage>(decoded));
        const auto& task = std::get<acoustic::SectionTaskMessage>(decoded);
        ASSERT_EQ(task.preparation.provenance.size(), 5U);
        EXPECT_EQ(task.preparation.provenance.front().fingerprint, globalFingerprint);
        EXPECT_EQ(task.identity.sectionIndex, index / 2);
    };
    const auto result = Calculate(regional, request, regionalDriver);
    ASSERT_TRUE(result.IsSucceeded()) << result.message;
    EXPECT_EQ(regionalDriver.dispatched, 10U);
    fixture.Change("partial.nc");
    CallDriver changedDriver;
    changedDriver.afterPrepare = [&](std::size_t index) {
        if (index == 0) {
            fixture.Change("partial.nc");
        }
    };
    const auto changed = Calculate(regional, request, changedDriver);
    EXPECT_FALSE(changed.IsSucceeded());
    EXPECT_EQ(changedDriver.dispatched, 0U);
}

TEST(AcousticWorkflowTest, NativeMaterialChangeBetweenRolesConsumeAndFinalEncodingDiscardsWholeCase)
{
    for (const std::string boundary : {"BetweenRoles", "Consume", "Encoding"}) {
        SCOPED_TRACE(boundary);
        test::NativeAcousticEnvironmentFixture fixture;
        const auto environment = fixture.Options();
        CallDriver driver;
        if (boundary == "BetweenRoles") {
            driver.afterPrepare = [&](std::size_t index) {
                if (index == 0) {
                    fixture.Change(test::NativeAcousticEnvironmentFixture::AttenuationPath());
                }
            };
        } else if (boundary == "Consume") {
            driver.beforeConsume = [&](std::size_t index, ExecutionOutcome&) {
                if (index == 0) {
                    fixture.Change(test::NativeAcousticEnvironmentFixture::DensityPath());
                }
            };
        } else {
            driver.onProgress = [&](const WorkflowProgress& progress) {
                if (progress.stage == "Encoding") {
                    fixture.Change(test::NativeAcousticEnvironmentFixture::SpeedPath());
                }
            };
        }
        const auto result = Calculate(environment, NativeRequest(environment), driver);
        EXPECT_FALSE(result.IsSucceeded());
        EXPECT_EQ(result.Code(), ExecutionCode::kExecutionFailed);
        if (boundary == "BetweenRoles") {
            EXPECT_EQ(driver.dispatched, 0U);
        } else if (boundary == "Consume") {
            EXPECT_EQ(driver.dispatched, 1U);
        } else {
            EXPECT_EQ(driver.dispatched, 6U);
        }
    }
}
TEST(AcousticWorkflowTest, InvalidReceiveRoleRejectsBothInputsBeforeFirstDispatch)
{
    test::AcousticEnvironmentFixture fixture;
    const auto environment = fixture.Options();
    auto request = Request(environment);
    request["sources"] = {{"mode", "ACT"}, {"transmit_depth", 100.0}, {"receive_depth", 99999.0}};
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
    options.maxInputMemorySize = 128;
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
    request["bearings"] = {90.0, 0.0, 90.0, 0.0, 90.0};
    CallDriver driver;
    driver.beforeConsume = [](std::size_t index, ExecutionOutcome& outcome) {
        if (index == 0 && outcome.IsSucceeded()) {
            auto result = std::get<acoustic::SectionResultMessage>(
                acoustic::SectionCodec::DecodeResult(std::get<ExecutionSuccess>(outcome.value).resultData)
            );
            result.output.frequency += 1.0;
            auto encoded = std::get<std::string>(acoustic::SectionCodec::EncodeResult(result));
            outcome = ExecutionOutcome::Succeeded(
                PayloadEncoding::kProtobuf, std::move(encoded), "",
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
TEST(AcousticWorkflowTest, StopAtPreparingDispatchConsumeOrFinalEncodingDiscardsResult)
{
    for (const std::string boundary : {"Preparing", "Calculating", "Consume", "Encoding"}) {
        SCOPED_TRACE(boundary);
        test::AcousticEnvironmentFixture fixture;
        const auto environment = fixture.Options();
        CallDriver driver;
        driver.onProgress = [&](const WorkflowProgress& progress) {
            if (progress.stage == boundary) {
                driver.stopped = true;
            }
        };
        if (boundary == "Consume") {
            driver.beforeConsume = [&](std::size_t, ExecutionOutcome&) { driver.stopped = true; };
        }
        const auto result = Calculate(environment, Request(environment), driver);
        EXPECT_EQ(result.Code(), ExecutionCode::kCancelled);
        EXPECT_FALSE(result.IsSucceeded());
        if (boundary == "Preparing") {
            EXPECT_EQ(driver.calls, 0U);
            EXPECT_EQ(driver.prepared, 0U);
        }
        if (boundary == "Calculating") {
            EXPECT_EQ(driver.dispatched, 0U);
        }
    }
}
}  // namespace
}  // namespace dcp::plugin
