#include <cstdlib>
#include <fstream>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <vector>

#include <nlohmann/json.hpp>

#include "OriginalTrace.h"
#include "QuerySpace.h"

int main(int argc, char** argv)
{
    try {
        if (argc != 2) {
            throw std::invalid_argument("用法：original_reader_probe 查询参数.json");
        }
        std::ifstream stream(argv[1]);
        nlohmann::json input;
        stream >> input;
        std::string path = input.at("file");
        const std::string type = input.at("type");
        const int source = input.at("source");
        const double longitude = input.at("longitude");
        const double latitude = input.at("latitude");
        auto directions = input.at("directionsDeg").get<std::vector<double>>();
        const double distance = input.at("distanceKm");
        int dataType = 0;
        if (type == "sound") {
            dataType = SOUND;
        } else if (type == "bathy") {
            dataType = BATHYMETRY;
        } else if (type == "sss") {
            dataType = SEDIMENT_SOUND;
        } else if (type == "alpha") {
            dataType = SEDIMENT_ALPHA;
        } else if (type == "density") {
            dataType = SEDIMENT_DENSITY;
        } else {
            throw std::invalid_argument("未知原读取数据类型");
        }
        std::unique_ptr<Query::AcModelQuery> query;
        if (input.contains("pointCount")) {
            query = std::make_unique<Query::AcModelQuery>(
                dataType, source, path, longitude, latitude, directions.data(), directions.size(), distance,
                input.at("pointCount").get<int>()
            );
        } else {
            query = std::make_unique<Query::AcModelQuery>(
                dataType, source, path, longitude, latitude, directions.data(), directions.size(), distance
            );
        }
        if (type == "sound") {
            std::vector<std::vector<std::vector<double>>> data(
                query->m_L_Dir,
                std::vector<std::vector<double>>(query->m_pointsNum, std::vector<double>(query->m_LengthDep))
            );
            std::vector<std::vector<double*>> pointPointers(query->m_L_Dir, std::vector<double*>(query->m_pointsNum));
            std::vector<double**> directionPointers(query->m_L_Dir);
            for (int direction = 0; direction < query->m_L_Dir; ++direction) {
                for (int point = 0; point < query->m_pointsNum; ++point) {
                    pointPointers[direction][point] = data[direction][point].data();
                }
                directionPointers[direction] = pointPointers[direction].data();
            }
            query->m_AcModelQuery(directionPointers.data());
            RecordQuery(*query, directionPointers.data());
        } else if (type == "bathy") {
            std::vector<std::vector<double>> data(query->m_L_Dir, std::vector<double>(query->m_pointsNum));
            std::vector<double*> pointers;
            for (auto& direction : data) {
                pointers.push_back(direction.data());
            }
            query->m_AcModelQuery(pointers.data());
            RecordQuery(*query, pointers.data());
        } else {
            std::vector<std::vector<float>> data(query->m_L_Dir, std::vector<float>(query->m_pointsNum));
            std::vector<float*> pointers;
            for (auto& direction : data) {
                pointers.push_back(direction.data());
            }
            query->m_AcModelQuery(pointers.data());
            RecordQuery(*query, pointers.data());
        }
        auto positions = nlohmann::json::array();
        for (int direction = 0; direction < query->m_L_Dir; ++direction) {
            auto points = nlohmann::json::array();
            for (int point = 0; point < query->m_pointsNum; ++point) {
                const double pointDistance = query->m_DistVec[point];
                double lon = get_lng(latitude, longitude, pointDistance, directions[direction]);
                double lat = get_lat(latitude, longitude, pointDistance, directions[direction]);
                Query::changeLonLatSpan(
                    query->m_DataLimitMinLon, query->m_DataLimitMinLat, query->m_DataLimitMaxLon,
                    query->m_DataLimitMaxLat, lat, lon
                );
                points.push_back({{"longitude", lon}, {"latitude", lat}, {"distanceKm", pointDistance}});
            }
            positions.push_back(std::move(points));
        }
        const char* trace = std::getenv("DCP_ORIGINAL_TRACE");
        if (!trace) {
            throw std::runtime_error("缺少原读取记录路径");
        }
        std::ofstream output(trace, std::ios::app);
        output << nlohmann::json{{"kind", "positions"}, {"input", input}, {"positions", positions}}.dump() << '\n';
        if (!output) {
            throw std::runtime_error("原读取位置记录失败");
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "原读取参考失败：" << error.what() << '\n';
        return 1;
    }
}
