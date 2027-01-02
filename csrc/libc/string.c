/* The string functions of the C library. The compiler also calls some of them. */
#include <stdint.h>
#include <string.h>
#undef memcpy
#undef memmove
#undef memset
#undef memcmp
#undef strlen

typedef uint8_t u8;
typedef uint64_t u64;
typedef u8 vec16 __attribute__((vector_size(16), aligned(1), may_alias));
typedef u64 word8 __attribute__((aligned(1), may_alias));
typedef uint32_t word4 __attribute__((aligned(1), may_alias));
typedef uint16_t word2 __attribute__((aligned(1), may_alias));

#define COPY(type)                                      \
  {                                                     \
    type first = *(const type *)s;                      \
    type last = *(const type *)(s + n - sizeof(type));  \
    *(type *)d = first;                                 \
    *(type *)(d + n - sizeof(type)) = last;             \
    return dest;                                        \
  }

__attribute__((no_builtin)) void *memmove(void *dest, const void *src, size_t n)
{
  u8 *d = dest;
  const u8 *s = src;

  if (n < 2)
  {
    if (n)
      *d = *s;
    return dest;
  }
  if (n < 4)
    COPY(word2)
  if (n < 8)
    COPY(word4)
  if (n < 16)
    COPY(word8)
  if (n <= 32)
    COPY(vec16)

#if defined(__x86_64__)
  /* Processors have a fast path for large copies. */
  if (n >= 2048 && (u64)(d - s) >= n)
  {
    __asm__ volatile("rep movsb" : "+D"(d), "+S"(s), "+c"(n) : : "memory");
    return dest;
  }
#endif

  vec16 first = *(const vec16 *)s, last = *(const vec16 *)(s + n - 16);
  if ((u64)(d - s) >= n)
  {
    size_t i = 16;
    for (; i + 32 < n; i += 32)
    {
      vec16 a = *(const vec16 *)(s + i), b = *(const vec16 *)(s + i + 16);
      *(vec16 *)(d + i) = a;
      *(vec16 *)(d + i + 16) = b;
    }
    for (; i + 16 < n; i += 16)
      *(vec16 *)(d + i) = *(const vec16 *)(s + i);
  }
  else
  {
    size_t i = n - 16;
    for (; i > 16; i -= 16)
      *(vec16 *)(d + i - 16) = *(const vec16 *)(s + i - 16);
  }
  *(vec16 *)d = first;
  *(vec16 *)(d + n - 16) = last;
  return dest;
}

__attribute__((no_builtin)) void *memcpy(void *dest, const void *src, size_t n)
{
  return memmove(dest, src, n);
}

__attribute__((no_builtin)) void *memset(void *dest, int value, size_t n)
{
  u8 *d = dest;

  if (n < 16)
  {
    for (size_t i = 0; i < n; i++)
      d[i] = value;
    return dest;
  }

#if defined(__x86_64__)
  if (n >= 1024)
  {
    __asm__ volatile("rep stosb" : "+D"(d), "+c"(n) : "a"(value) : "memory");
    return dest;
  }
#endif

  vec16 v = (vec16){} + (u8)value;
  for (size_t i = 0; i + 16 < n; i += 16)
    *(vec16 *)(d + i) = v;
  *(vec16 *)(d + n - 16) = v;
  return dest;
}

/* whether the first byte that is not the same is smaller in v */
static int order(u64 v, u64 w) { return __builtin_bswap64(v) < __builtin_bswap64(w) ? -1 : 1; }

__attribute__((no_builtin)) int memcmp(const void *a, const void *b, size_t n)
{
  const u8 *x = a, *y = b;
  u64 v, w;

  if (n < 4)
  {
    for (; n; n--, x++, y++)
      if (*x != *y)
        return *x - *y;
    return 0;
  }
  if (n < 8)
  {
    v = *(const word4 *)x | (u64)*(const word4 *)(x + n - 4) << 32;
    w = *(const word4 *)y | (u64)*(const word4 *)(y + n - 4) << 32;
    return v == w ? 0 : order(v, w);
  }
  for (; n >= 32; n -= 32, x += 32, y += 32)
  {
    const word8 *p = (const word8 *)x, *q = (const word8 *)y;
    if ((p[0] ^ q[0]) | (p[1] ^ q[1]) | (p[2] ^ q[2]) | (p[3] ^ q[3]))
    {
      for (; *p == *q; p++, q++)
        ;
      return order(*p, *q);
    }
  }
  for (; n >= 8; n -= 8, x += 8, y += 8)
  {
    v = *(const word8 *)x;
    w = *(const word8 *)y;
    if (v != w)
      return order(v, w);
  }
  if (!n)
    return 0;
  /* the last 8 bytes, of which some are known to be the same */
  v = *(const word8 *)(x + n - 8);
  w = *(const word8 *)(y + n - 8);
  return v == w ? 0 : order(v, w);
}

/* Is not 0 if one of the 8 bytes is 0. The lowest bit that is set shows the first one. */
static u64 zero_bytes(u64 v) { return (v - 0x0101010101010101) & ~v & 0x8080808080808080; }

__attribute__((no_builtin)) void *memchr(const void *memory, int value, size_t n)
{
  const u8 *p = memory;
  u64 pattern = (u8)value * UINT64_C(0x0101010101010101);
#ifdef __SSE2__
  const __typeof__((vec16){0} == (vec16){0}) all = (__typeof__(all))((vec16){0} + (u8)value);
  for (; n >= 16; n -= 16, p += 16)
  {
    unsigned found = __builtin_ia32_pmovmskb128((__attribute__((vector_size(16))) char)(*(const vec16 *)p == (vec16)all));
    if (found)
      return (void *)(p + __builtin_ctz(found));
  }
#endif
  for (; n >= 8; n -= 8, p += 8)
  {
    u64 found = zero_bytes(*(const word8 *)p ^ pattern);
    if (found)
      return (void *)(p + __builtin_ctzll(found) / 8);
  }
  for (; n; n--, p++)
    if (*p == (u8)value)
      return (void *)p;
  return NULL;
}

__attribute__((no_builtin)) size_t strlen(const char *text)
{
  const char *p = text;
  for (; (uintptr_t)p % 8; p++)
    if (!*p)
      return p - text;
  /* These reads can not leave a page. */
  for (;; p += 8)
  {
    u64 found = zero_bytes(*(const word8 *)p);
    if (found)
      return p - text + __builtin_ctzll(found) / 8;
  }
}

int strcmp(const char *a, const char *b)
{
  for (; *a && *a == *b; a++, b++)
    ;
  return *(const u8 *)a - *(const u8 *)b;
}

int strncmp(const char *a, const char *b, size_t n)
{
  for (; n && *a && *a == *b; n--, a++, b++)
    ;
  return n ? *(const u8 *)a - *(const u8 *)b : 0;
}

char *strchr(const char *text, int value)
{
  for (;; text++)
  {
    if (*text == (char)value)
      return (char *)text;
    if (!*text)
      return NULL;
  }
}

char *strrchr(const char *text, int value)
{
  const char *found = NULL;
  for (; (text = strchr(text, value)); text++)
  {
    found = text;
    if (!*text)
      break;
  }
  return (char *)found;
}

char *strcpy(char *to, const char *from)
{
  memcpy(to, from, strlen(from) + 1);
  return to;
}

char *strcat(char *to, const char *from)
{
  strcpy(to + strlen(to), from);
  return to;
}

size_t strspn(const char *text, const char *accepted)
{
  size_t n = 0;
  while (text[n] && strchr(accepted, text[n]))
    n++;
  return n;
}
