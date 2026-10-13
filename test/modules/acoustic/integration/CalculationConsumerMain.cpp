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
                {{"bearing", section.bearing()},
                 {"frequency", section.frequency()},
                 {"source_depths", Values(section.source_depths())},
                 {"range", Values(section.range())},
                 {"depth", Values(section.depth())},
                 {"tl", Values(section.tl())},
                 {"min_tl", section.min_tl()},
                 {"display_min_tl", section.display_min_tl()},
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
