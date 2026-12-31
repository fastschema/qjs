/* Support for copies of a runtime, see snapshot.go. A copy has the memory of the
 * original, so everything that must differ is set again here. */
#include "qjs.h"
#include <stdio.h>
#include <unistd.h>
#include <wasi/libc-environ.h>

static uint64_t random_state;
/* The performance object that QuickJS has created. */
static JSValue performance_object = JS_UNDEFINED;
/* Is not 0 when a file was opened. Copies of the memory do not include open files. */
static int files_opened;

/* The linker replaces all calls of __wasilibc_nocwd_openat_nomode, see qjswasm.cmake. */
int __real___wasilibc_nocwd_openat_nomode(int fd, const char *path, int oflag);
int __wrap___wasilibc_nocwd_openat_nomode(int fd, const char *path, int oflag)
{
    int result = __real___wasilibc_nocwd_openat_nomode(fd, path, oflag);
    if (result >= 0)
        files_opened = 1;
    return result;
}

static int seed_random(void)
{
    if (getentropy(&random_state, sizeof(random_state)) != 0)
        return -1;
    if (random_state == 0)
        random_state = 1;
    return 0;
}

/* Like Math.random of QuickJS, which has a state that can not be set. */
static JSValue js_random(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    uint64_t x = random_state;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    random_state = x;
    return JS_NewFloat64(ctx, (double)((x * 0x2545F4914F6CDD1D) >> 11) * 0x1p-53);
}

int qjs_init_state(JSContext *ctx)
{
    if (seed_random() < 0)
        return -1;

    JSValue global = JS_GetGlobalObject(ctx);
    JSValue math = JS_GetPropertyStr(ctx, global, "Math");
    int result = JS_DefinePropertyValueStr(
        ctx, math, "random", JS_NewCFunction(ctx, js_random, "random", 0),
        JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
    JS_FreeValue(ctx, math);

    performance_object = JS_GetPropertyStr(ctx, global, "performance");
    JS_FreeValue(ctx, global);
    return result < 0 ? -1 : 0;
}

void qjs_free_state(JSContext *ctx)
{
    JS_FreeValue(ctx, performance_object);
    performance_object = JS_UNDEFINED;
}

/* Lets performance.now start at 0, unless a script has replaced the object. */
static int reset_performance(JSContext *ctx)
{
    JSValue global = JS_GetGlobalObject(ctx);
    JSAtom name = JS_NewAtom(ctx, "performance");
    JSPropertyDescriptor desc;
    int result = JS_GetOwnProperty(ctx, &desc, global, name);

    if (result > 0)
    {
        bool original = JS_VALUE_GET_TAG(desc.value) == JS_TAG_OBJECT &&
                        JS_IsStrictEqual(ctx, desc.value, performance_object) &&
                        (desc.flags & JS_PROP_CONFIGURABLE);
        JS_FreeValue(ctx, desc.value);
        JS_FreeValue(ctx, desc.getter);
        JS_FreeValue(ctx, desc.setter);

        if (original)
        {
            result = JS_AddPerformance(ctx);
            JS_FreeValue(ctx, performance_object);
            performance_object = JS_GetPropertyStr(ctx, global, "performance");
        }
    }

    JS_FreeAtom(ctx, name);
    JS_FreeValue(ctx, global);
    return result < 0 ? -1 : 0;
}

/* Prepares the memory to be copied. A copy can use spare_memory bytes before its
 * memory must grow. Returns the address where the state starts. The stack is before
 * it, and has no content between two calls. */
uint32_t QJS_PrepareSnapshot(QJSRuntime *qjs, size_t spare_memory)
{
    JS_RunGC(qjs->runtime);
    free(malloc(spare_memory));
    fflush(NULL);
    files_opened = 0;
    return QJS_WASM_STACK_SIZE;
}

/* Must be called first in a copy. Returns -1 if it can not be used. */
int QJS_StartCopy(
    QJSRuntime *qjs,
    size_t memory_limit,
    size_t max_stack_size,
    size_t max_execution_time,
    size_t gc_threshold,
    int read_environment)
{
    if (read_environment)
        __wasilibc_initialize_environ();
    if (seed_random() < 0 || reset_performance(qjs->context) < 0)
        return -1;

    qjs_set_limits(qjs->runtime, memory_limit, max_stack_size, gc_threshold);
    qjs_set_execution_timeout(qjs->runtime, max_execution_time);

    void *memory = js_malloc_rt(qjs->runtime, 1024);
    js_free_rt(qjs->runtime, memory);
    return memory ? 0 : -1;
}

/* Returns 0 if the memory can not be used for another copy. */
int QJS_EndCopy(void)
{
    fflush(NULL);
    return !files_opened;
}
