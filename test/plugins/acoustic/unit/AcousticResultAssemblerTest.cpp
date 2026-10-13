#include <algorithm>
#include <cmath>
#include <cstddef>
#include <functional>
#include <optional>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "acoustic/Acoustic.h"
#include "calculation/AcousticCase.h"
#include "calculation/ResultAssembler.h"
#include "request/AcousticInput.h"

namespace {
using namespace dcp::acoustic;
using namespace dcp::acoustic_plugin;

AcousticCase Case(int calType = 3)
{
    double targetDepth = 100.0;
    if (calType == 4 || calType == 5) {
        targetDepth = 150.0;
    }
    return std::get<AcousticCase>(AcousticCase::Create(0, 150.0, 30.0, 500.0, 100.0, targetDepth, calType));
}
AcousticPropagation Propagation(std::size_t directionCount = 3)
{
    AcousticPropagation propagation;
    propagation.directions = {90.0, 0.0, 90.0};
    propagation.directions.resize(directionCount);
    propagation.calRange = 5.0;
    propagation.rangeResolution = 0.5;
    propagation.depthResolution = 100.0;
    return propagation;
}
SectionResult Result(
    std::size_t direction, SourceRole role, double value, std::size_t depthCount = 2, double endDepth = 100.0
)
{
    SectionResult result;
    result.key = {0, direction, role};
    result.source = {500.0, role == SourceRole::kReceive ? 150.0 : 100.0, std::nullopt};
    SoundField data;
    data.grid.ranges = {0.0, 1000.0};
    for (std::size_t depth = 0; depth < depthCount; ++depth) {
        data.grid.depths.push_back(endDepth * static_cast<double>(depth) / static_cast<double>(depthCount - 1));
    }
    for (std::size_t cell = 0; cell < 2 * depthCount; ++cell) {
        data.loss.push_back(value + static_cast<double>(cell));
    }
    result.field.data = std::move(data);
    result.field.statistics = {value, value + 0.5};
    return result;
}
ExpectedSection Expected(const SectionResult& result)
{
    if (!result.field.data) {
        ADD_FAILURE() << "示例结果缺少固定合同所需声场";
        return {};
    }
    const auto& data = *result.field.data;
    return {
        result.key,
        {result.source,
         {data.grid.ranges.front(), data.grid.ranges.back(), data.grid.ranges.size(), data.grid.depths.front(),
          data.grid.depths.back(), data.grid.depths.size()},
         result.effectiveSolver,
         result.preparation}
    };
}
// 在模拟接收前固定各叶合同；到达顺序不改变工况的方向和RX/TX槽位。
bool Receive(AcousticCase& item, std::vector<SectionResult> results, const AcousticPropagation& propagation)
{
    if (const auto failure = item.InitializeResults(propagation.directions.size())) {
        ADD_FAILURE() << failure->message;
        return false;
    }
    for (const auto& result : results) {
        if (const auto failure = item.ExpectResult(Expected(result))) {
            ADD_FAILURE() << failure->message;
            return false;
        }
    }
    for (auto& result : results) {
        if (const auto failure = item.AcceptResult(std::move(result))) {
            ADD_FAILURE() << failure->message;
            return false;
        }
    }
    return true;
}

TEST(AcousticResultAssemblerTest, OutOfOrderPairingPreservesRepeatedBearingsAndOriginalDbAverage)
{
    auto created = AcousticCase::Create(0, 150.0, 30.0, 500.0, 100.0, 150.0, 4);
    ASSERT_TRUE(std::holds_alternative<AcousticCase>(created));
    auto item = std::get<AcousticCase>(std::move(created));
    const auto propagation = Propagation();
    std::vector<SectionResult> results;
    for (std::size_t direction = 0; direction < 3; ++direction) {
        results.push_back(Result(direction, SourceRole::kTransmit, 10.0 + static_cast<double>(direction)));
        results.push_back(Result(direction, SourceRole::kReceive, 20.0 + static_cast<double>(direction)));
    }
    std::reverse(results.begin(), results.end());
    ASSERT_TRUE(Receive(item, std::move(results), propagation));
    auto output = item.Assemble(propagation);
    ASSERT_TRUE(std::holds_alternative<CaseResult>(output));
    const auto& result = std::get<CaseResult>(output);
    EXPECT_EQ(result.index, 0U);
    EXPECT_EQ(result.outcome, CaseOutcome::kCalculated);
    ASSERT_EQ(result.directions.size(), 3U);
    for (std::size_t direction = 0; direction < result.directions.size(); ++direction) {
        EXPECT_EQ(result.directions[direction].index, direction);
    }
    EXPECT_EQ(result.directions[0].direction, 90.0);
    EXPECT_EQ(result.directions[1].direction, 0.0);
    EXPECT_EQ(result.directions[2].direction, 90.0);
    const auto& last = result.directions[2];
    if (!last.field.data) {
        FAIL() << "配对结果缺少声场";
        return;
    }
    const auto& data = *last.field.data;
    EXPECT_EQ(data.loss, (std::vector<double>{17.0, 18.0, 19.0, 20.0}));
    EXPECT_EQ(last.field.statistics.minimum, 17.0);
    EXPECT_EQ(last.field.statistics.displayThreshold, 17.5);
    ASSERT_EQ(last.sources.size(), 2U);
    EXPECT_EQ(last.sources[0].role, SourceRole::kReceive);
    EXPECT_EQ(last.sources[0].source.depth, 150.0);
    EXPECT_EQ(last.sources[1].role, SourceRole::kTransmit);
    EXPECT_EQ(last.sources[1].source.depth, 100.0);
    EXPECT_TRUE(last.sources[0].effectiveSolver);
    EXPECT_TRUE(last.sources[1].effectiveSolver);
}

TEST(AcousticResultAssemblerTest, AssemblerKeepsWarningsAndRejectsDifferentPairCorrections)
{
    const auto propagation = Propagation(1);
    auto transmit = Result(0, SourceRole::kTransmit, 10.0);
    transmit.preparation.warnings = {"声速尾部已填补"};
    auto receive = Result(0, SourceRole::kReceive, 20.0);
    receive.preparation.warnings = transmit.preparation.warnings;
    auto item = Case(4);
    ASSERT_TRUE(Receive(item, {transmit, receive}, propagation));
    auto output = item.Assemble(propagation);
    ASSERT_TRUE(std::holds_alternative<CaseResult>(output));
    EXPECT_EQ(std::get<CaseResult>(output).directions.front().preparation.warnings, transmit.preparation.warnings);
    receive.preparation.warnings.clear();
    item = Case(4);
    ASSERT_TRUE(Receive(item, {transmit, receive}, propagation));
    EXPECT_TRUE(std::holds_alternative<ResultFailure>(item.Assemble(propagation)));
}

TEST(AcousticResultAssemblerTest, AssemblerRejectsMissingSlotsAndPreservesTransmitCoordinates)
{
    const auto propagation = Propagation(1);
    auto item = Case(5);
    ASSERT_TRUE(Receive(item, {Result(0, SourceRole::kTransmit, 10.0)}, propagation));
    EXPECT_TRUE(std::holds_alternative<ResultFailure>(item.Assemble(propagation)));
    item = Case(5);
    ASSERT_FALSE(item.InitializeResults(1));
    EXPECT_TRUE(std::holds_alternative<ResultFailure>(item.Assemble(propagation)));
    auto receive = Result(0, SourceRole::kReceive, 20.0);
    if (!receive.field.data) {
        FAIL() << "示例接收场缺少矩阵";
        return;
    }
    auto& receiveData = *receive.field.data;
    receiveData.grid.ranges.back() += 1e-12;
    receiveData.grid.depths.back() = 90.0;
    // 双方各自满足固定网格合同；原索引平均采用TX轴，不按RX坐标重采样。
    item = Case(5);
    ASSERT_TRUE(Receive(item, {Result(0, SourceRole::kTransmit, 10.0), receive}, propagation));
    auto output = item.Assemble(propagation);
    ASSERT_TRUE(std::holds_alternative<CaseResult>(output));
    const auto& direction = std::get<CaseResult>(output).directions.front();
    if (!direction.field.data) {
        FAIL() << "索引平均结果缺少矩阵";
        return;
    }
    const auto& data = *direction.field.data;
    EXPECT_EQ(data.grid.ranges, (std::vector<double>{0.0, 1000.0}));
    EXPECT_EQ(data.grid.depths, (std::vector<double>{0.0, 100.0}));
    EXPECT_EQ(data.loss, (std::vector<double>{15.0, 16.0, 17.0, 18.0}));
    ASSERT_EQ(direction.sources.size(), 2U);
    EXPECT_EQ(direction.sources[0].originalGrid.endRange, receiveData.grid.ranges.back());
    EXPECT_EQ(direction.sources[0].originalGrid.endDepth, 90.0);
}

TEST(AcousticResultAssemblerTest, SingleAssemblyMovesAcceptedPayloadWithoutAnotherArray)
{
    auto item = Case();
    const auto propagation = Propagation(1);
    auto value = Result(0, SourceRole::kSingle, 10.0);
    if (!value.field.data) {
        FAIL() << "示例单角色缺少矩阵";
        return;
    }
    const auto& originalData = *value.field.data;
    const auto* payload = originalData.loss.data();
    const auto* ranges = originalData.grid.ranges.data();
    const auto* depths = originalData.grid.depths.data();
    const auto expected = Expected(value);
    ASSERT_FALSE(item.InitializeResults(1));
    ASSERT_FALSE(item.ExpectResult(expected));
    ASSERT_FALSE(item.AcceptResult(std::move(value)));
    auto output = item.Assemble(propagation);
    ASSERT_TRUE(std::holds_alternative<CaseResult>(output));
    const auto& direction = std::get<CaseResult>(output).directions.front();
    if (!direction.field.data) {
        FAIL() << "单角色交付缺少移动后的矩阵";
        return;
    }
    const auto& data = *direction.field.data;
    EXPECT_EQ(data.loss.data(), payload);
    EXPECT_EQ(data.grid.ranges.data(), ranges);
    EXPECT_EQ(data.grid.depths.data(), depths);
    EXPECT_EQ(data.loss, (std::vector<double>{10.0, 11.0, 12.0, 13.0}));
}

TEST(AcousticResultAssemblerTest, RejectsTamperedIdentitySourceParametersAxesAndPreparation)
{
    auto reference = Result(0, SourceRole::kSingle, 10.0);
    reference.source.array = VerticalArray{{100.0, 102.54}, 12.5, true, -1};
    reference.preparation.provenance = {{"dataset", "sound_speed", "digest", 0, false}};
    reference.preparation.warnings = {"准备告警"};
    reference.effectiveSolver.step = 10.0;
    const auto expected = Expected(reference);
    auto accepted = AcceptSectionResult(reference, expected);
    const auto* collected = std::get_if<CollectedSource>(&accepted);
    if (!collected || !reference.field.data) {
        FAIL() << "成功回执未交付完整角色场";
        return;
    }
    const auto& referenceData = *reference.field.data;
    EXPECT_EQ(collected->field.tl, referenceData.loss);
    EXPECT_EQ(collected->summary.source, reference.source);
    auto completed = Case();
    ASSERT_FALSE(completed.InitializeResults(1));
    ASSERT_FALSE(completed.ExpectResult(expected));
    ASSERT_FALSE(completed.AcceptResult(reference));
    EXPECT_TRUE(completed.AcceptResult(reference));
    auto pending = Case();
    ASSERT_FALSE(pending.InitializeResults(1));
    ASSERT_FALSE(pending.ExpectResult(expected));
    const std::vector<std::function<void(SectionResult&)>> corruptions{
        [](auto& value) { value.key.caseIndex = 1; },
        [](auto& value) { value.key.directionIndex = 1; },
        [](auto& value) { value.key.caseIndex.reset(); },
        [](auto& value) { value.key.directionIndex.reset(); },
        [](auto& value) { value.key.role = SourceRole::kReceive; },
        [](auto& value) { value.source.frequency += 1.0; },
        [](auto& value) { value.source.depth += 1.0; },
        [](auto& value) { value.source.array.reset(); },
        [](auto& value) {
            if (!value.source.array) {
                ADD_FAILURE() << "示例缺少实际阵列";
                return;
            }
            auto& array = *value.source.array;
            array.phaseSign = 1;
        },
        [](auto& value) {
            if (!value.source.array) {
                ADD_FAILURE() << "示例缺少实际阵列";
                return;
            }
            auto& array = *value.source.array;
            array.elementDepths.back() += 1.0;
        },
        [](auto& value) {
            if (!value.field.data) {
                ADD_FAILURE() << "示例缺少实际矩阵";
                return;
            }
            auto& data = *value.field.data;
            data.grid.ranges.back() += 1.0;
        },
        [](auto& value) {
            if (!value.field.data) {
                ADD_FAILURE() << "示例缺少实际矩阵";
                return;
            }
            auto& data = *value.field.data;
            data.grid.depths.back() = std::nextafter(data.grid.depths.back(), 180.0);
        },
        [](auto& value) { value.field.data.reset(); },
        [](auto& value) { value.field.statistics.minimum.reset(); },
        [](auto& value) { value.field.statistics.displayThreshold.reset(); },
        [](auto& value) { value.effectiveSolver.step += 1.0; },
        [](auto& value) { value.preparation.provenance.front().fingerprint += "changed"; },
        [](auto& value) { value.preparation.preparationRule += "changed"; },
        [](auto& value) { value.preparation.warnings.clear(); }
    };
    for (const auto& corrupt : corruptions) {
        auto value = reference;
        corrupt(value);
        EXPECT_TRUE(std::holds_alternative<ResultFailure>(AcceptSectionResult(value, expected)));
        EXPECT_TRUE(pending.AcceptResult(value));
        EXPECT_TRUE(completed.AcceptResult(std::move(value)));
    }
    // 被拒绝的回执不消费预期槽，也不清除已经接管的完整矩阵。
    ASSERT_FALSE(pending.AcceptResult(reference));
    for (auto* item : {&pending, &completed}) {
        auto output = item->Assemble(Propagation(1));
        ASSERT_TRUE(std::holds_alternative<CaseResult>(output));
        const auto& direction = std::get<CaseResult>(output).directions.front();
        if (!direction.field.data) {
            FAIL() << "拒绝坏回执后丢失已接收矩阵";
            return;
        }
        const auto& data = *direction.field.data;
        EXPECT_EQ(data.loss, referenceData.loss);
        EXPECT_EQ(direction.index, 0U);
        ASSERT_EQ(direction.sources.size(), 1U);
        EXPECT_EQ(direction.sources.front().source, reference.source);
    }
}

TEST(AcousticResultAssemblerTest, UnequalReceiveAndTransmitRowsUseTransmitAxisAndFillOnlyMissingReceiveTail)
{
    const auto propagation = Propagation(1);
    for (const auto receiveShorter : {true, false}) {
        auto item = Case(4);
        const std::size_t receiveRows = receiveShorter ? 70 : 101;
        const std::size_t transmitRows = receiveShorter ? 101 : 70;
        const double receiveEndDepth = receiveShorter ? 690.0 : 1000.0;
        const double transmitEndDepth = receiveShorter ? 1000.0 : 690.0;
        auto receive = Result(0, SourceRole::kReceive, 20.0, receiveRows, receiveEndDepth);
        auto transmit = Result(0, SourceRole::kTransmit, 10.0, transmitRows, transmitEndDepth);
        if (!transmit.field.data) {
            FAIL() << "示例发射场缺少矩阵";
            return;
        }
        const auto* transmitStorage = transmit.field.data->loss.data();
        std::vector<SectionResult> results;
        results.push_back(std::move(receive));
        results.push_back(std::move(transmit));
        ASSERT_TRUE(Receive(item, std::move(results), propagation));
        auto output = item.Assemble(propagation);
        ASSERT_TRUE(std::holds_alternative<CaseResult>(output));
        const auto& direction = std::get<CaseResult>(output).directions.front();
        if (!direction.field.data) {
            FAIL() << "不等层数配对缺少交付矩阵";
            return;
        }
        const auto& data = *direction.field.data;
        EXPECT_EQ(data.grid.depths.size(), transmitRows);
        EXPECT_EQ(data.grid.depths.back(), transmitEndDepth);
        EXPECT_EQ(data.loss.data(), transmitStorage);
        EXPECT_EQ(data.loss.front(), 15.0);
        EXPECT_EQ(data.loss[139], 154.0);
        if (receiveShorter) {
            EXPECT_EQ(data.loss[140], 155.0);    // (160 + TX[140]=150) / 2。
            EXPECT_EQ(data.loss.back(), 185.5);  // (160 + TX[201]=211) / 2。
        } else {
            EXPECT_EQ(data.loss.back(), 154.0);
        }
        ASSERT_EQ(direction.sources.size(), 2U);
        EXPECT_EQ(direction.sources[0].originalGrid.depthCount, receiveRows);
        EXPECT_EQ(direction.sources[1].originalGrid.depthCount, transmitRows);
        EXPECT_EQ(direction.field.statistics.displayThreshold, 15.5);
    }
}

TEST(AcousticResultAssemblerTest, CommonPrefixCropsThousandAndEightHundredMetresButKeepsOriginalStatistics)
{
    auto item = Case(4);
    const auto propagation = Propagation(2);
    auto receive = Result(0, SourceRole::kReceive, 20.0, 101, 1000.0);
    auto transmit = Result(0, SourceRole::kTransmit, 10.0, 101, 1000.0);
    if (!receive.field.data || !transmit.field.data) {
        FAIL() << "示例千米配对缺少矩阵";
        return;
    }
    auto& receiveData = *receive.field.data;
    auto& transmitData = *transmit.field.data;
    receiveData.loss.back() = 0.0;
    transmitData.loss.back() = 0.0;
    receive.field.statistics.minimum = 0.0;
    transmit.field.statistics.minimum = 0.0;
    ASSERT_TRUE(Receive(
        item,
        {receive, transmit, Result(1, SourceRole::kReceive, 20.0, 101, 1000.0),
         Result(1, SourceRole::kTransmit, 10.0, 81, 800.0)},
        propagation
    ));
    auto output = item.Assemble(propagation);
    ASSERT_TRUE(std::holds_alternative<CaseResult>(output));
    const auto& result = std::get<CaseResult>(output);
    ASSERT_EQ(result.directions.size(), 2U);
    for (const auto& direction : result.directions) {
        if (!direction.field.data) {
            FAIL() << "公共前缀裁剪丢失声场";
            return;
        }
        const auto& data = *direction.field.data;
        EXPECT_EQ(data.grid.depths.size(), 81U);
        EXPECT_EQ(data.grid.depths.back(), 800.0);
        EXPECT_EQ(data.loss.size(), 162U);
        EXPECT_EQ(direction.field.statistics.minimum, 15.0);
        EXPECT_EQ(direction.field.statistics.displayThreshold, 15.5);
    }
    const auto& original = result.directions.front().sources;
    ASSERT_EQ(original.size(), 2U);
    for (const auto& source : original) {
        EXPECT_EQ(source.originalGrid.depthCount, 101U);
        EXPECT_EQ(source.originalGrid.endDepth, 1000.0);
        EXPECT_EQ(source.originalStatistics.minimum, 0.0);
    }
    EXPECT_EQ(result.directions[1].sources[1].originalGrid.depthCount, 81U);
}

TEST(AcousticResultAssemblerTest, LocalNoPropagationAndNotCalculatedKeepDistinctPresence)
{
    auto item = Case();
    const auto propagation = Propagation(1);
    auto constant = MakeConstantField({0.0, 1000.0, 2, 10.0, {}});
    ASSERT_TRUE(std::holds_alternative<SectionField>(constant));
    auto local = CollectLocalSource(
        SourceRole::kSingle, {500.0, 100.0, std::nullopt}, std::get<SectionField>(std::move(constant)), {}
    );
    EXPECT_FALSE(local.summary.effectiveSolver);
    ASSERT_FALSE(item.InitializeResults(1));
    ASSERT_FALSE(item.AcceptLocal(0, std::move(local)));
    auto output = item.Assemble(propagation);
    ASSERT_TRUE(std::holds_alternative<CaseResult>(output));
    const auto& result = std::get<CaseResult>(output);
    EXPECT_EQ(result.outcome, CaseOutcome::kCalculated);
    const auto& direction = result.directions.front();
    if (!direction.field.data) {
        FAIL() << "本地无传播场缺少实际矩阵";
        return;
    }
    const auto& data = *direction.field.data;
    EXPECT_EQ(data.grid.depths.size(), 70U);
    EXPECT_EQ(data.loss, std::vector<double>(140, 160.0));
    EXPECT_EQ(direction.field.statistics.minimum, 160.0);
    EXPECT_EQ(direction.field.statistics.displayThreshold, 160.0);
    ASSERT_EQ(direction.sources.size(), 1U);
    EXPECT_FALSE(direction.sources.front().effectiveSolver);
    auto notCalculated = Case();
    auto other = Propagation();
    other.acType = 1;
    auto empty = notCalculated.Assemble(other);
    ASSERT_TRUE(std::holds_alternative<CaseResult>(empty));
    const auto& absent = std::get<CaseResult>(empty);
    EXPECT_EQ(absent.outcome, CaseOutcome::kNotCalculated);
    ASSERT_EQ(absent.directions.size(), 3U);
    for (std::size_t index = 0; index < absent.directions.size(); ++index) {
        const auto& value = absent.directions[index];
        EXPECT_EQ(value.index, index);
        EXPECT_EQ(value.direction, other.directions[index]);
        EXPECT_FALSE(value.field.data);
        EXPECT_FALSE(value.field.statistics.minimum);
        EXPECT_EQ(value.field.statistics.displayThreshold, index == 0 ? 160.0 : 0.0);
        EXPECT_TRUE(value.sources.empty());
    }
}
TEST(AcousticResultAssemblerTest, FirstEmptyDepthPrefixKeepsLaterTransmitRangesAndDisplayStatistics)
{
    const auto item = Case();
    const auto propagation = Propagation(2);
    SectionField first;
    first.range = {0.0, 1000.0};
    first.displayMinTl = 160.0;
    auto firstSource = CollectLocalSource(SourceRole::kSingle, {500.0, 100.0, std::nullopt}, std::move(first), {});
    auto later = AcceptSectionResult(
        Result(1, SourceRole::kSingle, 10.0, 101, 1000.0), Expected(Result(1, SourceRole::kSingle, 10.0, 101, 1000.0))
    );
    const auto* collected = std::get_if<CollectedSource>(&later);
    if (!collected) {
        FAIL() << "后项完整场未通过固定合同";
        return;
    }
    EXPECT_FALSE(firstSource.summary.originalStatistics.minimum);
    std::vector<CollectedSource> sources;
    sources.push_back(std::move(firstSource));
    sources.push_back(std::get<CollectedSource>(std::move(later)));
    // 直接验证纯场入口的原首0规则，不把空层结果伪装成有效远端求解回执。
    auto output = AssembleResults(item, propagation, std::move(sources));
    ASSERT_TRUE(std::holds_alternative<CaseResult>(output));
    const auto& result = std::get<CaseResult>(output);
    ASSERT_EQ(result.directions.size(), 2U);
    for (std::size_t index = 0; index < result.directions.size(); ++index) {
        const auto& direction = result.directions[index];
        if (!direction.field.data) {
            FAIL() << "裁空声场丢失原距离轴";
            return;
        }
        const auto& data = *direction.field.data;
        EXPECT_EQ(data.grid.ranges, (std::vector<double>{0.0, 1000.0}));
        EXPECT_TRUE(data.grid.depths.empty());
        EXPECT_TRUE(data.loss.empty());
        EXPECT_FALSE(direction.field.statistics.minimum);
        EXPECT_EQ(direction.field.statistics.displayThreshold, index == 0 ? 160.0 : 10.5);
    }
    ASSERT_EQ(result.directions[1].sources.size(), 1U);
    EXPECT_EQ(result.directions[1].sources.front().originalGrid.depthCount, 101U);
    EXPECT_EQ(result.directions[1].sources.front().originalStatistics.minimum, 10.0);
}

}  // namespace
