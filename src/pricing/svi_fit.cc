#include "pricing/svi_fit.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <optional>
#include <span>
#include <utility>

#include "base/math_functions.h"
#include "pricing/black76.h"
#include "pricing/contracts.h"
#include "pricing/implied_volatility.h"
#include "pricing/svi.h"

namespace strikeline {
namespace {

constexpr double kInfinity = std::numeric_limits<double>::infinity();

// For a given m and sigma, the curve is a sum of three known functions,
//
//   w = a * 1 + right * (z + y) / 2 + left * (z - y) / 2,
//
// where y = (k - m) / sigma and z = sqrt(y^2 + 1). Far from m, one of the last
// two is a straight line and the other vanishes. So right / sigma and
// left / sigma are the slopes of the wings, b * (1 + rho) and b * (1 - rho).
constexpr std::size_t kTerms = 3;
using Vector = std::array<double, kTerms>;
using Matrix = std::array<Vector, kTerms>;

// The error of the weights x = (a, right, left) is
// x * products * x - 2 * x * targets + constant.
struct LeastSquares {
  Matrix products{};
  Vector targets{};
  double constant = 0;

  [[nodiscard]] double Error(const Vector& x) const {
    double error = constant;
    for (std::size_t i = 0; i < kTerms; ++i) {
      error -= 2 * x[i] * targets[i];
      for (std::size_t j = 0; j < kTerms; ++j)
        error += x[i] * products[i][j] * x[j];
    }
    return error;
  }
};

LeastSquares MakeLeastSquares(std::span<const SviPoint> points,
                              double total_weight, double m, double sigma) {
  LeastSquares sum;
  for (const SviPoint& point : points) {
    const double share = point.weight / total_weight;
    const double y = (point.k - m) / sigma;
    const double z = std::sqrt(y * y + 1);
    const Vector terms = {1, (z + y) / 2, (z - y) / 2};
    for (std::size_t i = 0; i < kTerms; ++i) {
      for (std::size_t j = 0; j < kTerms; ++j)
        sum.products[i][j] += share * terms[i] * terms[j];
      sum.targets[i] += share * terms[i] * point.variance;
    }
    sum.constant += share * point.variance * point.variance;
  }
  return sum;
}

double Determinant(const Matrix& m) {
  return m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) -
         m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
         m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
}

// The solution of matrix * x = y by Cramer's rule, or nothing if rounding would
// decide it.
std::optional<Vector> Solve(const Matrix& matrix, const Vector& y) {
  const double determinant = Determinant(matrix);
  const double size = matrix[0][0] * matrix[1][1] * matrix[2][2];
  if (std::abs(determinant) <= 1e-14 * size) return std::nullopt;
  Vector x{};
  for (std::size_t column = 0; column < kTerms; ++column) {
    Matrix replaced = matrix;
    for (std::size_t row = 0; row < kTerms; ++row)
      replaced[row][column] = y[row];
    x[column] = Determinant(replaced) / determinant;
  }
  return x;
}

struct LinearFit {
  Vector x{};
  double error = kInfinity;
};

// The best x with every x[i] between 0 and highest[i]. In it, each x[i] is
// either at one of its bounds or free, which makes 27 cases.
LinearFit FitWithinBounds(const LeastSquares& problem, const Vector& highest) {
  LinearFit best;
  for (int number = 0; number < 27; ++number) {
    const std::array<int, kTerms> cases = {number % 3, number / 3 % 3,
                                           number / 9};
    Matrix matrix = problem.products;
    Vector y = problem.targets;
    for (std::size_t i = 0; i < kTerms; ++i) {
      if (cases[i] == 0) continue;  // free
      matrix[i] = {};
      matrix[i][i] = 1;
      y[i] = cases[i] == 1 ? 0 : highest[i];
    }
    std::optional<Vector> x = Solve(matrix, y);
    if (!x) continue;
    bool is_allowed = true;
    for (std::size_t i = 0; i < kTerms; ++i) {
      if (cases[i] == 0) {
        is_allowed = is_allowed && (*x)[i] >= 0 && (*x)[i] <= highest[i];
      } else {
        (*x)[i] = y[i];  // without the rounding error of the division
      }
    }
    if (!is_allowed) continue;
    const double error = problem.Error(*x);
    if (error < best.error) best = {.x = *x, .error = error};
    if (number == 0) break;  // nothing beats it if all three are free
  }
  return best;
}

struct Vertex {
  double m = 0;
  double log_sigma = 0;
  double error = kInfinity;
};

// Searches m and sigma for one set of points.
class Search {
 public:
  explicit Search(std::span<const SviPoint> points) : points_(points) {
    for (const SviPoint& point : points) {
      total_weight_ += point.weight;
      highest_ = std::max(highest_, point.variance);
    }
  }

  // Nelder and Mead's method: a triangle moves away from its worst corner, and
  // shrinks around the best one when nothing else helps.
  [[nodiscard]] Vertex From(double m, double log_sigma) const {
    constexpr int kMaxSteps = 200;
    Vertex best = At(m, log_sigma);
    Vertex middle = At(m + 0.05, log_sigma);
    Vertex worst = At(m, log_sigma + 0.4);
    for (int step = 0; step < kMaxSteps; ++step) {
      if (middle.error < best.error) std::swap(middle, best);
      if (worst.error < middle.error) std::swap(worst, middle);
      if (middle.error < best.error) std::swap(middle, best);
      if (worst.error - best.error <=
          1e-10 * best.error + 1e-16 * highest_ * highest_) {
        break;
      }
      // On the line from the worst corner through the middle of the others.
      const auto at = [&, from = worst](double distance) {
        const double m_centre = (best.m + middle.m) / 2;
        const double log_centre = (best.log_sigma + middle.log_sigma) / 2;
        return At(m_centre + distance * (m_centre - from.m),
                  log_centre + distance * (log_centre - from.log_sigma));
      };
      const Vertex opposite = at(1);
      if (opposite.error < best.error) {
        const Vertex further = at(2);
        worst = further.error < opposite.error ? further : opposite;
      } else if (opposite.error < middle.error) {
        worst = opposite;
      } else {
        const Vertex nearer = at(opposite.error < worst.error ? 0.5 : -0.5);
        if (nearer.error < std::min(opposite.error, worst.error)) {
          worst = nearer;
        } else {
          middle = At((best.m + middle.m) / 2,
                      (best.log_sigma + middle.log_sigma) / 2);
          worst = At((best.m + worst.m) / 2,
                     (best.log_sigma + worst.log_sigma) / 2);
        }
      }
    }
    return best;
  }

  // `a` lies below the highest point, and the slopes of the wings are at most
  // 2, because a steeper wing always allows arbitrage.
  [[nodiscard]] LinearFit FitAt(double m, double sigma) const {
    return FitWithinBounds(MakeLeastSquares(points_, total_weight_, m, sigma),
                           {highest_, 2 * sigma, 2 * sigma});
  }

 private:
  [[nodiscard]] Vertex At(double m, double log_sigma) const {
    Vertex vertex{.m = m, .log_sigma = log_sigma};
    const double sigma = Exp(log_sigma);
    if (std::abs(m) <= 1 && sigma >= 0.005 && sigma <= 2)
      vertex.error = FitAt(m, sigma).error;
    return vertex;
  }

  std::span<const SviPoint> points_;
  double total_weight_ = 0;
  double highest_ = 0;
};

}  // namespace

std::optional<SviPoint> MakeSviPoint(OptionType type, double future,
                                     double strike, double years,
                                     double value) {
  const auto volatility = ImpliedVolatility(type, future, strike, years, value);
  if (!volatility) return std::nullopt;
  const double variance = *volatility * *volatility * years;
  const double vega = Black76(type, future, strike, variance, years).vega;
  const double price_per_variance = vega / (2 * *volatility * years);
  return SviPoint{.k = Log(strike / future),
                  .variance = variance,
                  .weight = price_per_variance * price_per_variance};
}

SviFit FitSvi(std::span<const SviPoint> points,
              const std::optional<SviCurve>& last) {
  const Search search(points);
  Vertex best = search.From(0, Log(0.1));
  const auto improve = [&best](const Vertex& other) {
    if (other.error < best.error) best = other;
  };
  improve(search.From(-0.1, Log(0.05)));
  if (last) improve(search.From(last->m, Log(last->sigma)));

  const double sigma = Exp(best.log_sigma);
  const LinearFit fit = search.FitAt(best.m, sigma);
  const auto [a, right, left] = fit.x;
  const double sum = right + left;
  return {.curve = {.a = a,
                    .b = sum / (2 * sigma),
                    .rho = sum > 0 ? (right - left) / sum : 0,
                    .m = best.m,
                    .sigma = sigma},
          .error = fit.error};
}

}  // namespace strikeline
