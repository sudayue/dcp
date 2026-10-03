#ifndef DCP_ACOUSTIC_SECTION_SOLVE_H
#define DCP_ACOUSTIC_SECTION_SOLVE_H

#include <atomic>
#include <complex>
#include <exception>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <variant>
#include <vector>

#include "Engine/EngineParameters.h"
#include "acoustic/InputContract.h"
#include "acoustic/TlSolver.h"

namespace dcp::acoustic {
/** @brief 一次求解独占的输入、原核存储与执行生命周期；内部借用不越过 Run 返回。 */
class SectionSolve final
{
public:
    SectionSolve(SectionInput input, const SolverControl& control) noexcept;
    SectionSolve(const SectionSolve&) = delete;
    SectionSolve& operator=(const SectionSolve&) = delete;
    SectionSolve(SectionSolve&&) = delete;
    SectionSolve& operator=(SectionSolve&&) = delete;

    std::variant<SectionField, SolverFailure> Run();

private:
    /** @brief 输入预算通过后才构造原核值，所有参数指针只借用本存储内的稳定地址。 */
    struct EngineStorage
    {
        SectionField result;
        engine::FreqInfo frequency{};
        engine::Position positions{};
        engine::BeamStructure beam{};
        engine::SSPStructure soundSpeed{};
        engine::AnglesStructure angles{};
        engine::BdryType boundary{};
        engine::SrcBmPat sourcePattern{};
        engine::EngineParameters parameters{};

        EngineStorage()
        {
            parameters.freqinfo = &frequency;
            parameters.pos = &positions;
            parameters.beam = &beam;
            parameters.ssp = &soundSpeed;
            parameters.angles = &angles;
            parameters.bdry = &boundary;
            parameters.sbp = &sourcePattern;
        }
    };

    struct CapacityExceeded
    {
        SolverFailureCode code;
    };

    std::optional<SolverFailure> PrepareInput();
    std::optional<SolverFailure> AccumulatePressure();
    SectionField FinishField();
    void ConvertTransmissionLoss();
    void SmoothIntensity();
    double DisplayThreshold() const;

    std::size_t AddBytes(std::size_t first, std::size_t second) const;
    std::size_t ArrayBytes(std::size_t count, std::size_t valueBytes) const;
    std::size_t EigenBytes(std::size_t count, std::size_t valueBytes) const;
    std::size_t CurrentBytes() const;
    /** @brief 下次分配及仅在当前函数内存活的临时量，均在分配发生前计入工作峰值。 */
    void RequirePeak(std::size_t allocationBytes, std::size_t temporaryBytes = 0) const;

    SectionInput m_input;
    const SolverControl& m_control;
    std::optional<InputContract> m_contract;
    std::unique_ptr<EngineStorage> m_engine;
    SolverFailureCode m_capacityCode = SolverFailureCode::kInputCapacityExceeded;
    std::size_t m_cells = 0;
    std::size_t m_sourceCells = 0;
    std::size_t m_tasks = 0;
    std::size_t m_threadCount = 0;
    /** @brief 工作线程加入前同时存活的启动 payload 预留；线程运行库变化时须重新实测核对。 */
    std::size_t m_threadStartBytes = 0;
    std::atomic<bool> m_abort{false};
    std::vector<std::vector<std::complex<float>>> m_fields;
    std::mutex m_failureMutex;
    std::exception_ptr m_failure;
    std::exception_ptr m_allocationFailure;
    std::vector<std::thread> m_workers;
    engine::EngineOutput m_output;
    std::vector<std::complex<float>> m_pressure;
};
}  // namespace dcp::acoustic

#endif  // DCP_ACOUSTIC_SECTION_SOLVE_H
