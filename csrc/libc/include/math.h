/* The functions are those of musl, see libc/math. */
#ifndef QJS_MATH_H
#define QJS_MATH_H

typedef float float_t;
typedef double double_t;

#define NAN __builtin_nanf("")
#define INFINITY __builtin_inff()
#define HUGE_VAL __builtin_huge_val()

double acos(double), acosh(double), asin(double), asinh(double), atan(double), atan2(double, double);
double atanh(double), cbrt(double), ceil(double), copysign(double, double), cos(double), cosh(double);
double exp(double), expm1(double), fabs(double), floor(double), fmax(double, double), fmin(double, double);
double fmod(double, double), hypot(double, double), log(double), log10(double), log1p(double), log2(double);
double modf(double, double *), pow(double, double), rint(double), round(double), scalbn(double, int);
double sin(double), sinh(double), sqrt(double), tan(double), tanh(double), trunc(double);

/* The compiler has instructions for these. */
#define isnan(x) __builtin_isnan(x)
#define isinf(x) __builtin_isinf(x)
#define isfinite(x) __builtin_isfinite(x)
#define signbit(x) __builtin_signbit(x)
#define ceil(x) __builtin_ceil(x)
#define fabs(x) __builtin_fabs(x)
#define floor(x) __builtin_floor(x)
#define rint(x) __builtin_rint(x)
#define sqrt(x) __builtin_sqrt(x)
#define trunc(x) __builtin_trunc(x)
#define lrint(x) ((long)__builtin_rint(x))

#endif
