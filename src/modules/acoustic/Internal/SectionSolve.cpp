
#include "SectionSolve.h"

#include <algorithm>
#include <new>
#include <tuple>
#include <utility>

#include "Engine/Influence.h"
#include "Engine/Interpolation.h"
#include "Engine/SoundSpeed.h"
#include "Engine/Trace.h"
#include "Engine/VerticalArray.h"

namespace dcp::acoustic {
namespace {
/** @brief 线程启动或调用异常时先停止并加入已启动线程；正常加入后不改变求解停止状态。 */
class WorkerJoiner final
{
public:
    WorkerJoiner(std::vector<std::thread>& workers, std::atomic<bool>& abort) noexcept
        : m_workers(workers)
        , m_abort(abort)
    {
    }
    WorkerJoiner(const WorkerJoiner&) = delete;
    WorkerJoiner& operator=(const WorkerJoiner&) = delete;

    ~WorkerJoiner()
    {
        if (std::any_of(m_workers.begin(), m_workers.end(), [](const auto& worker) { return worker.joinable(); })) {
            m_abort.store(true);
            Join();
        }
    }

    void Join()
    {
        for (auto& worker : m_workers) {
            if (worker.joinable()) {
                worker.join();
            }
        }
    }

private:
    std::vector<std::thread>& m_workers;
    std::atomic<bool>& m_abort;
};
}  // namespace

SectionSolve::SectionSolve(SectionInput input, const SolverControl& control) noexcept
    : m_input(std::move(input))
    , m_control(control)
{
}

std::variant<SectionField, SolverFailure> SectionSolve::Run()
{
    try {
        if (m_control.maxThreads == 0 || m_control.maxThreads > 8 || m_control.maxWorkBytes == 0) {
            return SolverFailure{SolverFailureCode::kInvalidInput, "线程或工作内存预算无效"};
        }
        if (m_control.shouldStop && m_control.shouldStop()) {
            throw engine::SolverCanceled{};
        }
        if (const auto failure = PrepareInput()) {
            return *failure;
        }
        m_capacityCode = SolverFailureCode::kWorkCapacityExceeded;
        if (const auto failure = AccumulatePressure()) {
            return *failure;
        }
        return FinishField();
    } catch (const CapacityExceeded& failure) {
        if (failure.code == SolverFailureCode::kInputCapacityExceeded) {
            return SolverFailure{failure.code, "输入与原核转换存储超过求解工作内存预算"};
        }
        return SolverFailure{failure.code, "声压与 TL 后处理存储超过求解工作内存预算"};
    } catch (const engine::SolverCanceled&) {
        return SolverFailure{SolverFailureCode::kCanceled, "本地求解在停止检查点结束"};
    } catch (const std::bad_alloc&) {
        throw;
    } catch (const std::exception& failure) {
        return SolverFailure{SolverFailureCode::kNumericalError, std::string("声场求解失败：") + failure.what()};
    } catch (...) {
        return SolverFailure{SolverFailureCode::kNumericalError, "声场求解或停止检查抛出未知异常"};
    }
}

std::optional<SolverFailure> SectionSolve::AccumulatePressure()
{
    auto& state = *m_engine;
    auto& params = state.parameters;
    m_cells = static_cast<std::size_t>(state.positions.nRr) * state.positions.nRzPerRange;
    m_sourceCells = m_cells * static_cast<std::size_t>(state.positions.nSz);
    m_tasks = static_cast<std::size_t>(engine::GetNumJobs(params.pos, params.angles));
    m_threadCount = std::min(m_control.maxThreads, m_tasks);
    const auto pressureBytes = ArrayBytes(m_sourceCells, sizeof(std::complex<float>));
    RequirePeak(AddBytes(
        ArrayBytes(m_threadCount, sizeof(std::vector<std::complex<float>>)), ArrayBytes(m_threadCount, pressureBytes)
    ));
    params.shouldStop = [this] { return m_abort.load() || (m_control.shouldStop && m_control.shouldStop()); };
    m_fields.resize(m_threadCount);
    for (auto& field : m_fields) {
        field.resize(m_sourceCells);
    }
    const auto run = [this, &params](std::size_t threadIndex) {
        try {
            for (std::size_t taskIndex = threadIndex; taskIndex < m_tasks; taskIndex += m_threadCount) {
                if (params.shouldStop()) {
                    throw engine::SolverCanceled{};
                }
                engine::RayID ray{};
                if (engine::GetJobIndex(ray, static_cast<int>(taskIndex), params.pos, params.angles)) {
                    engine::RayTrace(ray, m_fields[threadIndex].data(), params).Accumulate();
                }
            }
        } catch (const std::bad_alloc&) {
            std::lock_guard<std::mutex> lock(m_failureMutex);
            if (!m_allocationFailure) {
                m_allocationFailure = std::current_exception();
            }
            m_abort.store(true);
        } catch (...) {
            std::lock_guard<std::mutex> lock(m_failureMutex);
            if (!m_failure) {
                m_failure = std::current_exception();
            }
            m_abort.store(true);
        }
    };
    // 当前 libstdc++ 实测的启动 payload 由调用值元组及派发头组成；额外两个指针覆盖头与对齐。
    // 这是经运行库核对的保守上界，不是标准规定的布局或 RSS；升级运行库须重新验证。
    const auto threadStartBytes =
        AddBytes(sizeof(std::tuple<decltype(run), std::size_t>), ArrayBytes(2, sizeof(void*)));
    m_threadStartBytes = ArrayBytes(m_threadCount - 1, threadStartBytes);
    RequirePeak(ArrayBytes(m_threadCount - 1, sizeof(std::thread)));
    m_workers.reserve(m_threadCount - 1);
    WorkerJoiner joiner(m_workers, m_abort);
    std::exception_ptr launchFailure;
    try {
        for (std::size_t index = 1; index < m_threadCount; ++index) {
            m_workers.emplace_back(run, index);
        }
    } catch (...) {
        launchFailure = std::current_exception();
        m_abort.store(true);
    }
    if (!launchFailure) {
        run(0);
    }
    joiner.Join();
    m_threadStartBytes = 0;
    // 分配失败必须到达运行时异常边界，不能被更早的普通取消或回调异常覆盖。
    if (m_allocationFailure) {
        std::rethrow_exception(m_allocationFailure);
    }
    if (launchFailure) {
        std::rethrow_exception(launchFailure);
    }
    if (m_failure) {
        std::rethrow_exception(m_failure);
    }
    return std::nullopt;
}

SectionField SectionSolve::FinishField()
{
    auto& state = *m_engine;
    auto& params = state.parameters;
    auto& fields = m_fields;
    const auto cells = m_cells;
    const auto sourceCells = m_sourceCells;
    const auto threads = m_threadCount;
    auto& output = m_output;
    output.pressure = std::move(fields[0]);
    for (std::size_t index = 1; index < threads; ++index) {
        for (std::size_t cell = 0; cell < sourceCells; ++cell) {
            output.pressure[cell] += fields[index][cell];
        }
    }
    for (int source = 0; source < params.pos->nSz; ++source) {
        int rangeSegment = 0;
        int depthSegment = 0;
        engine::SSPOutput sound{};
        engine::EvaluateSSP(
            engine::Vector2d(0.0, params.pos->sz[source]), depthSegment, rangeSegment, *params.ssp, sound
        );
        engine::ScalePressure(
            params.angles->dalpha, sound.c.real(), params.pos->rr,
            output.pressure.data() + static_cast<std::size_t>(source) * cells, params.pos->nRz, params.pos->nRr,
            params.freqinfo->freq, params.beam
        );
    }
    if (params.txVerticalArray.enable) {
        const auto elements = static_cast<std::size_t>(params.pos->nSz);
        const auto depthsBytes = ArrayBytes(elements, sizeof(double));
        const auto elementsBytes = ArrayBytes(elements, sizeof(engine::TxArrayElement));
        const auto arrayBytes = ArrayBytes(cells, sizeof(std::complex<float>));
        // 参考声速只借用临时深度；权重生成时深度与阵元并存，合成时阵元与场并存。
        RequirePeak(AddBytes(elementsBytes, std::max(depthsBytes, arrayBytes)));
    }
    engine::CombineTxVerticalArrayPressure(params, output);
    if (params.shouldStop()) {
        throw engine::SolverCanceled{};
    }
    if (params.txVerticalArray.enable) {
        m_pressure = std::move(output.arrayPressure);
    } else {
        m_pressure = std::move(output.pressure);
    }
    ConvertTransmissionLoss();
    auto& result = state.result;
    RequirePeak(ArrayBytes(static_cast<std::size_t>(state.positions.nRr), sizeof(double)));
    result.rangeM.assign(state.positions.rr.data(), state.positions.rr.data() + state.positions.nRr);
    RequirePeak(ArrayBytes(static_cast<std::size_t>(state.positions.nRz), sizeof(double)));
    result.depthM.assign(state.positions.rz.data(), state.positions.rz.data() + state.positions.nRz);
    return std::move(result);
}
}  // namespace dcp::acoustic
