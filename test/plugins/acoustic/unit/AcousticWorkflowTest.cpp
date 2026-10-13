#include <array>
#include <chrono>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>
#include <netcdf.h>
#include <nlohmann/json.hpp>

#include "acoustic/AcousticResultTypes.h"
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
        {"plan",
         {{"sourceFiles",
           {{"soundSpeedFilePath", options.soundSpeed.path},
            {"bathymetryFilePath", options.bathymetry.path},
            {"sedimentFilePath", "SedimetData"}}},
          {"propagation",
           {{"acType", 0},
            {"calMonth", 1},
            {"directions", {90.0, 0.0, 90.0}},
            {"calRange", 5.0},
            {"rangeResolution", 0.5},
            {"depthResolution", 200.0}}},
          {"cases",
           {{{"longitude", 120.5},
             {"latitude", 20.5},
             {"frequency", 500.0},
             {"sonarDepth", 100.0},
             {"targetDepth", 100.0},
             {"calType", 3}}}}}},
        {"task",
         {{"AcousticParamsData",
           {{"modelCode", 14},
            {"attnUnit", "dB/lambda"},
            {"attn", "Thorp"},
            {"surfaceType", "vacuum"},
            {"bottomType", "halfspace"},
            {"anglesStart", -89},
            {"anglesEnd", 89},
            {"deltas", 0},
            {"anglesNumRays", 31},
            {"runType", "Incoherent"},
            {"beamType", "B"}}},
          {"acoustics", {{"dataOrigionType", 0}, {"arraymode", 0}, {"arrayangle", 0.0}}}}}
    };
}
std::variant<acoustic::SectionTask, acoustic::SectionCodecFailure> DecodedTask(const ExecutionCall& call)
{
    acoustic::DecodeOptions options;
    options.receivedCapacity = call.request.inputData.capacity() + 1;
    return acoustic::SectionCodec::DecodeTask(call.request.inputData, options);
}
acoustic::CalculationResult DecodedResult(const ExecutorOutcome& outcome)
{
    const auto& bytes = std::get<ExecutorSuccess>(outcome.value).result;
    acoustic::DecodeOptions options;
    options.receivedCapacity = bytes.capacity() + 1;
    auto decoded = acoustic::DecodeCalculationResult(bytes, options);
    if (const auto* failure = std::get_if<acoustic::CalculationCodecFailure>(&decoded)) {
        throw std::runtime_error(failure->message);
    }
    return std::get<acoustic::CalculationResult>(std::move(decoded));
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
    auto& item = request["plan"]["cases"][0];
    item["frequency"] = 1000.0;
    item["calType"] = 4;
    item["sonarDepth"] = 20.0;
    item["targetDepth"] = 25.0;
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
    bool reverseWindow = false;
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
                bool pendingStopped = false;
                while (next < count && !pendingStopped) {
                    const auto begin = next;
                    std::vector<ExecutionCall> inputs;
                    for (; next < std::min(count, begin + options.maxInFlight); ++next) {
                        ++prepared;
                        auto value = prepare(next);
                        if (auto* failure = std::get_if<CallFailure>(&value)) {
                            outcomes[next] = *failure;
                            pendingStopped = true;
                            break;
                        }
                        auto preparedCall = std::get<WorkflowContext::PreparedInvocation>(std::move(value));
                        auto invocation = std::move(preparedCall.invocation);
                        if (preparedCall.remainingTimeout) {
                            invocation.remainingTimeout = *preparedCall.remainingTimeout;
                        }
                        inputs.push_back(std::move(invocation));
                        if (afterPrepare) {
                            afterPrepare(next);
                        }
                    }
                    if (pendingStopped) {
                        break;
                    }
                    AcousticSectionExecutor solver;
                    for (std::size_t index = 0; index < inputs.size(); ++index) {
                        const auto original = begin + (reverseWindow ? inputs.size() - index - 1 : index);
                        ++dispatched;
                        PluginExecutionContext budget;
                        budget.maxResultSize = inputs[original - begin].maxResultSize;
                        // 作者只交付原始字节；测试驱动模拟控制端对冻结操作的编码选择。
                        inputs[original - begin].request.inputEncoding = PayloadEncoding::kProtobuf;
                        if (inspectInput) {
                            inspectInput(original, inputs[original - begin]);
                        }
                        auto result = test::CompleteExecutorResult(
                            solver.Execute(inputs[original - begin].request, budget), {kTarget, "solve_section"},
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
                            pendingStopped = true;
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
TEST(AcousticWorkflowTest, RootActualCapacityRejectsBeforeParsingReadingOrDispatch)
{
    test::NativeAcousticEnvironmentFixture fixture;
    const auto environment = fixture.Options();
    AcousticWorkflowOptions options;
    options.maxInputMemorySize = 1024 * 1024;
    AcousticWorkflow workflow(kTarget, Catalog(environment), options);
    for (const bool invalidJson : {false, true}) {
        CallDriver driver;
        CountNativeReads countReads;
        ExecutionRequest request{
            "calculation", "calculate", PayloadEncoding::kJson, invalidJson ? "{not-json" : Request(environment).dump()
        };
        request.inputData.reserve(options.maxInputMemorySize);
        ASSERT_LT(request.inputData.size(), options.maxInputMemorySize / 2);
        ASSERT_GT(request.inputData.capacity() + 1, options.maxInputMemorySize / 2);
        const auto result = workflow.ExecuteWorkflow(request, driver.Context());
        EXPECT_EQ(result.Code(), ExecutionCode::kUnavailable);
        EXPECT_EQ(driver.calls, 0U);
        EXPECT_EQ(driver.prepared, 0U);
        EXPECT_EQ(driver.dispatched, 0U);
        EXPECT_TRUE(nativeBodyReads.empty());
    }
}
TEST(AcousticWorkflowTest, KeepsRepeatedOriginalSlotsAndEachActualChildReceipt)
{
    test::NativeAcousticEnvironmentFixture fixture;
    const auto environment = fixture.Options();
    CallDriver driver;
    const auto result = Calculate(environment, Request(environment), driver);
    ASSERT_TRUE(result.IsSucceeded()) << result.message;
    EXPECT_EQ(driver.dispatched, 3U);
    const auto decoded = DecodedResult(result);
    ASSERT_EQ(decoded.cases.front().directions.size(), 3);
    ASSERT_EQ(decoded.executions.size(), 3);
    EXPECT_EQ(decoded.cases.front().directions[0].direction, 90.0);
    EXPECT_EQ(decoded.cases.front().directions[1].direction, 0.0);
    EXPECT_EQ(decoded.cases.front().directions[2].direction, 90.0);
    EXPECT_EQ(decoded.executions[2].key.directionIndex, 2U);
    EXPECT_EQ(decoded.executions[2].pluginInstanceId, "f5062d40-b8fd-4c99-a86f-c0d20764c36e");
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
        auto decoded = DecodedTask(call);
        ASSERT_TRUE(std::holds_alternative<acoustic::SectionTask>(decoded));
        const auto& task = std::get<acoustic::SectionTask>(decoded);
        EXPECT_EQ(task.key.directionIndex, index / 2);
        EXPECT_EQ(task.key.caseIndex, 0U);
        const auto role = index % 2 == 0 ? acoustic::SourceRole::kReceive : acoustic::SourceRole::kTransmit;
        EXPECT_EQ(task.key.role, role);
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
    const auto decoded = DecodedResult(result);
    ASSERT_EQ(decoded.cases.front().directions.size(), 3);
    EXPECT_EQ(decoded.cases.front().directions[0].direction, decoded.cases.front().directions[2].direction);
    ASSERT_EQ(decoded.executions.size(), 6);
    EXPECT_EQ(decoded.executions[4].key.directionIndex, 2U);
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
TEST(AcousticWorkflowTest, NativeMaterialNaNUsesS7PhysicalDefaultAndActualProvenance)
{
    test::NativeAcousticEnvironmentFixture fixture;
    fixture.SetMaterialNaN(test::NativeAcousticEnvironmentFixture::AttenuationPath(), "ALPHA");
    const auto environment = fixture.Options();
    CallDriver driver;
    driver.inspectInput = [](std::size_t, const ExecutionCall& call) {
        const auto decoded = std::get<acoustic::SectionTask>(DecodedTask(call));
        EXPECT_EQ(decoded.preparation.provenance.size(), 5U);
        for (const auto& material : decoded.input.medium.bottomMaterials) {
            EXPECT_DOUBLE_EQ(material.compressionalAttenuation, 0.5);
        }
    };
    const auto result = Calculate(environment, NativeRequest(environment), driver);
    ASSERT_TRUE(result.IsSucceeded()) << result.message;
    EXPECT_EQ(driver.dispatched, 6U);
}
TEST(AcousticWorkflowTest, NativeLateRegionalOutsideDirectionSelectsGlobalForEveryOriginalSlot)
{
    test::NativeAcousticEnvironmentFixture fixture;
    const auto regional = fixture.Options(true, true);
    auto request = NativeRequest(regional);
    request["plan"]["cases"][0]["latitude"] = 20.98;
    request["plan"]["propagation"]["calRange"] = 5.0;
    request["plan"]["propagation"]["directions"] = {90.0, 180.0, 270.0, 0.0, 90.0};
    // 全球文件先单独交付同工况，比较正式编码的实际来源身份；不能用请求的regional登记伪报来源。
    const auto global = fixture.Options();
    std::string globalFingerprint;
    CallDriver globalDriver;
    globalDriver.inspectInput = [&](std::size_t, const ExecutionCall& call) {
        auto decoded = DecodedTask(call);
        ASSERT_TRUE(std::holds_alternative<acoustic::SectionTask>(decoded));
        const auto& sources = std::get<acoustic::SectionTask>(decoded).preparation.provenance;
        ASSERT_FALSE(sources.empty());
        globalFingerprint = sources.front().fingerprint;
    };
    auto globalRequest = request;
    globalRequest["plan"]["sourceFiles"]["soundSpeedFilePath"] = global.soundSpeed.path;
    ASSERT_TRUE(Calculate(global, globalRequest, globalDriver).IsSucceeded());
    ASSERT_FALSE(globalFingerprint.empty());
    CallDriver regionalDriver;
    regionalDriver.inspectInput = [&](std::size_t index, const ExecutionCall& call) {
        auto decoded = DecodedTask(call);
        ASSERT_TRUE(std::holds_alternative<acoustic::SectionTask>(decoded));
        const auto& task = std::get<acoustic::SectionTask>(decoded);
        ASSERT_EQ(task.preparation.provenance.size(), 5U);
        EXPECT_EQ(task.preparation.provenance.front().fingerprint, globalFingerprint);
        EXPECT_EQ(task.key.directionIndex, index / 2);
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
TEST(AcousticWorkflowTest, InvalidTwoRolePreparationRejectsBothInputsBeforeFirstDispatch)
{
    test::NativeAcousticEnvironmentFixture fixture;
    const auto environment = fixture.Options();
    auto request = NativeRequest(environment);
    request["plan"]["cases"][0]["targetDepth"] = 100.0;
    request["plan"]["cases"][0]["sonarDepth"] = 2.0;
    request["task"]["acoustics"]["arraymode"] = 1;
    // 原有限阵元跨水域合法；此处用已有float步长量化边界验证双角色准备失败不派发。
    request["task"]["AcousticParamsData"]["deltas"] = 1e40;
    CallDriver driver;
    const auto result = Calculate(environment, request, driver);
    EXPECT_EQ(result.Code(), ExecutionCode::kInvalidArgument);
    EXPECT_EQ(driver.dispatched, 0U);
    EXPECT_FALSE(result.IsSucceeded());
}

TEST(AcousticWorkflowTest, RejectsChildReceiptFromDifferentReleaseOperationOrMissingInstance)
{
    test::NativeAcousticEnvironmentFixture fixture;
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
    test::NativeAcousticEnvironmentFixture fixture;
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
    test::NativeAcousticEnvironmentFixture fixture;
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
    test::NativeAcousticEnvironmentFixture fixture;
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
        test::NativeAcousticEnvironmentFixture fixture;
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
    test::NativeAcousticEnvironmentFixture fixture;
    const auto environment = fixture.Options();
    auto request = Request(environment);
    request["plan"]["propagation"]["directions"] = {90.0, 0.0, 90.0, 0.0, 90.0};
    CallDriver driver;
    driver.beforeConsume = [](std::size_t index, ExecutionOutcome& outcome) {
        if (index == 0 && outcome.IsSucceeded()) {
            auto result = std::get<acoustic::SectionResult>(acoustic::SectionCodec::DecodeResult(
                std::get<ExecutionSuccess>(outcome.value).resultData,
                acoustic::DecodeOptions{0, 0, std::get<ExecutionSuccess>(outcome.value).resultData.capacity() + 1}
            ));
            result.source.frequency += 1.0;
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
    test::NativeAcousticEnvironmentFixture fixture;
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
        test::NativeAcousticEnvironmentFixture fixture;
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
TEST(AcousticWorkflowTest, MultiCaseKeepsCompleteOriginalOrderAndActualThreePartReceipts)
{
    test::NativeAcousticEnvironmentFixture fixture;
    const auto environment = fixture.Options();
    auto request = Request(environment);
    auto item = request["plan"]["cases"][0];
    item["calType"] = 4;
    item["sonarDepth"] = 80.0;
    request["plan"]["cases"].push_back(item);
    item["calType"] = 5;
    request["plan"]["cases"].push_back(item);
    CallDriver driver;
    driver.reverseWindow = true;
    const auto outcome = Calculate(environment, request, driver);
    ASSERT_TRUE(outcome.IsSucceeded()) << outcome.message;
    const auto result = DecodedResult(outcome);
    ASSERT_EQ(result.cases.size(), 3U);
    EXPECT_EQ(driver.calls, 3U);
    EXPECT_EQ(driver.dispatched, 15U);
    ASSERT_EQ(result.executions.size(), 15U);
    for (std::size_t index = 0; index < result.cases.size(); ++index) {
        EXPECT_EQ(result.cases[index].index, index);
        ASSERT_EQ(result.cases[index].directions.size(), 3U);
        EXPECT_EQ(result.cases[index].directions[0].direction, 90.0);
        EXPECT_EQ(result.cases[index].directions[2].direction, 90.0);
    }
    EXPECT_EQ(result.executions[3].key.caseIndex, 1U);
    EXPECT_EQ(result.executions[3].key.directionIndex, 0U);
    EXPECT_EQ(result.executions[3].key.role, acoustic::SourceRole::kReceive);
    EXPECT_EQ(result.executions[4].key.role, acoustic::SourceRole::kTransmit);
    EXPECT_EQ(result.executions[14].key.caseIndex, 2U);
    EXPECT_EQ(result.executions[14].key.directionIndex, 2U);
}
TEST(AcousticWorkflowTest, LocalNoPropagationKeepsSeventyLayersWithoutFakeEngineOrReceipt)
{
    test::NativeAcousticEnvironmentFixture fixture;
    fixture.SetWaterDepth(50.0);
    const auto environment = fixture.Options();
    auto request = Request(environment);
    request["task"]["AcousticParamsData"]["runType"] = "Ray";
    CallDriver driver;
    const auto outcome = Calculate(environment, request, driver);
    ASSERT_TRUE(outcome.IsSucceeded()) << outcome.message;
    const auto result = DecodedResult(outcome);
    EXPECT_EQ(driver.calls, 0U);
    EXPECT_EQ(driver.dispatched, 0U);
    EXPECT_TRUE(result.executions.empty());
    ASSERT_EQ(result.cases.size(), 1U);
    EXPECT_EQ(result.cases[0].outcome, acoustic::CaseOutcome::kCalculated);
    for (const auto& direction : result.cases[0].directions) {
        ASSERT_TRUE(direction.field.data);
        EXPECT_EQ(direction.field.data->grid.depths.size(), 70U);
        EXPECT_EQ(direction.field.statistics.minimum, 160.0);
        EXPECT_EQ(direction.field.statistics.displayThreshold, 160.0);
        EXPECT_TRUE(std::all_of(direction.field.data->loss.begin(), direction.field.data->loss.end(), [](double value) {
            return value == 160.0;
        }));
        ASSERT_EQ(direction.sources.size(), 1U);
        EXPECT_FALSE(direction.sources[0].effectiveSolver);
    }
}
TEST(AcousticWorkflowTest, MixedLocalAndRemoteUsesTransmitIndexGridAndOnlyActualReceiveReceipts)
{
    test::NativeAcousticEnvironmentFixture fixture;
    fixture.SetWaterDepth(50.0);
    const auto environment = fixture.Options();
    auto request = NativeRequest(environment);
    request["plan"]["cases"][0]["sonarDepth"] = 80.0;
    // 水深50/深度步长200只含海面接收层；原规则要求显式正射线步长。
    request["task"]["AcousticParamsData"]["deltas"] = 1.0;
    CallDriver driver;
    const auto outcome = Calculate(environment, request, driver);
    ASSERT_TRUE(outcome.IsSucceeded()) << outcome.message;
    const auto result = DecodedResult(outcome);
    EXPECT_EQ(driver.dispatched, 3U);
    ASSERT_EQ(result.executions.size(), 3U);
    for (const auto& receipt : result.executions) {
        EXPECT_EQ(receipt.key.role, acoustic::SourceRole::kReceive);
    }
    for (const auto& direction : result.cases[0].directions) {
        ASSERT_EQ(direction.sources.size(), 2U);
        EXPECT_TRUE(direction.sources[0].effectiveSolver);
        EXPECT_FALSE(direction.sources[1].effectiveSolver);
        ASSERT_TRUE(direction.field.data);
        EXPECT_EQ(direction.field.data->grid.depths.size(), 70U);
        EXPECT_EQ(direction.field.data->grid.depths.back(), 69 * 200.0);
    }
}
TEST(AcousticWorkflowTest, NotCalculatedDoesNotReadUnneededSourcesOrInventMatrixMinimumAndReceipt)
{
    test::NativeAcousticEnvironmentFixture fixture;
    const auto environment = fixture.Options();
    auto request = Request(environment);
    request["plan"]["propagation"]["acType"] = 1;
    request["plan"]["sourceFiles"]["soundSpeedFilePath"] = "never-read.nc";
    request["task"]["AcousticParamsData"]["runType"] = "unknown";
    CallDriver driver;
    CountNativeReads reads;
    const auto outcome = Calculate(environment, request, driver);
    ASSERT_TRUE(outcome.IsSucceeded()) << outcome.message;
    const auto result = DecodedResult(outcome);
    EXPECT_EQ(driver.calls, 0U);
    EXPECT_TRUE(nativeBodyReads.empty());
    EXPECT_TRUE(result.executions.empty());
    ASSERT_EQ(result.cases[0].directions.size(), 3U);
    EXPECT_EQ(result.cases[0].outcome, acoustic::CaseOutcome::kNotCalculated);
    for (std::size_t index = 0; index < 3; ++index) {
        const auto& direction = result.cases[0].directions[index];
        EXPECT_EQ(direction.index, index);
        EXPECT_EQ(direction.direction, request["plan"]["propagation"]["directions"][index].get<double>());
        EXPECT_FALSE(direction.field.data);
        EXPECT_FALSE(direction.field.statistics.minimum);
        EXPECT_EQ(direction.field.statistics.displayThreshold, index == 0 ? 160.0 : 0.0);
        EXPECT_TRUE(direction.sources.empty());
    }
}
TEST(AcousticWorkflowTest, ArrayRolesUseActualExpandedGeometryAndPreparedCaseTimeout)
{
    for (int mode : {1, 2}) {
        test::NativeAcousticEnvironmentFixture fixture;
        const auto environment = fixture.Options();
        auto request = NativeRequest(environment);
        request["plan"]["propagation"]["directions"] = {90.0};
        request["plan"]["cases"][0]["sonarDepth"] = 50.0;
        request["plan"]["cases"][0]["targetDepth"] = 60.0;
        request["task"]["AcousticParamsData"]["runType"] = "Ray";
        request["task"]["acoustics"]["arraymode"] = mode;
        CallDriver driver;
        driver.inspectInput = [mode](std::size_t, const ExecutionCall& call) {
            const auto task = std::get<acoustic::SectionTask>(DecodedTask(call));
            EXPECT_EQ(task.input.solver.settings.fieldMode, acoustic::FieldMode::kCoherent);
            EXPECT_EQ(task.input.solver.verticalArray.actual.elementDepths.size(), mode == 1 ? 5U : 18U);
            EXPECT_GT(call.remainingTimeout, 0U);
            EXPECT_LE(call.remainingTimeout, 100000U);
        };
        const auto outcome = Calculate(environment, request, driver);
        ASSERT_TRUE(outcome.IsSucceeded()) << outcome.message;
        EXPECT_EQ(driver.dispatched, 2U);
    }
}
TEST(AcousticWorkflowTest, NonZeroPreparationFailureRetainsCauseInsteadOfEarlierNotDispatched)
{
    test::NativeAcousticEnvironmentFixture fixture;
    const auto environment = fixture.Options();
    CallDriver driver;
    driver.afterPrepare = [&](std::size_t index) {
        if (index == 0) {
            fixture.Change(test::NativeAcousticEnvironmentFixture::AttenuationPath());
        }
    };
    const auto outcome = Calculate(environment, NativeRequest(environment), driver);
    EXPECT_EQ(outcome.Code(), ExecutionCode::kExecutionFailed);
    EXPECT_EQ(driver.dispatched, 0U);
    EXPECT_FALSE(outcome.IsSucceeded());
    EXPECT_FALSE(outcome.message.empty());
    EXPECT_EQ(outcome.message.find("必需叶派发"), std::string::npos);
}
TEST(AcousticWorkflowTest, RejectsLegalWireWithWrongCaseDirectionRoleOrRepeatedDelivery)
{
    for (const std::string changed : {"case", "direction", "role", "duplicate"}) {
        SCOPED_TRACE(changed);
        test::NativeAcousticEnvironmentFixture fixture;
        const auto environment = fixture.Options();
        CallDriver driver;
        driver.beforeConsume = [&](std::size_t index, ExecutionOutcome& outcome) {
            const auto target = changed == "duplicate" ? 1U : 0U;
            if (index != target || !outcome.IsSucceeded()) {
                return;
            }
            auto& success = std::get<ExecutionSuccess>(outcome.value);
            const acoustic::DecodeOptions decodeOptions{0, 0, success.resultData.capacity() + 1};
            auto result = std::get<acoustic::SectionResult>(
                acoustic::SectionCodec::DecodeResult(success.resultData, decodeOptions)
            );
            if (changed == "case") {
                result.key.caseIndex = 1;
            } else if (changed == "direction") {
                result.key.directionIndex = 1;
            } else if (changed == "role") {
                result.key.role = acoustic::SourceRole::kReceive;
            } else {
                result.key.directionIndex = 0;
            }
            const auto encoded = acoustic::SectionCodec::EncodeResult(result);
            ASSERT_TRUE(std::holds_alternative<std::string>(encoded));
            success.resultData = std::get<std::string>(encoded);
        };
        const auto outcome = Calculate(environment, Request(environment), driver);
        EXPECT_EQ(outcome.Code(), ExecutionCode::kExecutionFailed);
        EXPECT_FALSE(outcome.IsSucceeded());
        EXPECT_EQ(driver.dispatched, changed == "duplicate" ? 2U : 1U);
    }
}
TEST(AcousticWorkflowTest, ReceivedActualCapacityExhaustsDecodePermitAfterDispatch)
{
    test::NativeAcousticEnvironmentFixture fixture;
    const auto environment = fixture.Options();
    AcousticWorkflowOptions options;
    options.maxResultMemorySize = 8 * 1024 * 1024;
    CallDriver driver;
    driver.beforeConsume = [&](std::size_t index, ExecutionOutcome& result) {
        if (index == 0 && result.IsSucceeded()) {
            auto& bytes = std::get<ExecutionSuccess>(result.value).resultData;
            bytes.reserve(options.maxResultMemorySize);
            EXPECT_LT(bytes.size(), bytes.capacity());
        }
    };
    const auto outcome = Calculate(environment, Request(environment), driver, options);
    EXPECT_EQ(outcome.Code(), ExecutionCode::kUnavailable);
    EXPECT_FALSE(outcome.IsSucceeded());
    EXPECT_EQ(driver.calls, 1U);
    EXPECT_GT(driver.prepared, 0U);
    EXPECT_EQ(driver.dispatched, 1U);
}
TEST(AcousticWorkflowTest, SingleCaseDeadlineIncludesFinalEncodingBoundary)
{
    test::NativeAcousticEnvironmentFixture fixture;
    const auto environment = fixture.Options();
    CallDriver driver;
    driver.onProgress = [](const WorkflowProgress& progress) {
        if (progress.stage == "Encoding") {
            std::this_thread::sleep_for(std::chrono::milliseconds(1100));
        }
    };
    AcousticWorkflowOptions options;
    options.caseTimeout = 1000;
    const auto outcome = Calculate(environment, Request(environment), driver, options);
    EXPECT_EQ(outcome.Code(), ExecutionCode::kTimeout);
    EXPECT_FALSE(outcome.IsSucceeded());
    EXPECT_EQ(driver.dispatched, 3U);
}
TEST(AcousticWorkflowTest, CompletedCaseDeadlineDoesNotExpireTheNextCaseButItsSourcesRemainFrozen)
{
    for (bool changeSource : {false, true}) {
        test::NativeAcousticEnvironmentFixture fixture;
        const auto environment = fixture.Options();
        auto request = Request(environment);
        request["plan"]["cases"].push_back(request["plan"]["cases"][0]);
        CallDriver driver;
        driver.onProgress = [&](const WorkflowProgress& progress) {
            if (progress.stage == "Preparing" && progress.completed == 1) {
                if (changeSource) {
                    fixture.Change("sp_1.nc");
                } else {
                    std::this_thread::sleep_for(std::chrono::milliseconds(1100));
                }
            }
        };
        AcousticWorkflowOptions options;
        options.caseTimeout = 1000;
        const auto outcome = Calculate(environment, request, driver, options);
        if (changeSource) {
            EXPECT_EQ(outcome.Code(), ExecutionCode::kExecutionFailed);
            EXPECT_FALSE(outcome.IsSucceeded());
            EXPECT_EQ(driver.dispatched, 3U);
        } else {
            ASSERT_TRUE(outcome.IsSucceeded()) << outcome.message;
            EXPECT_EQ(DecodedResult(outcome).cases.size(), 2U);
            EXPECT_EQ(driver.dispatched, 6U);
        }
    }
}
}  // namespace dcp::plugin
