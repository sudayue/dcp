/**
 * @file PluginAvailabilityView.h
 * @brief Master 插件可用性应用接口
 */

#ifndef DCP_MASTER_APPLICATION_PLUGIN_PLUGIN_AVAILABILITY_VIEW_H
#define DCP_MASTER_APPLICATION_PLUGIN_PLUGIN_AVAILABILITY_VIEW_H

#include <string>
#include <vector>

namespace dcp {

/** @brief 算法当前可用性 */
struct AlgorithmAvailability
{
    std::string name;
    int workerCount = 0;
};

/**
 * @class PluginAvailabilityView
 * @brief 查询所有活动插件提供的算法
 */
class PluginAvailabilityView
{
public:
    virtual ~PluginAvailabilityView() = default;

    /**
     * @brief 列出当前活动插件提供的算法
     * @return 算法名称及其可用 Worker 数
     */
    virtual std::vector<AlgorithmAvailability> ListAlgorithms() const = 0;
};

}  // namespace dcp

#endif  // DCP_MASTER_APPLICATION_PLUGIN_PLUGIN_AVAILABILITY_VIEW_H
