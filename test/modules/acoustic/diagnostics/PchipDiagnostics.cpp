#include <algorithm>
#include <cmath>
#include <complex>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "Interpolation.h"
#include "Pchip.h"
#include "Trace.h"

namespace {
namespace engine = dcp::acoustic::engine;
using Complex = std::complex<double>;
constexpr double kRelativeTolerance = 1e-12;

struct Profile
{
    std::string name;
    std::vector<double> depth;
    std::vector<Complex> speed;
    bool linear = false;
};

std::vector<Profile> Profiles()
{
    std::vector<Profile> profiles{
        {"two_point_linear", {0.0, 3.0}, {{1500.0, 0.1}, {1506.0, 0.7}}, true},
        {"three_point_constant", {0.0, 1.0, 3.0}, {{1500.0, 0.25}, {1500.0, 0.25}, {1500.0, 0.25}}, true},
        {"four_point_linear", {0.0, 1.0, 3.0, 8.0}, {{1500.0, 3.0}, {1502.0, 2.9}, {1506.0, 2.7}, {1516.0, 2.2}}, true},
        {"monotone_uneven",
         {0.0, 1.0, 4.0, 9.0, 10.0},
         {{1500.0, 0.2}, {1501.0, 0.4}, {1502.0, 0.5}, {1502.2, 0.7}, {1503.0, 1.0}}},
        {"decreasing_uneven",
         {0.0, 2.0, 3.0, 7.0, 12.0},
         {{1530.0, 1.0}, {1510.0, 0.9}, {1509.0, 0.8}, {1502.0, 0.6}, {1501.0, 0.1}}},
        {"turning_and_flat",
         {0.0, 1.0, 2.5, 4.0, 8.0},
         {{1500.0, 0.2}, {1503.0, 0.4}, {1498.0, 0.4}, {1502.0, 0.1}, {1502.0, 0.3}}},
        {"complex_nonuniform",
         {0.0, 0.25, 2.0, 4.5, 11.0, 13.0},
         {{1497.0, 0.9}, {1500.0, 0.3}, {1502.0, 0.6}, {1501.0, 0.8}, {1501.5, 0.8}, {1506.0, 0.4}}}
    };
    Profile longer{"long_monotone", {}, {}};
    for (int index = 0; index < 33; ++index) {
        const double depth = 0.125 * index * index + index;
        longer.depth.push_back(depth);
        longer.speed.emplace_back(1490.0 + std::sqrt(depth + 1.0), 0.1 + 0.01 * std::sqrt(depth + 2.0));
    }
    profiles.push_back(std::move(longer));
    return profiles;
}

void Require(bool condition, const std::string& description)
{
    if (!condition) {
        throw std::runtime_error(description);
    }
}

void CheckSearch(const std::vector<double>& axis, double target, int expectedGreater, int expectedRoot)
{
    engine::VectorXd values(static_cast<engine::Index>(axis.size()));
    for (std::size_t index = 0; index < axis.size(); ++index) {
        values[static_cast<engine::Index>(index)] = axis[index];
    }
    Require(engine::BinarySearchGT(values, target) == expectedGreater, "严格较大点查找改变边界或重复元素规则");
    Require(engine::FindRoot(values, target) == expectedRoot, "角度区间查找改变边界或重复元素规则");
}

void CheckSearchBoundaries()
{
    const double infinity = std::numeric_limits<double>::infinity();
    const double nan = std::numeric_limits<double>::quiet_NaN();
    for (const double target : {-infinity, -1.0, 0.0, 1.0, infinity, nan}) {
        CheckSearch({}, target, -1, 0);
    }
    CheckSearch({2.0}, -infinity, 0, -1);
    CheckSearch({2.0}, 1.0, 0, -1);
    CheckSearch({2.0}, 2.0, 0, 0);
    CheckSearch({2.0}, 3.0, 0, 0);
    CheckSearch({2.0}, infinity, 0, 0);
    CheckSearch({2.0}, nan, 0, 0);
    const std::vector<double> repeated{1.0, 2.0, 2.0, 4.0};
    CheckSearch(repeated, -infinity, 0, -1);
    CheckSearch(repeated, 0.0, 0, -1);
    CheckSearch(repeated, 1.0, 1, 0);
    CheckSearch(repeated, std::nextafter(2.0, 0.0), 1, 0);
    CheckSearch(repeated, 2.0, 3, 2);
    CheckSearch(repeated, std::nextafter(2.0, 4.0), 3, 2);
    CheckSearch(repeated, 3.0, 3, 2);
    CheckSearch(repeated, 4.0, 3, 0);
    CheckSearch(repeated, 5.0, 3, 0);
    CheckSearch(repeated, infinity, 3, 0);
    CheckSearch(repeated, nan, 0, 0);
    CheckSearch({2.0, 2.0, 2.0}, 1.0, 0, -1);
    CheckSearch({2.0, 2.0, 2.0}, 2.0, 2, 0);
    CheckSearch({2.0, 2.0, 2.0}, 3.0, 2, 0);
    std::cout << "通过：engine_search_boundaries，26 组查找边界与重复元素输入" << std::endl;
}

void RequireClose(double actual, double expected, const std::string& description)
{
    const double scale = std::max({1.0, std::abs(actual), std::abs(expected)});
    Require(
        std::isfinite(actual) && std::isfinite(expected) && std::abs(actual - expected) <= kRelativeTolerance * scale,
        description
    );
}

void RequireClose(Complex actual, Complex expected, const std::string& description)
{
    RequireClose(actual.real(), expected.real(), description + "（实部）");
    RequireClose(actual.imag(), expected.imag(), description + "（虚部）");
}

Complex Value(const engine::MatrixXcd& coefficients, int segment, double offset)
{
    return coefficients(0, segment) +
           offset *
               (coefficients(1, segment) + offset * (coefficients(2, segment) + offset * coefficients(3, segment)));
}

Complex Derivative(const engine::MatrixXcd& coefficients, int segment, double offset)
{
    return coefficients(1, segment) +
           offset * (2.0 * coefficients(2, segment) + 3.0 * offset * coefficients(3, segment));
}

// 直接按靠近端点与远离端点的两段割线计算，避免复用待诊断的 HDel 索引和导数函数。
double EndpointDerivative(double nearSlope, double farSlope, double nearWidth, double farWidth)
{
    const double extrapolated = nearSlope + nearWidth * (nearSlope - farSlope) / (nearWidth + farWidth);
    if (nearSlope == 0.0 || std::signbit(extrapolated) != std::signbit(nearSlope)) {
        return 0.0;
    }
    if (std::signbit(nearSlope) != std::signbit(farSlope) && std::abs(extrapolated) > 3.0 * std::abs(nearSlope)) {
        return 3.0 * nearSlope;
    }
    return extrapolated;
}

Complex EndpointDerivative(Complex nearSlope, Complex farSlope, double nearWidth, double farWidth)
{
    return {
        EndpointDerivative(nearSlope.real(), farSlope.real(), nearWidth, farWidth),
        EndpointDerivative(nearSlope.imag(), farSlope.imag(), nearWidth, farWidth)
    };
}

void CheckMonotonicity(double slope, double first, double second, double third, double width)
{
    // 导数为二次式；端点及内部极值足以证明整个区间的符号，无需用稀疏采样代替。
    std::vector<double> positions{0.0, width};
    if (third != 0.0) {
        const double vertex = -second / (3.0 * third);
        if (vertex > 0.0 && vertex < width) {
            positions.push_back(vertex);
        }
    }
    const double scale = std::max(
        {1.0, std::abs(slope), std::abs(first), std::abs(2.0 * second * width), std::abs(3.0 * third * width * width)}
    );
    for (const double offset : positions) {
        const double derivative = first + offset * (2.0 * second + 3.0 * third * offset);
        Require(std::isfinite(derivative), "单调性检查出现非有限导数");
        if (slope == 0.0) {
            Require(std::abs(derivative) <= kRelativeTolerance * scale, "平坦区间产生非零导数");
        } else {
            const double directed = slope > 0.0 ? derivative : -derivative;
            Require(directed >= -kRelativeTolerance * scale, "区间内部导数违反逐分量单调性");
        }
    }
}

void CheckProfile(const Profile& profile, const engine::MatrixXcd& coefficients)
{
    const int count = static_cast<int>(profile.depth.size());
    for (int segment = 0; segment < count - 1; ++segment) {
        for (int row = 0; row < 4; ++row) {
            const auto coefficient = coefficients(row, segment);
            Require(std::isfinite(coefficient.real()) && std::isfinite(coefficient.imag()), "有效区间系数未完全初始化");
        }
        const double width = profile.depth[segment + 1] - profile.depth[segment];
        RequireClose(Value(coefficients, segment, 0.0), profile.speed[segment], "左节点插值不一致");
        RequireClose(Value(coefficients, segment, width), profile.speed[segment + 1], "右节点插值不一致");
        if (segment + 1 < count - 1) {
            RequireClose(
                Derivative(coefficients, segment, width), Derivative(coefficients, segment + 1, 0.0),
                "相邻区间一阶导数不连续"
            );
        }
        const auto slope = (profile.speed[segment + 1] - profile.speed[segment]) / width;
        CheckMonotonicity(
            slope.real(), coefficients(1, segment).real(), coefficients(2, segment).real(),
            coefficients(3, segment).real(), width
        );
        CheckMonotonicity(
            slope.imag(), coefficients(1, segment).imag(), coefficients(2, segment).imag(),
            coefficients(3, segment).imag(), width
        );
        if (profile.linear) {
            RequireClose(coefficients(1, segment), slope, "常量或线性剖面的斜率错误");
            RequireClose(coefficients(2, segment), Complex{}, "线性剖面出现二次项");
            RequireClose(coefficients(3, segment), Complex{}, "线性剖面出现三次项");
        }
    }
    if (count > 2) {
        const double firstWidth = profile.depth[1] - profile.depth[0];
        const double secondWidth = profile.depth[2] - profile.depth[1];
        const auto firstSlope = (profile.speed[1] - profile.speed[0]) / firstWidth;
        const auto secondSlope = (profile.speed[2] - profile.speed[1]) / secondWidth;
        RequireClose(
            coefficients(1, 0), EndpointDerivative(firstSlope, secondSlope, firstWidth, secondWidth),
            "左端点导数与相邻区间公式不一致"
        );
        const double lastWidth = profile.depth[count - 1] - profile.depth[count - 2];
        const double penultimateWidth = profile.depth[count - 2] - profile.depth[count - 3];
        const auto lastSlope = (profile.speed[count - 1] - profile.speed[count - 2]) / lastWidth;
        const auto penultimateSlope = (profile.speed[count - 2] - profile.speed[count - 3]) / penultimateWidth;
        RequireClose(
            Derivative(coefficients, count - 2, lastWidth),
            EndpointDerivative(lastSlope, penultimateSlope, lastWidth, penultimateWidth),
            "右端点导数与相邻区间公式不一致"
        );
    }
}

void FillWorkspace(engine::MatrixXcd& values, int pattern)
{
    const double nan = std::numeric_limits<double>::quiet_NaN();
    for (engine::Index column = 0; column < values.cols(); ++column) {
        for (engine::Index row = 0; row < values.rows(); ++row) {
            const double value = 17.0 + 3.0 * row + 11.0 * column;
            if (pattern == 0) {
                values(row, column) = Complex{};
            } else if (pattern == 1) {
                values(row, column) = {value, 2.0 * value};
            } else if (pattern == 2) {
                values(row, column) = {-value, -2.0 * value};
            } else if (pattern == 3) {
                values(row, column) = {(column % 2 == 0 ? value : -value), (row % 2 == 0 ? -value : value)};
            } else {
                values(row, column) = {nan, nan};
            }
        }
    }
}

void Run(const Profile& profile)
{
    Require(profile.depth.size() >= 2 && profile.depth.size() == profile.speed.size(), "诊断剖面维度无效");
    const int count = static_cast<int>(profile.depth.size());
    engine::VectorXd depth(count);
    engine::VectorXcd speed(count);
    for (int index = 0; index < count; ++index) {
        depth(index) = profile.depth[index];
        speed(index) = profile.speed[index];
    }
    engine::MatrixXcd reference;
    for (int pattern = 0; pattern < 5; ++pattern) {
        for (int repeat = 0; repeat < 3; ++repeat) {
            engine::MatrixXcd coefficients(4, count);
            engine::MatrixXcd workspace(4, count);
            FillWorkspace(coefficients, pattern);
            FillWorkspace(workspace, pattern);
            engine::PCHIP(depth, speed, count, coefficients, workspace);
            CheckProfile(profile, coefficients);
            if (pattern == 0 && repeat == 0) {
                reference = coefficients.leftCols(count - 1);
            } else {
                for (int column = 0; column < count - 1; ++column) {
                    for (int row = 0; row < 4; ++row) {
                        RequireClose(
                            coefficients(row, column), reference(row, column), "有效系数依赖初始污染或调用次数"
                        );
                    }
                }
            }
        }
    }
    std::cout << "通过：" << profile.name << "，" << count << " 节点，5 种工作区污染各重复 3 次" << std::endl;
}
}  // namespace

int main(int argc, char** argv)
{
    try {
        const auto profiles = Profiles();
        Require(!profiles.empty(), "诊断用例不能为空");
        Require(argc == 2, "必须指定一个诊断用例或 --list-cases");
        const std::string selected = argv[1];
        if (selected == "--list-cases") {
            std::cout << "engine_search_boundaries\n";
            for (const auto& profile : profiles) {
                std::cout << profile.name << '\n';
            }
            return 0;
        }
        if (selected == "engine_search_boundaries") {
            CheckSearchBoundaries();
            return 0;
        }
        const auto found = std::find_if(profiles.begin(), profiles.end(), [&](const auto& profile) {
            return profile.name == selected;
        });
        Require(found != profiles.end(), "未选择有效诊断用例：" + selected);
        Run(*found);
        return 0;
    } catch (const std::exception& failure) {
        std::cerr << "PCHIP 诊断失败：" << failure.what() << std::endl;
        return 1;
    }
}
