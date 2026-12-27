#include "base/math_functions.h"

#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <span>

#include "base/check.h"

namespace strikeline {
namespace {

// ln 2 in two parts. The high part has trailing zero bits, so k * kLn2High is
// exact for every exponent k.
constexpr double kLn2High = 6.93147180369123816490e-01;
constexpr double kLn2Low = 1.90821492927058770002e-10;

constexpr int kMantissaBits = 52;
constexpr int kExponentBias = 1023;

// Evaluates c[0] + c[1] x + c[2] x^2 + ...
template <std::size_t kTerms>
double Polynomial(double x, const std::array<double, kTerms>& c) {
  double sum = c[kTerms - 1];
  for (std::size_t i = kTerms - 1; i > 0; --i) sum = sum * x + c[i - 1];
  return sum;
}

// Doubles of this size are whole numbers, and their low bits are that number.
// Before AVX-512, x86-64 has no vector instructions that convert between
// doubles and 64-bit integers, but it can add this and look at the bits.
constexpr double kTwo52 = 0x1p52;

// The functions below have no branches, so that a loop over them can use vector
// instructions. For arguments out of range, the result has no meaning.

// For |x| <= 700.
inline double ExpInRange(double x) {
  // x = k ln 2 + r with |r| <= ln 2 / 2, so e^x = 2^k e^r, and a Taylor series
  // gives e^r.
  static constexpr std::array<double, 14> kTaylor = {1.0,
                                                     1.0,
                                                     1.0 / 2,
                                                     1.0 / 6,
                                                     1.0 / 24,
                                                     1.0 / 120,
                                                     1.0 / 720,
                                                     1.0 / 5040,
                                                     1.0 / 40320,
                                                     1.0 / 362880,
                                                     1.0 / 3628800,
                                                     1.0 / 39916800,
                                                     1.0 / 479001600,
                                                     1.0 / 6227020800};
  const double k = std::floor(x * std::numbers::log2e + 0.5);
  const double r = (x - k * kLn2High) - k * kLn2Low;
  const auto exponent =
      std::bit_cast<std::uint64_t>(k + kExponentBias + kTwo52);
  return Polynomial(r, kTaylor) *
         std::bit_cast<double>(exponent << kMantissaBits);
}

// For positive, normal x.
inline double LogInRange(double x) {
  // x = 2^e m with m in [sqrt(1/2), sqrt(2)], so ln x = e ln 2 + ln m, and with
  // s = (m - 1) / (m + 1) ln m = 2 (s + s^3 / 3 + s^5 / 5 + ...).
  static constexpr std::array<double, 11> kSeries = {
      1.0,      1.0 / 3,  1.0 / 5,  1.0 / 7,  1.0 / 9, 1.0 / 11,
      1.0 / 13, 1.0 / 15, 1.0 / 17, 1.0 / 19, 1.0 / 21};
  constexpr std::uint64_t kMantissaMask =
      (std::uint64_t{1} << kMantissaBits) - 1;
  const auto bits = std::bit_cast<std::uint64_t>(x);
  double e = std::bit_cast<double>((bits >> kMantissaBits) |
                                   std::bit_cast<std::uint64_t>(kTwo52)) -
             (kTwo52 + kExponentBias);
  auto m = std::bit_cast<double>(
      (bits & kMantissaMask) | (std::uint64_t{kExponentBias} << kMantissaBits));
  if (m > std::numbers::sqrt2) {
    m *= 0.5;
    e += 1;
  }
  const double s = (m - 1) / (m + 1);
  return e * kLn2High + (2 * s * Polynomial(s * s, kSeries) + e * kLn2Low);
}

constexpr double kTailLimit = 7.07106781186547;

// NormCdf(-a) for a in [0, kTailLimit).
inline double TailInRange(double a) {
  // Hart's approximation as given by West, "Better approximations to cumulative
  // normal functions" (2005).
  static constexpr std::array<double, 7> kNumerator = {
      220.206867912376, 221.213596169931,  112.079291497871,    33.912866078383,
      6.37396220353165, 0.700383064443688, 3.52624965998911e-02};
  static constexpr std::array<double, 8> kDenominator = {
      440.413735824752, 793.826512519948,    637.333633378831,
      296.564248779674, 86.7807322029461,    16.064177579207,
      1.75566716318264, 8.83883476483184e-02};
  return ExpInRange(-a * a / 2) * Polynomial(a, kNumerator) /
         Polynomial(a, kDenominator);
}

constexpr double kInverseSqrt2Pi = 0.3989422804014327;

}  // namespace

double Exp(double x) {
  SL_DCHECK(x <= 700);
  return x < -700 ? 0 : ExpInRange(x);
}

double Log(double x) {
  SL_DCHECK(x > 0);
  return LogInRange(x);
}

double NormCdf(double x) {
  constexpr double kSqrt2Pi = 2.506628274631;
  const double a = std::fabs(x);
  double tail = 0;
  if (a < kTailLimit) {
    tail = TailInRange(a);
  } else if (a < 37) {
    const double fraction = a + 1 / (a + 2 / (a + 3 / (a + 4 / (a + 0.65))));
    tail = Exp(-a * a / 2) / fraction / kSqrt2Pi;
  }
  return x > 0 ? 1 - tail : tail;
}

double NormPdf(double x) { return kInverseSqrt2Pi * Exp(-x * x / 2); }

void Log(std::span<const double> x, std::span<double> results) {
  for (std::size_t i = 0; i < x.size(); ++i) results[i] = LogInRange(x[i]);
}

void NormCdf(std::span<const double> x, std::span<double> results) {
  for (std::size_t i = 0; i < x.size(); ++i) {
    const double tail = TailInRange(std::fabs(x[i]));
    results[i] = x[i] > 0 ? 1 - tail : tail;
  }
  // Few values are so far out.
  for (std::size_t i = 0; i < x.size(); ++i)
    if (std::fabs(x[i]) >= kTailLimit) results[i] = NormCdf(x[i]);
}

void NormPdf(std::span<const double> x, std::span<double> results) {
  for (std::size_t i = 0; i < x.size(); ++i) {
    const double exponent = -x[i] * x[i] / 2;
    const double power = ExpInRange(exponent);
    results[i] = kInverseSqrt2Pi * (exponent < -700 ? 0 : power);
  }
}

double NormInv(double p) {
  SL_DCHECK(p > 0 && p < 1);
  // Wichura, "Algorithm AS 241: The percentage points of the normal
  // distribution" (1988), PPND16.
  static constexpr std::array<double, 8> kCentreTop = {
      3.3871328727963666080e0, 1.3314166789178437745e2, 1.9715909503065514427e3,
      1.3731693765509461125e4, 4.5921953931549871457e4, 6.7265770927008700853e4,
      3.3430575583588128105e4, 2.5090809287301226727e3};
  static constexpr std::array<double, 8> kCentreBottom = {
      1.0,
      4.2313330701600911252e1,
      6.8718700749205790830e2,
      5.3941960214247511077e3,
      2.1213794301586595867e4,
      3.9307895800092710610e4,
      2.8729085735721942674e4,
      5.2264952788528545610e3};
  static constexpr std::array<double, 8> kMiddleTop = {
      1.42343711074968357734e0,  4.63033784615654529590e0,
      5.76949722146069140550e0,  3.64784832476320460504e0,
      1.27045825245236838258e0,  2.41780725177450611770e-1,
      2.27238449892691845833e-2, 7.74545014278341407640e-4};
  static constexpr std::array<double, 8> kMiddleBottom = {
      1.0,
      2.05319162663775882187e0,
      1.67638483018380384940e0,
      6.89767334985100004550e-1,
      1.48103976427480074590e-1,
      1.51986665636164571966e-2,
      5.47593808499534494600e-4,
      1.05075007164441684324e-9};
  static constexpr std::array<double, 8> kTailTop = {
      6.65790464350110377720e0,  5.46378491116411436990e0,
      1.78482653991729133580e0,  2.96560571828504891230e-1,
      2.65321895265761230930e-2, 1.24266094738807843860e-3,
      2.71155556874348757815e-5, 2.01033439929228813265e-7};
  static constexpr std::array<double, 8> kTailBottom = {
      1.0,
      5.99832206555887937690e-1,
      1.36929880922735805310e-1,
      1.48753612908506148525e-2,
      7.86869131145613259100e-4,
      1.84631831751005468180e-5,
      1.42151175831644588870e-7,
      2.04426310338993978564e-15};
  const double q = p - 0.5;
  if (std::fabs(q) <= 0.425) {
    const double r = 0.180625 - q * q;
    return q * Polynomial(r, kCentreTop) / Polynomial(r, kCentreBottom);
  }
  const double r = std::sqrt(-Log(q < 0 ? p : 1 - p));
  const double size =
      r <= 5
          ? Polynomial(r - 1.6, kMiddleTop) / Polynomial(r - 1.6, kMiddleBottom)
          : Polynomial(r - 5, kTailTop) / Polynomial(r - 5, kTailBottom);
  return q < 0 ? -size : size;
}

}  // namespace strikeline
