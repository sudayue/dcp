#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <string>

#include "plugin/PluginRuntimeManager.h"

namespace dcp {
namespace {

std::string GetPluginPackageDir() {
    const char* dir = std::getenv("DCP_TEST_PLUGIN_PACKAGE_DIR");
    return dir != nullptr ? dir : "";
}

}  // namespace

TEST(PluginRuntimeManagerTest, CanLoadBellhopPluginPackage) {
    PluginRuntimeManager manager;
    ASSERT_TRUE(manager.LoadFromDirectory(GetPluginPackageDir()));
    EXPECT_TRUE(manager.HasAlgorithm("bellhop-tl"));
    EXPECT_FALSE(manager.ListAlgorithms().empty());
    manager.StopAll();
}

TEST(PluginRuntimeManagerTest, ExecuteReturnsBusinessErrorOnInvalidPayload) {
    PluginRuntimeManager manager;
    ASSERT_TRUE(manager.LoadFromDirectory(GetPluginPackageDir()));

    PluginExecutionResult result;
    const auto outputDir = (std::filesystem::temp_directory_path() / "dcp-plugin-runtime-invalid").string();
    ASSERT_TRUE(manager.Execute("bellhop-tl", "job-invalid", "{}", outputDir, &result));
    EXPECT_NE(result.code, 0);
    EXPECT_FALSE(result.message.empty());

    manager.StopAll();
}

TEST(PluginRuntimeManagerTest, ExecuteReturnsFileReferenceOnSuccess) {
    PluginRuntimeManager manager;
    ASSERT_TRUE(manager.LoadFromDirectory(GetPluginPackageDir()));

    const std::string payload =
        R"({"freq":100,"NumThreads":1,"is_Velocity":false,"Box":{"r":5.0,"z":500.0},"deltas":0.0,"BeamType":"B","BeamWidth":"Fill","CurvatureType":"Zero","BeamShift":"None","GridType":"Rectangular","SourceType":"Point","RunType":"Coherent","Angles":{"Start":-15.0,"End":15.0,"NumRays":21},"RecvRange":{"Start":0.0,"End":1000.0,"NRr":11},"RecvDepth":{"Start":0.0,"End":200.0,"NRz":11},"SrcDepth":[50.0],"SSP":{"Dim1":{"Depth":[0.0,250.0,500.0],"C":[1500.0,1500.0,1500.0],"AlphaI":[0.0,0.0,0.0],"BetaR":[0.0,0.0,0.0],"BetaI":[0.0,0.0,0.0],"Density":[1.0,1.0,1.0]},"interpType":"cLinear","AttnUnit":"dB/lambda","Thorp":false,"Dim2":{"C2D":[],"Distance":[]}},"Boundary":{"Surface":{"type":"vacuum","InputType":"None","Shape":{"Distance":[],"Depth":[]}},"Bottom":{"type":"halfspace","InputType":"None","halfspace":{"Depth":500.0,"AlphaR":1600.0,"AlphaI":0.2,"BetaR":0.0,"BetaI":0.0,"Density":1.8},"Shape":{"Distance":[],"Depth":[]}}},"ReflCoef":{"Surface":{"R":[],"theta":[],"phi":[]},"Bottom":{"R":[],"theta":[],"phi":[]}},"SBP":{"theta":[0.0],"pat":[1.0]},"is_outpres":false})";
    const auto outputDir = std::filesystem::temp_directory_path() / "dcp-plugin-runtime-success";
    std::filesystem::create_directories(outputDir);

    PluginExecutionResult result;
    ASSERT_TRUE(manager.Execute("bellhop-tl", "job-success", payload, outputDir.string(), &result));
    EXPECT_EQ(result.code, 0);
    EXPECT_EQ(result.resultType, dcp::plugin::v1::PLUGIN_RESULT_TYPE_FILE_REF);
    EXPECT_FALSE(result.resultPath.empty());
    EXPECT_FALSE(result.resultFilename.empty());
    EXPECT_TRUE(std::filesystem::is_regular_file(result.resultPath));

    manager.StopAll();
}

}  // namespace dcp
