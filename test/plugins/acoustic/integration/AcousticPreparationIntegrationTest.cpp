#include <variant>

#include <gtest/gtest.h>

#include "acoustic/Acoustic.h"
#include "acoustic_protocol/AcousticProtocol.h"
#include "calculation/AcousticEnvironmentPreparer.h"
#include "request/CalculationParameters.h"
#include "support/acoustic/EnvironmentTestSupport.h"

namespace {
using namespace dcp::acoustic;
using namespace dcp::acoustic_plugin;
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
    return std::get<AcousticEnvironmentPreparer>(created).Prepare(index);
}

TEST(AcousticPreparationIntegrationTest, EncodesBothRolesFromOneOwnedMediumAndRejectsSecondInvalidSource)
{
    dcp::test::AcousticEnvironmentFixture environment;
    dcp::environment::EnvironmentReader reader;
    PreparationCase request;
    request.calculation.longitude = 150.0;
    request.calculation.latitude = 30.0;
    request.calculation.bearings = {90.0};
    request.calculation.frequency = 500.0;
    request.calculation.maxRange = 5000.0;
    request.calculation.rangeStep = 500.0;
    request.calculation.depthStep = 200.0;
    request.calculation.sources = ActSources{100.0, 150.0};
    request.environment = environment.Options();
    auto outcome = Prepare(reader, request, 0);
    ASSERT_TRUE(std::holds_alternative<PreparedSection>(outcome));
    auto prepared = std::get<PreparedSection>(std::move(outcome));
    const auto* speeds = prepared.input.medium.soundSpeed.speed.data();
    SectionKey key{0, 0, SourceRole::kTransmit};
    const auto transmit = SectionCodec::EncodeTask(SectionTask{key, prepared.input, prepared.preparation});
    key.role = SourceRole::kReceive;
    prepared.input.sourceDepth = std::get<ActSources>(request.calculation.sources).receiveDepth;
    const auto receive = SectionCodec::EncodeTask(SectionTask{key, prepared.input, prepared.preparation});
    EXPECT_EQ(speeds, prepared.input.medium.soundSpeed.speed.data());
    ASSERT_TRUE(std::holds_alternative<std::string>(transmit));
    ASSERT_TRUE(std::holds_alternative<std::string>(receive));
    const auto first = std::get<SectionTask>(SectionCodec::DecodeTask(
        std::get<std::string>(transmit), DecodeOptions{0, 0, std::get<std::string>(transmit).capacity() + 1}
    ));
    const auto second = std::get<SectionTask>(SectionCodec::DecodeTask(
        std::get<std::string>(receive), DecodeOptions{0, 0, std::get<std::string>(receive).capacity() + 1}
    ));
    EXPECT_EQ(first.input.medium.soundSpeed.speed, second.input.medium.soundSpeed.speed);
    EXPECT_TRUE(std::holds_alternative<SectionField>(TlSolver::Solve(first.input)));
    EXPECT_DOUBLE_EQ(first.input.sourceDepth, 100.0);
    EXPECT_DOUBLE_EQ(second.input.sourceDepth, 150.0);
    std::get<ActSources>(request.calculation.sources).receiveDepth = 99999.0;
    EXPECT_TRUE(std::holds_alternative<PreparationFailure>(Prepare(reader, request, 0)));
}
}  // namespace
