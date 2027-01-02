/* The functions that the compiler calls on ARM, where the processor has no instructions for them. The
 * names and the registers are those of the "Run-time ABI for the Arm Architecture". */
#ifdef __arm__
#include <stdint.h>

typedef uint32_t u32;
typedef uint64_t u64;

/* The result of a division and the rest, in r0 and r1. */
static inline u64 pair(u32 first, u32 second) { return first | (u64)second << 32; }

static inline u32 divide(u32 a, u32 b)
{
  /* A double has enough digits for the exact result. Nothing stops a program that divides by 0,
   * and C does not define the result. */
  return b ? (u32)((double)a / (double)b) : 0;
}

u32 __aeabi_uidiv(u32 a, u32 b) { return divide(a, b); }

u64 __aeabi_uidivmod(u32 a, u32 b)
{
  u32 result = divide(a, b);
  return pair(result, a - result * b);
}

static inline u32 absolute(int32_t a) { return a < 0 ? -(u32)a : (u32)a; }

int32_t __aeabi_idiv(int32_t a, int32_t b)
{
  u32 result = divide(absolute(a), absolute(b));
  return (a ^ b) < 0 ? -result : result;
}

u64 __aeabi_idivmod(int32_t a, int32_t b)
{
  u32 result = __aeabi_idiv(a, b);
  return pair(result, (u32)a - result * (u32)b);
}

/* Divides a by b. The upper half of a must be less than b, so that the result has 32 bits. This is
 * the long division with digits of 16 bits. */
static u32 divide_long(u64 a, u32 b)
{
  int shift = __builtin_clz(b);
  b <<= shift;
  a <<= shift;
  u32 high = b >> 16, low = b & 0xffff, rest = a >> 32, result = 0;
  for (int i = 16; i >= 0; i -= 16)
  {
    u32 next = (u32)a >> i & 0xffff;
    u32 digit = divide(rest, high), left = rest - digit * high;
    while (digit >> 16 || (u64)digit * low > ((u64)left << 16 | next))
    {
      digit--;
      left += high;
      if (left >> 16)
        break;
    }
    rest = (rest << 16 | next) - digit * b;
    result = result << 16 | digit;
  }
  return result;
}

__attribute__((used)) static u64 divide_u64(u64 a, u64 b, u64 *rest)
{
  u64 result;
  if (!(b >> 32))
  {
    u32 divisor = b, upper = a >> 32, first = 0;
    if (!divisor)
    {
      *rest = a;
      return 0;
    }
    if (upper >= divisor)
    {
      first = divide(upper, divisor);
      upper -= first * divisor;
    }
    u32 second = upper ? divide_long((u64)upper << 32 | (u32)a, divisor) : divide((u32)a, divisor);
    result = (u64)first << 32 | second;
  }
  else
  {
    /* The result has at most 32 bits. This one is right or 1 too large. */
    int shift = __builtin_clz((u32)(b >> 32));
    result = ((u64)divide_long(a >> 1, (u32)(b << shift >> 32)) << shift) >> 31;
    if (result)
      result--;
    if (a - result * b >= b)
      result++;
  }
  *rest = a - result * b;
  return result;
}

__attribute__((used)) static int64_t divide_i64(int64_t a, int64_t b, int64_t *rest)
{
  u64 left, result = divide_u64(a < 0 ? -(u64)a : (u64)a, b < 0 ? -(u64)b : (u64)b, &left);
  *rest = a < 0 ? -left : left;
  return (a ^ b) < 0 ? -result : result;
}

/* The result is in r0 and r1, and the rest in r2 and r3. */
#define DIVMOD(name, function)                                                            \
  __attribute__((naked)) void name(void)                                                  \
  {                                                                                       \
    __asm__("push {r4, lr}\n sub sp, sp, #16\n add r4, sp, #8\n str r4, [sp]\n"           \
            "bl " #function "\n ldrd r2, r3, [sp, #8]\n add sp, sp, #16\n pop {r4, pc}"); \
  }
DIVMOD(__aeabi_uldivmod, divide_u64)
DIVMOD(__aeabi_ldivmod, divide_i64)

/* These use the registers for integers, also for the numbers. */
#define BASE __attribute__((pcs("aapcs")))

BASE double __aeabi_ul2d(u64 a) { return (double)(u32)(a >> 32) * 0x1p32 + (double)(u32)a; }
BASE double __aeabi_l2d(int64_t a) { return (double)(int32_t)(a >> 32) * 0x1p32 + (double)(u32)a; }

BASE u64 __aeabi_d2ulz(double a)
{
  if (!(a > 0))
    return 0;
  if (a >= 0x1p64)
    return UINT64_MAX;
  u32 upper = (u32)(a * 0x1p-32);
  return (u64)upper << 32 | (u32)(a - (double)upper * 0x1p32);
}

BASE int64_t __aeabi_d2lz(double a)
{
  if (a >= 0x1p63)
    return INT64_MAX;
  if (a < -0x1p63)
    return INT64_MIN;
  return a < 0 ? -__aeabi_d2ulz(-a) : __aeabi_d2ulz(a);
}

/* These go on with the function of string.c. In C they would call themselves, because the compiler
 * uses them for memcpy, memmove and memset. */
#define JUMP(name, code) \
  __attribute__((naked)) void name(void) { __asm__(code); }
#define JUMPS(name, code) JUMP(name, code) JUMP(name##4, code) JUMP(name##8, code)
JUMPS(__aeabi_memcpy, "b memcpy")
JUMPS(__aeabi_memmove, "b memmove")
/* The size comes before the value. */
JUMPS(__aeabi_memset, "mov r3, r1\n mov r1, r2\n mov r2, r3\n b memset")
JUMPS(__aeabi_memclr, "mov r2, r1\n mov r1, #0\n b memset")
#endif
