#include "SectionSolve.h"

// 工作存储核算属于求解实现；Eigen 的额外对齐申请按当前编译配置计入。
#include <limits>
#include <type_traits>

namespace dcp::acoustic {
std::size_t SectionSolve::AddBytes(std::size_t first, std::size_t second) const
{
    if (second > std::numeric_limits<std::size_t>::max() - first) {
        throw CapacityExceeded{m_capacityCode};
    }
    return first + second;
}

std::size_t SectionSolve::ArrayBytes(std::size_t count, std::size_t valueBytes) const
{
    if (valueBytes != 0 && count > std::numeric_limits<std::size_t>::max() / valueBytes) {
        throw CapacityExceeded{m_capacityCode};
    }
    return count * valueBytes;
}

std::size_t SectionSolve::EigenBytes(std::size_t count, std::size_t valueBytes) const
{
    const auto bytes = ArrayBytes(count, valueBytes);
    if (count != 0 && EIGEN_DEFAULT_ALIGN_BYTES != 0 && EIGEN_MALLOC_ALREADY_ALIGNED == 0) {
        // Eigen 3.3.8 的手工对齐路径向 malloc 多申请一个对齐单位，ASan 配置也可能使用此路径。
        return AddBytes(bytes, static_cast<std::size_t>(EIGEN_DEFAULT_ALIGN_BYTES));
    }
    return bytes;
}

std::size_t SectionSolve::CurrentBytes() const
{
    std::size_t bytes = AddBytes(sizeof(SectionSolve), m_threadStartSize);
    const auto addVector = [&](const auto& values) {
        bytes = AddBytes(bytes, ArrayBytes(values.capacity(), sizeof(*values.data())));
    };
    const auto addEigen = [&](const auto& values) {
        using Scalar = typename std::decay_t<decltype(values)>::Scalar;
        bytes = AddBytes(bytes, EigenBytes(static_cast<std::size_t>(values.size()), sizeof(Scalar)));
    };
    const auto& medium = m_input.medium;
    addVector(medium.soundSpeed.range);
    addVector(medium.soundSpeed.depth);
    addVector(medium.soundSpeed.speed);
    addVector(medium.bathymetry.range);
    addVector(medium.bathymetry.waterDepth);
    addVector(medium.bottomRange);
    addVector(medium.bottomMaterials);
    addVector(m_input.solver.verticalArray.actual.elementDepths);
    addVector(m_fields);
    for (const auto& field : m_fields) {
        addVector(field);
    }
    addVector(m_workers);
    addVector(m_output.pressure);
    addVector(m_output.arrayPressure);
    addVector(m_output.arrayElements);
    addVector(m_pressure);
    if (!m_engine) {
        return bytes;
    }
    bytes = AddBytes(bytes, sizeof(EngineStorage));
    const auto& state = *m_engine;
    addVector(state.result.range);
    addVector(state.result.depth);
    addVector(state.result.tl);
    addVector(state.result.effectiveParameters.verticalArray.actual.elementDepths);
    addVector(state.parameters.txVerticalArray.actual.elementDepths);
    addEigen(state.frequency.freqvec);
    addEigen(state.frequency.weights);
    addEigen(state.positions.sz);
    addEigen(state.positions.rr);
    addEigen(state.positions.rz);
    addEigen(state.positions.theta);
    addEigen(state.angles.alpha);
    addEigen(state.sourcePattern.theta);
    addEigen(state.sourcePattern.pat);
    addEigen(state.parameters.top);
    addEigen(state.parameters.bot);
    addEigen(state.parameters.reflectionCoef.rTop);
    addEigen(state.parameters.reflectionCoef.rBot);
    const auto& sound = state.soundSpeed;
    addEigen(sound.z);
    addEigen(sound.rho);
    addEigen(sound.c);
    addEigen(sound.cz);
    addEigen(sound.n2);
    addEigen(sound.n2z);
    addEigen(sound.cSpline);
    addEigen(sound.cCoef);
    addEigen(sound.csWork);
    addEigen(sound.cMat);
    addEigen(sound.czMat);
    addEigen(sound.seg.r);
    addEigen(sound.seg.x);
    addEigen(sound.seg.y);
    addEigen(sound.seg.z);
    addEigen(sound.alphaR);
    addEigen(sound.alphaI);
    addEigen(sound.betaR);
    addEigen(sound.betaI);
    addVector(sound.cMat3);
    addVector(sound.czMat3);
    for (const auto& matrix : sound.cMat3) {
        addEigen(matrix);
    }
    for (const auto& matrix : sound.czMat3) {
        addEigen(matrix);
    }
    return bytes;
}

void SectionSolve::RequirePeak(std::size_t allocationBytes, std::size_t temporaryBytes) const
{
    const auto peak = AddBytes(CurrentBytes(), AddBytes(allocationBytes, temporaryBytes));
    if (peak > m_control.maxWorkSize) {
        throw CapacityExceeded{m_capacityCode};
    }
}
}  // namespace dcp::acoustic
