/* snprintf and vsnprintf. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../engine/dtoa.h"

typedef struct
{
  char *to;
  size_t size, length;
} output;

typedef struct
{
  bool left, plus, space, zero, alternate, upper;
  int width;
  /* Is -1 if there is none. */
  int precision;
} spec;

static void put(output *o, const char *text, size_t length)
{
  if (o->length < o->size)
  {
    size_t room = o->size - o->length;
    memcpy(o->to + o->length, text, length < room ? length : room);
  }
  o->length += length;
}

static void fill(output *o, char c, size_t count)
{
  if (o->length < o->size)
  {
    size_t room = o->size - o->length;
    memset(o->to + o->length, c, count < room ? count : room);
  }
  o->length += count;
}

/* Writes prefix, zeros and text, and fills up the width. */
static void put_padded(output *o, const spec *s, const char *prefix, size_t zeros, const char *text, size_t length)
{
  size_t prefix_length = strlen(prefix), total = prefix_length + zeros + length;
  size_t padding = (size_t)s->width > total ? s->width - total : 0;

  if (!s->left && !s->zero)
    fill(o, ' ', padding);
  put(o, prefix, prefix_length);
  if (!s->left && s->zero)
    fill(o, '0', padding);
  fill(o, '0', zeros);
  put(o, text, length);
  if (s->left)
    fill(o, ' ', padding);
}

static const char *sign_of(const spec *s, bool negative) { return negative ? "-" : s->plus ? "+" : s->space ? " " : ""; }

static void put_integer(output *o, spec *s, const char *prefix, uint64_t value, unsigned base)
{
  char digits[24];
  size_t start = sizeof(digits);
  const char *alphabet = s->upper ? "0123456789ABCDEF" : "0123456789abcdef";

  for (; value; value /= base)
    digits[--start] = alphabet[value % base];

  size_t length = sizeof(digits) - start;
  size_t wanted = s->precision < 0 ? 1 : s->precision;
  if (s->alternate && base == 8 && wanted <= length)
    wanted = length + 1;
  if (s->precision >= 0)
    s->zero = false;
  put_padded(o, s, prefix, wanted > length ? wanted - length : 0, digits + start, length);
}

/* The engine rounds a value in the middle of two results up, but C takes the even one. This
 * corrects the last digit. Precision is its position after the point, and can be negative. */
static void round_to_even(char *last, double value, int precision)
{
  bool middle;
  if (precision >= 0)
  {
    /* A number has as many decimals as it has binary digits after the point. */
    double scaled = scalbn(value, precision + 1);
    middle = scaled < 0x1p53 && fmod(scaled, 2) == 1;
  }
  else
  {
    double power = 1;
    for (int i = precision; i < -1; i++)
      power *= 10;
    /* Larger powers of 10 are not exact, but they also have too many digits. */
    middle = precision >= -22 && fmod(value, power * 10) == power * 5;
  }
  if (middle && (*last - '0') % 2)
    --*last;
}

/* Returns the decimal exponent of value after it is rounded to this number of digits, which
 * are written to digits. */
static int decimal(char *digits, double value, int count)
{
  char text[JS_DTOA_MAX_DIGITS + 16];
  JSDTOATempMem memory;
  int length = js_dtoa(text, value, 10, count, JS_DTOA_FORMAT_FIXED | JS_DTOA_EXP_ENABLED, &memory);
  int exponent = 0, i = 0, n = 0;

  for (; i < length && text[i] != 'e'; i++)
    if (text[i] != '.')
      digits[n++] = text[i];
  memset(digits + n, '0', count - n);

  if (i < length)
  {
    bool negative = text[++i] == '-';
    if (negative || text[i] == '+')
      i++;
    for (; i < length; i++)
      exponent = exponent * 10 + text[i] - '0';
    if (negative)
      exponent = -exponent;
  }
  if (value == 0)
    return 0;
  round_to_even(digits + count - 1, value, count - 1 - exponent);
  return exponent;
}

/* The digits after this number of digits are always 0. */
#define MAX_PRECISION 100

static void put_double(output *o, spec *s, char conversion, double value)
{
  /* The largest number has 309 digits before the point. */
  char text[309 + MAX_PRECISION + 16], digits[JS_DTOA_MAX_DIGITS + 1];
  const char *prefix = sign_of(s, signbit(value));
  size_t length = 0;

  value = fabs(value);
  if (!isfinite(value))
  {
    s->zero = false;
    const char *name = isnan(value) ? "nan" : "inf";
    put_padded(o, s, prefix, 0, s->upper ? isnan(value) ? "NAN" : "INF" : name, 3);
    return;
  }

  int precision = s->precision < 0 ? 6 : s->precision > MAX_PRECISION ? MAX_PRECISION : s->precision;
  bool scientific = conversion == 'e', trim = false;

  if (conversion == 'g')
  {
    if (precision == 0)
      precision = 1;
    int exponent = decimal(digits, value, precision);
    scientific = exponent < -4 || exponent >= precision;
    precision = scientific ? precision - 1 : precision - 1 - exponent;
    trim = !s->alternate;
    if (precision > MAX_PRECISION)
      precision = MAX_PRECISION;
  }

  int exponent = 0;
  if (scientific)
  {
    exponent = decimal(digits, value, precision + 1);
    text[length++] = digits[0];
    text[length++] = '.';
    memcpy(text + length, digits + 1, precision);
    length += precision;
  }
  else
  {
    JSDTOATempMem memory;
    length = js_dtoa(text, value, 10, precision, JS_DTOA_FORMAT_FRAC | JS_DTOA_EXP_DISABLED, &memory);
    round_to_even(text + length - 1, value, precision);
    if (precision == 0)
      text[length++] = '.';
  }

  if (trim)
    while (text[length - 1] == '0')
      length--;
  if (text[length - 1] == '.' && !s->alternate)
    length--;

  if (scientific)
  {
    text[length++] = s->upper ? 'E' : 'e';
    text[length++] = exponent < 0 ? '-' : '+';
    exponent = abs(exponent);
    if (exponent >= 100)
      text[length++] = '0' + exponent / 100;
    text[length++] = '0' + exponent / 10 % 10;
    text[length++] = '0' + exponent % 10;
  }
  put_padded(o, s, prefix, 0, text, length);
}

static int read_number(const char **format)
{
  int number = 0;
  for (; **format >= '0' && **format <= '9'; ++*format)
    number = number * 10 + **format - '0';
  return number;
}

int vsnprintf(char *restrict to, size_t size, const char *restrict format, va_list args)
{
  output o = {to, size ? size - 1 : 0, 0};

  while (*format)
  {
    const char *start = format;
    while (*format && *format != '%')
      format++;
    put(&o, start, format - start);
    if (!*format)
      break;

    spec s = {.precision = -1};
    for (format++;; format++)
    {
      if (*format == '-')
        s.left = true;
      else if (*format == '+')
        s.plus = true;
      else if (*format == ' ')
        s.space = true;
      else if (*format == '0')
        s.zero = true;
      else if (*format == '#')
        s.alternate = true;
      else
        break;
    }

    if (*format == '*')
    {
      format++;
      s.width = va_arg(args, int);
      if (s.width < 0)
      {
        s.left = true;
        s.width = -s.width;
      }
    }
    else
      s.width = read_number(&format);

    if (*format == '.')
    {
      format++;
      if (*format == '*')
      {
        format++;
        s.precision = va_arg(args, int);
      }
      else
        s.precision = read_number(&format);
    }

    /* The number of bytes of an integer. All long types have 8. */
    int bytes = 4;
    for (;; format++)
    {
      if (*format == 'h')
        bytes /= 2;
      else if (*format == 'l' || *format == 'z' || *format == 'j' || *format == 't')
        bytes = 8;
      else
        break;
    }

    char conversion = *format++;
    s.upper = conversion >= 'A' && conversion <= 'Z';
    switch (conversion)
    {
    case 'd':
    case 'i':
    {
      int64_t value = bytes == 8 ? va_arg(args, int64_t) : va_arg(args, int);
      if (bytes == 2)
        value = (int16_t)value;
      else if (bytes == 1)
        value = (int8_t)value;
      put_integer(&o, &s, sign_of(&s, value < 0), value < 0 ? -(uint64_t)value : value, 10);
      break;
    }
    case 'u':
    case 'o':
    case 'x':
    case 'X':
    {
      uint64_t value = bytes == 8 ? va_arg(args, uint64_t) : va_arg(args, unsigned);
      if (bytes < 4)
        value &= (1u << bytes * 8) - 1;
      bool prefix = s.alternate && value && (conversion | 32) == 'x';
      put_integer(&o, &s, prefix ? s.upper ? "0X" : "0x" : "", value, conversion == 'u' ? 10 : conversion == 'o' ? 8 : 16);
      break;
    }
    case 'p':
      put_integer(&o, &s, "0x", (uintptr_t)va_arg(args, void *), 16);
      break;
    case 'e':
    case 'E':
    case 'f':
    case 'F':
    case 'g':
    case 'G':
      put_double(&o, &s, conversion | 32, va_arg(args, double));
      break;
    case 'c':
    {
      char c = va_arg(args, int);
      s.zero = false;
      put_padded(&o, &s, "", 0, &c, 1);
      break;
    }
    case 's':
    {
      const char *text = va_arg(args, const char *);
      if (!text)
        text = "(null)";
      size_t length = 0;
      while ((s.precision < 0 || length < (size_t)s.precision) && text[length])
        length++;
      s.zero = false;
      put_padded(&o, &s, "", 0, text, length);
      break;
    }
    case '%':
      put(&o, "%", 1);
      break;
    default:
      abort();
    }
  }

  if (size)
    to[o.length < size ? o.length : size - 1] = 0;
  return o.length;
}

int snprintf(char *restrict to, size_t size, const char *restrict format, ...)
{
  va_list args;
  va_start(args, format);
  int length = vsnprintf(to, size, format, args);
  va_end(args);
  return length;
}
