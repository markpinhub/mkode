// rt_math.cpp - MKOD runtime: floating point mathematics (MarkK 1.0.5).
//
// std/math.mkod declares these with `extern "C"` and wraps them in ordinary
// MarkK functions, so both backends (native and MSVC) reach them through
// mkod_rt.dll. Every entry point takes and returns IEEE-754 doubles; the
// `*_f32` variants exist for callers that hold an f32.
#include <cmath>
#include <cstdint>

extern "C" {

double mk_rt_sin(double x) { return std::sin(x); }
double mk_rt_cos(double x) { return std::cos(x); }
double mk_rt_tan(double x) { return std::tan(x); }
double mk_rt_asin(double x) { return std::asin(x); }
double mk_rt_acos(double x) { return std::acos(x); }
double mk_rt_atan(double x) { return std::atan(x); }
double mk_rt_atan2(double y, double x) { return std::atan2(y, x); }
double mk_rt_sinh(double x) { return std::sinh(x); }
double mk_rt_cosh(double x) { return std::cosh(x); }
double mk_rt_tanh(double x) { return std::tanh(x); }

double mk_rt_sqrt(double x) { return std::sqrt(x); }
double mk_rt_cbrt(double x) { return std::cbrt(x); }
double mk_rt_pow(double base, double exponent) { return std::pow(base, exponent); }
double mk_rt_exp(double x) { return std::exp(x); }
double mk_rt_log(double x) { return std::log(x); }
double mk_rt_log2(double x) { return std::log2(x); }
double mk_rt_log10(double x) { return std::log10(x); }

double mk_rt_floor(double x) { return std::floor(x); }
double mk_rt_ceil(double x) { return std::ceil(x); }
double mk_rt_round(double x) { return std::round(x); }
double mk_rt_trunc(double x) { return std::trunc(x); }
double mk_rt_fmod(double x, double y) { return std::fmod(x, y); }
double mk_rt_hypot(double x, double y) { return std::hypot(x, y); }
double mk_rt_fabs(double x) { return std::fabs(x); }

// 1 when the value is NaN / +/-Infinity, 0 otherwise (i32 for MarkK bool use).
int32_t mk_rt_is_nan(double x) { return std::isnan(x) ? 1 : 0; }
int32_t mk_rt_is_inf(double x) { return std::isinf(x) ? 1 : 0; }

// Single precision wrappers: f32 arguments are widened by the caller.
double mk_rt_sin_f32(double x) { return static_cast<double>(std::sin(static_cast<float>(x))); }
double mk_rt_cos_f32(double x) { return static_cast<double>(std::cos(static_cast<float>(x))); }
double mk_rt_sqrt_f32(double x) { return static_cast<double>(std::sqrt(static_cast<float>(x))); }

}  // extern "C"
