#include "compat.h"
#include "state.h"
#include "std/quickjs-libc.h"
#include "engine/cutils.h"
#include <stdlib.h>
#include <time.h>

JSValue QJS_ThrowSyntaxError(JSContext *ctx, const char *fmt);
JSValue QJS_ThrowTypeError(JSContext *ctx, const char *fmt);
JSValue QJS_ThrowReferenceError(JSContext *ctx, const char *fmt);
JSValue QJS_ThrowRangeError(JSContext *ctx, const char *fmt);
JSValue QJS_ThrowInternalError(JSContext *ctx, const char *fmt);

/* The most that JavaScript can use of the stack. The rest is for C code that runs between
 * two stack checks. */
#define MAX_JS_STACK (1024 * 1024)
/* Must match stackFactor in image_amd64.go, image_arm64.go and image_arm.go. The frames are larger on arm64. */
#ifdef __aarch64__
#define STACK_FACTOR 5
#else
#define STACK_FACTOR 4
#endif

/* Return all exports of a module, not only the default one. This is not a flag of
 * QuickJS. Keep it in sync with JsEvalFlagExports in options.go. */
#define QJS_EVAL_FLAG_EXPORTS (1 << 16)

/*
 * Go and the functions that it calls exchange values in 64 bits: the tag and 32 bits of
 * data, or a double with an offset, so that it can not look like a tag. Keep it in sync
 * with jsvalue.go.
 */
typedef uint64_t RawValue;

#define RAW_FLOAT64_OFFSET ((uint64_t)(0x7ff80000 - JS_TAG_FIRST + 1) << 32)

static inline RawValue to_raw(JSValueConst val)
{
  if (JS_VALUE_GET_TAG(val) != JS_TAG_FLOAT64)
  {
    /* Values with a negative tag are pointers. */
    uint32_t data = JS_VALUE_GET_TAG(val) < 0 ? address_of(JS_VALUE_GET_PTR(val)) : (uint32_t)val.u.uint64;
    return (uint64_t)(uint32_t)JS_VALUE_GET_TAG(val) << 32 | data;
  }
  if (JS_VALUE_IS_NAN(val))
    return 0x7ff8000000000000 - RAW_FLOAT64_OFFSET;
  return val.u.uint64 - RAW_FLOAT64_OFFSET;
}

static inline JSValue from_raw(RawValue raw)
{
  int32_t tag = (int32_t)(raw >> 32);
  if ((uint32_t)(tag - JS_TAG_FIRST) >= JS_TAG_FLOAT64 - JS_TAG_FIRST)
    return (JSValue){.u.uint64 = raw + RAW_FLOAT64_OFFSET, .tag = JS_TAG_FLOAT64};
  if (tag == JS_TAG_SHORT_BIG_INT)
    return __JS_NewShortBigInt(NULL, (int32_t)raw);
  return (JSValue){.u.uint64 = (uint32_t)raw + (tag < 0 ? (uintptr_t)region_start() : 0), .tag = tag};
}

/* What Go gets from an evaluation, so that other runtimes do not have to do the same again.
 * updateCache in codecache.go must match. */
typedef struct QJSEvalResult
{
  /* In: return the bytecode of the source code. */
  uint32_t want_bytecode;
  /* Out: the bytecode has no errors. */
  uint32_t checked;
  /* Out: the bytecode of the source code, or 0. QJS_FreeEvalOption frees it. */
  uint32_t bytecode, bytecode_len;
} QJSEvalResult;

typedef struct QJSEvalOptions
{
  QJSEvalResult own_result; /* must come first */
  const void *buf;
  size_t buf_len;
  const uint8_t *bytecode_buf;
  size_t bytecode_len;
  const char *filename;
  int eval_flags;
  bool exports;
  /* The ID of the Go value that contains the bytecode, which another runtime has checked. It is
   * 0 when the bytecode is in the memory of this runtime and nothing has checked it. */
  uint64_t shared_id;
  /* own_result of the original, because the options are copied, or NULL */
  QJSEvalResult *result;
} QJSEvalOptions;

typedef struct QJSRuntime
{
  JSRuntime *runtime;
  JSContext *context;
} QJSRuntime;

bool file_exists(const char *path);
void remove_trailing_slashes(char *path);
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

// Headers for GO exported functions
// JSValue goFunctionProxy(JSContext *ctx, JSValueConst thisVal, int argc, JSValueConst *argv);
// JSValue goAsyncFunctionProxy(JSContext *ctx, JSValueConst thisVal, int argc, JSValueConst *argv);

/*
 * Functions of Go. Other goroutines can use the runtime while jsFunctionProxy or jsWait
 * runs.
 */

/* Calls a Go function. Go owns the promise and the arguments, and this_val if the
 * function is async. */
static inline RawValue jsFunctionProxy(RawValue this_val, int argc, const RawValue *argv)
{
  return host(HOST_CALL_GO, this_val, argc, address_of(argv), 0);
}
/* Waits for the given time, or until another goroutine has used the runtime. */
static inline void jsWait(uint32_t ms) { host(HOST_WAIT, ms, 0, 0, 0); }
/* Tells Go that no script can use the Go value with this ID any more. */
static inline void jsReleaseGoValue(uint64_t id) { host(HOST_RELEASE_GO, id, 0, 0, 0); }

void qjs_drop_exception(JSContext *ctx);
int qjs_init_go_values(JSContext *ctx);
void qjs_free_go_values(JSContext *ctx);
int qjs_init_go_functions(JSContext *ctx);
void qjs_free_go_functions(JSContext *ctx);
uint64_t qjs_go_function_id(JSValueConst val);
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

uint64_t qjs_pack(JSContext *ctx, JSValueConst val, uint32_t start, uint64_t *memory);
JSValue qjs_unpack(JSContext *ctx, const uint64_t *data, size_t size);
uint64_t qjs_text(JSContext *ctx, const char *str, size_t len, uint64_t *memory);
const char *qjs_display_string(JSContext *ctx, size_t *len, JSValueConst val);

int init_qjs_proxy_value_class(JSContext *ctx);

JSContext *New_QJSContext(JSRuntime *rt);
QJSRuntime *New_QJS(void);
bool QJS_Start(
    QJSRuntime *qjs,
    size_t memory_limit,
    size_t max_stack_size,
    size_t max_execution_time,
    size_t gc_threshold);
JSModuleDef *QJS_ModuleLoader(JSContext *ctx, const char *module_name, void *opaque);
void QJS_SetModuleLoader(JSContext *ctx, JSValue loader);
void qjs_free_module_loader(JSContext *ctx);
JSValue QJS_Load(JSContext *ctx, QJSEvalOptions opts);
JSValue QJS_Eval(JSContext *ctx, QJSEvalOptions opts);
unsigned char *QJS_Compile(JSContext *c, QJSEvalOptions opts, size_t *outSize);
uint64_t *QJS_Compile2(JSContext *ctx, QJSEvalOptions opts);
QJSEvalOptions *QJS_CreateEvalOption(void *buf, size_t buf_len, uint8_t *bytecode_buf, size_t bytecode_len, char *filename, int eval_flags,
                                     uint64_t shared_id, bool want_bytecode);
void QJS_FreeEvalOption(JSContext *ctx, QJSEvalOptions *opts);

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
JSValue QJS_CreateFunctionProxy(JSContext *ctx, uint64_t func_id, uint64_t ctx_id, uint64_t kind);
JSValue QJS_NewInt64(JSContext *ctx, int64_t val);
JSValue QJS_NewUint32(JSContext *ctx, uint32_t val);
JSValue QJS_NewInt32(JSContext *ctx, int32_t val);
JSValue QJS_NewBigInt64(JSContext *ctx, int64_t val);
JSValue QJS_NewBigUint64(JSContext *ctx, uint64_t val);
JSValue QJS_NewFloat64(JSContext *ctx, uint64_t bits);
uint64_t *QJS_AtomToCString(JSContext *ctx, JSAtom atom);

uint64_t *QJS_GetOwnPropertyNames(JSContext *ctx, JSValue v);
uint64_t *QJS_GetOwnEnumerableNames(JSContext *ctx, JSValue v);
void QJS_Panic();
int qjs_init_collections(JSContext *ctx);
void qjs_free_collections(JSContext *ctx);
JSValue QJS_GetEntries(JSContext *ctx, JSValue obj);
JSValue QJS_ParseJSON(JSContext *ctx, const char *buf, size_t len);
JSValue QJS_NewBool(JSContext *ctx, int val);
uint64_t *QJS_GetArrayBuffer(JSContext *ctx, JSValue obj);
uint64_t *QJS_JSONStringify(JSContext *ctx, JSValue v);
int QJS_SetPropertyUint32(JSContext *ctx, JSValue this_obj, uint64_t idx, JSValue val);
JSValue QJS_GetPropertyUint32(JSContext *ctx, JSValue this_obj, uint32_t idx);
int QJS_NewAtomUInt32(JSContext *ctx, uint64_t n);
JSValue QJS_NewArrayBufferCopy(JSContext *ctx, uint64_t addr, uint64_t len);
JSValue QJS_NewProxyValue(JSContext *ctx, int64_t proxyId);
QJSRuntime *QJS_GetRuntime();

void initialize();
