#include <type_traits>
#include <utility>
#include <variant>

#include <gtest/gtest.h>

#include "environment/Environment.h"

namespace dcp::environment {
namespace {
TEST(EnvironmentPublicHeaderTest, OwnsValuesAndLinksReaderThroughItsOnlyPublicHeader)
{
    static_assert(!std::is_copy_constructible_v<EnvironmentReader>);
    static_assert(!std::is_copy_assignable_v<EnvironmentReader>);
    DatasetSelection selection;
    selection.path = "/dcp-environment-public-consumer/no-dataset.nc";
    selection.datasetId = "public-consumer";
    selection.timeIndex = 3;
    auto normalized = MakeDatasetSpec(DatasetLayout::kDirectSoundSpeed, selection);
    if (!std::holds_alternative<DatasetSpec>(normalized)) {
        FAIL() << "公开环境选择应能建立有效值规格";
    }
    const auto spec = std::get<DatasetSpec>(std::move(normalized));
    selection.datasetId.clear();
    EXPECT_EQ(spec.selection.datasetId, "public-consumer");
    EXPECT_EQ(spec.selection.timeIndex, 3U);
    EXPECT_EQ(spec.quantity, "sound_speed.m_per_s");
    EXPECT_EQ(spec.valueVariable, "sp_array");

    EnvironmentReader reader({0, 0, 16, 64});
    const auto inspected = reader.Inspect(spec);
    if (!std::holds_alternative<EnvironmentReadFailure>(inspected)) {
        FAIL() << "不存在的数据文件应通过公开失败值返回";
    }
    EXPECT_EQ(std::get<EnvironmentReadFailure>(inspected).code, EnvironmentReadCode::kIoError);
}

TEST(EnvironmentPublicHeaderTest, SamplesNativeValuesWithoutAcousticOrPrivateHeaders)
{
    DatasetInfo info;
    info.longitude = {-1.0, 1.0};
    info.latitude = {-1.0, 1.0};
    const auto sampled = SampleSection(info, GeographicSection{}, SamplingRule::kNearest, 1);
    if (!std::holds_alternative<GeographicSamples>(sampled)) {
        FAIL() << "单个起点应通过公开纯数值采样接口返回";
    }
    const auto& samples = std::get<GeographicSamples>(sampled);
    ASSERT_EQ(samples.range.size(), 1U);
    EXPECT_EQ(samples.range.front(), 0.0);
    EXPECT_EQ(samples.latitudeIndices.size(), samples.range.size());
    EXPECT_EQ(samples.longitudeIndices.size(), samples.range.size());
}
}  // namespace
}  // namespace dcp::environment
