/* The memory of an instance, and what the C code has instead of global variables.
 *
 * One read-only copy of the machine code serves all instances, so it has no data that can be
 * written. Everything that an instance changes is in its own region, which has 4 GiB on
 * processors with 64 bits:
 *
 *   STACK_SIZE bytes    the stack
 *   CONTROL_SIZE bytes  control, which Go also uses
 *   struct state        all variables
 *   ...                 the memory of malloc
 *
 * The code finds the region with the stack pointer, because it starts at a multiple of
 * REGION_ALIGNMENT, and the stack is in the first part of that size. An address that Go uses is
 * the distance to the start. With 64 bits, these are the lower 32 bits of a pointer. */
#ifndef QJS_STATE_H
#define QJS_STATE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "engine/quickjs.h"

/* These must match layout_64.go and layout_arm.go. */
#if UINTPTR_MAX > UINT32_MAX
#define REGION_ALIGNMENT (UINT64_C(4) << 30)
#define STACK_SIZE (UINT64_C(16) << 20)
#else
#define REGION_ALIGNMENT (16u << 20)
#define STACK_SIZE (6u << 20)
#endif
#define CONTROL_SIZE 4096
#define TEXT_SIZE (CONTROL_SIZE - 19 * 8)

/* What Go must do. It is HOST_DONE when the function has returned. */
enum
{
  HOST_DONE,
  HOST_ABORT,
  HOST_GROW,
  HOST_YIELD,
  /* The second argument is 1 if the time is only for the execution time limit. */
  HOST_CLOCK,
  HOST_RANDOM,
  HOST_SLEEP,
  HOST_CALL_GO,
  HOST_WAIT,
  HOST_RELEASE_GO,
  HOST_FILE,
  /* Returns the address of more memory of the given size that can be written and executed, or 0 when
   * there is none. It is always near the other memory of the instance, and is never given back. */
  HOST_CODE_MEMORY,
  /* Returns a function of the system for machine code, see CODE_PROTECT. */
  HOST_CODE_FUNCTION,
  /* The arguments are the address and the size of machine code that has changed. */
  HOST_FLUSH_CODE,
};

/* The first argument of HOST_CODE_FUNCTION. The result is 0 when the system needs no function. */
enum
{
  /* void (*)(int): with 0 this thread can write to machine code and not run it, with 1 it is the other way. */
  CODE_PROTECT,
  /* void (*)(void *, size_t): must be called when machine code has changed. FLUSH_IN_GO means HOST_FLUSH_CODE. */
  CODE_FLUSH,
};
#define FLUSH_IN_GO 1

/* The first argument of HOST_FILE. The result is negative after an error, see errno.h. */
enum
{
  FILE_OPEN,
  FILE_CLOSE,
  FILE_READ,
  FILE_WRITE,
  FILE_SEEK,
  FILE_STAT,
  FILE_LSTAT,
  FILE_LIST,
  FILE_MKDIR,
  FILE_REMOVE,
  FILE_RENAME,
  FILE_UTIMES,
};

/* Must match control in instance.go and the offsets in entry.S. */
typedef struct
{
  uint64_t go_sp;
  uint64_t c_sp;
  uint64_t reason;
  /* The arguments of a call, and then its result. */
  uint64_t args[16];
  /* Short strings and packed values, so that they need no malloc. Each call can change it. */
  char text[TEXT_SIZE];
} control;

/* The state of malloc, see libc/malloc.c. */
#define MALLOC_ROWS 28
#define MALLOC_COLUMNS 16

typedef struct
{
  /* The memory from top to end was never used, or was given back. It only contains zeros
   * from clean on, except for the first 8 bytes, which belong to the block before. */
  uint8_t *top, *end, *clean;
  uint32_t rows;
  uint16_t columns[MALLOC_ROWS];
  struct free_block *bins[MALLOC_ROWS][MALLOC_COLUMNS];
} malloc_state;

typedef struct FILE
{
  int fd;
  bool used, error, eof, writing;
  /* buffer holds the bytes from start to end, which were read or must be written. */
  uint32_t start, end;
  uint8_t *buffer;
} FILE;

#define MAX_FILES 64

typedef struct
{
  /* Go also uses this. */
  malloc_state heap;

  int error;
  char **environment;
  FILE files[MAX_FILES];

  /* engine/ext.c */
  uintptr_t stack_floor;
  int (*interrupt_handler)(JSContext *, void *);
  void *interrupt_opaque;
  JSRuntime *interrupt_runtime;
  void (*finalizer)(JSRuntime *, void *);
  void *finalizer_arg;
  JSValue other_builtins;
  int stack_trace_limit;
  JSValue stack_trace_limit_value;
  JSValue prepare_stack_trace;
  bool preparing_stack_trace;
  int64_t performance_origin;
  /* What qjs_start has set, and the object performance. */
  uint64_t start_random;
  double start_time;
  void *performance;

  /* eval.c, function.c, helpers.c and proxy.c */
  JSValue go_module_loader;
  JSClassID go_function_class_id, go_value_class_id;
  JSAtom prototype_atom;
  /* Hidden property that ties a Go value to the lifetime of an object. */
  JSAtom go_value_atom;
  /* Compiled when it is needed for the first time. */
  JSValue async_factory;
  /* The number of Go functions that are running. */
  int host_depth;
  uint64_t exec_timeout_ms, exec_deadline_ms;
  /* The forEach functions of QuickJS. */
  JSValue map_for_each, set_for_each;
  /* The number of values that collect_entry has added to its array. */
  uint32_t collected;
  /* Prototype of the QJS_PROXY_VALUE objects. */
  JSValue proxy_value_proto;

  /* std/quickjs-libc.c */
  uint64_t pending_signals;

#if defined(__aarch64__)
  /* engine/regvm-jit-a64.h: see HOST_CODE_FUNCTION. Writing is true while this thread can write to machine code. */
  void (*code_protect)(int);
  uintptr_t code_flush;
  bool code_writing;
#endif
} state;

static inline __attribute__((always_inline, const)) uint8_t *region_start(void)
{
  uintptr_t sp;
#if defined(__x86_64__)
  __asm__("mov %%rsp, %0" : "=r"(sp));
#elif defined(__aarch64__)
  __asm__("mov %0, sp" : "=r"(sp));
#elif defined(__arm__)
  __asm__("mov %0, sp" : "=r"(sp));
#endif
  return (uint8_t *)(sp & ~(uintptr_t)(REGION_ALIGNMENT - 1));
}

#define CONTROL ((control *)(region_start() + STACK_SIZE))
#define STATE ((state *)(region_start() + STACK_SIZE + CONTROL_SIZE))

void malloc_init(void);
bool malloc_is_used(void *memory);
void malloc_clear(void);

/* Lets Go do something and returns its result. */
uint64_t host(int reason, uint64_t a, uint64_t b, uint64_t c, uint64_t d);

/* A script, a job or a timer has ended. What WeakRef kept alive for it may go, unless a Go function that other
   scripts wait for started it. */
static inline void qjs_end_job(JSRuntime *rt)
{
  if (STATE->host_depth == 0)
    JS_ClearKeptObjects(rt);
}

/* Conversions between pointers and the addresses that Go uses. */
static inline uint32_t address_of(const void *pointer)
{
#if UINTPTR_MAX > UINT32_MAX
  return (uint32_t)(uintptr_t)pointer;
#else
  return pointer ? (const uint8_t *)pointer - region_start() : 0;
#endif
}
static inline void *pointer_to(uint64_t address)
{
  return (uint32_t)address ? region_start() + (uint32_t)address : NULL;
}

#endif
