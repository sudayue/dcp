#include "bisection_arrivals.h"

#include "arr.h"
#include "trace.h"
#include "util.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstring>
#include <iostream>
#include <limits>
#include <utility>
#include <vector>

namespace {

constexpr int kMaxBisectionIterations = 12;             // 二分法迭代次数 
constexpr int kFineSubdivisions = 24;                   // 精细分段数 96 -> 24
constexpr double kAngleToleranceRad = 1.0e-9;           // 角度计算容差
constexpr double kDuplicateAngleToleranceRad = 1.0e-8;  // 角度容差
constexpr double kReceiverDepthTolerance = 0.1;         // 接收器深度误差容差
constexpr double kLocalMinimumSearchDepth = 500.0;      // 搜索深度范围

struct RayAtRange {
    bool valid = false;
    double depth = 0.0;
    int topBounces = -1;
    int bottomBounces = -1;
};

struct TracedRay {
    bool valid = false;
    RayID id{};
    int steps = 0;
    std::vector<Ray2DPoint> points;
};

struct AngleBracket {
    double leftAngle = 0.0;
    double rightAngle = 0.0;
    RayAtRange leftSample;
    RayAtRange rightSample;
};

struct AngleSolution {
    double angle = 0.0;
    RayAtRange sample;
};

enum class ArrivalResult {
    Added,
    InvalidRay,
    DegenerateQ,
    OutsideBeam,
    NoReceiverSegment
};

double signed_depth_error(const RayAtRange &sample, double receiverDepth)
{
    return sample.depth - receiverDepth;
}

bool same_ray_family(const RayAtRange &a, const RayAtRange &b)
{
    return a.valid && b.valid &&
           a.topBounces == b.topBounces &&
           a.bottomBounces == b.bottomBounces;
}

bool brackets_receiver(const RayAtRange &a, const RayAtRange &b, double receiverDepth)
{
    if (!same_ray_family(a, b)) {
        return false;
    }

    const double fa = signed_depth_error(a, receiverDepth);
    const double fb = signed_depth_error(b, receiverDepth);
    return std::abs(fa) <= kReceiverDepthTolerance ||
           std::abs(fb) <= kReceiverDepthTolerance ||
           (fa < 0.0 && fb > 0.0) ||
           (fa > 0.0 && fb < 0.0);
}

TracedRay trace_angle(const parameters &params, int sourceIndex, double angleRad)
{
    TracedRay result;
    result.points.resize(MaxN);
    result.id.iSz = sourceIndex;
    result.id.iFreq = 0;
    result.id.iAlpha = -1;
    result.id.alpha = angleRad;
    result.id.SrcDeclAngle = RadDeg * angleRad;
    result.id.SrcAzimAngle = NAN;

    RayMainMode(result.id, result.points.data(), result.steps, params);
    result.valid = result.steps > 1;
    if (result.steps > 0 && result.steps < static_cast<int>(result.points.size())) {
        result.points.resize(result.steps);
    }
    return result;
}

RayAtRange sample_ray_at_range(const TracedRay &ray, double receiverRange)
{
    RayAtRange out;
    if (!ray.valid || ray.points.size() < 2) {
        return out;
    }

    for (int i = 0; i + 1 < ray.steps; ++i) {
        const auto &a = ray.points[i];
        const auto &b = ray.points[i + 1];
        const double rA = a.x.x();
        const double rB = b.x.x();

        if (!((rA <= receiverRange && receiverRange <= rB) ||
              (rB <= receiverRange && receiverRange <= rA))) {
            continue;
        }

        const double dr = rB - rA;
        if (std::abs(dr) < 1.0e-12) {
            continue;
        }

        const double w = (receiverRange - rA) / dr;
        out.valid = true;
        out.depth = a.x.y() + w * (b.x.y() - a.x.y());
        out.topBounces = a.NumTopBnc;
        out.bottomBounces = a.NumBotBnc;
        return out;
    }

    return out;
}

RayAtRange sample_ray_points_at_range(
    const Ray2DPoint *points,
    int steps,
    double receiverRange)
{
    RayAtRange out;
    if (!points || steps < 2) {
        return out;
    }

    for (int i = 0; i + 1 < steps; ++i) {
        const auto &a = points[i];
        const auto &b = points[i + 1];
        const double rA = a.x.x();
        const double rB = b.x.x();

        if (!((rA <= receiverRange && receiverRange <= rB) ||
              (rB <= receiverRange && receiverRange <= rA))) {
            continue;
        }

        const double dr = rB - rA;
        if (std::abs(dr) < 1.0e-12) {
            continue;
        }

        const double w = (receiverRange - rA) / dr;
        out.valid = true;
        out.depth = a.x.y() + w * (b.x.y() - a.x.y());
        out.topBounces = a.NumTopBnc;
        out.bottomBounces = a.NumBotBnc;
        return out;
    }
    return out;
}

RayAtRange trace_and_sample(
    const parameters &params,
    int sourceIndex,
    double angle,
    double receiverRange)
{
    static thread_local std::vector<Ray2DPoint> scratch(MaxN);
    RayID id{};
    id.iSz = sourceIndex;
    id.iFreq = 0;
    id.iAlpha = -1;
    id.alpha = angle;
    id.SrcDeclAngle = RadDeg * angle;
    id.SrcAzimAngle = NAN;

    int steps = 0;
    RayMainMode(id, scratch.data(), steps, params);
    return sample_ray_points_at_range(scratch.data(), steps, receiverRange);
}

void append_unique_bracket(std::vector<AngleBracket> &brackets, const AngleBracket &candidate)
{
    if (candidate.rightAngle < candidate.leftAngle) {
        return;
    }

    for (const auto &existing : brackets) {
        if (std::abs(existing.leftAngle - candidate.leftAngle) < kAngleToleranceRad &&
            std::abs(existing.rightAngle - candidate.rightAngle) < kAngleToleranceRad &&
            existing.leftSample.topBounces == candidate.leftSample.topBounces &&
            existing.leftSample.bottomBounces == candidate.leftSample.bottomBounces) {
            return;
        }
    }
    brackets.push_back(candidate);
}

void append_unique_solution(std::vector<AngleSolution> &solutions, const AngleSolution &candidate)
{
    if (!candidate.sample.valid) {
        return;
    }

    for (const auto &existing : solutions) {
        if (std::abs(existing.angle - candidate.angle) < kDuplicateAngleToleranceRad &&
            existing.sample.topBounces == candidate.sample.topBounces &&
            existing.sample.bottomBounces == candidate.sample.bottomBounces) {
            return;
        }
    }
    solutions.push_back(candidate);
}

std::vector<int> find_local_minima(
    const std::vector<RayAtRange> &samples,
    double receiverDepth)
{
    std::vector<int> minima;
    for (int i = 1; i + 1 < static_cast<int>(samples.size()); ++i) {
        if (!samples[i - 1].valid || !samples[i].valid || !samples[i + 1].valid) {
            continue;
        }

        const double center = std::abs(samples[i].depth - receiverDepth);
        const double left = std::abs(samples[i - 1].depth - receiverDepth);
        const double right = std::abs(samples[i + 1].depth - receiverDepth);
        if (center < kLocalMinimumSearchDepth && center < left && center < right) {
            minima.push_back(i);
        }
    }
    return minima;
}

void scan_angle_interval(
    const parameters &params,
    int sourceIndex,
    double receiverRange,
    double receiverDepth,
    double lowerAngle,
    double upperAngle,
    int subdivisions,
    std::vector<AngleBracket> &brackets,
    std::vector<AngleSolution> &solutions)
{
    if (subdivisions < 1 || upperAngle <= lowerAngle) {
        return;
    }

    const double step = (upperAngle - lowerAngle) / subdivisions;
    double previousAngle = lowerAngle;
    RayAtRange previous = trace_and_sample(params, sourceIndex, previousAngle, receiverRange);

    if (previous.valid &&
        std::abs(signed_depth_error(previous, receiverDepth)) <= kReceiverDepthTolerance) {
        append_unique_solution(solutions, {previousAngle, previous});
    }

    for (int i = 1; i <= subdivisions; ++i) {
        const double currentAngle = (i == subdivisions) ? upperAngle : lowerAngle + i * step;
        RayAtRange current = trace_and_sample(params, sourceIndex, currentAngle, receiverRange);

        if (current.valid &&
            std::abs(signed_depth_error(current, receiverDepth)) <= kReceiverDepthTolerance) {
            append_unique_solution(solutions, {currentAngle, current});
        }

        if (brackets_receiver(previous, current, receiverDepth)) {
            append_unique_bracket(brackets, {
                previousAngle, currentAngle, previous, current
            });
        }

        previousAngle = currentAngle;
        previous = current;
    }
}

bool refine_bracket(
    const parameters &params,
    int sourceIndex,
    double receiverRange,
    double receiverDepth,
    AngleBracket bracket,
    AngleSolution &solution)
{
    double leftAngle = bracket.leftAngle;
    double rightAngle = bracket.rightAngle;
    RayAtRange left = bracket.leftSample;
    RayAtRange right = bracket.rightSample;

    if (!brackets_receiver(left, right, receiverDepth)) {
        return false;
    }

    if (std::abs(signed_depth_error(left, receiverDepth)) <= kReceiverDepthTolerance) {
        solution = {leftAngle, left};
        return true;
    }
    if (std::abs(signed_depth_error(right, receiverDepth)) <= kReceiverDepthTolerance) {
        solution = {rightAngle, right};
        return true;
    }

    for (int iter = 0; iter < kMaxBisectionIterations; ++iter) {
        const double midAngle = 0.5 * (leftAngle + rightAngle);
        RayAtRange mid = trace_and_sample(params, sourceIndex, midAngle, receiverRange);
        if (!mid.valid) {
            return false;
        }

        const double midError = signed_depth_error(mid, receiverDepth);
        if (std::abs(midError) <= kReceiverDepthTolerance) {
            solution = {midAngle, mid};
            return true;
        }

        if (same_ray_family(left, mid) &&
            brackets_receiver(left, mid, receiverDepth)) {
            rightAngle = midAngle;
            right = mid;
        } else if (same_ray_family(mid, right) &&
                   brackets_receiver(mid, right, receiverDepth)) {
            leftAngle = midAngle;
            left = mid;
        } else {
            return false;
        }

        if (std::abs(rightAngle - leftAngle) < kAngleToleranceRad) {
            const double preciseAngle = 0.5 * (leftAngle + rightAngle);
            RayAtRange precise = trace_and_sample(params, sourceIndex, preciseAngle, receiverRange);
            if (!precise.valid) {
                return false;
            }
            solution = {preciseAngle, precise};
            return true;
        }
    }

    const double preciseAngle = 0.5 * (leftAngle + rightAngle);
    RayAtRange precise = trace_and_sample(params, sourceIndex, preciseAngle, receiverRange);
    if (!precise.valid) {
        return false;
    }
    solution = {preciseAngle, precise};
    return true;
}

std::vector<AngleSolution> find_eigen_angles(
    const parameters &params,
    int sourceIndex,
    double receiverRange,
    double receiverDepth,
    const std::vector<RayAtRange> &coarseSamples)
{
    const AnglesStructure *angles = params.Angles;
    std::vector<AngleBracket> brackets;
    std::vector<AngleSolution> solutions;

    for (int ia = 0; ia < angles->Nalpha; ++ia) {
        const auto &sample = coarseSamples[ia];
        if (sample.valid &&
            std::abs(signed_depth_error(sample, receiverDepth)) <= kReceiverDepthTolerance) {
            append_unique_solution(solutions, {angles->alpha(ia), sample});
        }
    }

    for (int ia = 0; ia + 1 < angles->Nalpha; ++ia) {
        if (brackets_receiver(coarseSamples[ia], coarseSamples[ia + 1], receiverDepth)) {
            append_unique_bracket(brackets, {
                angles->alpha(ia), angles->alpha(ia + 1),
                coarseSamples[ia], coarseSamples[ia + 1]
            });
        }
    }

    // The Fortran implementation searches around local minima of
    // |ray depth - receiver depth| and scans the coarse interval at a
    // much finer angular resolution. This catches tangent and multi-root
    // cases that do not appear as a simple coarse-grid sign change.
    const std::vector<int> minima = find_local_minima(coarseSamples, receiverDepth);
    for (int index : minima) {
        const int lower = std::max(0, index - 1);
        const int upper = std::min(angles->Nalpha - 1, index + 1);
        scan_angle_interval(
            params, sourceIndex, receiverRange, receiverDepth,
            angles->alpha(lower), angles->alpha(upper),
            kFineSubdivisions, brackets, solutions);
    }

    for (const auto &bracket : brackets) {
        AngleSolution solution;
        if (refine_bracket(
                params, sourceIndex, receiverRange, receiverDepth,
                bracket, solution)) {
            append_unique_solution(solutions, solution);
        }
    }

    std::sort(solutions.begin(), solutions.end(), [](const AngleSolution &a, const AngleSolution &b) {
        return a.angle < b.angle;
    });
    return solutions;
}

double fan_angle_width(const AnglesStructure *angles)
{
    if (!angles || angles->Nalpha < 2) {
        return 0.0;
    }
    return std::abs(
        (angles->alpha(angles->Nalpha - 1) - angles->alpha(0)) /
        static_cast<double>(angles->Nalpha - 1));
}

ArrivalResult add_arrival_from_ray(
    const parameters &params,
    bhc_output &output,
    const TracedRay &ray,
    double receiverRange,
    double receiverDepth,
    int receiverDepthIndex,
    int receiverRangeIndex,
    double angleWidth,
    bool commitArrival)
{
    if (!ray.valid || ray.points.size() < 2 || angleWidth <= 0.0) {
        return ArrivalResult::InvalidRay;
    }

    const double omega = 2.0 * pi * params.freqinfo->freq;
    const double ratio = (params.Beam->SourceType == Source_Mode::MODE_X_Line)
        ? 1.0
        : std::sqrt(std::abs(std::cos(ray.id.alpha)));
    const double q0 = ray.points.front().c / angleWidth;
    double phase = 0.0;
    double qOld = ray.points.front().q.x();

    for (int i = 1; i < ray.steps; ++i) {
        const auto &p0 = ray.points[i - 1];
        const auto &p1 = ray.points[i];
        const double rA = p0.x.x();
        const double rB = p1.x.x();

        const bool rangeBracketed =
            (rA <= receiverRange && receiverRange <= rB) ||
            (rB <= receiverRange && receiverRange <= rA);
        if (!rangeBracketed) {
            const double q = p0.q.x();
            if ((q <= 0.0 && qOld > 0.0) || (q >= 0.0 && qOld < 0.0)) {
                phase += pi / 2.0;
            }
            qOld = q;
            continue;
        }

        Vector2d segment = p1.x - p0.x;
        const double segmentLength = segment.norm();
        if (segmentLength < 1.0e-9) {
            continue;
        }

        Vector2d rayTangent = segment / segmentLength;
        Vector2d rayNormal(-rayTangent.y(), rayTangent.x());
        Vector2d receiver(receiverRange, receiverDepth);
        Vector2d rel = receiver - p0.x;
        const double s = rel.dot(rayTangent) / segmentLength;

        const double normalDistance = std::abs(rel.dot(rayNormal));
        const double q = p0.q.x() + s * (p1.q.x() - p0.q.x());
        if (std::abs(q) < 1.0e-12 || std::abs(q0) < 1.0e-12) {
            return ArrivalResult::DegenerateQ;
        }

        const double radius = std::abs(q / q0);
        if (normalDistance >= radius && normalDistance > kReceiverDepthTolerance) {
            return ArrivalResult::OutsideBeam;
        }
        const double weight = (radius > 0.0)
            ? std::max(0.0, (radius - normalDistance) / radius)
            : 0.0;

        std::complex<double> delay = p0.tau + s * (p1.tau - p0.tau);
        const double amplitude = ratio * std::sqrt(p1.c / std::abs(q)) * p1.Amp * weight;
        double phaseInt = p0.Phase + phase;
        if ((q <= 0.0 && qOld > 0.0) || (q >= 0.0 && qOld < 0.0)) {
            phaseInt += pi / 2.0;
        }

        const double rcvrDeclAngle = RadDeg * std::atan2(rayTangent.y(), rayTangent.x());
        if (commitArrival) {
            AddArr(receiverDepthIndex, receiverRangeIndex, amplitude, omega, phaseInt,
                   delay, ray.id, rcvrDeclAngle, NAN, p1.NumTopBnc, p1.NumBotBnc,
                   &output.arrInfo, params.Pos);
        }
        return ArrivalResult::Added;
    }

    return ArrivalResult::NoReceiverSegment;
}

bool trim_ray_at_receiver(
    TracedRay &ray,
    double receiverRange,
    double receiverDepth)
{
    if (!ray.valid || ray.steps < 2) {
        return false;
    }

    for (int i = 1; i < ray.steps; ++i) {
        const auto &p0 = ray.points[i - 1];
        const auto &p1 = ray.points[i];
        const double r0 = p0.x.x();
        const double r1 = p1.x.x();

        if (!((r0 <= receiverRange && receiverRange <= r1) ||
              (r1 <= receiverRange && receiverRange <= r0))) {
            continue;
        }

        Ray2DPoint endpoint = p1;
        endpoint.x.x() = receiverRange;
        endpoint.x.y() = receiverDepth;
        ray.points[i] = endpoint;
        ray.steps = i + 1;
        ray.points.resize(ray.steps);
        return true;
    }
    return false;
}

void append_unique_eigen_ray(std::vector<TracedRay> &rays, TracedRay ray)
{
    if (!ray.valid || ray.steps <= 1) {
        return;
    }

    const int topBounces = ray.points.back().NumTopBnc;
    const int bottomBounces = ray.points.back().NumBotBnc;
    for (const auto &existing : rays) {
        if (existing.id.iSz == ray.id.iSz &&
            std::abs(existing.id.alpha - ray.id.alpha) < kDuplicateAngleToleranceRad &&
            existing.points.back().NumTopBnc == topBounces &&
            existing.points.back().NumBotBnc == bottomBounces &&
            std::abs(existing.points.back().x.x() - ray.points.back().x.x()) < 1.0e-6 &&
            std::abs(existing.points.back().x.y() - ray.points.back().x.y()) < 1.0e-6) {
            return;
        }
    }
    rays.push_back(std::move(ray));
}

void store_eigen_rays(const std::vector<TracedRay> &rays, RayInfo &rayInfo)
{
    rayInfo.clear();
    if (rays.empty()) {
        return;
    }

    int totalPoints = 0;
    int maxPoints = 0;
    for (const auto &ray : rays) {
        if (!ray.valid || ray.steps <= 0) {
            continue;
        }
        totalPoints += ray.steps;
        maxPoints = std::max(maxPoints, ray.steps);
    }

    if (totalPoints <= 0) {
        return;
    }

    rayInfo.NRays = static_cast<int>(rays.size());
    rayInfo.RayPointCount = totalPoints;
    rayInfo.MaxPointsPerRay = maxPoints;
    rayInfo.rayResult = new RayResult[rayInfo.NRays];
    rayInfo.RayMem = new Ray2DPoint[totalPoints];

    int pointOffset = 0;
    for (int i = 0; i < rayInfo.NRays; ++i) {
        const auto &src = rays[i];
        RayResult &dst = rayInfo.rayResult[i];
        dst.SrcDeclAngle = src.id.SrcDeclAngle;
        dst.Nsteps = std::max(0, src.steps);
        dst.Ray = (dst.Nsteps > 0) ? rayInfo.RayMem + pointOffset : nullptr;

        if (dst.Nsteps > 0) {
            std::memcpy(dst.Ray, src.points.data(), sizeof(Ray2DPoint) * dst.Nsteps);
            pointOffset += dst.Nsteps;
        }
    }
}

} // namespace

void RunBisectionArrivals(const parameters &params, bhc_output &output)
{
    const Position *pos = params.Pos;
    const AnglesStructure *angles = params.Angles;
    const bool writeArrivals =
        params.Beam->RunType == Run_Mode::MODE_A_Arrivals ||
        params.Beam->RunType == Run_Mode::MODE_EA_EigenRay_Arrivals;
    const bool writeEigenRays =
        params.Beam->RunType == Run_Mode::MODE_E_EigenRay ||
        params.Beam->RunType == Run_Mode::MODE_EA_EigenRay_Arrivals;
    std::vector<TracedRay> eigenRays;

    if (!pos || !angles || angles->Nalpha < 2) {
        return;
    }

    const double angleWidth = fan_angle_width(angles);
    int totalSolutions = 0;
    int storedArrivals = 0;
    int degenerateQ = 0;
    int outsideBeam = 0;
    int noReceiverSegment = 0;

    for (int isz = 0; isz < pos->NSz; ++isz) {
        for (int ir = 0; ir < pos->NRr; ++ir) {
            const double receiverRange = pos->Rr(ir);
            std::vector<RayAtRange> coarseSamples(angles->Nalpha);

            for (int ia = 0; ia < angles->Nalpha; ++ia) {
                coarseSamples[ia] = trace_and_sample(
                    params, isz, angles->alpha(ia), receiverRange);
            }

            for (int iz = 0; iz < pos->NRz_per_range; ++iz) {
                const double receiverDepth = pos->Rz(iz);
                const std::vector<AngleSolution> solutions = find_eigen_angles(
                    params, isz, receiverRange, receiverDepth, coarseSamples);
                totalSolutions += static_cast<int>(solutions.size());

                for (const auto &solution : solutions) {
                    TracedRay preciseRay = trace_angle(params, isz, solution.angle);
                    if (!preciseRay.valid) {
                        continue;
                    }

                    ArrivalResult arrivalResult = ArrivalResult::InvalidRay;
                    if (writeArrivals || writeEigenRays) {
                        arrivalResult = add_arrival_from_ray(
                            params, output, preciseRay,
                            receiverRange, receiverDepth, iz, ir, angleWidth,
                            writeArrivals);
                    }
                    if (writeArrivals) {
                        if (arrivalResult == ArrivalResult::Added) {
                            ++storedArrivals;
                        } else if (arrivalResult == ArrivalResult::DegenerateQ) {
                            ++degenerateQ;
                        } else if (arrivalResult == ArrivalResult::OutsideBeam) {
                            ++outsideBeam;
                        } else if (arrivalResult == ArrivalResult::NoReceiverSegment) {
                            ++noReceiverSegment;
                        }
                    }
                    if (writeEigenRays && arrivalResult == ArrivalResult::Added) {
                        if (trim_ray_at_receiver(
                                preciseRay, receiverRange, receiverDepth)) {
                            append_unique_eigen_ray(eigenRays, std::move(preciseRay));
                        }
                    }
                }
            }
        }
    }

    if (writeArrivals) {
        PostProcessArrivals(params, &output.arrInfo);
    }
    if (writeEigenRays) {
        if (!output.eigenInfo.eigenRayInfo) {
            output.eigenInfo.eigenRayInfo = new RayInfo();
        }
        store_eigen_rays(eigenRays, *output.eigenInfo.eigenRayInfo);
        output.eigenInfo.neigen = output.eigenInfo.eigenRayInfo->NRays;
    }

    // std::cout << "Bisection search: " << totalSolutions << " eigen-angle solutions";
    // if (writeArrivals) {
    //     int finalArrivals = 0;
    //     for (int i = 0; i < output.arrInfo.NArr.size(); ++i) {
    //         finalArrivals += output.arrInfo.NArr(i);
    //     }
    //     std::cout << ", " << storedArrivals << " arrival contributions"
    //               << ", " << finalArrivals << " merged arrivals"
    //               << " (degenerate q: " << degenerateQ
    //               << ", outside beam: " << outsideBeam
    //               << ", no receiver segment: " << noReceiverSegment << ")";
    // }
    // std::cout << std::endl;
}
