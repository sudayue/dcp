#include "BellhopSolver.h"

#include <stdexcept>
#include <utility>

#include "FastAcoustic.h"
#include "ThreadPool.h"

namespace dcp::plugin {
BellhopSolver::BellhopSolver(std::size_t threads)
{
    if (threads < 1 || threads > 8) {
        throw std::invalid_argument("Bellhop 常驻池线程数必须为 1 至 8");
    }
    m_pool = std::make_unique<ThreadPool>(threads);
}

BellhopSolver::~BellhopSolver() = default;

prepared_field::FastAcousticResult BellhopSolver::Solve(
    const nlohmann::json& input, const PluginExecutionContext& context, std::size_t maxWorkBytes
)
{
    FastAcousticControl control;
    control.cancelRequested = context.stopRequested;
    control.deadline = context.deadline;
    control.maxWorkBytes = maxWorkBytes;
    auto solved = FastAcousticLocal(input, *m_pool, control);
    return {solved.NRz, solved.NRr, solved.NumThreads, std::move(solved.TLout)};
}

bool BellhopSolver::Drain(std::chrono::steady_clock::time_point deadline)
{
    return m_pool->CloseAndDrainUntil(deadline);
}
}  // namespace dcp::plugin