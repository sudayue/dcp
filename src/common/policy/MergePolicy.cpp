/**
 * @file MergePolicy.cpp
 * @brief 框架内置分片聚合策略实现
 */

#include "policy/MergePolicy.h"

#include <nlohmann/json.hpp>

namespace dcp {

bool ResultMerger::Merge(MergePolicy policy,
                         const std::vector<std::string>& shardResults,
                         std::string& merged) {
    if (shardResults.empty()) return false;

    switch (policy) {
        case MergePolicy::CONCAT:
            return MergeConcat(shardResults, merged);
        case MergePolicy::JSON_ARRAY:
            return MergeJsonArray(shardResults, merged);
        case MergePolicy::JSON_MERGE:
            return MergeJsonDeep(shardResults, merged);
        case MergePolicy::NONE:
            return false;
    }
    return false;
}

bool ResultMerger::MergeConcat(const std::vector<std::string>& results,
                               std::string& merged) {
    merged.clear();
    for (const auto& r : results) {
        merged += r;
    }
    return true;
}

bool ResultMerger::MergeJsonArray(const std::vector<std::string>& results,
                                  std::string& merged) {
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& r : results) {
        auto parsed = nlohmann::json::parse(r, nullptr, false);
        if (!parsed.is_discarded()) {
            arr.push_back(std::move(parsed));
        }
    }
    merged = arr.dump(2);
    return true;
}

bool ResultMerger::MergeJsonDeep(const std::vector<std::string>& results,
                                 std::string& merged) {
    nlohmann::json base = nlohmann::json::object();
    for (const auto& r : results) {
        auto parsed = nlohmann::json::parse(r, nullptr, false);
        if (!parsed.is_discarded() && parsed.is_object()) {
            base.merge_patch(parsed);
        }
    }
    merged = base.dump(2);
    return true;
}

}  // namespace dcp
