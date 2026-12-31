#include "./quickjs/quickjs.h"
#include "./quickjs/quickjs-libc.h"
#include "./quickjs/cutils.h"
#include <time.h>

JSValue JS_NewNull();
JSValue JS_NewUndefined();
JSValue JS_NewUninitialized();
JSValue JS_GetException(JSContext *ctx);
JSValue QJS_ThrowSyntaxError(JSContext *ctx, const char *fmt);
JSValue QJS_ThrowTypeError(JSContext *ctx, const char *fmt);
JSValue QJS_ThrowReferenceError(JSContext *ctx, const char *fmt);
JSValue QJS_ThrowRangeError(JSContext *ctx, const char *fmt);
JSValue QJS_ThrowInternalError(JSContext *ctx, const char *fmt);
int JS_DeletePropertyInt64(JSContext *ctx, JSValueConst obj, int64_t idx, int flags);

/* Minimum and maximum values a `signed long int' can hold. (Same as `int').  */
#undef LONG_MIN
#define LONG_MIN (-LONG_MAX - 1L)
#undef LONG_MAX
#define LONG_MAX __LONG_MAX__

#ifndef QJS_NATIVE_MODULE_SUFFIX
#ifdef _WIN32
#define QJS_NATIVE_MODULE_SUFFIX ".dll"
#else
#define QJS_NATIVE_MODULE_SUFFIX ".so"
#endif
#endif

/* Must match the stack-size linker option in qjswasm.cmake. */
#define QJS_WASM_STACK_SIZE (1280 * 1024)
/* The most that JavaScript can use. The rest is for C code that runs between two
 * stack checks. wazero has its own limit for the native stack, which deep
 * recursion reaches when this is more than about 2 MiB. */
#define QJS_WASM_MAX_JS_STACK (1024 * 1024)

/* Return all exports of a module, not only the default one. This is not a flag of
 * QuickJS. Keep it in sync with JsEvalFlagExports in options.go. */
#define QJS_EVAL_FLAG_EXPORTS (1 << 16)

typedef struct QJSEvalOptions
{
  const void *buf;
  size_t buf_len;
  const uint8_t *bytecode_buf;
  size_t bytecode_len;
  const char *filename;
  int eval_flags;
  bool exports;
} QJSEvalOptions;

typedef struct QJSRuntime
{
  JSRuntime *runtime;
  JSContext *context;
} QJSRuntime;

bool file_exists(const char *path);
void remove_trailing_slashes(char *path);
int js__has_suffix(const char *str, const char *suffix);
char *append_suffix(const char *base, const char *suffix);
bool input_is_file(QJSEvalOptions opts);
void js_set_global_objs(JSContext *ctx);
char *detect_entry_point(char *module_name);
void qjs_set_execution_timeout(JSRuntime *rt, uint64_t timeout_ms);
uint64_t *QJS_ExecDeadline(void);
bool qjs_loop(JSContext *ctx);
JSValue QJS_Await(JSContext *ctx, JSValue obj);
void QJS_Free(QJSRuntime *qjs);
void QJS_FreeValue(JSContext *ctx, JSValue val);
JSValue QJS_CloneValue(JSContext *ctx, JSValue val);
JSContext *QJS_GetContext(QJSRuntime *qjs);
JSRuntime *JS_GetRuntime(JSContext *ctx);

JSValue InvokeFunctionProxy(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
JSValue InvokeAsyncFunctionProxy(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);

// Headers for GO exported functions
// JSValue goFunctionProxy(JSContext *ctx, JSValueConst thisVal, int argc, JSValueConst *argv);
// JSValue goAsyncFunctionProxy(JSContext *ctx, JSValueConst thisVal, int argc, JSValueConst *argv);

/*
 * Functions of the host. Other goroutines can use the runtime while
 * jsFunctionProxy or jsWait runs.
 */
#define QJS_IMPORT(name) __attribute__((import_module("env"), import_name(name)))

/* Calls a Go function. Go owns the promise and the arguments, and this_val if the
 * function is async. */
QJS_IMPORT("jsFunctionProxy") extern JSValue jsFunctionProxy(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
/* Waits for the given time, or until another goroutine has used the runtime. */
QJS_IMPORT("jsWait") extern void jsWait(uint32_t ms);
/* Tells Go that no script can use the Go value with this ID any more. */
QJS_IMPORT("jsReleaseGoValue") extern void jsReleaseGoValue(uint64_t id);

/* The number of Go functions that are running. */
extern int qjs_host_depth;

void qjs_drop_exception(JSContext *ctx);
int qjs_init_go_values(JSContext *ctx);
void qjs_free_go_values(JSContext *ctx);
void qjs_free_function_factories(JSContext *ctx);
bool qjs_is_go_value_atom(JSAtom atom);
bool qjs_is_proxy_value(JSContext *ctx, JSValueConst obj);
JSValue qjs_new_go_value(JSContext *ctx, uint64_t id);
uint64_t qjs_go_value_id(JSValueConst ref);
int qjs_attach_go_value(JSContext *ctx, JSValueConst obj, JSValue ref);
int QJS_AttachGoValue(JSContext *ctx, JSValue obj, uint64_t id);
uint64_t QJS_GetGoValueID(JSContext *ctx, JSValue obj);
int QJS_GetKind(JSContext *ctx, JSValue v);
uint64_t *QJS_ToDisplayString(JSContext *ctx, JSValueConst val);
JSValue QJS_NewStringLen(JSContext *ctx, const char *str, size_t len);
JSValue QJS_GetPropertyStrLen(JSContext *ctx, JSValue this_obj, const char *name, size_t len);
int QJS_SetPropertyStrLen(JSContext *ctx, JSValue this_obj, const char *name, size_t len, JSValue val);
#ifdef QJS_DEBUG_RUNTIME_ADDRESS
void randomize_address_space(void);
#endif

int init_qjs_proxy_value_class(JSContext *ctx);

JSContext *New_QJSContext(JSRuntime *rt);
// QJSRuntime *New_QJS(QJSRuntimeOptions);
QJSRuntime *New_QJS(
    size_t memory_limit,
    size_t max_stack_size,
    size_t max_execution_time,
    size_t gc_threshold);
void QJS_UpdateStackTop(QJSRuntime *qjs);
JSModuleDef *QJS_ModuleLoader(JSContext *ctx, const char *module_name, void *opaque);
void QJS_SetModuleLoader(JSContext *ctx, JSValue loader);
void qjs_free_module_loader(JSContext *ctx);
JSValue QJS_Load(JSContext *ctx, QJSEvalOptions opts);
JSValue QJS_Eval(JSContext *ctx, QJSEvalOptions opts);
unsigned char *QJS_Compile(JSContext *c, QJSEvalOptions opts, size_t *outSize);
uint64_t *QJS_Compile2(JSContext *ctx, QJSEvalOptions opts);
QJSEvalOptions *QJS_CreateEvalOption(void *buf, size_t buf_len, uint8_t *bytecode_buf, size_t bytecode_len, char *filename, int eval_flags);

uint64_t *QJS_ToCString(JSContext *ctx, JSValueConst val);
int64_t QJS_ToInt64(JSContext *ctx, JSValue val);
int32_t QJS_ToInt32(JSContext *ctx, JSValue val);
uint32_t QJS_ToUint32(JSContext *ctx, JSValue val);
double QJS_ToFloat64(JSContext *ctx, JSValue val);
double QJS_ToEpochTime(JSContext *ctx, JSValue val);
bool QJS_IsUndefined(JSValue val);
bool QJS_IsException(JSValue val);
bool QJS_IsError(JSContext *ctx, JSValue val);
bool QJS_IsPromise(JSContext *ctx, JSValue v);
bool QJS_IsFunction(JSContext *ctx, JSValue v);
bool QJS_IsObject(JSValue v);
bool QJS_IsNumber(JSValue v);
bool QJS_IsBigInt(JSValue v);
bool QJS_IsBool(JSValue v);
bool QJS_IsNull(JSValue v);
bool QJS_IsUninitialized(JSValue val);
bool QJS_IsString(JSValue val);
bool QJS_IsSymbol(JSValue val);
bool QJS_IsArray(JSValue v);
bool QJS_IsConstructor(JSContext *ctx, JSValue v);
bool QJS_IsInstanceOf(JSContext *ctx, JSValue v, JSValue obj);
JSValue QJS_NewString(JSContext *ctx, const char *str);
JSValue QJS_CreateFunctionProxy(JSContext *ctx, uint64_t handle_id, uint64_t ctx_id, uint64_t is_async);
JSValue QJS_NewInt64(JSContext *ctx, int64_t val);
JSValue QJS_NewUint32(JSContext *ctx, uint32_t val);
JSValue QJS_NewInt32(JSContext *ctx, int32_t val);
JSValue QJS_NewBigInt64(JSContext *ctx, int64_t val);
JSValue QJS_NewBigUint64(JSContext *ctx, uint64_t val);
JSValue QJS_NewFloat64(JSContext *ctx, uint64_t bits);
uint64_t *QJS_AtomToCString(JSContext *ctx, JSAtom atom);

uint64_t *QJS_GetOwnPropertyNames(JSContext *ctx, JSValue v);
int qjs_init_collections(JSContext *ctx);
void qjs_free_collections(JSContext *ctx);
int qjs_init_state(JSContext *ctx);
void qjs_free_state(JSContext *ctx);
void qjs_set_limits(JSRuntime *runtime, size_t memory_limit, size_t max_stack_size, size_t gc_threshold);
JSValue QJS_GetEntries(JSContext *ctx, JSValue obj);
JSValue QJS_ParseJSON(JSContext *ctx, const char *buf, size_t len);
JSValue QJS_NewBool(JSContext *ctx, int val);
uint64_t *QJS_GetArrayBuffer(JSContext *ctx, JSValue obj);
uint64_t *QJS_JSONStringify(JSContext *ctx, JSValue v);
int QJS_SetPropertyUint32(JSContext *ctx, JSValue this_obj, uint64_t idx, JSValue val);
JSValue QJS_GetPropertyUint32(JSContext *ctx, JSValue this_obj, uint32_t idx);
int QJS_NewAtomUInt32(JSContext *ctx, uint64_t n);
JSValue QJS_NewArrayBufferCopy(JSContext *ctx, uint64_t addr, uint64_t len);
JSValue QJS_Call(JSContext *ctx, JSValue func, JSValue this, int argc, uint64_t argv);
JSValue QJS_NewProxyValue(JSContext *ctx, int64_t proxyId);
QJSRuntime *QJS_GetRuntime();

void initialize();
