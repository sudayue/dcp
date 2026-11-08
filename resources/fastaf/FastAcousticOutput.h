#ifndef DCP_FAST_ACOUSTIC_OUTPUT_H
#define DCP_FAST_ACOUSTIC_OUTPUT_H

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "AcousticResult.h"

class ThreadPool;
class bhc_interface;

/** @brief 同次求解的结果选择；不保存或重读物理网格。 */
struct FastAcousticResultSelection
{
    fast_acoustic_result::RunMode mode = fast_acoustic_result::RunMode::kCoherent;
    std::vector<fast_acoustic_result::ResultKind> parts{fast_acoustic_result::ResultKind::kTl};
};

/** @brief 本次输出的正文额度和同步检查点；借用仅持续到调用返回。 */
struct FastAcousticOutputOptions
{
    std::size_t maxResultBytes = fast_acoustic_result::kMaxResultBytes;
    std::function<void()> checkpoint;
};

/** @brief 本机工作项数和阶段耗时；工作项数不是线程池大小或瞬时CPU并发数。 */
struct FastAcousticRunStatistics
{
    std::uint32_t actualThreads = 0;
    double solveMs = 0;
    double encodeMs = 0;
    bool encodingStarted = false;
};

/** @brief 从请求读取模式与结果选择；frequencyCount为原核实际频率数，不解释物理网格。
 * @throws std::invalid_argument 选择为空、重复、未知或不适用于该模式。
 */
FastAcousticResultSelection SelectResultParts(const nlohmann::json& input, std::uint32_t frequencyCount);

/** @brief 一次求解并返回完整acoustic_cbor_v1正文；失败不交付部分正文。
 * @param input 已解析物理JSON，调用者保证NumThreads与借用池的配额匹配。
 * @param pool 借用到求解和编码完成，不关闭或缩放线程池。
 * @param options 同步检查期限、取消及本次正文额度；检查点不进入求解线程。
 * @param stats 每次重置并记录本机工作项数、求解/编码阶段；异常保留阶段耗时。
 */
std::string FastAcousticCbor(
    const nlohmann::json& input, ThreadPool& pool, const FastAcousticOutputOptions& options,
    FastAcousticRunStatistics& stats
);

/** @brief 从成功且仍存活的原核快照编码；selection来自同一请求，tl为该快照的TL后处理结果。
 * @note 正式入口、科学对照和性能探针共用本实现；不再次求解，不回解码自产正文。
 */
std::string EncodeFastAcousticCbor(
    const bhc_interface& execution, const FastAcousticResultSelection& selection, const std::vector<double>& tl,
    const FastAcousticOutputOptions& options
);

#endif
