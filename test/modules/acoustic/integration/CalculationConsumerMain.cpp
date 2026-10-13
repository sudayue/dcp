#include <exception>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "acoustic_v2.pb.h"

namespace {
namespace pb = dcp::acoustic::v2;
using Json = nlohmann::json;
std::vector<double> Values(const google::protobuf::RepeatedField<double>& values)
{
    return {values.begin(), values.end()};
}
Json Key(const pb::SectionKey& key)
{
    return {
        {"case_index", key.has_case_index() ? Json(key.case_index()) : Json(nullptr)},
        {"direction_index", key.has_direction_index() ? Json(key.direction_index()) : Json(nullptr)},
        {"role", key.role()}
    };
}
Json Statistics(const pb::FieldStatistics& statistics)
{
    return {
        {"minimum", statistics.has_minimum() ? Json(statistics.minimum()) : Json(nullptr)},
        {"display_threshold", statistics.has_display_threshold() ? Json(statistics.display_threshold()) : Json(nullptr)}
    };
}
Json Field(const pb::FieldResult& field)
{
    Json data = nullptr;
    if (field.has_data()) {
        data = {
            {"grid",
             {{"ranges", Values(field.data().grid().ranges())}, {"depths", Values(field.data().grid().depths())}}},
            {"loss", Values(field.data().loss())}
        };
    }
    return {{"data", std::move(data)}, {"statistics", Statistics(field.statistics())}};
}
Json Source(const pb::Source& source)
{
    Json array = nullptr;
    if (source.has_array()) {
        array = {
            {"element_depths", Values(source.array().element_depths())},
            {"steering_angle", source.array().steering_angle()},
            {"normalize_power", source.array().normalize_power()},
            {"phase_sign", source.array().phase_sign()}
        };
    }
    return {{"frequency", source.frequency()}, {"depth", source.depth()}, {"array", std::move(array)}};
}
Json Solver(const pb::SolverSettings& solver)
{
    return {
        {"field_mode", solver.field_mode()},
        {"beam",
         {{"type", solver.beam().type()},
          {"width", solver.beam().width()},
          {"curvature", solver.beam().curvature()},
          {"shift", solver.beam().shift()}}},
        {"rays",
         {{"count", solver.rays().count()},
          {"start_angle", solver.rays().start_angle()},
          {"end_angle", solver.rays().end_angle()},
          {"step", solver.rays().step()}}},
        {"box", {{"range", solver.box().range()}, {"depth", solver.box().depth()}}},
        {"interpolation", solver.interpolation()}
    };
}
Json Axis(const pb::AxisSpecification& axis)
{
    return {{"start", axis.start()}, {"end", axis.end()}, {"count", axis.count()}};
}
Json Preparation(const pb::PreparationRecord& preparation)
{
    Json sources = Json::array();
    for (const auto& source : preparation.sources()) {
        sources.push_back(
            {{"dataset_id", source.dataset_id()},
             {"quantity", source.quantity()},
             {"fingerprint", source.fingerprint()},
             {"time_index", source.time_index()},
             {"observations_applied", source.observations_applied()}}
        );
    }
    return {
        {"sources", std::move(sources)},
        {"rule", preparation.rule()},
        {"warnings", std::vector<std::string>(preparation.warnings().begin(), preparation.warnings().end())}
    };
}
Json Direction(const pb::DirectionResult& direction)
{
    Json sources = Json::array();
    for (const auto& source : direction.sources()) {
        sources.push_back(
            {{"role", source.role()},
             {"source", Source(source.source())},
             {"effective_solver", source.has_effective_solver() ? Solver(source.effective_solver()) : Json(nullptr)},
             {"original_grid",
              {{"range", Axis(source.original_grid().range())}, {"depth", Axis(source.original_grid().depth())}}},
             {"original_statistics", Statistics(source.original_statistics())}}
        );
    }
    return {
        {"index", direction.has_index() ? Json(direction.index()) : Json(nullptr)},
        {"direction", direction.direction()},
        {"field", Field(direction.field())},
        {"sources", std::move(sources)},
        {"preparation", Preparation(direction.preparation())}
    };
}
Json Case(const pb::CaseResult& item)
{
    Json directions = Json::array();
    for (const auto& direction : item.directions()) {
        directions.push_back(Direction(direction));
    }
    const auto& parameters = item.parameters();
    return {
        {"index", item.has_index() ? Json(item.index()) : Json(nullptr)},
        {"outcome", item.outcome()},
        {"parameters",
         {{"position",
           {{"longitude",
             parameters.position().has_longitude() ? Json(parameters.position().longitude()) : Json(nullptr)},
            {"latitude", parameters.position().has_latitude() ? Json(parameters.position().latitude()) : Json(nullptr)}}
          },
          {"frequency", parameters.frequency()},
          {"sonar_depth", parameters.sonar_depth()},
          {"target_depth", parameters.target_depth()},
          {"cal_type", parameters.has_cal_type() ? Json(parameters.cal_type()) : Json(nullptr)},
          {"ac_type", parameters.has_ac_type() ? Json(parameters.ac_type()) : Json(nullptr)}}},
        {"directions", std::move(directions)}
    };
}
}  // namespace
/** @brief 只使用安装的protobuf v2与JSON的普通结果消费者，不依赖声学SDK、codec或插件。 */
int main(int argc, char** argv)
{
    try {
        if (argc != 2) {
            throw std::runtime_error("用法：dcp_acoustic_result_consumer <下载的protobuf结果>");
        }
        std::ifstream input(argv[1], std::ios::binary);
        pb::AcousticPayload payload;
        if (!input || !payload.ParseFromIstream(&input) || payload.version() != 2 ||
            !payload.has_calculation_result()) {
            throw std::runtime_error("完整计算AcousticPayload protobuf v2解析失败");
        }
        const auto& result = payload.calculation_result();
        Json cases = Json::array();
        for (const auto& item : result.cases()) {
            cases.push_back(Case(item));
        }
        Json executions = Json::array();
        for (const auto& execution : result.executions()) {
            executions.push_back(
                {{"key", Key(execution.key())},
                 {"plugin_id", execution.implementation().plugin_id()},
                 {"version", execution.implementation().version()},
                 {"package_digest", execution.implementation().package_digest()},
                 {"operation", execution.operation()},
                 {"plugin_instance_id", execution.plugin_instance_id()}}
            );
        }
        std::cout
            << Json{{"version", payload.version()}, {"calculation_id", result.calculation_id()}, {"cases", std::move(cases)}, {"executions", std::move(executions)}}
                   .dump()
            << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
