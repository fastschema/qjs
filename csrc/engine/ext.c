/* Functions that the other files of this package need from the engine. They are the same
 * as in quickjs-ng, unless a comment says something else. quickjs.c includes this file. */
#include <time.h>
#include "ext.h"

#undef free

/* ---- interrupts ---- */

/* The number of polls until the next call of the interrupt handler. */
#define QJS_POLL_INTERVAL 10000

void JS_SetInterruptHandler(JSRuntime *rt, JSInterruptHandler *cb, void *opaque)
{
    STATE->interrupt_runtime = rt;
    STATE->interrupt_handler = cb;
    STATE->interrupt_opaque = opaque;
}

/* See poll_flag in cutils.h. */
no_inline int qjs_poll(const volatile int *flag)
{
    JSRuntime *rt = STATE->interrupt_runtime;
    ((int *)flag)[-1] = QJS_POLL_INTERVAL;
    if (STATE->interrupt_handler && !list_empty(&rt->context_list) &&
        STATE->interrupt_handler(list_entry(rt->context_list.next, JSContext, link), STATE->interrupt_opaque))
        rt->interrupt_flag |= 1;
    return *flag;
}

/* ---- the host ---- */

int64_t host_now(uint32_t vm, int kind)
{
    struct timespec ts;
    clock_gettime(kind == HOST_NOW_MONOTONIC ? CLOCK_MONOTONIC : CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

JSValue host_call(uint32_t vm, const JSValue *this_val, int argc, JSValueConst *argv, int magic)
{
    __builtin_trap();
}

void host_release(uint32_t vm, uint32_t handle) {}

void JS_SetMaxStackSize(JSRuntime *rt, size_t size) { STATE->stack_floor = (uintptr_t)CONTROL - size; }

/* The engine keeps the margin free. */
long __shadow_remaining(void)
{
    return (long)((size_t)__builtin_frame_address(0) + JS_STACK_MARGIN - STATE->stack_floor);
}

int qjs_stack_short(JSContext *ctx) { return js_stack_short(ctx->rt, 0); }

/* ---- types of values ---- */

static JSClassID qjs_class_id(JSValueConst v)
{
    return JS_VALUE_GET_TAG(v) == JS_TAG_OBJECT ? JS_VALUE_GET_OBJ(v)->class_id : JS_INVALID_CLASS_ID;
}

int qjs_is_array(JSValueConst v) { return qjs_class_id(v) == JS_CLASS_ARRAY; }
int qjs_is_error(JSValueConst v) { return qjs_class_id(v) == JS_CLASS_ERROR; }
int JS_IsDate(JSValueConst v) { return qjs_class_id(v) == JS_CLASS_DATE; }
int JS_IsRegExp(JSValueConst v) { return qjs_class_id(v) == JS_CLASS_REGEXP; }
int JS_IsMap(JSValueConst v) { return qjs_class_id(v) == JS_CLASS_MAP; }
int JS_IsSet(JSValueConst v) { return qjs_class_id(v) == JS_CLASS_SET; }
int JS_IsDataView(JSValueConst v) { return qjs_class_id(v) == JS_CLASS_DATAVIEW; }
int JS_IsPromise(JSValueConst v) { return qjs_class_id(v) == JS_CLASS_PROMISE; }
int JS_IsProxy(JSValueConst v) { return qjs_class_id(v) == JS_CLASS_PROXY; }

int JS_IsArrayBuffer(JSValueConst v)
{
    JSClassID id = qjs_class_id(v);
    return id == JS_CLASS_ARRAY_BUFFER || id == JS_CLASS_SHARED_ARRAY_BUFFER;
}

/* Returns -1 for other values. */
int JS_GetTypedArrayType(JSValueConst v)
{
    JSClassID id = qjs_class_id(v);
    return id >= JS_CLASS_UINT8C_ARRAY && id <= JS_CLASS_FLOAT64_ARRAY ? (int)(id - JS_CLASS_UINT8C_ARRAY) : -1;
}

/* ---- objects ---- */

JSValue qjs_to_object(JSContext *ctx, JSValueConst val) { return JS_ToObject(ctx, val); }
JSValue JS_ToObjectString(JSContext *ctx, JSValueConst val) { return js_object_toString(ctx, val, 0, NULL); }
JSValue JS_GetFunctionProto(JSContext *ctx) { return JS_DupValue(ctx, ctx->function_proto); }
int JS_GetLength(JSContext *ctx, JSValueConst obj, int64_t *pres) { return js_get_length64(ctx, pres, obj); }

JSValue qjs_get_property_int64(JSContext *ctx, JSValueConst obj, int64_t idx) { return JS_GetPropertyInt64(ctx, obj, idx); }

/* Takes the values. */
JSValue JS_NewArrayFrom(JSContext *ctx, int count, const JSValue *values)
{
    JSValue obj = js_create_array(ctx, count, (JSValueConst *)values);
    for (int i = 0; i < count; i++)
        JS_FreeValue(ctx, values[i]);
    return obj;
}

/* Takes buf, which must have been allocated with js_malloc. */
static void qjs_free_array_buffer(JSRuntime *rt, void *opaque, void *ptr) { js_free_rt(rt, ptr); }
JSValue qjs_new_uint8_array(JSContext *ctx, uint8_t *buf, size_t len)
{
    JSValue buffer = JS_NewArrayBuffer(ctx, buf, len, qjs_free_array_buffer, NULL, FALSE);
    if (JS_IsException(buffer))
        return buffer;
    JSValue array = JS_NewTypedArray(ctx, 1, &buffer, JS_TYPED_ARRAY_UINT8);
    JS_FreeValue(ctx, buffer);
    return array;
}

/* ---- errors ---- */

/* Throws an Error, not one of its subclasses. */
JSValue JS_ThrowPlainError(JSContext *ctx, const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);

    JSValue error = JS_NewError(ctx);
    if (JS_IsException(error))
        return error;
    JS_DefinePropertyValue(ctx, error, JS_ATOM_message, JS_NewString(ctx, buf), JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
    build_backtrace(ctx, error, NULL, 0, 0, 0);
    return JS_Throw(ctx, error);
}

void JS_ResetUncatchableError(JSContext *ctx) { JS_SetUncatchableException(ctx, FALSE); }

/* in the part for the built-ins */
static JSValue js_error_capture_stack_trace(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);

/* ---- performance and queueMicrotask ---- */


static JSValue js_performance_now(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    return JS_NewFloat64(ctx, (double)(host_now(0, HOST_NOW_MONOTONIC) - STATE->performance_origin) / 1e6);
}

int JS_AddPerformance(JSContext *ctx)
{
    JSValue performance = JS_NewObject(ctx);
    if (JS_IsException(performance))
        return -1;
    /* qjs_start sets the time. */
    if (JS_DefinePropertyValueStr(ctx, performance, "now", JS_NewCFunction(ctx, js_performance_now, "now", 0),
                                  JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE) < 0 ||
        JS_DefinePropertyValueStr(ctx, performance, "timeOrigin", __JS_NewFloat64(ctx, 0),
                                  JS_PROP_ENUMERABLE | JS_PROP_CONFIGURABLE) < 0)
    {
        JS_FreeValue(ctx, performance);
        return -1;
    }
    STATE->performance = JS_VALUE_GET_OBJ(JS_DupValue(ctx, performance));
    return JS_DefinePropertyValueStr(ctx, ctx->global_obj, "performance", performance, JS_PROP_C_W_E) < 0 ? -1 : 0;
}

int qjs_start(JSContext *ctx, uint64_t seed)
{
    ctx->rt->random_seed = seed;
    js_random_init(ctx);

    STATE->performance_origin = host_now(0, HOST_NOW_MONOTONIC);
    STATE->start_random = ctx->random_state;
    STATE->start_time = (double)host_now(0, HOST_NOW_WALL) / 1e6;
    return JS_DefinePropertyValueStr(ctx, JS_MKPTR(JS_TAG_OBJECT, STATE->performance), "timeOrigin",
                                     __JS_NewFloat64(ctx, STATE->start_time), JS_PROP_ENUMERABLE);
}

/* Frees all machine code, which a copy of the memory could not use, and other buffers, and clears what is free. Gives
 * the addresses of all words that qjs_start has made different in each runtime, each with the address of a word that
 * never moves and has the same value. Returns false if a script has used or changed one. */
bool qjs_settle(JSContext *ctx, uint64_t *words)
{
#ifdef QJS_JIT
    if (ctx->rt->jit)
    {
        if (ctx->rt->jit->running)
            return false;
        jit_free(ctx->rt);
        ctx->rt->jit_ticks = JIT_FIRST;
    }
    js_regexp_jit_free(ctx->rt);
#endif
    /* Its content depends on the addresses. */
    rv_scratch_free(ctx->rt);
    /* The next call starts the clock. */
    STATE->exec_deadline_ms = 0;
    malloc_clear();

    JSProperty *property;
    JSAtom atom = JS_NewAtom(ctx, "timeOrigin");
    JSShapeProperty *found = find_own_property(&property, STATE->performance, atom);
    JS_FreeAtom(ctx, atom);
    if (!found || (found->flags & JS_PROP_TMASK) != JS_PROP_NORMAL ||
        !JS_TAG_IS_FLOAT64(JS_VALUE_GET_TAG(property->u.value)))
        return false;

    uint64_t *random = &STATE->start_random, *time = (uint64_t *)&STATE->start_time;
    uint64_t *origin = (uint64_t *)&STATE->performance_origin;
    uint64_t *list[] = {&ctx->random_state, random, &ctx->rt->random_seed, random, random, random, origin, origin,
                        (uint64_t *)&JS_VALUE_GET_FLOAT64(property->u.value), time, time, time};
    for (int i = 0; i < countof(list); i += 2)
        if (*list[i] != *list[i + 1])
            return false;
    for (int i = 0; i < countof(list); i++)
        words[i] = (uintptr_t)list[i];
    return true;
}

static JSValue js_microtask_job(JSContext *ctx, int argc, JSValueConst *argv)
{
    return JS_Call(ctx, argv[0], JS_UNDEFINED, 0, NULL);
}

static JSValue js_queue_microtask(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    if (check_function(ctx, argv[0]) || JS_EnqueueJob(ctx, js_microtask_job, 1, argv))
        return JS_EXCEPTION;
    return JS_UNDEFINED;
}

/* ---- built-ins in JavaScript ---- */

/* The files in builtins/ as strings, see build.sh. */
#include "builtins.inc"

/* Like Function.prototype.call, but scripts can not replace it. */
static JSValue js_kit_call(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    return JS_Call(ctx, argv[1], argv[0], max_int(argc - 2, 0), argv + 2);
}

/* construct(func, new_target, ...args) */
static JSValue js_kit_construct(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    return JS_CallConstructor2(ctx, argv[0], argv[1], max_int(argc - 2, 0), argv + 2);
}

static JSValue js_kit_own_keys(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    return JS_GetOwnPropertyNames2(ctx, argv[0], JS_GPN_STRING_MASK | JS_GPN_SYMBOL_MASK, JS_ITERATOR_KIND_KEY);
}

static JSValue js_kit_has_own_enumerable(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    if (!JS_IsObject(argv[0]))
        return JS_ThrowTypeErrorNotAnObject(ctx);
    JSAtom key = JS_ValueToAtom(ctx, argv[1]);
    if (key == JS_ATOM_NULL)
        return JS_EXCEPTION;

    JSPropertyDescriptor desc;
    int result = JS_GetOwnProperty(ctx, &desc, argv[0], key);
    JS_FreeAtom(ctx, key);
    if (result < 0)
        return JS_EXCEPTION;
    if (result == 0)
        return JS_FALSE;
    JS_FreeValue(ctx, desc.value);
    JS_FreeValue(ctx, desc.getter);
    JS_FreeValue(ctx, desc.setter);
    return JS_NewBool(ctx, desc.flags & JS_PROP_ENUMERABLE);
}

/* The constructor of the engine, also when a script has replaced the global one. */
static JSValue qjs_error_constructor(JSContext *ctx, int kind)
{
    JSValueConst proto = kind < 0 ? ctx->class_proto[JS_CLASS_ERROR] : ctx->native_error_proto[kind];
    return JS_GetProperty(ctx, proto, JS_ATOM_constructor);
}

/* Evaluates a file of builtins/, which is a function, and calls it. Takes the arguments. */
static JSValue qjs_run_builtin(JSContext *ctx, const char *source, size_t len, int argc, JSValue *argv)
{
    int strip = JS_GetStripInfo(ctx->rt);
    /* toString must return [native code]. */
    JS_SetStripInfo(ctx->rt, strip | JS_STRIP_SOURCE);
    JSValue func = JS_Eval(ctx, source, len, "<builtin>", JS_EVAL_TYPE_GLOBAL);
    JS_SetStripInfo(ctx->rt, strip);

    JSValue result = JS_IsException(func) ? JS_EXCEPTION : JS_Call(ctx, func, JS_UNDEFINED, argc, argv);
    JS_FreeValue(ctx, func);
    for (int i = 0; i < argc; i++)
        JS_FreeValue(ctx, argv[i]);
    return result;
}

static JSValue qjs_call_function(JSContext *ctx) { return JS_NewCFunction(ctx, js_kit_call, "call", 2); }

static JSValue qjs_builtin_array_from_async(JSContext *ctx)
{
    JSCFunctionType array = {.constructor = js_array_constructor};
    JSValue argv[] = {
        JS_NewCFunction2(ctx, array.generic, "Array", 0, JS_CFUNC_constructor_or_func, 0),
        qjs_error_constructor(ctx, JS_TYPE_ERROR),
        JS_AtomToValue(ctx, JS_ATOM_Symbol_asyncIterator),
        JS_NewCFunctionMagic(ctx, js_object_defineProperty, "defineProperty", 3, JS_CFUNC_generic_magic, 0),
        JS_AtomToValue(ctx, JS_ATOM_Symbol_iterator),
        qjs_call_function(ctx),
    };
    return qjs_run_builtin(ctx, builtin_array_fromasync, sizeof(builtin_array_fromasync) - 1, countof(argv), argv);
}

static JSValue qjs_builtin_iterator_zip(JSContext *ctx, BOOL keyed)
{
    JSValue helper = JS_DupValue(ctx, ctx->class_proto[JS_CLASS_ITERATOR_HELPER]);
    JSValue internal_error = qjs_error_constructor(ctx, JS_INTERNAL_ERROR);
    JSValue type_error = qjs_error_constructor(ctx, JS_TYPE_ERROR);
    JSValue iterator = JS_AtomToValue(ctx, JS_ATOM_Symbol_iterator);
    if (keyed)
    {
        JSValue argv[] = {helper, internal_error, type_error, qjs_call_function(ctx),
                          JS_NewCFunction(ctx, js_kit_has_own_enumerable, "hasOwnEnumProperty", 2),
                          JS_NewCFunction(ctx, js_kit_own_keys, "getOwnPropertyKeys", 1), iterator};
        return qjs_run_builtin(ctx, builtin_iterator_zip_keyed, sizeof(builtin_iterator_zip_keyed) - 1, countof(argv), argv);
    }
    JSValue argv[] = {helper, internal_error, type_error, qjs_call_function(ctx), iterator};
    return qjs_run_builtin(ctx, builtin_iterator_zip, sizeof(builtin_iterator_zip) - 1, countof(argv), argv);
}

/* The array that others.js returns. */

/* The positions in other_builtins. */
enum
{
    BUILTIN_CHUNKS,
    BUILTIN_WINDOWS,
    BUILTIN_INCLUDES,
    BUILTIN_JOIN,
    BUILTIN_DISPOSE,
    BUILTIN_ASYNC_DISPOSE,
    BUILTIN_SUPPRESSED_ERROR,
    BUILTIN_DISPOSABLE_STACK,
    BUILTIN_ASYNC_DISPOSABLE_STACK,
    BUILTIN_DOM_EXCEPTION,
    BUILTIN_CALL_SITE,
    /* in files of their own */
    BUILTIN_FROM_ASYNC,
    BUILTIN_ZIP,
    BUILTIN_ZIP_KEYED,
};

static JSValue qjs_other_builtin(JSContext *ctx, int index)
{
    if (JS_IsUndefined(STATE->other_builtins))
    {
        const struct { const char *name; JSValue value; } entries[] = {
            {"call", qjs_call_function(ctx)},
            {"construct", JS_NewCFunction(ctx, js_kit_construct, "construct", 2)},
            {"helperProto", JS_DupValue(ctx, ctx->class_proto[JS_CLASS_ITERATOR_HELPER])},
            {"dispose", JS_AtomToValue(ctx, JS_ATOM_Symbol_dispose)},
            {"asyncDispose", JS_AtomToValue(ctx, JS_ATOM_Symbol_asyncDispose)},
            {"toStringTag", JS_AtomToValue(ctx, JS_ATOM_Symbol_toStringTag)},
            {"Error", qjs_error_constructor(ctx, -1)},
            {"TypeError", qjs_error_constructor(ctx, JS_TYPE_ERROR)},
            {"RangeError", qjs_error_constructor(ctx, JS_RANGE_ERROR)},
            {"ReferenceError", qjs_error_constructor(ctx, JS_REFERENCE_ERROR)},
            {"defineProperty", JS_NewCFunctionMagic(ctx, js_object_defineProperty, "defineProperty", 3, JS_CFUNC_generic_magic, 0)},
        };
        JSValue kit = JS_NewObjectProto(ctx, JS_NULL);
        int failed = JS_IsException(kit);
        for (int i = 0; i < countof(entries); i++)
        {
            if (failed)
                JS_FreeValue(ctx, entries[i].value);
            else
                failed = JS_DefinePropertyValueStr(ctx, kit, entries[i].name, entries[i].value, JS_PROP_C_W_E) < 0;
        }
        if (failed)
        {
            JS_FreeValue(ctx, kit);
            return JS_EXCEPTION;
        }

        JSValue result = qjs_run_builtin(ctx, builtin_others, sizeof(builtin_others) - 1, 1, &kit);
        if (JS_IsException(result))
            return result;
        STATE->other_builtins = result;
    }
    return JS_GetPropertyUint32(ctx, STATE->other_builtins, index);
}

/* The engine calls this when a script uses the property for the first time. */
static JSValue js_make_builtin(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv, int index)
{
    if (index < BUILTIN_FROM_ASYNC)
        return qjs_other_builtin(ctx, index);

    JSValue func = index == BUILTIN_FROM_ASYNC ? qjs_builtin_array_from_async(ctx)
                                               : qjs_builtin_iterator_zip(ctx, index == BUILTIN_ZIP_KEYED);
    if (JS_IsException(func))
        return func;
    JS_SetConstructorBit(ctx, func, FALSE);
    if (JS_SetPrototype(ctx, func, ctx->function_proto) < 0)
    {
        JS_FreeValue(ctx, func);
        return JS_EXCEPTION;
    }
    return func;
}

static int qjs_define_builtin(JSContext *ctx, JSValueConst obj, JSAtom name, int index)
{
    JSValue make = JS_NewCFunctionMagic(ctx, js_make_builtin, "", 0, JS_CFUNC_generic_magic, index);
    int result = JS_IsException(make) || name == JS_ATOM_NULL ? -1
        : JS_DefineLazyProperty(ctx, obj, name, make, JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
    JS_FreeValue(ctx, make);
    JS_FreeAtom(ctx, name);
    return result;
}

/* ---- Error.stackTraceLimit and Error.prepareStackTrace ---- */


/* Classes that extend Error inherit the accessors, they must not change the values of Error. */
static BOOL qjs_is_error_constructor(JSContext *ctx, JSValueConst this_val)
{
    JSValue error = qjs_error_constructor(ctx, -1);
    BOOL result = JS_IsObject(this_val) && JS_IsObject(error) && JS_VALUE_GET_PTR(this_val) == JS_VALUE_GET_PTR(error);
    JS_FreeValue(ctx, error);
    return result;
}

static JSValue js_error_get_option(JSContext *ctx, JSValueConst this_val, int prepare)
{
    if (!qjs_is_error_constructor(ctx, this_val))
        return JS_UNDEFINED;
    return JS_DupValue(ctx, prepare ? STATE->prepare_stack_trace : STATE->stack_trace_limit_value);
}

static JSValue js_error_set_option(JSContext *ctx, JSValueConst this_val, JSValueConst value, int prepare)
{
    if (!qjs_is_error_constructor(ctx, this_val))
        return JS_UNDEFINED;

    JSValue *slot = prepare ? &STATE->prepare_stack_trace : &STATE->stack_trace_limit_value, old = *slot;
    *slot = JS_DupValue(ctx, value);
    if (!prepare)
    {
        /* Without a number there are no stacks, as in V8. */
        STATE->stack_trace_limit = 0;
        if (JS_IsNumber(value))
        {
            int limit;
            JS_ToInt32Clamp(ctx, &limit, value, 0, INT32_MAX, 0);
            STATE->stack_trace_limit = limit;
        }
    }
    JS_FreeValue(ctx, old);
    return JS_UNDEFINED;
}

/* The array of call sites that Error.prepareStackTrace gets. */
static JSValue qjs_call_sites(JSContext *ctx, int flags)
{
    JSValue sites = JS_NewArray(ctx), make = qjs_other_builtin(ctx, BUILTIN_CALL_SITE);
    if (JS_IsException(sites) || JS_IsException(make))
        goto fail;

    JSFrameWalk walk;
    int count = js_backtrace_count(ctx, flags), i = 0;
    for (js_frame_first(ctx->rt, &walk); i < count; js_frame_next(&walk))
    {
        if (js_backtrace_skip(&flags))
            continue;

        JSBacktraceFrame frame;
        js_backtrace_frame(ctx, &frame, &walk, FALSE);
        JSValue args[] = {JS_DupValue(ctx, js_frame_func(&walk)), JS_NULL, JS_NULL, JS_NULL, JS_NULL, JS_NewBool(ctx, !frame.b)};
        if (frame.func_name)
            args[1] = JS_MKPTR(JS_TAG_STRING, frame.func_name);
        if (frame.b && frame.b->has_debug)
        {
            int column, line = find_line_num(ctx, frame.b, frame.pc, &column);
            args[2] = JS_AtomToString(ctx, js_debug_file_name(frame.b));
            args[3] = JS_NewInt32(ctx, line);
            args[4] = JS_NewInt32(ctx, column);
        }

        JSValue site = JS_IsException(args[2]) ? JS_EXCEPTION : JS_Call(ctx, make, JS_UNDEFINED, countof(args), args);
        for (int j = 0; j < countof(args); j++)
            JS_FreeValue(ctx, args[j]);
        if (JS_IsException(site) || JS_DefinePropertyValueUint32(ctx, sites, i++, site, JS_PROP_C_W_E) < 0)
            goto fail;
    }
    JS_FreeValue(ctx, make);
    return sites;
fail:
    JS_FreeValue(ctx, make);
    JS_FreeValue(ctx, sites);
    return JS_EXCEPTION;
}

/* Adds the stack to an error that a script makes. Errors that the engine throws do not call
   Error.prepareStackTrace, because no script may run at that time. Returns -1 only for exceptions
   that a script can not catch, for example an interrupt. */
static int qjs_build_stack(JSContext *ctx, JSValueConst error, int flags)
{
    if (STATE->preparing_stack_trace || !JS_IsFunction(ctx, STATE->prepare_stack_trace))
    {
        build_backtrace(ctx, error, NULL, 0, 0, flags);
        return 0;
    }

    STATE->preparing_stack_trace = TRUE;
    JSValue stack = JS_EXCEPTION, sites = qjs_call_sites(ctx, flags);
    if (!JS_IsException(sites))
    {
        JSValue prepare = JS_DupValue(ctx, STATE->prepare_stack_trace), ctor = qjs_error_constructor(ctx, -1);
        JSValueConst args[] = {error, sites};
        stack = JS_Call(ctx, prepare, ctor, countof(args), args);
        JS_FreeValue(ctx, prepare);
        JS_FreeValue(ctx, ctor);
        JS_FreeValue(ctx, sites);
    }
    STATE->preparing_stack_trace = FALSE;

    if (JS_IsException(stack))
    {
        if (ctx->rt->current_exception_is_uncatchable)
            return -1;
        JS_FreeValue(ctx, JS_GetException(ctx));
        stack = JS_NULL;
    }
    if (JS_DefinePropertyValue(ctx, error, JS_ATOM_stack, stack, JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE) < 0)
    {
        if (ctx->rt->current_exception_is_uncatchable)
            return -1;
        JS_FreeValue(ctx, JS_GetException(ctx));
    }
    return 0;
}

/* captureStackTrace(object, function): the stack starts below the function. */
static JSValue js_error_capture_stack_trace(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    if (!JS_IsObject(argv[0]))
        return JS_ThrowTypeErrorNotAnObject(ctx);

    int skip = 0;
    if (JS_IsFunction(ctx, argv[1]))
    {
        JSFrameWalk walk;
        int i = 0;
        for (js_frame_first(ctx->rt, &walk); walk.sf != NULL; js_frame_next(&walk), i++)
        {
            JSValueConst func = js_frame_func(&walk);
            if (JS_IsObject(func) && JS_VALUE_GET_PTR(func) == JS_VALUE_GET_PTR(argv[1]))
            {
                skip = i;
                break;
            }
        }
    }
    int flags = JS_BACKTRACE_FLAG_SKIP_FIRST_LEVEL | skip << JS_BACKTRACE_SKIP_SHIFT;
    return qjs_build_stack(ctx, argv[0], flags) < 0 ? JS_EXCEPTION : JS_UNDEFINED;
}

static const JSCFunctionListEntry js_error_options[] = {
    JS_CGETSET_MAGIC_DEF("stackTraceLimit", js_error_get_option, js_error_set_option, 0),
    JS_CGETSET_MAGIC_DEF("prepareStackTrace", js_error_get_option, js_error_set_option, 1),
};

/* ---- base64 ---- */

static JSValue qjs_throw_invalid_character(JSContext *ctx, const char *text)
{
    JSValue ctor = qjs_other_builtin(ctx, BUILTIN_DOM_EXCEPTION);
    if (JS_IsException(ctor))
        return ctor;
    JSValue args[2] = {JS_NewString(ctx, text), JS_NewString(ctx, "InvalidCharacterError")};
    JSValue error = JS_CallConstructor(ctx, ctor, 2, args);
    JS_FreeValue(ctx, args[0]);
    JS_FreeValue(ctx, args[1]);
    JS_FreeValue(ctx, ctor);
    return JS_IsException(error) ? error : JS_Throw(ctx, error);
}

static const char qjs_base64_digits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static JSValue js_btoa(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    JSValue val = JS_ToString(ctx, argv[0]);
    if (JS_IsException(val))
        return val;

    JSString *in = JS_VALUE_GET_STRING(val), *out;
    JSValue result = JS_EXCEPTION;
    uint32_t len = in->len, i, n = 0;
    for (i = 0; in->is_wide_char && i < len; i++)
    {
        if (in->u.str16[i] > 0xff)
        {
            qjs_throw_invalid_character(ctx, "String contains an invalid character");
            goto done;
        }
    }
    if (len > JS_STRING_LEN_MAX / 4 * 3 - 3)
    {
        JS_ThrowRangeError(ctx, "output too large");
        goto done;
    }
    if (!(out = js_alloc_string(ctx, (len + 2) / 3 * 4, 0)))
        goto done;

    for (i = 0; i < len; i += 3)
    {
        uint32_t left = len - i, bits = string_get(in, i) << 16;
        if (left > 1)
            bits |= string_get(in, i + 1) << 8;
        if (left > 2)
            bits |= string_get(in, i + 2);
        out->u.str8[n++] = qjs_base64_digits[bits >> 18];
        out->u.str8[n++] = qjs_base64_digits[bits >> 12 & 63];
        out->u.str8[n++] = left > 1 ? qjs_base64_digits[bits >> 6 & 63] : '=';
        out->u.str8[n++] = left > 2 ? qjs_base64_digits[bits & 63] : '=';
    }
    out->u.str8[n] = '\0';
    result = JS_MKPTR(JS_TAG_STRING, out);
done:
    JS_FreeValue(ctx, val);
    return result;
}

/* The forgiving decoder of the Infra standard. */
static JSValue js_atob(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    /* -1 is an invalid character, -2 is white space and -3 is the character for padding. */
    static const int8_t values[256] = {
        [0 ... 255] = -1,
        [' '] = -2, ['\t'] = -2, ['\n'] = -2, ['\f'] = -2, ['\r'] = -2, ['='] = -3,
        ['A'] = 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25,
        ['a'] = 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 47, 48, 49, 50, 51,
        ['0'] = 52, 53, 54, 55, 56, 57, 58, 59, 60, 61, ['+'] = 62, ['/'] = 63,
    };

    JSValue val = JS_ToString(ctx, argv[0]);
    if (JS_IsException(val))
        return val;

    JSString *in = JS_VALUE_GET_STRING(val), *out;
    uint32_t len = in->len, digits = 0, padding = 0, bits = 0, n = 0;
    JSValue result = JS_EXCEPTION;
    uint8_t *buf = js_malloc(ctx, len / 4 * 3 + 3);
    if (!buf)
        goto done;

    for (uint32_t i = 0; i < len; i++)
    {
        uint32_t c = string_get(in, i);
        int value = c > 0xff ? -1 : values[c];
        if (value == -2)
            continue;
        if (value == -3)
        {
            padding++;
            continue;
        }
        if (value < 0 || padding)
            goto invalid;
        bits = bits << 6 | value;
        if ((++digits & 3) == 0)
        {
            buf[n++] = bits >> 16;
            buf[n++] = bits >> 8;
            buf[n++] = bits;
        }
    }
    if ((digits & 3) == 1 || (padding && (padding > 2 || ((digits + padding) & 3))))
        goto invalid;
    if ((digits & 3) == 2)
        buf[n++] = bits >> 4;
    if ((digits & 3) == 3)
    {
        buf[n++] = bits >> 10;
        buf[n++] = bits >> 2;
    }

    if ((out = js_alloc_string(ctx, n, 0)))
    {
        memcpy(out->u.str8, buf, n);
        out->u.str8[n] = '\0';
        result = JS_MKPTR(JS_TAG_STRING, out);
    }
    goto done;
invalid:
    qjs_throw_invalid_character(ctx, "The string to be decoded is not correctly encoded");
done:
    js_free(ctx, buf);
    JS_FreeValue(ctx, val);
    return result;
}

/* ---- setup ---- */

/* Adds the functions that quickjs-ng has and the engine does not. */
int qjs_add_builtins(JSContext *ctx)
{
    int flags = JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE;
    JSValueConst global = ctx->global_obj;
    JSValue error = qjs_error_constructor(ctx, -1);
    JSValue array = JS_GetPropertyStr(ctx, global, "Array");
    JSValue iterator = JS_GetPropertyStr(ctx, global, "Iterator");
    JSValueConst iterator_proto = ctx->class_proto[JS_CLASS_ITERATOR];

    STATE->stack_trace_limit_value = JS_NewInt32(ctx, STATE->stack_trace_limit);
    int failed =
        JS_SetPropertyFunctionList(ctx, error, js_error_options, countof(js_error_options)) < 0 ||
        JS_DefinePropertyValueStr(ctx, error, "captureStackTrace", JS_NewCFunction(ctx, js_error_capture_stack_trace, "captureStackTrace", 2), flags) < 0 ||
        JS_DefinePropertyValueStr(ctx, global, "queueMicrotask", JS_NewCFunction(ctx, js_queue_microtask, "queueMicrotask", 1), flags) < 0 ||
        JS_DefinePropertyValueStr(ctx, global, "btoa", JS_NewCFunction(ctx, js_btoa, "btoa", 1), flags) < 0 ||
        JS_DefinePropertyValueStr(ctx, global, "atob", JS_NewCFunction(ctx, js_atob, "atob", 1), flags) < 0 ||
        qjs_define_builtin(ctx, array, JS_NewAtom(ctx, "fromAsync"), BUILTIN_FROM_ASYNC) < 0 ||
        qjs_define_builtin(ctx, iterator, JS_NewAtom(ctx, "zip"), BUILTIN_ZIP) < 0 ||
        qjs_define_builtin(ctx, iterator, JS_NewAtom(ctx, "zipKeyed"), BUILTIN_ZIP_KEYED) < 0 ||
        qjs_define_builtin(ctx, iterator_proto, JS_NewAtom(ctx, "chunks"), BUILTIN_CHUNKS) < 0 ||
        qjs_define_builtin(ctx, iterator_proto, JS_NewAtom(ctx, "windows"), BUILTIN_WINDOWS) < 0 ||
        qjs_define_builtin(ctx, iterator_proto, JS_NewAtom(ctx, "includes"), BUILTIN_INCLUDES) < 0 ||
        qjs_define_builtin(ctx, iterator_proto, JS_NewAtom(ctx, "join"), BUILTIN_JOIN) < 0 ||
        qjs_define_builtin(ctx, iterator_proto, JS_DupAtom(ctx, JS_ATOM_Symbol_dispose), BUILTIN_DISPOSE) < 0 ||
        qjs_define_builtin(ctx, ctx->async_iterator_proto, JS_DupAtom(ctx, JS_ATOM_Symbol_asyncDispose), BUILTIN_ASYNC_DISPOSE) < 0 ||
        qjs_define_builtin(ctx, global, JS_NewAtom(ctx, "SuppressedError"), BUILTIN_SUPPRESSED_ERROR) < 0 ||
        qjs_define_builtin(ctx, global, JS_NewAtom(ctx, "DisposableStack"), BUILTIN_DISPOSABLE_STACK) < 0 ||
        qjs_define_builtin(ctx, global, JS_NewAtom(ctx, "AsyncDisposableStack"), BUILTIN_ASYNC_DISPOSABLE_STACK) < 0 ||
        qjs_define_builtin(ctx, global, JS_NewAtom(ctx, "DOMException"), BUILTIN_DOM_EXCEPTION) < 0 ||
        JS_AddPerformance(ctx) < 0;

    JS_FreeValue(ctx, error);
    JS_FreeValue(ctx, array);
    JS_FreeValue(ctx, iterator);
    return failed ? -1 : 0;
}

void qjs_free_builtins(JSContext *ctx)
{
    if (STATE->performance)
        JS_FreeValue(ctx, JS_MKPTR(JS_TAG_OBJECT, STATE->performance));
    STATE->performance = NULL;
    JS_FreeValue(ctx, STATE->other_builtins);
    STATE->other_builtins = JS_UNDEFINED;
    JS_FreeValue(ctx, STATE->prepare_stack_trace);
    STATE->prepare_stack_trace = JS_UNDEFINED;
    JS_FreeValue(ctx, STATE->stack_trace_limit_value);
    STATE->stack_trace_limit_value = JS_UNDEFINED;
}

/* ---- for quickjs-libc.c ---- */


/* There can only be one. */
int JS_AddRuntimeFinalizer(JSRuntime *rt, JSRuntimeFinalizer *finalizer, void *arg)
{
    STATE->finalizer = finalizer;
    STATE->finalizer_arg = arg;
    return 0;
}

void qjs_free_runtime(JSRuntime *rt)
{
    JS_FreeRuntime(rt);
    /* It still needs the memory of the runtime. */
    if (STATE->finalizer)
        STATE->finalizer(rt, STATE->finalizer_arg);
    STATE->finalizer = NULL;
    free(rt);
}

uintptr_t js_std_cmd(int cmd, ...)
{
    uintptr_t result = 0;
    va_list ap;
    va_start(ap, cmd);

    switch (cmd)
    {
    case 0: /* GetOpaque */
        result = (uintptr_t)JS_GetRuntimeOpaque(va_arg(ap, JSRuntime *));
        break;
    case 1: /* SetOpaque */
    {
        JSRuntime *rt = va_arg(ap, JSRuntime *);
        JS_SetRuntimeOpaque(rt, va_arg(ap, void *));
        break;
    }
    case 2: /* ErrorBackTrace. The stack is always a property of the error here. */
        (void)va_arg(ap, JSContext *);
        *va_arg(ap, JSValue *) = JS_UNDEFINED;
        break;
    case 5: /* GetInterruptHandler */
        result = (uintptr_t)STATE->interrupt_handler;
        break;
    case 6: /* GetInterruptOpaque */
        result = (uintptr_t)STATE->interrupt_opaque;
        break;
    default:
        result = (uintptr_t)-1;
    }

    va_end(ap);
    return result;
}
