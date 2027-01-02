/* Functions of ext.c, which quickjs-ng has and the engine does not. */
#ifndef QJS_EXT_H
#define QJS_EXT_H

#include "quickjs.h"

typedef int JSInterruptHandler(JSContext *ctx, void *opaque);
typedef void JSRuntimeFinalizer(JSRuntime *rt, void *arg);

void JS_SetInterruptHandler(JSRuntime *rt, JSInterruptHandler *cb, void *opaque);
void JS_SetMaxStackSize(JSRuntime *rt, size_t size);
int JS_AddRuntimeFinalizer(JSRuntime *rt, JSRuntimeFinalizer *finalizer, void *arg);
void qjs_free_runtime(JSRuntime *rt);
uintptr_t js_std_cmd(int cmd, ...);

int qjs_is_array(JSValueConst v);
int qjs_is_error(JSValueConst v);
int JS_IsDate(JSValueConst v);
int JS_IsRegExp(JSValueConst v);
int JS_IsMap(JSValueConst v);
int JS_IsSet(JSValueConst v);
int JS_IsDataView(JSValueConst v);
int JS_IsPromise(JSValueConst v);
int JS_IsProxy(JSValueConst v);
int JS_IsArrayBuffer(JSValueConst v);
int JS_GetTypedArrayType(JSValueConst v);

JSValue qjs_to_object(JSContext *ctx, JSValueConst val);
JSValue JS_ToObjectString(JSContext *ctx, JSValueConst val);
JSValue JS_GetFunctionProto(JSContext *ctx);
int JS_GetLength(JSContext *ctx, JSValueConst obj, int64_t *pres);
JSValue qjs_get_property_int64(JSContext *ctx, JSValueConst obj, int64_t idx);
JSValue JS_NewArrayFrom(JSContext *ctx, int count, const JSValue *values);
JSValue qjs_new_uint8_array(JSContext *ctx, uint8_t *buf, size_t len);

JSValue __js_printf_like(2, 3) JS_ThrowPlainError(JSContext *ctx, const char *fmt, ...);
void JS_ResetUncatchableError(JSContext *ctx);
int JS_AddPerformance(JSContext *ctx);
int qjs_add_builtins(JSContext *ctx);
/* Sets what is different in each context: the time of performance and the state of Math.random. */
int qjs_start(JSContext *ctx, uint64_t seed);
/* Prepares the memory for other runtimes that get a copy of it. */
bool qjs_settle(JSContext *ctx, uint64_t *words);
void qjs_free_builtins(JSContext *ctx);
/* Returns true if the C stack is nearly used up. */
int qjs_stack_short(JSContext *ctx);

#endif
