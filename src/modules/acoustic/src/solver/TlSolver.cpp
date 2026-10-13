
#include <utility>

#include "SectionSolve.h"
#include "acoustic/Acoustic.h"

namespace dcp::acoustic {
std::variant<SectionField, SolverFailure> TlSolver::Solve(SectionInput input, const SolverControl& control)
{
    SectionSolve solve(std::move(input), control);
    return solve.Run();
}
}  // namespace dcp::acoustic
