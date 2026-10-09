#include <variant>

#include <gtest/gtest.h>

#include "acoustic/Contract/CalculationParameters.h"
#include "acoustic/Preparation/AcousticEnvironmentPreparer.h"
#include "acoustic/TlSolver.h"
#include "acoustic/codec/SectionCodec.h"
#include "support/acoustic/EnvironmentTestSupport.h"

namespace {
using namespace dcp::acoustic;
struct PreparationCase
{
    CalculationParameters calculation;
    EnvironmentOptions environment;
};
std::variant<PreparedSection, PreparationFailure> Prepare(
    dcp::environment::EnvironmentReader& reader, const PreparationCase& request, std::size_t index = 0
)
{
    auto planned = PlanCalculation(request.calculation);
    if (const auto* failure = std::get_if<InputFailure>(&planned)) {
        return PreparationFailure{PreparationCode::kInvalidInput, failure->message};
    }
    const auto& plan = std::get<CalculationPlan>(planned);
    auto created = AcousticEnvironmentPreparer::Create(reader, request.environment, plan);
    if (const auto* failure = std::get_if<PreparationFailure>(&created)) {
        return *failure;
    }
    return std::get<AcousticEnvironmentPreparer>(created).Prepare(request.calculation.bearingsDeg.at(index));
}

TEST(AcousticPreparationIntegrationTest, EncodesBothRolesFromOneOwnedMediumAndRejectsSecondInvalidSource)
{
    dcp::test::AcousticEnvironmentFixture environment;
    dcp::environment::EnvironmentReader reader;
    PreparationCase request;
    request.calculation.longitudeDeg = 150.0;
    request.calculation.latitudeDeg = 30.0;
    request.calculation.bearingsDeg = {90.0};
    request.calculation.frequencyHz = 500.0;
    request.calculation.maxRangeM = 5000.0;
    request.calculation.rangeStepM = 500.0;
    request.calculation.depthStepM = 200.0;
    request.calculation.sources = ActSources{100.0, 150.0};
    request.environment = environment.Options();
    auto outcome = Prepare(reader, request, 0);
    ASSERT_TRUE(std::holds_alternative<PreparedSection>(outcome));
    auto prepared = std::get<PreparedSection>(std::move(outcome));
    const auto* speeds = prepared.input.medium.soundSpeed.speedMps.data();
    SectionIdentity identity{"calculate", "transmit", 0, SourceRole::kTransmit, 90.0};
    const auto transmit = SectionCodec::EncodeTask(identity, prepared.preparation, prepared.input);
    identity.taskId = "receive";
    identity.sourceRole = SourceRole::kReceive;
    prepared.input.sourceDepthM = std::get<ActSources>(request.calculation.sources).receiveDepthM;
    const auto receive = SectionCodec::EncodeTask(identity, prepared.preparation, prepared.input);
    EXPECT_EQ(speeds, prepared.input.medium.soundSpeed.speedMps.data());
    ASSERT_TRUE(std::holds_alternative<std::string>(transmit));
    ASSERT_TRUE(std::holds_alternative<std::string>(receive));
    const auto first = std::get<SectionTaskMessage>(SectionCodec::DecodeTask(std::get<std::string>(transmit)));
    const auto second = std::get<SectionTaskMessage>(SectionCodec::DecodeTask(std::get<std::string>(receive)));
    EXPECT_EQ(first.input.medium.soundSpeed.speedMps, second.input.medium.soundSpeed.speedMps);
    EXPECT_TRUE(std::holds_alternative<SectionField>(TlSolver::Solve(first.input)));
    EXPECT_DOUBLE_EQ(first.input.sourceDepthM, 100.0);
    EXPECT_DOUBLE_EQ(second.input.sourceDepthM, 150.0);
    std::get<ActSources>(request.calculation.sources).receiveDepthM = 99999.0;
    EXPECT_TRUE(std::holds_alternative<PreparationFailure>(Prepare(reader, request, 0)));
}
}  // namespace
