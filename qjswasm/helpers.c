#include "qjs.h"
#include <sys/stat.h>
#include <limits.h>
#include <float.h>
#include <math.h>
#include <unistd.h>

#ifdef QJS_DEBUG_RUNTIME_ADDRESS
/**
 * Allocates a random-sized block of memory to randomize address space layout.
 * This helps in debugging by ensuring runtime objects are allocated at different
 * addresses on each run, making pointer-related bugs more apparent.
 */
void randomize_address_space(void)
{
    static unsigned int call_counter = 0;
    int stack_variable;

    // Generate entropy from multiple sources for better randomization
    unsigned int entropy = (unsigned int)((uintptr_t)&stack_variable ^ // Stack address (varies per call)
                                          (uintptr_t)time(NULL) ^      // Current time
                                          (uintptr_t)clock() ^         // Clock ticks (higher resolution)
                                          (++call_counter)             // Incremental counter
    );

    // Allocate 1-1024 bytes to perturb the address space
    size_t allocation_size = (entropy % 1024) + 1;
    volatile void *random_allocation = malloc(allocation_size);

    // Note: Intentionally not freeing to affect subsequent allocations
    // Touch the allocated memory to ensure it's not optimized away
    if (random_allocation)
    {
        *((volatile char *)random_allocation) = 0;
    }
}
#endif

JSValue JS_NewNull() { return JS_NULL; }
JSValue JS_NewUndefined() { return JS_UNDEFINED; }
JSValue JS_NewUninitialized() { return JS_UNINITIALIZED; }

JSValue QJS_ThrowSyntaxError(JSContext *ctx, const char *fmt)
{
    return JS_ThrowSyntaxError(ctx, "%s", fmt);
}
JSValue QJS_ThrowTypeError(JSContext *ctx, const char *fmt)
{
    return JS_ThrowTypeError(ctx, "%s", fmt);
}
JSValue QJS_ThrowReferenceError(JSContext *ctx, const char *fmt)
{
    return JS_ThrowReferenceError(ctx, "%s", fmt);
}
JSValue QJS_ThrowRangeError(JSContext *ctx, const char *fmt)
{
    return JS_ThrowRangeError(ctx, "%s", fmt);
}
JSValue QJS_ThrowInternalError(JSContext *ctx, const char *fmt)
{
    return JS_ThrowInternalError(ctx, "%s", fmt);
}

/*
 * Execution time limit.
 *
 * The limit applies to each call from Go into the runtime. Go clears
 * exec_deadline_ms before an outermost call, and the first check after that
 * starts the clock.
 */
static uint64_t exec_timeout_ms;
static uint64_t exec_deadline_ms;

static uint64_t monotonic_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

static bool exec_expired(void)
{
    if (exec_timeout_ms == 0)
        return false;

    uint64_t now = monotonic_ms();
    if (exec_deadline_ms == 0)
        exec_deadline_ms = now + exec_timeout_ms + 1; // now is rounded down

    return now >= exec_deadline_ms;
}

static int exec_interrupt_handler(JSContext *ctx, void *opaque)
{
    return exec_expired();
}

void qjs_set_execution_timeout(JSRuntime *rt, uint64_t timeout_ms)
{
    exec_timeout_ms = timeout_ms;
    if (timeout_ms > 0)
        JS_SetInterruptHandler(rt, exec_interrupt_handler, NULL);
}

/* Address of the deadline, so that Go can clear it without an extra call. */
uint64_t *QJS_ExecDeadline(void)
{
    return &exec_deadline_ms;
}

/* Wait until the next timer is due. Other goroutines can use the runtime in the
 * meantime. The host returns early when one did, because it may have settled a
 * promise. */
static void wait_for_work(int delay_ms)
{
    if (delay_ms < 0)
        delay_ms = 1000;

    if (exec_timeout_ms > 0)
    {
        uint64_t now = monotonic_ms();
        uint64_t left = exec_deadline_ms > now ? exec_deadline_ms - now : 0;
        if ((uint64_t)delay_ms > left)
            delay_ms = (int)left;
    }

    if (delay_ms > 0)
        jsWait((uint32_t)delay_ms);
}

/* Like js_std_loop, but stops when the execution time limit is reached.
 * Returns true if an exception is pending. */
bool qjs_loop(JSContext *ctx)
{
    for (;;)
    {
        if (exec_expired())
        {
            JS_ThrowInternalError(ctx, "interrupted");
            return true;
        }

        int delay_ms = js_std_loop_once(ctx);
        if (delay_ms == -2 || delay_ms == -1)
            return JS_HasException(ctx);
        if (delay_ms > 0)
            wait_for_work(delay_ms);
    }
}

/* Like js_std_await, but stops when the execution time limit is reached and
 * does not keep the CPU busy while it waits. Consumes a promise. */
JSValue QJS_Await(JSContext *ctx, JSValue obj)
{
    for (;;)
    {
        JSValue ret;

        switch (JS_PromiseState(ctx, obj))
        {
        case JS_PROMISE_FULFILLED:
            ret = JS_PromiseResult(ctx, obj);
            JS_FreeValue(ctx, obj);
            return ret;
        case JS_PROMISE_REJECTED:
            ret = JS_Throw(ctx, JS_PromiseResult(ctx, obj));
            JS_FreeValue(ctx, obj);
            return ret;
        case JS_PROMISE_PENDING:
            break;
        default:
            return obj; /* not a promise */
        }

        if (exec_expired())
        {
            JS_FreeValue(ctx, obj);
            return JS_ThrowInternalError(ctx, "interrupted");
        }

        int delay_ms = js_std_loop_once(ctx);
        if (delay_ms == -2)
            js_std_dump_error(ctx);
        else if (delay_ms != 0 && JS_PromiseState(ctx, obj) == JS_PROMISE_PENDING)
            wait_for_work(delay_ms);
    }
}

/*
 * Copies a C string into the same allocation as its packed address (high 32
 * bits) and length (low 32 bits), and releases the original. A single free()
 * on the returned pointer releases everything. The string can contain NUL.
 */
static uint64_t *pack_cstring(JSContext *ctx, const char *str, size_t len)
{
    if (!str)
        return NULL;

    uint64_t *result = malloc(sizeof(uint64_t) + len + 1);
    if (result)
    {
        char *copy = (char *)(result + 1);
        memcpy(copy, str, len + 1);
        *result = ((uint64_t)(uintptr_t)copy << 32) | (uint32_t)len;
    }

    JS_FreeCString(ctx, str);
    return result;
}

// Copied from "quickjs/qjs.c"
#ifndef countof
#define countof(x) (sizeof(x) / sizeof((x)[0]))
#ifndef endof
#define endof(x) ((x) + countof(x))
#endif
#endif

static JSValue js_gc(
    JSContext *ctx,
    JSValue this_val,
    int argc,
    JSValue *argv)
{
    JS_RunGC(JS_GetRuntime(ctx));
    return JS_UNDEFINED;
}

static JSValue js_navigator_get_userAgent(JSContext *ctx, JSValue this_val)
{
    char version[32];
    snprintf(version, sizeof(version), "quickjs-ng/%s", JS_GetVersion());
    return JS_NewString(ctx, version);
}

static const JSCFunctionListEntry global_obj[] = {
    JS_CFUNC_DEF("gc", 0, js_gc),
};

static const JSCFunctionListEntry navigator_proto_funcs[] = {
    JS_CGETSET_DEF2("userAgent", js_navigator_get_userAgent, NULL, JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE),
    JS_PROP_STRING_DEF("[Symbol.toStringTag]", "Navigator", JS_PROP_CONFIGURABLE),
};

void js_set_global_objs(JSContext *ctx)
{
    JSValue global = JS_GetGlobalObject(ctx);
    JS_SetPropertyFunctionList(
        ctx,
        global,
        global_obj,
        countof(global_obj));
    JSValue navigator_proto = JS_NewObject(ctx);
    JS_SetPropertyFunctionList(
        ctx,
        navigator_proto,
        navigator_proto_funcs,
        countof(navigator_proto_funcs));
    JSValue navigator = JS_NewObjectProto(ctx, navigator_proto);
    JS_DefinePropertyValueStr(
        ctx,
        global,
        "navigator",
        navigator,
        JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE);

    JS_FreeValue(ctx, global);
    JS_FreeValue(ctx, navigator_proto);

    js_std_add_helpers(ctx, 0, 0);

    /* make 'std' and 'os' visible to non module code */
    const char *str =
        "import * as bjson from 'qjs:bjson';\n"
        "import * as std from 'qjs:std';\n"
        "import * as os from 'qjs:os';\n"
        "globalThis.bjson = bjson;\n"
        "globalThis.std = std;\n"
        "globalThis.os = os;\n"
        "globalThis.setTimeout = os.setTimeout;\n"
        "globalThis.setInterval = os.setInterval;\n"
        "globalThis.clearTimeout = os.clearTimeout;\n"
        "globalThis.clearInterval = os.clearInterval;\n";

    QJSEvalOptions opts = {
        .buf = str,
        .buf_len = strlen(str),
        .filename = "<init_global>",
        .eval_flags = JS_EVAL_TYPE_MODULE};

    JSValue val = QJS_Eval(ctx, opts);
    if (JS_IsException(val))
    {
        js_std_dump_error(ctx);
        exit(1);
    }
    JS_FreeValue(ctx, val);
}

bool file_exists(const char *path)
{
    struct stat path_stat;
    // Perform a stat() system call to get information about the path
    if (stat(path, &path_stat) != 0)
    {
        // If stat() returns a non-zero value, an error occurred (e.g., the path doesn't exist)
        return false;
    }
    // Use the S_ISREG macro to check if the path is a regular file
    return S_ISREG(path_stat.st_mode);
}

// Remove trailing slashes from a given path
void remove_trailing_slashes(char *path)
{
    size_t len = strlen(path);
    while (len > 0 && path[len - 1] == '/')
    {
        path[--len] = '\0';
    }
}

/* Allocate a new string by appending `suffix` to `base` */
char *append_suffix(const char *base, const char *suffix)
{
    size_t base_len = strlen(base);
    size_t suffix_len = strlen(suffix);
    char *result = malloc(base_len + suffix_len + 1);
    if (result)
    {
        strcpy(result, base);
        strcat(result, suffix);
    }
    return result;
}

bool input_is_file(QJSEvalOptions opts)
{
    bool has_bytecode = opts.bytecode_buf != NULL;
    bool has_script = opts.buf != NULL;
    return !has_bytecode && !has_script;
}

char *detect_entry_point(char *module_name)
{
    char *module_path = strdup(module_name);
    if (!module_path)
        return NULL;

    remove_trailing_slashes(module_path);

    if (file_exists(module_path))
        return module_path;

    const char *suffixes[] = {".js", ".mjs", "/index.js", "/index.mjs"};
    size_t num_suffixes = sizeof(suffixes) / sizeof(suffixes[0]);

    for (size_t i = 0; i < num_suffixes; i++)
    {
        char *candidate = append_suffix(module_path, suffixes[i]);
        if (!candidate)
            continue; // Allocation failure: skip to next suffix
        if (file_exists(candidate))
        {
            free(module_path);
            return candidate;
        }
    }
    free(module_path);

    return module_name;
}

bool QJS_IsUndefined(JSValue val)
{
    return JS_IsUndefined(val);
}

bool QJS_IsException(JSValue val)
{
    return JS_IsException(val);
}

bool QJS_IsError(JSContext *ctx, JSValue val)
{
    return JS_IsError(val);
}

bool QJS_IsUninitialized(JSValue val)
{
    return JS_IsUninitialized(val);
}

bool QJS_IsString(JSValue val)
{
    return JS_IsString(val);
}

bool QJS_IsSymbol(JSValue val)
{
    return JS_IsSymbol(val);
}

bool QJS_IsPromise(JSContext *ctx, JSValue v)
{
    JSPromiseStateEnum state = JS_PromiseState(ctx, v);
    if (state == JS_PROMISE_PENDING ||
        state == JS_PROMISE_FULFILLED ||
        state == JS_PROMISE_REJECTED)
    {
        return true;
    }
    return false;
}

bool QJS_IsFunction(JSContext *ctx, JSValue v)
{
    return JS_IsFunction(ctx, v);
}

bool QJS_IsConstructor(JSContext *ctx, JSValue v)
{
    return JS_IsConstructor(ctx, v);
}

bool QJS_IsInstanceOf(JSContext *ctx, JSValue v, JSValue obj)
{
    int result = JS_IsInstanceOf(ctx, v, obj);
    if (result < 0) // Symbol.hasInstance can throw
        qjs_drop_exception(ctx);
    return result > 0;
}

bool QJS_IsObject(JSValue v)
{
    return JS_IsObject(v);
}

bool QJS_IsNumber(JSValue v)
{
    return JS_IsNumber(v);
}

bool QJS_IsBigInt(JSValue v)
{
    return JS_IsBigInt(v);
}

bool QJS_IsBool(JSValue v)
{
    return JS_IsBool(v);
}

bool QJS_IsNull(JSValue v)
{
    return JS_IsNull(v);
}

bool QJS_IsArray(JSValue v)
{
    return JS_IsArray(v);
}

/**
 * Converts a JSValue to a C string and returns a packed uint64_t value
 * containing both the string's memory address (high 32 bits) and length (low 32 bits).
 * NOTE: The caller must free() the returned pointer, which also releases the string.
 * NOTE: This assumes a 32-bit memory model (as in WebAssembly 1.0).
 */
uint64_t *QJS_ToCString(JSContext *ctx, JSValueConst val)
{
    size_t len = 0;
    const char *str = JS_ToCStringLen(ctx, &len, val);
    return pack_cstring(ctx, str, len);
}

/**
 * Like QJS_ToCString, but does not throw. A symbol is described as in
 * JavaScript, and an object that can not be converted is "[object Object]".
 */
uint64_t *QJS_ToDisplayString(JSContext *ctx, JSValueConst val)
{
    size_t len = 0;
    const char *str;

    if (JS_IsSymbol(val))
    {
        JSValue desc = JS_GetPropertyStr(ctx, val, "description");
        str = JS_IsString(desc) ? JS_ToCStringLen(ctx, &len, desc) : NULL;
        JS_FreeValue(ctx, desc);
        qjs_drop_exception(ctx);

        size_t size = len + sizeof("Symbol()");
        char *text = malloc(size);
        if (!text)
        {
            if (str)
                JS_FreeCString(ctx, str);
            return NULL;
        }
        memcpy(text, "Symbol(", 7);
        if (str)
        {
            memcpy(text + 7, str, len);
            JS_FreeCString(ctx, str);
        }
        memcpy(text + 7 + len, ")", 2);

        JSValue result = JS_NewStringLen(ctx, text, size - 1);
        free(text);
        str = JS_ToCStringLen(ctx, &len, result);
        JS_FreeValue(ctx, result);
        return pack_cstring(ctx, str, len);
    }

    str = JS_ToCStringLen(ctx, &len, val);
    if (!str)
    {
        qjs_drop_exception(ctx);
        JSValue result = JS_NewString(ctx, "[object Object]");
        str = JS_ToCStringLen(ctx, &len, result);
        JS_FreeValue(ctx, result);
    }
    return pack_cstring(ctx, str, len);
}

/* Drops the pending exception, if there is one. */
void qjs_drop_exception(JSContext *ctx)
{
    if (JS_HasException(ctx))
        JS_FreeValue(ctx, JS_GetException(ctx));
}

/* Returns the type of a value without running any script. Keep the numbers in
 * sync with the Kind constants in value.go. */
int QJS_GetKind(JSContext *ctx, JSValue v)
{
    switch (JS_VALUE_GET_NORM_TAG(v))
    {
    case JS_TAG_UNDEFINED:
        return 1;
    case JS_TAG_NULL:
        return 2;
    case JS_TAG_BOOL:
        return 3;
    case JS_TAG_INT:
    case JS_TAG_FLOAT64:
        return 4;
    case JS_TAG_BIG_INT:
    case JS_TAG_SHORT_BIG_INT:
        return 5;
    case JS_TAG_STRING:
    case JS_TAG_STRING_ROPE:
        return 6;
    case JS_TAG_SYMBOL:
        return 7;
    case JS_TAG_OBJECT:
        break;
    default:
        return 0;
    }

    if (JS_IsError(v))
        return 9;
    if (JS_IsFunction(ctx, v))
        return 10;
    if (JS_IsArray(v))
        return 11;
    if (JS_IsDate(v))
        return 12;
    if (JS_IsRegExp(v))
        return 13;
    if (JS_IsMap(v))
        return 14;
    if (JS_IsSet(v))
        return 15;
    if (JS_IsArrayBuffer(v))
        return 16;
    if (JS_GetTypedArrayType(v) >= 0)
        return 17;
    if (JS_IsDataView(v))
        return 18;
    if (JS_IsPromise(v))
        return 19;
    if (qjs_is_proxy_value(ctx, v))
        return 20;
    return 8; /* any other object */
}

int64_t QJS_ToInt64(JSContext *ctx, JSValue val)
{
    int64_t i64;
    int ret = JS_ToInt64(ctx, &i64, val);
    if (ret != 0)
    {
        return 0;
    }
    return i64;
}

int32_t QJS_ToInt32(JSContext *ctx, JSValue val)
{
    int32_t i32;
    int ret = JS_ToInt32(ctx, &i32, val);
    if (ret != 0)
    {
        return 0;
    }

    return i32;
}

uint32_t QJS_ToUint32(JSContext *ctx, JSValue val)
{
    uint32_t u32;
    int ret = JS_ToUint32(ctx, &u32, val);
    if (ret != 0)
    {
        return 0;
    }
    return u32;
}

double QJS_ToFloat64(JSContext *ctx, JSValue val)
{
    double d;
    int ret = JS_ToFloat64(ctx, &d, val);
    if (ret != 0)
    {
        return 0.0;
    }
    return d;
}

double QJS_ToEpochTime(JSContext *ctx, JSValue val)
{
    // val is JSValue create from JS_NewDate
    // First check if val is a Date object
    if (!JS_IsDate(val))
    {
        return NAN;
    }

    // Get the "getTime" method from the Date object
    JSAtom getTime_atom = JS_NewAtom(ctx, "getTime");
    JSValue getTime_func = JS_GetProperty(ctx, val, getTime_atom);
    JS_FreeAtom(ctx, getTime_atom);

    if (JS_IsException(getTime_func))
    {
        qjs_drop_exception(ctx);
        return NAN;
    }

    // Call getTime() method
    JSValue result = JS_Call(ctx, getTime_func, val, 0, NULL);
    JS_FreeValue(ctx, getTime_func);

    if (JS_IsException(result))
    {
        qjs_drop_exception(ctx);
        return NAN;
    }

    // A script can replace getTime, so the result can be any value.
    double epoch_ms = JS_IsNumber(result) ? QJS_ToFloat64(ctx, result) : NAN;
    JS_FreeValue(ctx, result);

    return epoch_ms;
}

JSValue QJS_NewString(JSContext *ctx, const char *str)
{
    return JS_NewString(ctx, str);
}

/* The string can contain NUL. */
JSValue QJS_NewStringLen(JSContext *ctx, const char *str, size_t len)
{
    return JS_NewStringLen(ctx, str, len);
}

JSValue QJS_NewInt64(JSContext *ctx, int64_t val)
{
    return JS_NewInt64(ctx, val);
}

JSValue QJS_NewUint32(JSContext *ctx, uint32_t val)
{
    return JS_NewUint32(ctx, val);
}

JSValue QJS_NewInt32(JSContext *ctx, int32_t val)
{
    return JS_NewInt32(ctx, val);
}

JSValue QJS_NewBigInt64(JSContext *ctx, int64_t val)
{
    return JS_NewBigInt64(ctx, val);
}

JSValue QJS_NewBigUint64(JSContext *ctx, uint64_t val)
{
    return JS_NewBigUint64(ctx, val);
}

JSValue QJS_NewFloat64(JSContext *ctx, uint64_t bits)
{
    double val = uint64_as_float64(bits); // Using the helper function from cutils.h
    return JS_NewFloat64(ctx, val);
}

/**
 * Converts a JSAtom to a C string and returns a packed uint64_t value
 * containing both the string's memory address (high 32 bits) and length (low 32 bits).
 * NOTE: The caller must free() the returned pointer, which also releases the string.
 */
uint64_t *QJS_AtomToCString(JSContext *ctx, JSAtom atom)
{
    size_t len = 0;
    const char *str = JS_AtomToCStringLen(ctx, &len, atom);
    return pack_cstring(ctx, str, len);
}

// returns a packed uint64_t value containing both the string's memory address (high 32 bits) and length (low 32 bits).
static uint64_t *get_own_properties(JSContext *ctx, JSValue v, int flags)
{
    JSPropertyEnum *ptr;
    uint32_t size;

    int result = JS_GetOwnPropertyNames(
        ctx,
        &ptr,
        &size,
        v,
        flags);

    if (result < 0)
    {
        return NULL;
    }

    // The property that refers to a Go value is an internal detail.
    for (uint32_t i = 0; i < size; i++)
    {
        if (qjs_is_go_value_atom(ptr[i].atom))
        {
            JS_FreeAtom(ctx, ptr[i].atom);
            memmove(ptr + i, ptr + i + 1, (size - i - 1) * sizeof(JSPropertyEnum));
            size--;
            break;
        }
    }

    // Copy the entries next to the packed value, so that a single free() releases
    // both. The caller owns the atoms.
    size_t entries_size = size * sizeof(JSPropertyEnum);
    uint64_t *packed_result = malloc(sizeof(uint64_t) + entries_size);
    if (!packed_result)
    {
        JS_FreePropertyEnum(ctx, ptr, size);
        return NULL;
    }

    if (entries_size > 0)
        memcpy(packed_result + 1, ptr, entries_size);
    js_free(ctx, ptr);

    // Pack the pointer and size into the allocated memory
    *packed_result = ((uint64_t)(uintptr_t)(packed_result + 1) << 32) | (uint32_t)size;
    return packed_result;
}

uint64_t *QJS_GetOwnPropertyNames(JSContext *ctx, JSValue v)
{
    return get_own_properties(ctx, v, JS_GPN_STRING_MASK | JS_GPN_SYMBOL_MASK | JS_GPN_PRIVATE_MASK);
}

/* Like QJS_GetOwnPropertyNames, but only the properties that Object.keys returns. */
uint64_t *QJS_GetOwnEnumerableNames(JSContext *ctx, JSValue v)
{
    return get_own_properties(ctx, v, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY);
}

/* The forEach functions of QuickJS. */
static JSValue map_for_each = JS_UNDEFINED;
static JSValue set_for_each = JS_UNDEFINED;

static JSValue get_for_each(JSContext *ctx, const char *class_name)
{
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue ctor = JS_GetPropertyStr(ctx, global, class_name);
    JSValue proto = JS_GetPropertyStr(ctx, ctor, "prototype");
    JSValue func = JS_GetPropertyStr(ctx, proto, "forEach");
    JS_FreeValue(ctx, proto);
    JS_FreeValue(ctx, ctor);
    JS_FreeValue(ctx, global);
    return func;
}

int qjs_init_collections(JSContext *ctx)
{
    map_for_each = get_for_each(ctx, "Map");
    set_for_each = get_for_each(ctx, "Set");
    return JS_IsFunction(ctx, map_for_each) && JS_IsFunction(ctx, set_for_each) ? 0 : -1;
}

void qjs_free_collections(JSContext *ctx)
{
    JS_FreeValue(ctx, map_for_each);
    JS_FreeValue(ctx, set_for_each);
    map_for_each = JS_UNDEFINED;
    set_for_each = JS_UNDEFINED;
}

/* The number of values that collect_entry has added to its array. */
static uint32_t collected;

/* forEach calls this with the value, the key and the collection. */
static JSValue collect_entry(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv, int is_map, JSValueConst *data)
{
    if (is_map && JS_DefinePropertyValueUint32(ctx, data[0], collected++, JS_DupValue(ctx, argv[1]), JS_PROP_C_W_E) < 0)
        return JS_EXCEPTION;
    if (JS_DefinePropertyValueUint32(ctx, data[0], collected++, JS_DupValue(ctx, argv[0]), JS_PROP_C_W_E) < 0)
        return JS_EXCEPTION;
    return JS_UNDEFINED;
}

/* Returns an array with the values of a Set, or with the keys and values of a Map in
 * turn. */
JSValue QJS_GetEntries(JSContext *ctx, JSValue obj)
{
    bool is_map = JS_IsMap(obj);
    JSValue entries = JS_NewArray(ctx);
    if (JS_IsException(entries))
        return entries;

    collected = 0;
    JSValue result = JS_EXCEPTION;
    JSValue callback = JS_NewCFunctionData(ctx, collect_entry, 2, is_map, 1, &entries);
    if (!JS_IsException(callback))
        result = JS_Call(ctx, is_map ? map_for_each : set_for_each, obj, 1, &callback);
    JS_FreeValue(ctx, callback);

    if (JS_IsException(result))
    {
        JS_FreeValue(ctx, entries);
        return JS_EXCEPTION;
    }

    JS_FreeValue(ctx, result);
    return entries;
}

JSValue QJS_ParseJSON(JSContext *ctx, const char *buf, size_t len)
{
    JSValue obj = JS_ParseJSON(ctx, buf, len, "<parse_json>");
    return obj;
}

JSValue QJS_NewBool(JSContext *ctx, int val)
{
    return JS_NewBool(ctx, val == 0 ? 0 : 1);
}

uint64_t *QJS_GetArrayBuffer(JSContext *ctx, JSValue obj)
{
    size_t len = 0;
    uint8_t *arr = JS_GetArrayBuffer(ctx, &len, obj);

    if (!arr)
    {
        return NULL;
    }

    uint64_t *result = malloc(sizeof(uint64_t));
    if (!result)
    {
        return NULL; // Allocation failure
    }

    // Store the address of the arr in the high 32 bits and the length in the low 32 bits
    *result = ((uint64_t)(uintptr_t)arr << 32) | (uint32_t)len;
    return result;
}

uint64_t *QJS_JSONStringify(JSContext *ctx, JSValue v)
{
    JSValue json = JS_JSONStringify(ctx, v, JS_NULL, JS_NULL);
    if (JS_IsException(json))
        return NULL;

    size_t len = 0;
    const char *str = JS_ToCStringLen(ctx, &len, json);
    uint64_t *result = pack_cstring(ctx, str, len);
    JS_FreeValue(ctx, json);
    return result;
}

int QJS_SetPropertyUint32(JSContext *ctx, JSValue this_obj, uint64_t idx, JSValue val)
{
    uint32_t idx32 = (uint32_t)idx;
    return JS_SetPropertyUint32(ctx, this_obj, idx32, val);
}

JSValue QJS_GetPropertyUint32(JSContext *ctx, JSValue this_obj, uint32_t idx)
{
    uint32_t idx32 = (uint32_t)idx;
    return JS_GetPropertyUint32(ctx, this_obj, idx32);
}

/* Like JS_GetPropertyStr and JS_SetPropertyStr, but the name can contain NUL. */
JSValue QJS_GetPropertyStrLen(JSContext *ctx, JSValue this_obj, const char *name, size_t len)
{
    JSAtom atom = JS_NewAtomLen(ctx, name, len);
    if (atom == JS_ATOM_NULL)
        return JS_EXCEPTION;

    JSValue result = JS_GetProperty(ctx, this_obj, atom);
    JS_FreeAtom(ctx, atom);
    return result;
}

int QJS_SetPropertyStrLen(JSContext *ctx, JSValue this_obj, const char *name, size_t len, JSValue val)
{
    JSAtom atom = JS_NewAtomLen(ctx, name, len);
    if (atom == JS_ATOM_NULL)
    {
        JS_FreeValue(ctx, val);
        return -1;
    }

    int result = JS_SetProperty(ctx, this_obj, atom, val);
    JS_FreeAtom(ctx, atom);
    return result;
}

int QJS_NewAtomUInt32(JSContext *ctx, uint64_t n)
{
    uint32_t n32 = (uint32_t)n;
    return JS_NewAtomUInt32(ctx, n32);
}

JSValue QJS_NewArrayBufferCopy(JSContext *ctx, uint64_t addr, uint64_t len)
{
    uint8_t *arr = (uint8_t *)(uintptr_t)addr;
    return JS_NewArrayBufferCopy(ctx, arr, len);
}

JSValue QJS_Call(JSContext *ctx, JSValue func, JSValue this, int argc, uint64_t argv)
{
    JSValue *js_argv = (JSValue *)(uintptr_t)argv;
    return JS_Call(ctx, func, this, argc, js_argv);
}

void QJS_Panic()
{
    // Handle panic situation
    fprintf(stderr, "QJS Panic: Unrecoverable error occurred\n");
    abort();
}
