#include <exception>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "acoustic_calculation_v1.pb.h"

namespace {
std::vector<double> Values(const google::protobuf::RepeatedField<double>& values)
{
    return {values.begin(), values.end()};
}
}  // namespace
/** @brief 普通protobuf结果消费者，只链接生成协议，不使用声学SDK或业务模块。 */
int main(int argc, char** argv)
{
    try {
        if (argc != 2) {
            throw std::runtime_error("用法：dcp_acoustic_result_consumer <下载的protobuf结果>");
        }
        std::ifstream input(argv[1], std::ios::binary);
        dcp::acoustic::v1::CalculationResult result;
        if (!input || !result.ParseFromIstream(&input) || result.protocol_version() != 1) {
            throw std::runtime_error("完整计算protobuf v1解析失败");
        }
        nlohmann::json sections = nlohmann::json::array();
        for (const auto& section : result.sections()) {
            sections.push_back(
                {{"bearing_deg", section.bearing_deg()},
                 {"frequency_hz", section.frequency_hz()},
                 {"source_depths_m", Values(section.source_depths_m())},
                 {"range_m", Values(section.range_m())},
                 {"depth_m", Values(section.depth_m())},
                 {"tl_db", Values(section.tl_db())},
                 {"min_tl_db", section.min_tl_db()},
                 {"display_min_tl_db", section.display_min_tl_db()},
                 {"parameter_count", section.effective_parameters_size()},
                 {"provenance_count", section.provenance_size()}}
            );
        }
        nlohmann::json executions = nlohmann::json::array();
        for (const auto& execution : result.executions()) {
            executions.push_back(
                {{"section_index", execution.section_index()},
                 {"source_role", execution.source_role()},
                 {"task_id", execution.task_id()},
                 {"plugin_id", execution.implementation().plugin_id()},
                 {"version", execution.implementation().version()},
                 {"package_digest", execution.implementation().package_digest()},
                 {"operation", execution.operation()},
                 {"plugin_instance_id", execution.plugin_instance_id()}}
            );
        }
        std::cout
            << nlohmann::
                   json{{"calculation_id", result.calculation_id()}, {"mode", result.mode()}, {"sections", std::move(sections)}, {"executions", std::move(executions)}}
                       .dump()
            << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
