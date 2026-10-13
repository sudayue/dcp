#ifndef DCP_ACOUSTIC_ACOUSTIC_H
#define DCP_ACOUSTIC_ACOUSTIC_H

#include <functional>

#include "AcousticTypes.h"

namespace dcp::environment {
struct SoundSpeedSection;
struct ElevationSection;
struct BathymetrySection;
struct EnvironmentSection;
}  // namespace dcp::environment
namespace dcp::acoustic {
enum class SolverFailureCode
{
    kInvalidInput,
    kInputCapacityExceeded,
    kWorkCapacityExceeded,
    kCanceled,
    kNumericalError
};
struct SolverFailure
{
    SolverFailureCode code;
    std::string message;
};
/** @brief 本地执行预算；停止检查可从求解线程调用，必须线程安全，返回前所有线程退出。 */
struct SolverControl
{
    std::size_t maxThreads = 1;
    std::size_t maxWorkSize = 256 * 1024 * 1024;  ///< 单位：字节。
    std::function<bool()> shouldStop;
};
/** @brief 插件及本地测试使用的单断面求解；公共 SDK 通过 DCP 调用此能力。 */
class TlSolver final
{
public:
    /** @brief 接管输入并检查、转换、求解与后处理；失败不返回部分场，bad_alloc 传播到运行时边界。
     * @param input 自有物理输入，建议移动交付大数组；借用及工作线程均不越过本次调用。
     * @param control 独立调用预算，shouldStop 必须线程安全，抛异常视为求解失败。
     * @return 自有实际坐标、TL 与有效参数，或明确失败。 */
    static std::variant<SectionField, SolverFailure> Solve(SectionInput input, const SolverControl& control = {});
};

/** @brief 严格检查实际轴、有效参数、来源顺序与准备记录，不分配场数组。 */
std::optional<ResultFailure> CheckSectionResult(const SectionOutput& result, const SectionResultContract& expected);
/** @brief 借用已解码的成功物理值，与固定声源、求解设置、实际网格及准备记录精确比较。
 * @note data、minimum 和 displayThreshold 必须存在；不复制矩阵、不重算统计或规范化输入。
 * @return 一致时为 nullopt；不一致时返回明确失败，借用仅持续到返回。
 */
std::optional<ResultFailure> CheckSectionResult(
    const Source& source, const SolverSettings& effectiveSolver, const FieldResult& field,
    const PreparationRecord& preparation, const FieldResultContract& expected
);
/** @brief 消费已校验的单源结果；移动全部场数组，返回值独立拥有数据。 */
TlSection ComposeSection(double bearingDeg, SectionOutput result);
/** @brief 消费已校验的双源结果，配对实际轴及准备记录，复用发射 TL 缓冲原地求 dB 算术平均。 */
std::variant<TlSection, ResultFailure> ComposeSection(double bearingDeg, SectionOutput transmit, SectionOutput receive);
/** @brief 对自有环境值完成原声学物理准备，不读取文件或创建任务。
 * @param sound 读取后的深度主序声速；函数接管数组，不在返回后借用。
 * @param elevation 读取后的高程，按原规则转正水深。
 * @param parameters 已选物理标量、全部角色源深和显式材料；观测是否生效由调用者决定。
 * @param preparation 调用者交付的实际来源及业务告警，物理告警先于调用者告警。
 * @return 拥有完整物理输入、有效参数和准备记录，或原错误类型；失败不交付部分数据。
 */
std::variant<PreparedSection, PreparationFailure> PrepareSection(
    environment::SoundSpeedSection sound, environment::ElevationSection elevation,
    SectionPreparationParameters parameters, PreparationRecord preparation
);
/** @brief 接管原生正水深并复用同一物理准备规则；不重新读取、采样或默认填补。
 * @param bathymetry 已读取的正水深，单位米；仅取负一次适配既有高程入口，复用原数组。
 * @return 与对应负高程输入完全相同的结果；非法水深仍由既有准备规则拒绝。
 */
std::variant<PreparedSection, PreparationFailure> PrepareSection(
    environment::SoundSpeedSection sound, environment::BathymetrySection bathymetry,
    SectionPreparationParameters parameters, PreparationRecord preparation
);
/** @brief 接管完整原采样值，按原物理 JSON 的固定六位边界形成实际求解输入。
 * @note 来源缺测政策已在读取层执行，材料 NaN 默认由调用者唯一处理；不再次通用填补。
 */
std::variant<PreparedSection, PreparationFailure> PrepareSection(
    environment::EnvironmentSection environment, SectionPreparationParameters parameters, PreparationRecord preparation
);
/** @brief 接管已准备环境，在最终角色源深安装后形成原量化源和实际阵元，重建有效参数。
 * @param sourceArray 原角色配置；不能以 RX 已展开阵元替代 TX 原配置。
 * @note 不重新读取、复制或量化环境数组；隐式阵元在中心/间距量化之后按原式生成。
 */
std::variant<PreparedSection, PreparationFailure> PrepareSource(
    PreparedSection prepared, double sourceDepth, VerticalArrayParameters sourceArray
);
/** @brief 按已确认的无传播规格生成 70 层、160 dB 场；不分类角色、读取文件或调用算法。
 * @return 自有索引轴、场和选择参数，或维度/容量失败；bad_alloc 传播。
 */
std::variant<SectionField, InputFailure> MakeConstantField(NoPropagationSpec specification);
/** @brief 按原索引平均双源 dB 场，复用 TX 缓冲和 TX 网格；RX 不足的尾层取 160 dB。
 * @note 两场列数须一致，保持各索引的含义；不重采样或要求两角色原深度轴相同。
 */
std::variant<SectionField, ResultFailure> AverageFields(SectionField receive, SectionField transmit);
/** @brief 仅裁指定深度轴及矩阵前缀；0 层保留为空，不自行选择跨方向层数。
 * @note 显示阈值保留裁剪前原统计，非空最小 TL 按裁剪结果重算。
 */
std::variant<SectionField, ResultFailure> CropField(SectionField field, std::size_t selectedLayerCount);
/** @brief 原观测修正核，借用只持续到返回，成功为nullopt。 */
std::optional<PreparationFailure> ApplySoundSpeedObservation(
    environment::SoundSpeedSection& section, const SoundSpeedObservation& observation
);
}  // namespace dcp::acoustic

#endif  // DCP_ACOUSTIC_ACOUSTIC_H
