/**
 * @file BellhopAlgorithm.cpp
 * @brief Bellhop 算法静态注册
 *
 * 将 Bellhop 算法注册到 AlgorithmRegistry，供单机模式使用。
 * 此文件仅在构建 dcp_standalone 时链接。
 * 使用 google.protobuf.Any 体系：从 JsonPayload 解包 JSON，结果打包为 AlgorithmResult。
 */

#include "algorithm/AlgorithmRegistry.h"
#include "bhc_interface.h"
#include "ThreadPool.h"

#include <chrono>
#include <filesystem>
#include <memory>
#include <sstream>

#include <nlohmann/json.hpp>

#include "bellhop_algo.pb.h"

namespace dcp {
namespace {

std::string GenerateRunId() {
    auto ns = std::chrono::steady_clock::now().time_since_epoch().count();
    std::ostringstream oss;
    oss << "bellhop-" << ns;
    return oss.str();
}

int ExecuteBellhop(const google::protobuf::Message* request,
                   google::protobuf::Message* response) {
    auto* pluginReq = static_cast<const dcp::plugin::v1::PluginExecuteRequest*>(request);
    auto* pluginResp = static_cast<dcp::plugin::v1::PluginExecuteResponse*>(response);

    // 从 payload(Any) 解包 JsonPayload 获取 JSON 字符串
    std::string payloadJson;
    if (pluginReq->payload().Is<dcp::plugin::v1::JsonPayload>()) {
        dcp::plugin::v1::JsonPayload jsonPayload;
        pluginReq->payload().UnpackTo(&jsonPayload);
        payloadJson = jsonPayload.json();
    }

    const std::string& outputDir = pluginReq->output_dir();

    std::string runId = GenerateRunId();

    // 创建输出目录
    std::error_code ec;
    std::filesystem::create_directories(outputDir, ec);
    if (ec) {
        return -2;  // 创建目录失败
    }

    // 解析输入参数
    bhc_interface iface;
    try {
        iface.from_json_string(payloadJson);
    } catch (...) {
        return -3;  // JSON 解析失败
    }

    // 设置线程池
    int numThreads = iface.getNumThreads();
    if (numThreads <= 0) numThreads = 1;

    std::unique_ptr<ThreadPool> pool;
    try {
        pool = std::make_unique<ThreadPool>(static_cast<size_t>(numThreads));
        iface.setThreadPool(*pool);
    } catch (...) {
        return -4;  // 线程池创建失败
    }

    // 执行计算
    bool runOk = false;
    try {
        iface.run();
        runOk = true;
    } catch (...) {
        // 计算失败
    }

    pool.reset();
    if (!runOk) {
        return -5;  // 计算失败
    }

    // 导出结果
    std::filesystem::path basePath = std::filesystem::path(outputDir) / runId;
    try {
        iface.export_result(basePath.string());
    } catch (...) {
        return -6;  // 导出失败
    }

    // 验证输出文件
    std::filesystem::path tlPath(basePath.string() + "_tlt.txt");
    if (!std::filesystem::is_regular_file(tlPath)) {
        return -9;  // 缺少期望的输出文件
    }

    // 构造 AlgorithmResult（FILE_REF 类型）并打包到 response.result(Any)
    dcp::plugin::v1::AlgorithmResult algoResult;
    algoResult.set_result_type(dcp::plugin::v1::AlgorithmResult::RESULT_TYPE_FILE_REF);
    algoResult.set_result_path(tlPath.string());
    algoResult.set_result_filename(tlPath.filename().string());
    pluginResp->mutable_result()->PackFrom(algoResult);

    pluginResp->set_code(0);
    pluginResp->set_message("ok");
    return 0;
}

/**
 * @brief 将 JSON 字符串解析为 BellhopRequest 并打包到 Any
 *
 * Standalone 模式下 LocalJobExecutor 在检测到 JsonPayload 时调用此函数，
 * 将 HTTP 传入的 JSON 字符串解析为算法特定 BellhopRequest，打包到 Any 中。
 *
 * @param json 原始 JSON 字符串
 * @param any 输出 Any 对象，内含 BellhopRequest
 * @return true 转换成功，false JSON 格式错误或解析失败
 */
bool ParseBellhopPayload(const std::string& json, google::protobuf::Any* any) {
    try {
        auto j = nlohmann::json::parse(json);

        dcp::algo::v1::BellhopRequest req;

        // 频率
        if (j.contains("freq")) {
            if (j["freq"].is_array()) {
                auto freqs = j["freq"].get<std::vector<double>>();
                if (!freqs.empty()) {
                    req.set_freq(freqs[0]);
                }
            } else {
                req.set_freq(j["freq"].get<double>());
            }
        }

        // 线程数
        if (j.contains("NumThreads")) {
            req.set_num_threads(j["NumThreads"].get<int>());
        }

        // 是否计算振速
        if (j.contains("is_Velocity")) {
            req.set_is_velocity(j["is_Velocity"].get<bool>());
        }

        // Box
        if (j.contains("Box")) {
            auto box = j["Box"];
            auto* boxMsg = req.mutable_box();
            if (box.contains("r")) boxMsg->set_r(box["r"].get<double>());
            if (box.contains("z")) boxMsg->set_z(box["z"].get<double>());
        }

        // deltas
        if (j.contains("deltas")) {
            req.set_deltas(j["deltas"].get<double>());
        }

        // BeamType
        if (j.contains("BeamType")) {
            req.set_beam_type(j["BeamType"].get<std::string>());
        }

        // BeamWidth
        if (j.contains("BeamWidth")) {
            req.set_beam_width(j["BeamWidth"].get<std::string>());
        }

        // CurvatureType
        if (j.contains("CurvatureType")) {
            req.set_curvature_type(j["CurvatureType"].get<std::string>());
        }

        // BeamShift
        if (j.contains("BeamShift")) {
            req.set_beam_shift(j["BeamShift"].get<std::string>());
        }

        // GridType
        if (j.contains("GridType")) {
            req.set_grid_type(j["GridType"].get<std::string>());
        }

        // SourceType
        if (j.contains("SourceType")) {
            req.set_source_type(j["SourceType"].get<std::string>());
        }

        // RunType
        if (j.contains("RunType")) {
            req.set_run_type(j["RunType"].get<std::string>());
        }

        // Angles
        if (j.contains("Angles")) {
            auto angles = j["Angles"];
            auto* anglesMsg = req.mutable_angles();
            if (angles.contains("Start")) anglesMsg->set_start(angles["Start"].get<double>());
            if (angles.contains("End")) anglesMsg->set_end(angles["End"].get<double>());
            if (angles.contains("NumRays")) anglesMsg->set_num_rays(angles["NumRays"].get<int>());
        }

        // RecvRange
        if (j.contains("RecvRange")) {
            auto recvRange = j["RecvRange"];
            auto* recvRangeMsg = req.mutable_recv_range();
            if (recvRange.contains("Start")) recvRangeMsg->set_start(recvRange["Start"].get<double>());
            if (recvRange.contains("End")) recvRangeMsg->set_end(recvRange["End"].get<double>());
            if (recvRange.contains("NRr")) recvRangeMsg->set_num_rr(recvRange["NRr"].get<int>());
        }

        // RecvDepth
        if (j.contains("RecvDepth")) {
            auto recvDepth = j["RecvDepth"];
            auto* recvDepthMsg = req.mutable_recv_depth();
            if (recvDepth.contains("Start")) recvDepthMsg->set_start(recvDepth["Start"].get<double>());
            if (recvDepth.contains("End")) recvDepthMsg->set_end(recvDepth["End"].get<double>());
            if (recvDepth.contains("NRz")) recvDepthMsg->set_num_rz(recvDepth["NRz"].get<int>());
        }

        // SrcDepth
        if (j.contains("SrcDepth")) {
            for (const auto& depth : j["SrcDepth"]) {
                req.add_src_depth(depth.get<double>());
            }
        }

        // SSP
        if (j.contains("SSP")) {
            auto ssp = j["SSP"];
            auto* sspMsg = req.mutable_ssp();
            if (ssp.contains("interpType")) sspMsg->set_interp_type(ssp["interpType"].get<std::string>());
            if (ssp.contains("AttnUnit")) sspMsg->set_attn_unit(ssp["AttnUnit"].get<std::string>());
            if (ssp.contains("Thorp")) sspMsg->set_thorp(ssp["Thorp"].get<bool>());
            if (ssp.contains("Dim1")) {
                auto dim1 = ssp["Dim1"];
                auto* dim1Msg = sspMsg->mutable_dim1();
                if (dim1.contains("Depth")) {
                    for (const auto& v : dim1["Depth"]) dim1Msg->add_depth(v.get<double>());
                }
                if (dim1.contains("C")) {
                    for (const auto& v : dim1["C"]) dim1Msg->add_c(v.get<double>());
                }
                if (dim1.contains("AlphaI")) {
                    for (const auto& v : dim1["AlphaI"]) dim1Msg->add_alpha_i(v.get<double>());
                }
                if (dim1.contains("BetaR")) {
                    for (const auto& v : dim1["BetaR"]) dim1Msg->add_beta_r(v.get<double>());
                }
                if (dim1.contains("BetaI")) {
                    for (const auto& v : dim1["BetaI"]) dim1Msg->add_beta_i(v.get<double>());
                }
                if (dim1.contains("Density")) {
                    for (const auto& v : dim1["Density"]) dim1Msg->add_density(v.get<double>());
                }
            }
            if (ssp.contains("Dim2")) {
                auto dim2 = ssp["Dim2"];
                auto* dim2Msg = sspMsg->mutable_dim2();
                if (dim2.contains("C2D")) {
                    for (const auto& v : dim2["C2D"]) dim2Msg->add_c2d(v.get<double>());
                }
                if (dim2.contains("Distance")) {
                    for (const auto& v : dim2["Distance"]) dim2Msg->add_distance(v.get<double>());
                }
            }
        }

        // Boundary
        if (j.contains("Boundary")) {
            auto boundary = j["Boundary"];
            auto* boundaryMsg = req.mutable_boundary();
            if (boundary.contains("Surface")) {
                auto surface = boundary["Surface"];
                auto* surfaceMsg = boundaryMsg->mutable_surface();
                if (surface.contains("type")) surfaceMsg->set_type(surface["type"].get<std::string>());
                if (surface.contains("InputType")) surfaceMsg->set_input_type(surface["InputType"].get<std::string>());
                if (surface.contains("halfspace")) {
                    auto hs = surface["halfspace"];
                    auto* hsMsg = surfaceMsg->mutable_halfspace();
                    if (hs.contains("Depth")) hsMsg->set_depth(hs["Depth"].get<double>());
                    if (hs.contains("AlphaR")) hsMsg->set_alpha_r(hs["AlphaR"].get<double>());
                    if (hs.contains("AlphaI")) hsMsg->set_alpha_i(hs["AlphaI"].get<double>());
                    if (hs.contains("BetaR")) hsMsg->set_beta_r(hs["BetaR"].get<double>());
                    if (hs.contains("BetaI")) hsMsg->set_beta_i(hs["BetaI"].get<double>());
                    if (hs.contains("Density")) hsMsg->set_density(hs["Density"].get<double>());
                }
                if (surface.contains("Shape")) {
                    auto shape = surface["Shape"];
                    auto* shapeMsg = surfaceMsg->mutable_shape();
                    if (shape.contains("Distance")) {
                        for (const auto& v : shape["Distance"]) shapeMsg->add_distance(v.get<double>());
                    }
                    if (shape.contains("Depth")) {
                        for (const auto& v : shape["Depth"]) shapeMsg->add_depth(v.get<double>());
                    }
                }
            }
            if (boundary.contains("Bottom")) {
                auto bottom = boundary["Bottom"];
                auto* bottomMsg = boundaryMsg->mutable_bottom();
                if (bottom.contains("type")) bottomMsg->set_type(bottom["type"].get<std::string>());
                if (bottom.contains("InputType")) bottomMsg->set_input_type(bottom["InputType"].get<std::string>());
                if (bottom.contains("halfspace")) {
                    auto hs = bottom["halfspace"];
                    auto* hsMsg = bottomMsg->mutable_halfspace();
                    if (hs.contains("Depth")) hsMsg->set_depth(hs["Depth"].get<double>());
                    if (hs.contains("AlphaR")) hsMsg->set_alpha_r(hs["AlphaR"].get<double>());
                    if (hs.contains("AlphaI")) hsMsg->set_alpha_i(hs["AlphaI"].get<double>());
                    if (hs.contains("BetaR")) hsMsg->set_beta_r(hs["BetaR"].get<double>());
                    if (hs.contains("BetaI")) hsMsg->set_beta_i(hs["BetaI"].get<double>());
                    if (hs.contains("Density")) hsMsg->set_density(hs["Density"].get<double>());
                }
                if (bottom.contains("Shape")) {
                    auto shape = bottom["Shape"];
                    auto* shapeMsg = bottomMsg->mutable_shape();
                    if (shape.contains("Distance")) {
                        for (const auto& v : shape["Distance"]) shapeMsg->add_distance(v.get<double>());
                    }
                    if (shape.contains("Depth")) {
                        for (const auto& v : shape["Depth"]) shapeMsg->add_depth(v.get<double>());
                    }
                }
            }
        }

        // ReflCoef
        if (j.contains("ReflCoef")) {
            auto reflCoef = j["ReflCoef"];
            auto* reflCoefMsg = req.mutable_refl_coef();
            if (reflCoef.contains("Surface")) {
                auto entry = reflCoef["Surface"];
                auto* entryMsg = reflCoefMsg->mutable_surface();
                if (entry.contains("R")) { for (const auto& v : entry["R"]) entryMsg->add_r(v.get<double>()); }
                if (entry.contains("theta")) { for (const auto& v : entry["theta"]) entryMsg->add_theta(v.get<double>()); }
                if (entry.contains("phi")) { for (const auto& v : entry["phi"]) entryMsg->add_phi(v.get<double>()); }
            }
            if (reflCoef.contains("Bottom")) {
                auto entry = reflCoef["Bottom"];
                auto* entryMsg = reflCoefMsg->mutable_bottom();
                if (entry.contains("R")) { for (const auto& v : entry["R"]) entryMsg->add_r(v.get<double>()); }
                if (entry.contains("theta")) { for (const auto& v : entry["theta"]) entryMsg->add_theta(v.get<double>()); }
                if (entry.contains("phi")) { for (const auto& v : entry["phi"]) entryMsg->add_phi(v.get<double>()); }
            }
        }

        // SBP
        if (j.contains("SBP")) {
            auto sbp = j["SBP"];
            auto* sbpMsg = req.mutable_sbp();
            if (sbp.contains("theta")) { for (const auto& v : sbp["theta"]) sbpMsg->add_theta(v.get<double>()); }
            if (sbp.contains("pat")) { for (const auto& v : sbp["pat"]) sbpMsg->add_pat(v.get<double>()); }
        }

        // is_outpres
        if (j.contains("is_outpres")) {
            req.set_is_outpres(j["is_outpres"].get<bool>());
        }

        // title
        if (j.contains("title")) {
            req.set_title(j["title"].get<std::string>());
        }

        any->PackFrom(req);
        return true;
    } catch (...) {
        return false;
    }
}

AlgorithmInfo MakeBellhopInfo() {
    AlgorithmInfo info;
    info.name = "bellhop-tl";
    info.version = "2.0.0";
    info.execute = ExecuteBellhop;
    info.ParsePayload = ParseBellhopPayload;
    return info;
}

// 静态注册：在 main 之前自动执行
static struct BellhopAlgorithmRegistrar {
    BellhopAlgorithmRegistrar() {
        AlgorithmRegistry::Instance().Register("bellhop-tl", MakeBellhopInfo());
    }
} g_bellhopRegistrar;

}  // namespace
}  // namespace dcp
