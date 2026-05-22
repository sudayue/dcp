#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <string>

#include "PluginRuntimeManager.h"
#include "service/WorkerServiceImpl.h"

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

const char kBellhopPayload[] =
    R"({"freq":100,"NumThreads":1,"is_Velocity":false,"Box":{"r":5.0,"z":500.0},"deltas":0.0,"BeamType":"B","BeamWidth":"Fill","CurvatureType":"Zero","BeamShift":"None","GridType":"Rectangular","SourceType":"Point","RunType":"Coherent","Angles":{"Start":-15.0,"End":15.0,"NumRays":21},"RecvRange":{"Start":0.0,"End":1000.0,"NRr":11},"RecvDepth":{"Start":0.0,"End":200.0,"NRz":11},"SrcDepth":[50.0],"SSP":{"Dim1":{"Depth":[0.0,250.0,500.0],"C":[1500.0,1500.0,1500.0],"AlphaI":[0.0,0.0,0.0],"BetaR":[0.0,0.0,0.0],"BetaI":[0.0,0.0,0.0],"Density":[1.0,1.0,1.0]},"interpType":"cLinear","AttnUnit":"dB/lambda","Thorp":false,"Dim2":{"C2D":[],"Distance":[]}},"Boundary":{"Surface":{"type":"vacuum","InputType":"None","Shape":{"Distance":[],"Depth":[]}},"Bottom":{"type":"halfspace","InputType":"None","halfspace":{"Depth":500.0,"AlphaR":1600.0,"AlphaI":0.2,"BetaR":0.0,"BetaI":0.0,"Density":1.8},"Shape":{"Distance":[],"Depth":[]}}},"ReflCoef":{"Surface":{"R":[],"theta":[],"phi":[]},"Bottom":{"R":[],"theta":[],"phi":[]}},"SBP":{"theta":[0.0],"pat":[1.0]},"is_outpres":false})";

}  // namespace

TEST(WorkerPluginIntegrationTest, WorkerServiceExecutesBellhopPluginSuccessfully) {
    PluginRuntimeManager runtime;
    const auto hostPath = GetPluginHostPath();
    if (!hostPath.empty()) {
        runtime.SetPluginHostPath(hostPath);
    }
    ASSERT_TRUE(runtime.LoadFromDirectory(GetPluginPackageDir()));

    const auto outputDir = std::filesystem::temp_directory_path() / "dcp-worker-plugin-it";
    std::filesystem::create_directories(outputDir);
    WorkerServiceImpl service(&runtime, outputDir.string());

    dcp::v1::ExecuteJobRequest request;
    request.set_job_id("worker-plugin-success");
    request.set_algorithm("bellhop-tl");

    request.set_payload_json(kBellhopPayload);

    dcp::v1::ExecuteJobResponse response;
    service.ExecuteJob(nullptr, &request, &response, nullptr);

    EXPECT_EQ(response.code(), 0);
    ASSERT_TRUE(response.has_result());
    EXPECT_EQ(response.result().result_type(), dcp::plugin::v1::AlgorithmResult::RESULT_TYPE_FILE_REF);
    EXPECT_FALSE(response.result().result_data().empty());
    EXPECT_NE(response.result().result_filename().find("_tlt.txt"), std::string::npos);
}

}  // namespace dcp
