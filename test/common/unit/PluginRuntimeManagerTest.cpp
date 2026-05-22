#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <string>

#include "PluginRuntimeManager.h"
#include "plugin_runtime.pb.h"

namespace dcp {
namespace {

std::string GetPluginPackageDir() {
    const char* dir = std::getenv("DCP_TEST_PLUGIN_PACKAGE_DIR");
    return dir != nullptr ? dir : "";
}

std::string GetPluginHostPath() {
    const char* path = std::getenv("DCP_TEST_PLUGIN_HOST_PATH");
    return path != nullptr ? path : "";
}

}  // namespace

TEST(PluginRuntimeManagerTest, CanLoadBellhopPluginPackage) {
    PluginRuntimeManager manager;
    const auto hostPath = GetPluginHostPath();
    if (!hostPath.empty()) {
        manager.SetPluginHostPath(hostPath);
    }
    ASSERT_TRUE(manager.LoadFromDirectory(GetPluginPackageDir()));
    EXPECT_TRUE(manager.HasAlgorithm("bellhop-tl"));
    EXPECT_FALSE(manager.ListAlgorithms().empty());
    manager.StopAll();
}

TEST(PluginRuntimeManagerTest, ExecuteReturnsBusinessErrorOnInvalidPayload) {
    PluginRuntimeManager manager;
    const auto hostPath = GetPluginHostPath();
    if (!hostPath.empty()) {
        manager.SetPluginHostPath(hostPath);
    }
    ASSERT_TRUE(manager.LoadFromDirectory(GetPluginPackageDir()));

    dcp::plugin::v1::PluginExecuteRequest req;
    req.set_request_id("job-invalid");
    req.set_algorithm("bellhop-tl");
    req.set_payload_json("{}");
    const auto outputDir = (std::filesystem::temp_directory_path() / "dcp-plugin-runtime-invalid").string();
    req.set_output_dir(outputDir);

    dcp::plugin::v1::PluginExecuteResponse resp;
    ASSERT_TRUE(manager.Execute(&req, &resp));
    EXPECT_NE(resp.code(), 0);
    EXPECT_FALSE(resp.message().empty());

    manager.StopAll();
}

TEST(PluginRuntimeManagerTest, ExecuteReturnsFileReferenceOnSuccess) {
    PluginRuntimeManager manager;
    const auto hostPath = GetPluginHostPath();
    if (!hostPath.empty()) {
        manager.SetPluginHostPath(hostPath);
    }
    ASSERT_TRUE(manager.LoadFromDirectory(GetPluginPackageDir()));

    const std::string payload =
        R"({"freq":100,"NumThreads":1,"is_Velocity":false,"Box":{"r":5.0,"z":500.0},"deltas":0.0,"BeamType":"B","BeamWidth":"Fill","CurvatureType":"Zero","BeamShift":"None","GridType":"Rectangular","SourceType":"Point","RunType":"Coherent","Angles":{"Start":-15.0,"End":15.0,"NumRays":21},"RecvRange":{"Start":0.0,"End":1000.0,"NRr":11},"RecvDepth":{"Start":0.0,"End":200.0,"NRz":11},"SrcDepth":[50.0],"SSP":{"Dim1":{"Depth":[0.0,250.0,500.0],"C":[1500.0,1500.0,1500.0],"AlphaI":[0.0,0.0,0.0],"BetaR":[0.0,0.0,0.0],"BetaI":[0.0,0.0,0.0],"Density":[1.0,1.0,1.0]},"interpType":"cLinear","AttnUnit":"dB/lambda","Thorp":false,"Dim2":{"C2D":[],"Distance":[]}},"Boundary":{"Surface":{"type":"vacuum","InputType":"None","Shape":{"Distance":[],"Depth":[]}},"Bottom":{"type":"halfspace","InputType":"None","halfspace":{"Depth":500.0,"AlphaR":1600.0,"AlphaI":0.2,"BetaR":0.0,"BetaI":0.0,"Density":1.8},"Shape":{"Distance":[],"Depth":[]}}},"ReflCoef":{"Surface":{"R":[],"theta":[],"phi":[]},"Bottom":{"R":[],"theta":[],"phi":[]}},"SBP":{"theta":[0.0],"pat":[1.0]},"is_outpres":false})";

    dcp::plugin::v1::PluginExecuteRequest req;
    req.set_request_id("job-success");
    req.set_algorithm("bellhop-tl");
    req.set_payload_json(payload);
    const auto outputDir = std::filesystem::temp_directory_path() / "dcp-plugin-runtime-success";
    std::filesystem::create_directories(outputDir);
    req.set_output_dir(outputDir.string());

    dcp::plugin::v1::PluginExecuteResponse resp;
    ASSERT_TRUE(manager.Execute(&req, &resp));
    EXPECT_EQ(resp.code(), 0);
    ASSERT_TRUE(resp.has_result());
    EXPECT_EQ(resp.result().result_type(), dcp::plugin::v1::AlgorithmResult::RESULT_TYPE_FILE_REF);
    EXPECT_FALSE(resp.result().result_path().empty());
    EXPECT_FALSE(resp.result().result_filename().empty());
    EXPECT_TRUE(std::filesystem::is_regular_file(resp.result().result_path()));

    manager.StopAll();
}

}  // namespace dcp
