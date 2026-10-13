#include <chrono>
#include <cstddef>
#include <fstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "acoustic/Acoustic.h"
#include "acoustic_plugin/AcousticPlugin.h"
#include "acoustic_protocol/AcousticProtocol.h"
#include "acoustic_v2.pb.h"
#include "calculation/ResultAssembler.h"
#include "execution/AcousticExecutor.h"
#include "plugins/framework/application/PluginHostApp.h"
#include "support/acoustic/AllocationTracker.h"
#include "support/acoustic/MessageTestSupport.h"

namespace {
using ExecutionSuccess = dcp::plugin::ExecutorSuccess;
using namespace dcp;
using namespace dcp::acoustic;
using namespace dcp::acoustic_plugin;
using execution_contract::ExecutionCode;

TEST(AcousticPluginTest, LoadsSolveOnlyWithoutEnvironmentOrConfiguration)
{
    plugin::PluginProcessOptions options;
    options.enabledOperations = {"solve_section"};
    EXPECT_NO_THROW(plugin::ValidateAcousticConfiguration(options, {}));
    auto descriptor = plugin::AcousticDescriptor(std::string(64, 'a'));
    const auto release = descriptor.release;
    auto loaded = plugin::CreateAcousticPlugin(std::move(descriptor), options, {});
    EXPECT_EQ(loaded.descriptor.release, release);
    EXPECT_NE(loaded.executor, nullptr);
    EXPECT_EQ(loaded.workflow, nullptr);
}
TEST(AcousticPluginTest, RequiresDatasetsForDefaultOrExplicitCalculationOperation)
{
    const auto descriptor = plugin::AcousticDescriptor(std::string(64, 'a'));
    plugin::PluginProcessOptions options;
    EXPECT_THROW(plugin::ValidateAcousticConfiguration(options, {}), std::invalid_argument);
    EXPECT_THROW(plugin::CreateAcousticPlugin(descriptor, options, {}), std::invalid_argument);
    options.enabledOperations = {"calculate"};
    EXPECT_THROW(plugin::ValidateAcousticConfiguration(options, {}), std::invalid_argument);
    EXPECT_THROW(plugin::CreateAcousticPlugin(descriptor, options, {}), std::invalid_argument);
}
TEST(AcousticSectionExecutorTest, ComputesExactReferenceAndReturnsBinaryBusinessSchema)
{
    std::ifstream stream(std::string(DCP_ACOUSTIC_FIXTURE_DIRECTORY) + "/Incoherent.json");
    ASSERT_TRUE(stream);
    nlohmann::json reference;
    stream >> reference;
    const auto task = test_support::TaskFromReference(reference.at("input"));
    const auto bytes = SectionCodec::EncodeTask(task);
    ASSERT_TRUE(std::holds_alternative<std::string>(bytes));
    plugin::AcousticSectionExecutor executor;
    plugin::ExecutionRequest request{
        "request.1", std::string(kSolveSectionOperation), execution_contract::PayloadEncoding::kProtobuf,
        std::get<std::string>(bytes)
    };
    const auto result = executor.Execute(request, {});
    ASSERT_EQ(result.Code(), ExecutionCode::kSucceeded) << result.message;
    const auto& resultBytes = std::get<ExecutionSuccess>(result.value).result;
    DecodeOptions decodeOptions;
    decodeOptions.receivedCapacity = resultBytes.capacity() + 1;
    const auto decoded = SectionCodec::DecodeResult(resultBytes, decodeOptions);
    ASSERT_TRUE(std::holds_alternative<SectionResult>(decoded));
    const auto& output = std::get<SectionResult>(decoded);
    EXPECT_EQ(output.key, task.key);
    ASSERT_TRUE(output.key.caseIndex);
    ASSERT_TRUE(output.key.directionIndex);
    if (!output.key.caseIndex || !output.key.directionIndex) {
        FAIL() << "成功断面缺少显式零索引";
        return;
    }
    EXPECT_EQ(*output.key.caseIndex, 0U);
    EXPECT_EQ(*output.key.directionIndex, 0U);
    EXPECT_EQ(output.source.frequency, task.input.frequency);
    EXPECT_EQ(output.source.depth, task.input.sourceDepth);
    EXPECT_FALSE(output.source.array);
    EXPECT_EQ(output.preparation, task.preparation);
    ASSERT_TRUE(output.field.data);
    ASSERT_TRUE(output.field.statistics.minimum);
    ASSERT_TRUE(output.field.statistics.displayThreshold);
    if (!output.field.data) {
        FAIL() << "成功断面缺少实际声场";
        return;
    }
    const auto& outputData = *output.field.data;
    EXPECT_EQ(outputData.loss, reference.at("expected").at("tlDb").get<std::vector<double>>());
    EXPECT_EQ(outputData.grid.ranges, reference.at("expected").at("rangeM").get<std::vector<double>>());
    auto parameters = task.input.solver;
    const auto checked = InputContract::Check(task.input);
    ASSERT_TRUE(std::holds_alternative<InputContract>(checked));
    std::get<InputContract>(checked).ApplyTo(parameters);
    EXPECT_EQ(output.effectiveSolver, parameters.settings);
    plugin::PluginExecutionContext limited;
    limited.maxResultSize = 1;
    EXPECT_EQ(executor.Execute(request, limited).Code(), ExecutionCode::kUnavailable);
    const auto matrixBytes = InputContract::ResultBytes(task.input.grid);
    ASSERT_TRUE(matrixBytes);
    if (!matrixBytes) {
        FAIL() << "冻结网格没有合法结果字节数";
        return;
    }
    limited.maxResultSize = *matrixBytes;
    EXPECT_EQ(executor.Execute(request, limited).Code(), ExecutionCode::kUnavailable);
    limited = {};
    limited.stopRequested = [] { return true; };
    EXPECT_EQ(executor.Execute(request, limited).Code(), ExecutionCode::kCancelled);
    request.inputEncoding = execution_contract::PayloadEncoding::kJson;
    EXPECT_EQ(executor.Execute(request, {}).Code(), ExecutionCode::kInvalidArgument);
}
TEST(AcousticSectionExecutorTest, KeepsInvalidInputWorkCapacityAndDeadlineFailureMappings)
{
    std::ifstream stream(std::string(DCP_ACOUSTIC_FIXTURE_DIRECTORY) + "/Incoherent.json");
    const auto reference = nlohmann::json::parse(stream);
    auto task = test_support::TaskFromReference(reference.at("input"));
    plugin::AcousticSectionExecutor executor;
    const auto execute = [&](const plugin::PluginExecutionContext& context) {
        const auto bytes = SectionCodec::EncodeTask(task);
        if (const auto* failure = std::get_if<SectionCodecFailure>(&bytes)) {
            throw std::runtime_error("执行器回归输入编码失败：" + failure->message);
        }
        plugin::ExecutionRequest request{
            "failure-case", std::string(kSolveSectionOperation), execution_contract::PayloadEncoding::kProtobuf,
            std::get<std::string>(bytes)
        };
        return executor.Execute(request, context).Code();
    };
    task.input.sourceDepth = 99999.0;
    EXPECT_EQ(execute({}), ExecutionCode::kInvalidArgument);
    task = test_support::TaskFromReference(reference.at("input"));
    task.input.grid.rangeCount = 2048;
    task.input.grid.depthCount = 1024;
    auto& array = task.input.solver.verticalArray;
    array.enabled = true;
    array.elementCount = 64;
    std::vector<double> actualDepths;
    actualDepths.reserve(array.elementCount);
    for (std::size_t index = 0; index < array.elementCount; ++index) {
        actualDepths.push_back(InputContract::SourceElementDepth(task.input.sourceDepth, array, index));
    }
    array.actual.elementDepths = std::move(actualDepths);
    task.input.solver.settings.fieldMode = InputContract::EffectiveFieldMode(task.input.solver);
    EXPECT_EQ(execute({}), ExecutionCode::kUnavailable);
    task = test_support::TaskFromReference(reference.at("input"));
    plugin::PluginExecutionContext deadline;
    deadline.deadline = std::chrono::steady_clock::now();
    deadline.stopRequested = [] { return true; };
    EXPECT_EQ(execute(deadline), ExecutionCode::kTimeout);
}
TEST(AcousticSectionExecutorTest, PreservesNonzeroIdentityAndRejectsMissingIndexOnActualWire)
{
    std::ifstream stream(std::string(DCP_ACOUSTIC_FIXTURE_DIRECTORY) + "/Incoherent.json");
    const auto reference = nlohmann::json::parse(stream);
    auto task = test_support::TaskFromReference(reference.at("input"));
    task.key = {7, 5, SourceRole::kReceive};
    const auto bytes = SectionCodec::EncodeTask(task);
    ASSERT_TRUE(std::holds_alternative<std::string>(bytes));
    plugin::ExecutionRequest request{
        "identity-case", std::string(kSolveSectionOperation), execution_contract::PayloadEncoding::kProtobuf,
        std::get<std::string>(bytes)
    };
    plugin::AcousticSectionExecutor executor;
    const auto result = executor.Execute(request, {});
    ASSERT_EQ(result.Code(), ExecutionCode::kSucceeded) << result.message;
    const auto& resultBytes = std::get<ExecutionSuccess>(result.value).result;
    DecodeOptions decodeOptions;
    decodeOptions.receivedCapacity = resultBytes.capacity() + 1;
    const auto decoded = SectionCodec::DecodeResult(resultBytes, decodeOptions);
    ASSERT_TRUE(std::holds_alternative<SectionResult>(decoded));
    EXPECT_EQ(std::get<SectionResult>(decoded).key, task.key);
    v2::AcousticPayload message;
    ASSERT_TRUE(message.ParseFromString(std::get<std::string>(bytes)));
    message.mutable_section_task()->mutable_key()->clear_case_index();
    request.inputData = message.SerializeAsString();
    EXPECT_EQ(executor.Execute(request, {}).Code(), ExecutionCode::kInvalidArgument);
    ASSERT_TRUE(message.ParseFromString(std::get<std::string>(bytes)));
    message.mutable_section_task()->mutable_key()->clear_direction_index();
    request.inputData = message.SerializeAsString();
    EXPECT_EQ(executor.Execute(request, {}).Code(), ExecutionCode::kInvalidArgument);
}
TEST(AcousticSectionExecutorTest, UsesAllowedThreadsWithinTheEightThreadSolverLimit)
{
    std::ifstream stream(std::string(DCP_ACOUSTIC_FIXTURE_DIRECTORY) + "/Incoherent.json");
    const auto reference = nlohmann::json::parse(stream);
    const auto task = test_support::TaskFromReference(reference.at("input"));
    const auto bytes = SectionCodec::EncodeTask(task);
    ASSERT_TRUE(std::holds_alternative<std::string>(bytes));
    plugin::ExecutionRequest request{
        "thread-case", std::string(kSolveSectionOperation), execution_contract::PayloadEncoding::kProtobuf,
        std::get<std::string>(bytes)
    };
    plugin::AcousticSectionExecutor executor;
    plugin::PluginExecutionContext context;
    context.allowedThreads = 0;
    EXPECT_EQ(executor.Execute(request, context).Code(), ExecutionCode::kInvalidArgument);
    context.allowedThreads = 9;
    const auto result = executor.Execute(request, context);
    ASSERT_EQ(result.Code(), ExecutionCode::kSucceeded) << result.message;
    const auto& resultBytes = std::get<ExecutionSuccess>(result.value).result;
    DecodeOptions decodeOptions;
    decodeOptions.receivedCapacity = resultBytes.capacity() + 1;
    const auto decoded = SectionCodec::DecodeResult(resultBytes, decodeOptions);
    ASSERT_TRUE(std::holds_alternative<SectionResult>(decoded));
    ASSERT_TRUE(std::get<SectionResult>(decoded).field.data);
    const auto& field = std::get<SectionResult>(decoded).field;
    if (!field.data) {
        FAIL() << "线程限幅成功结果缺少矩阵";
        return;
    }
    const auto& data = *field.data;
    EXPECT_EQ(data.loss.size(), task.input.grid.rangeCount * task.input.grid.depthCount);
}
TEST(AcousticSectionExecutorTest, DescribesBuiltinSourceWithSamePlatformExecutionContract)
{
    const auto descriptor = plugin::AcousticDescriptor(std::string(64, 'a'));
    EXPECT_FALSE(descriptor.Validate().has_value());
    EXPECT_EQ(descriptor.release.pluginId, "dcp.acoustic");
    ASSERT_EQ(descriptor.operations.size(), 2U);
    EXPECT_EQ(descriptor.operations[1].name, kSolveSectionOperation);
    EXPECT_EQ(descriptor.operations[1].inputEncoding, execution_contract::PayloadEncoding::kProtobuf);
}
TEST(AcousticSectionExecutorTest, ChargesRetainedReceiveAndDecodedInputAgainstIndependentWorkQuota)
{
    EXPECT_THROW(plugin::AcousticSectionExecutor(0), std::invalid_argument);
    std::ifstream stream(std::string(DCP_ACOUSTIC_FIXTURE_DIRECTORY) + "/Incoherent.json");
    ASSERT_TRUE(stream);
    const auto reference = nlohmann::json::parse(stream);
    const auto task = test_support::TaskFromReference(reference.at("input"));
    const auto encoded = SectionCodec::EncodeTask(task);
    ASSERT_TRUE(std::holds_alternative<std::string>(encoded));
    plugin::ExecutionRequest request{
        "work-quota-case", std::string(kSolveSectionOperation), execution_contract::PayloadEncoding::kProtobuf,
        std::get<std::string>(encoded)
    };
    request.inputData.reserve(2 * 1024 * 1024);
    const auto receivedCapacity = request.inputData.capacity() + 1;
    ASSERT_GT(receivedCapacity, request.inputData.size());
    plugin::AcousticSectionExecutor retainedOnly(receivedCapacity);
    EXPECT_EQ(retainedOnly.Execute(request, {}).Code(), ExecutionCode::kUnavailable);

    const auto decodeQuota = receivedCapacity + sizeof(SectionTask);
    const DecodeOptions options{kMaxSectionMessageBytes, decodeQuota, receivedCapacity};
    const auto decoded = SectionCodec::DecodeTask(request.inputData, options);
    const auto* failure = std::get_if<SectionCodecFailure>(&decoded);
    if (!failure) {
        FAIL() << "工作额度未覆盖解码自有数组却被接收";
        return;
    }
    EXPECT_EQ(failure->code, CodecFailureCode::kCapacity);
    plugin::AcousticSectionExecutor cannotDecode(decodeQuota);
    EXPECT_EQ(cannotDecode.Execute(request, {}).Code(), ExecutionCode::kUnavailable);

    // 求解工作额度独立于发布字节上限；保留接收余量仍可在充分工作额度内准确求解。
    plugin::AcousticSectionExecutor sufficient(64 * 1024 * 1024);
    const auto baseline = sufficient.Execute(request, {});
    ASSERT_EQ(baseline.Code(), ExecutionCode::kSucceeded) << baseline.message;
    const auto& baselineBytes = std::get<ExecutionSuccess>(baseline.value).result;
    plugin::PluginExecutionContext exactPublication;
    exactPublication.maxResultSize = baselineBytes.size();
    ASSERT_LT(exactPublication.maxResultSize, receivedCapacity);
    const auto actual = sufficient.Execute(request, exactPublication);
    ASSERT_EQ(actual.Code(), ExecutionCode::kSucceeded) << actual.message;
    EXPECT_EQ(std::get<ExecutionSuccess>(actual.value).result, baselineBytes);
}

TEST(AcousticSectionExecutorTest, RejectsFinalEncodingBeforeAllocatingBodyBeyondIndependentWorkQuota)
{
    std::ifstream stream(std::string(DCP_ACOUSTIC_FIXTURE_DIRECTORY) + "/Incoherent.json");
    ASSERT_TRUE(stream);
    const auto reference = nlohmann::json::parse(stream);
    auto task = test_support::TaskFromReference(reference.at("input"));
    task.input.sourceDepth = 100.0;
    task.input.grid = {0.0, 1000.0, 2, 0.0, 200.0, 2};
    task.input.medium.soundSpeed = {{}, {0.0, 1000.0}, {1500.0, 1500.0}};
    task.input.medium.bathymetry = {{}, {1000.0}};
    task.input.solver.verticalArray = {};
    auto& settings = task.input.solver.settings;
    settings.soundSpeedInterpolation = SoundSpeedInterpolation::kLinear;
    settings.rayCount = 2;
    settings.minLaunchAngle = -1.0;
    settings.maxLaunchAngle = 1.0;
    settings.step = 100.0;
    settings.boxRange = 2000.0;
    settings.boxDepth = 1100.0;
    constexpr std::size_t kWarningCount = 128;
    constexpr std::size_t kWarningBytes = 1024;
    task.preparation.warnings.assign(kWarningCount, std::string(kWarningBytes, 'w'));

    // 输入和预期正文先完整建立，描述符及求解初始化均在计量区外完成。
    const auto inputBytes = SectionCodec::EncodeTask(task);
    ASSERT_TRUE(std::holds_alternative<std::string>(inputBytes));
    plugin::ExecutionRequest request{
        "encoding-work-quota", std::string(kSolveSectionOperation), execution_contract::PayloadEncoding::kProtobuf,
        std::get<std::string>(inputBytes)
    };
    const auto receivedCapacity = request.inputData.capacity() + 1;
    DecodeOptions options;
    options.receivedCapacity = receivedCapacity;
    auto decoded = SectionCodec::DecodeTask(request.inputData, options);
    ASSERT_TRUE(std::holds_alternative<SectionTask>(decoded));
    auto owned = std::get<SectionTask>(std::move(decoded));
    const auto source = MakeSource(owned.input);
    const auto metadataSize = PreparationMemorySize(owned.preparation) + SourceMemorySize(source);
    auto solved = TlSolver::Solve(std::move(owned.input));
    ASSERT_TRUE(std::holds_alternative<SectionField>(solved));
    auto field = std::get<SectionField>(std::move(solved));
    const auto fieldSize = FieldMemorySize(field);
    const SectionResult expected{
        owned.key, source, field.effectiveParameters.settings, TakeFieldResult(std::move(field)),
        std::move(owned.preparation)
    };
    const auto outputBytes = SectionCodec::EncodeResult(expected);
    ASSERT_TRUE(std::holds_alternative<std::string>(outputBytes));
    const auto& legalOutput = std::get<std::string>(outputBytes);
    ASSERT_GT(legalOutput.size(), kWarningCount * kWarningBytes);
    const auto encodingCapacity = legalOutput.size() / 2;
    const auto maxWorkSize = receivedCapacity + metadataSize + fieldSize + encodingCapacity;

    // 先验证同一接收和数值额度能成功，防止早期解码或求解拒绝使分配断言空通过。
    options.memoryLimit = maxWorkSize;
    decoded = SectionCodec::DecodeTask(request.inputData, options);
    ASSERT_TRUE(std::holds_alternative<SectionTask>(decoded));
    owned = std::get<SectionTask>(std::move(decoded));
    ASSERT_EQ(PreparationMemorySize(owned.preparation) + SourceMemorySize(MakeSource(owned.input)), metadataSize);
    SolverControl control;
    control.maxThreads = 1;
    control.maxWorkSize = maxWorkSize - receivedCapacity - metadataSize;
    const auto boundedSolve = TlSolver::Solve(std::move(owned.input), control);
    if (const auto* failure = std::get_if<SolverFailure>(&boundedSolve)) {
        FAIL() << "编码回归的数值额度不足：" << failure->message;
        return;
    }
    const auto* boundedField = std::get_if<SectionField>(&boundedSolve);
    if (!boundedField) {
        FAIL() << "编码回归没有真实数值结果";
        return;
    }
    ASSERT_EQ(FieldMemorySize(*boundedField), fieldSize);

    plugin::AcousticSectionExecutor executor(maxWorkSize);
    plugin::PluginExecutionContext context;
    context.allowedThreads = 1;
    ASSERT_GE(context.maxResultSize, legalOutput.size());
    test_support::AllocationStats measured;
    plugin::ExecutorOutcome actual;
    {
        test_support::AllocationScope scope;
        actual = executor.Execute(request, context);
        measured = scope.Stats();
    }
    EXPECT_EQ(actual.Code(), ExecutionCode::kUnavailable) << actual.message;
    ASSERT_TRUE(measured.complete);
    EXPECT_GT(measured.cppAllocationCount, 0U);
    EXPECT_GT(measured.peakSize, kWarningCount * kWarningBytes);
    // 接收正文已在计量区外持有；加回其capacity后，实际峰值必须仍在独立work额度内。
    // 旧实现在拒绝前分配整份合法正文，会与自有告警同时存活并突破此界。
    EXPECT_LE(measured.peakSize, maxWorkSize - receivedCapacity)
        << "先分配后拒绝；合法正文长度=" << legalOutput.size() << "，可用编码容量=" << encodingCapacity;
}

}  // namespace