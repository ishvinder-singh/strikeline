#ifndef STRIKELINE_BASE_MATH_FUNCTIONS_H_
#define STRIKELINE_BASE_MATH_FUNCTIONS_H_

#include <span>

namespace strikeline {

// These functions replace the C library, whose results differ between platforms
// in the last bits. They use only operations that IEEE 754 defines exactly, so
// a simulation gives the same result everywhere.

// e^x for x <= 700. Returns 0 below -700.
double Exp(double x);

// Natural logarithm for positive, normal x.
double Log(double x);

// Probability that a standard normal variable is at most x.
double NormCdf(double x);

// Density of the standard normal distribution at x.
double NormPdf(double x);

// The same for many values at a time, with the same bits. Compilers can use
// vector instructions here. `results` is as long as `x` and does not overlap
// it.
void Log(std::span<const double> x, std::span<double> results);
void NormCdf(std::span<const double> x, std::span<double> results);
void NormPdf(std::span<const double> x, std::span<double> results);

// The x for which NormCdf(x) = p, for p in (0, 1).
double NormInv(double p);

}  // namespace strikeline

#endif  // STRIKELINE_BASE_MATH_FUNCTIONS_H_
