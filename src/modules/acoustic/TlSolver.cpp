#include "TlSolver.h"

#include <algorithm>
#include <atomic>
#include <complex>
#include <exception>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#include "Internal/Engine/Influence.h"
#include "Internal/Engine/Interpolation.h"
#include "Internal/Engine/SoundSpeed.h"
#include "Internal/Engine/Trace.h"
#include "Internal/Engine/VerticalArray.h"
#include "Internal/FastAcousticInputState.h"
#include "Internal/TransmissionLoss.h"

namespace dcp::acoustic {
std::variant<SectionField, SolverFailure> TlSolver::Solve(SectionInput input, const SolverControl& control)
{
    try {
        if (control.maxThreads == 0 || control.maxThreads > 8 || control.maxWorkBytes == 0) {
            return SolverFailure{SolverFailureCode::kInvalidInput, "线程或工作内存预算无效"};
        }
        if (control.shouldStop && control.shouldStop()) {
            throw engine::SolverCanceled{};
        }
        auto checked = InputContract::Check(input);
        if (const auto* failure = std::get_if<InputFailure>(&checked)) {
            return SolverFailure{SolverFailureCode::kInvalidInput, failure->message};
        }
        const auto& contract = std::get<InputContract>(checked);
        if (contract.ownedInputBytes + contract.conversionBytes > control.maxWorkBytes) {
            return SolverFailure{
                SolverFailureCode::kInputCapacityExceeded, "输入、声速转换与参数对象超过求解工作内存预算"
            };
        }
        auto converted = FastAcousticInput::Prepare(input, contract);
        if (const auto* failure = std::get_if<SolverFailure>(&converted)) {
            return *failure;
        }
        auto& state = *std::get<FastAcousticInput>(converted).m_impl;
        auto& params = state.parameters;
        const auto cells = static_cast<std::size_t>(state.positions.nRr) * state.positions.nRzPerRange;
        const auto sourceCells = cells * static_cast<std::size_t>(state.positions.nSz);
        const auto tasks = static_cast<std::size_t>(engine::GetNumJobs(params.pos, params.angles));
        const auto threads = std::min(control.maxThreads, tasks);
        // 含各线程声压、合并声压、阵列场及高斯的两份 double 数组；分配前拒绝超预算。
        const auto pressureBytes = sizeof(std::complex<float>) * sourceCells;
        const auto fixedBytes = state.reservedInputBytes + cells * (3 * sizeof(double) + sizeof(std::complex<float>));
        if (fixedBytes > control.maxWorkBytes || pressureBytes > (control.maxWorkBytes - fixedBytes) / (threads + 1)) {
            return SolverFailure{
                SolverFailureCode::kWorkCapacityExceeded, "本断面、阵元与线程组合超过求解工作内存预算"
            };
        }
        std::atomic<bool> abort{false};
        params.shouldStop = [&] { return abort.load() || (control.shouldStop && control.shouldStop()); };
        std::vector<std::vector<std::complex<float>>> fields(threads);
        for (auto& field : fields) {
            field.resize(sourceCells);
        }
        std::mutex failureMutex;
        std::exception_ptr failure;
        const auto run = [&](std::size_t threadIndex) {
            try {
                for (std::size_t taskIndex = threadIndex; taskIndex < tasks; taskIndex += threads) {
                    if (params.shouldStop()) {
                        throw engine::SolverCanceled{};
                    }
                    engine::RayID ray{};
                    if (engine::GetJobIndex(ray, static_cast<int>(taskIndex), params.pos, params.angles)) {
                        engine::RayTrace(ray, fields[threadIndex].data(), params).Accumulate();
                    }
                }
            } catch (...) {
                std::lock_guard<std::mutex> lock(failureMutex);
                if (!failure) {
                    failure = std::current_exception();
                }
                abort.store(true);
            }
        };
        std::vector<std::thread> workers;
        workers.reserve(threads - 1);
        try {
            for (std::size_t index = 1; index < threads; ++index) {
                workers.emplace_back(run, index);
            }
            run(0);
        } catch (...) {
            abort.store(true);
            for (auto& worker : workers) {
                worker.join();
            }
            throw;
        }
        for (auto& worker : workers) {
            worker.join();
        }
        if (failure) {
            std::rethrow_exception(failure);
        }
        engine::EngineOutput output;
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
        engine::CombineTxVerticalArrayPressure(params, output);
        if (params.shouldStop()) {
            throw engine::SolverCanceled{};
        }
        std::vector<std::complex<float>> pressure;
        if (params.txVerticalArray.enable) {
            pressure = std::move(output.arrayPressure);
        } else {
            pressure = std::move(output.pressure);
        }
        auto tl =
            ConvertTransmissionLoss(pressure, state.positions.nRzPerRange, state.positions.nRr, state.angles.nalpha);
        auto result = std::move(state.result);
        result.rangeM.assign(state.positions.rr.data(), state.positions.rr.data() + state.positions.nRr);
        result.depthM.assign(state.positions.rz.data(), state.positions.rz.data() + state.positions.nRz);
        result.tlDb = std::move(tl.tlDb);
        result.minTlDb = tl.minTlDb;
        result.displayMinTlDb = tl.displayMinTlDb;
        return result;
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
}  // namespace dcp::acoustic
