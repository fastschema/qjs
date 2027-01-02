/* Most processors have instructions for these functions, which the compiler uses for the builtins. */
#include <math.h>
#include <stdint.h>
#undef ceil
#undef fabs
#undef floor
#undef rint
#undef sqrt
#undef trunc

double fabs(double x) { return __builtin_fabs(x); }
double sqrt(double x) { return __builtin_sqrt(x); }

#ifndef __arm__

double ceil(double x) { return __builtin_ceil(x); }
double floor(double x) { return __builtin_floor(x); }
double rint(double x) { return __builtin_rint(x); }
double trunc(double x) { return __builtin_trunc(x); }

#else

/* ARMv7 has none for the others, so the builtins are calls of these functions. */

typedef union
{
  double number;
  uint64_t bits;
} double_bits;

#define SIGN (UINT64_C(1) << 63)

double trunc(double x)
{
  double_bits value = {x};
  int exponent = (int)(value.bits >> 52 & 0x7ff) - 1023;
  if (exponent >= 52)
    return x;
  if (exponent < 0)
    value.bits &= SIGN;
  else
    value.bits &= ~((UINT64_C(1) << (52 - exponent)) - 1);
  return value.number;
}

double ceil(double x)
{
  double result = trunc(x);
  /* -0.5 becomes -0. */
  return result < x ? result + 1 : result;
}

double floor(double x)
{
  double result = trunc(x);
  return result > x ? result - 1 : result;
}

double rint(double x)
{
  double_bits value = {x};
  if ((int)(value.bits >> 52 & 0x7ff) >= 1023 + 52)
    return x;

  /* Numbers of this size have no fraction, so the processor rounds the sum. */
  double size = value.bits & SIGN ? -0x1p52 : 0x1p52;
  double_bits result = {x + size - size};
  result.bits = (result.bits & ~SIGN) | (value.bits & SIGN);
  return result.number;
}

#endif
