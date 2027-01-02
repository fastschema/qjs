/* The functions that Go calls. Values are in the form that qjs.h describes at RawValue. */
#include "qjs.h"
#include "state.h"

/* The table of these functions, which instance.go reads. */
typedef struct
{
  const char *name;
  uint64_t (*function)(uint64_t *args);
  uint64_t params;
} export;

#define EXPORT(name, params)                                                 \
  static uint64_t export_##name(uint64_t *args);                             \
  __attribute__((section(".qjs.exports"), used)) static const export entry_##name = {#name, export_##name, params}; \
  static uint64_t export_##name(uint64_t *args)

#define CONTEXT ((JSContext *)pointer_to(args[0]))
#define POINTER(i) pointer_to(args[i])
#define VALUE(i) from_raw(args[i])
#define NUMBER(i) ((union { uint64_t bits; double number; }){args[i]}.number)

static uint64_t bits_of(double number) { return (union { double number; uint64_t bits; }){number}.bits; }

/* Go passes the arguments of a script function as an array of raw values. */
static JSValue call_raw(JSContext *ctx, JSValueConst func, const JSValue *this_val, int argc, const RawValue *argv)
{
  JSValue stack_args[16];
  JSValue *args = stack_args;
  if (argc > (int)(sizeof(stack_args) / sizeof(stack_args[0])))
  {
    args = js_malloc(ctx, argc * sizeof(*args));
    if (!args)
      return JS_EXCEPTION;
  }
  for (int i = 0; i < argc; i++)
    args[i] = from_raw(argv[i]);

  JSValue result = this_val ? JS_Call(ctx, func, *this_val, argc, args) : JS_CallConstructor(ctx, func, argc, args);
  if (args != stack_args)
    js_free(ctx, args);
  qjs_end_job(JS_GetRuntime(ctx));
  return result;
}

EXPORT(malloc, 1) { return address_of(malloc(args[0])); }
EXPORT(free, 1)
{
  if (malloc_is_used(POINTER(0)))
    free(POINTER(0));
  return 0;
}
EXPORT(QJS_Call, 5)
{
  JSValue this_val = VALUE(2);
  return to_raw(call_raw(CONTEXT, VALUE(1), &this_val, (int)args[3], POINTER(4)));
}

/* Like QJS_Call, but with up to 12 arguments in args, which need no memory. */
EXPORT(QJS_CallDirect, 16)
{
  JSValue this_val = VALUE(2);
  return to_raw(call_raw(CONTEXT, VALUE(1), &this_val, (int)args[3], args + 4));
}

EXPORT(JS_CallConstructor, 4) { return to_raw(call_raw(CONTEXT, VALUE(1), NULL, (int)args[2], POINTER(3))); }
EXPORT(JS_NewUninitialized, 0) { return to_raw(JS_UNINITIALIZED); }
EXPORT(JS_ToObject, 2) { return to_raw(JS_ToObject(CONTEXT, VALUE(1))); }
EXPORT(QJS_Await, 2) { return to_raw(QJS_Await(CONTEXT, VALUE(1))); }
EXPORT(QJS_ExecDeadline, 0) { return address_of(QJS_ExecDeadline()); }
EXPORT(New_QJS, 0) { return address_of(New_QJS()); }
EXPORT(QJS_Settle, 1) { return qjs_settle(CONTEXT, args + 1); }
EXPORT(QJS_Start, 5) { return QJS_Start(POINTER(0), args[1], args[2], args[3], args[4]); }
EXPORT(QJS_FreeValue, 2) { QJS_FreeValue(CONTEXT, VALUE(1)); return 0; }
EXPORT(QJS_Free, 1) { QJS_Free(POINTER(0)); return 0; }
EXPORT(QJS_CloneValue, 2) { return to_raw(QJS_CloneValue(CONTEXT, VALUE(1))); }
/* Programs with an own pool call this before they use a runtime in another thread. The stack belongs to
   the runtime, so nothing has to be done. */
EXPORT(QJS_UpdateStackTop, 1) { return 0; }
EXPORT(QJS_GetContext, 1) { return address_of(QJS_GetContext(POINTER(0))); }
EXPORT(JS_NewDate, 2) { return to_raw(JS_NewDate(CONTEXT, NUMBER(1))); }
EXPORT(QJS_NewStringLen, 3) { return to_raw(QJS_NewStringLen(CONTEXT, POINTER(1), args[2])); }
EXPORT(QJS_ToCString, 2) { return address_of(QJS_ToCString(CONTEXT, VALUE(1))); }
EXPORT(QJS_ToDisplayString, 2) { return address_of(QJS_ToDisplayString(CONTEXT, VALUE(1))); }
EXPORT(QJS_GetKind, 2) { return (uint32_t)QJS_GetKind(CONTEXT, VALUE(1)); }
EXPORT(QJS_AttachGoValue, 3) { return (uint32_t)QJS_AttachGoValue(CONTEXT, VALUE(1), args[2]); }
EXPORT(QJS_GetGoValueID, 2) { return QJS_GetGoValueID(CONTEXT, VALUE(1)); }
EXPORT(QJS_GetPropertyStrLen, 4) { return to_raw(QJS_GetPropertyStrLen(CONTEXT, VALUE(1), POINTER(2), args[3])); }
EXPORT(QJS_SetPropertyStrLen, 5) { return (uint32_t)QJS_SetPropertyStrLen(CONTEXT, VALUE(1), POINTER(2), args[3], VALUE(4)); }
EXPORT(QJS_ToInt64, 2) { return QJS_ToInt64(CONTEXT, VALUE(1)); }
EXPORT(QJS_ToInt32, 2) { return (uint32_t)QJS_ToInt32(CONTEXT, VALUE(1)); }
EXPORT(QJS_ToUint32, 2) { return QJS_ToUint32(CONTEXT, VALUE(1)); }
EXPORT(QJS_ToFloat64, 2) { return bits_of(QJS_ToFloat64(CONTEXT, VALUE(1))); }
EXPORT(JS_GetGlobalObject, 1) { return to_raw(JS_GetGlobalObject(CONTEXT)); }
EXPORT(JS_HasException, 1) { return (uint32_t)JS_HasException(CONTEXT); }
EXPORT(JS_GetException, 1) { return to_raw(JS_GetException(CONTEXT)); }
EXPORT(QJS_CreateFunctionProxy, 4) { return to_raw(QJS_CreateFunctionProxy(CONTEXT, args[1], args[2], args[3])); }
EXPORT(QJS_NewInt64, 2) { return to_raw(QJS_NewInt64(CONTEXT, args[1])); }
EXPORT(QJS_NewUint32, 2) { return to_raw(QJS_NewUint32(CONTEXT, args[1])); }
EXPORT(QJS_NewInt32, 2) { return to_raw(QJS_NewInt32(CONTEXT, (int)args[1])); }
EXPORT(JS_NewError, 1) { return to_raw(JS_NewError(CONTEXT)); }
EXPORT(JS_Throw, 2) { return to_raw(JS_Throw(CONTEXT, VALUE(1))); }
EXPORT(JS_NewAtomLen, 3) { return JS_NewAtomLen(CONTEXT, POINTER(1), args[2]); }
EXPORT(JS_AtomToValue, 2) { return to_raw(JS_AtomToValue(CONTEXT, args[1])); }
EXPORT(JS_FreeAtom, 2) { JS_FreeAtom(CONTEXT, args[1]); return 0; }
EXPORT(JS_NewObject, 1) { return to_raw(JS_NewObject(CONTEXT)); }
EXPORT(JS_ValueToAtom, 2) { return JS_ValueToAtom(CONTEXT, VALUE(1)); }
EXPORT(JS_GetProperty, 3) { return to_raw(JS_GetProperty(CONTEXT, VALUE(1), args[2])); }
EXPORT(JS_SetProperty, 4) { return (uint32_t)JS_SetProperty(CONTEXT, VALUE(1), args[2], VALUE(3)); }
EXPORT(JS_HasProperty, 3) { return (uint32_t)JS_HasProperty(CONTEXT, VALUE(1), args[2]); }
EXPORT(JS_DeleteProperty, 4) { return (uint32_t)JS_DeleteProperty(CONTEXT, VALUE(1), args[2], (int)args[3]); }
EXPORT(JS_ToBool, 2) { return (uint32_t)JS_ToBool(CONTEXT, VALUE(1)); }
EXPORT(JS_NewArray, 1) { return to_raw(JS_NewArray(CONTEXT)); }
EXPORT(JS_SetPropertyUint32, 4) { return (uint32_t)JS_SetPropertyUint32(CONTEXT, VALUE(1), args[2], VALUE(3)); }
EXPORT(QJS_ThrowSyntaxError, 2) { return to_raw(QJS_ThrowSyntaxError(CONTEXT, POINTER(1))); }
EXPORT(QJS_ThrowTypeError, 2) { return to_raw(QJS_ThrowTypeError(CONTEXT, POINTER(1))); }
EXPORT(QJS_ThrowReferenceError, 2) { return to_raw(QJS_ThrowReferenceError(CONTEXT, POINTER(1))); }
EXPORT(QJS_ThrowRangeError, 2) { return to_raw(QJS_ThrowRangeError(CONTEXT, POINTER(1))); }
EXPORT(QJS_ThrowInternalError, 2) { return to_raw(QJS_ThrowInternalError(CONTEXT, POINTER(1))); }
EXPORT(QJS_SetModuleLoader, 2) { QJS_SetModuleLoader(CONTEXT, VALUE(1)); return 0; }
EXPORT(QJS_Load, 2) { return to_raw(QJS_Load(CONTEXT, *(const QJSEvalOptions *)POINTER(1))); }
EXPORT(QJS_Eval, 2) { return to_raw(QJS_Eval(CONTEXT, *(const QJSEvalOptions *)POINTER(1))); }
EXPORT(QJS_Compile2, 2) { return address_of(QJS_Compile2(CONTEXT, *(const QJSEvalOptions *)POINTER(1))); }
EXPORT(QJS_CreateEvalOption, 8)
{
  /* Shared bytecode is not in the memory of the runtime, so Go passes the whole pointer. */
  uint8_t *bytecode = args[6] ? (uint8_t *)args[2] : POINTER(2);
  return address_of(QJS_CreateEvalOption(POINTER(0), args[1], bytecode, args[3], POINTER(4), (int)args[5], args[6], args[7] != 0));
}
EXPORT(QJS_FreeEvalOption, 2) { QJS_FreeEvalOption(CONTEXT, POINTER(1)); return 0; }
EXPORT(QJS_AtomToCString, 2) { return address_of(QJS_AtomToCString(CONTEXT, args[1])); }
EXPORT(QJS_IsConstructor, 2) { return QJS_IsConstructor(CONTEXT, VALUE(1)); }
EXPORT(QJS_IsInstanceOf, 3) { return QJS_IsInstanceOf(CONTEXT, VALUE(1), VALUE(2)); }
EXPORT(QJS_GetOwnPropertyNames, 2) { return address_of(QJS_GetOwnPropertyNames(CONTEXT, VALUE(1))); }
EXPORT(QJS_GetOwnEnumerableNames, 2) { return address_of(QJS_GetOwnEnumerableNames(CONTEXT, VALUE(1))); }
EXPORT(QJS_GetEntries, 2) { return to_raw(QJS_GetEntries(CONTEXT, VALUE(1))); }
EXPORT(QJS_ParseJSON, 3) { return to_raw(QJS_ParseJSON(CONTEXT, POINTER(1), args[2])); }
EXPORT(QJS_NewBool, 2) { return to_raw(QJS_NewBool(CONTEXT, (int)args[1])); }
EXPORT(QJS_NewBigInt64, 2) { return to_raw(QJS_NewBigInt64(CONTEXT, args[1])); }
EXPORT(QJS_NewBigUint64, 2) { return to_raw(QJS_NewBigUint64(CONTEXT, args[1])); }
EXPORT(QJS_NewFloat64, 2) { return to_raw(QJS_NewFloat64(CONTEXT, args[1])); }
EXPORT(QJS_NewProxyValue, 2) { return to_raw(QJS_NewProxyValue(CONTEXT, args[1])); }
EXPORT(QJS_GetArrayBuffer, 2) { return address_of(QJS_GetArrayBuffer(CONTEXT, VALUE(1))); }
EXPORT(QJS_JSONStringify, 2) { return address_of(QJS_JSONStringify(CONTEXT, VALUE(1))); }
EXPORT(QJS_ToEpochTime, 2) { return bits_of(QJS_ToEpochTime(CONTEXT, VALUE(1))); }
EXPORT(QJS_GetPropertyUint32, 3) { return to_raw(QJS_GetPropertyUint32(CONTEXT, VALUE(1), args[2])); }
EXPORT(QJS_NewAtomUInt32, 2) { return (uint32_t)QJS_NewAtomUInt32(CONTEXT, args[1]); }
EXPORT(QJS_NewArrayBufferCopy, 3) { return to_raw(QJS_NewArrayBufferCopy(CONTEXT, args[1], args[2])); }
EXPORT(QJS_Panic, 0) { QJS_Panic(); return 0; }
EXPORT(QJS_Flush, 0) { fflush(NULL); return 0; }

/* The results of these are described in convert.c. The second argument is another result. A call of
 * Go changes args, so they are read before. */
EXPORT(QJS_Pack, 3)
{
  uint64_t memory, result = qjs_pack(CONTEXT, VALUE(1), args[2], &memory);
  args[1] = memory;
  return result;
}
EXPORT(QJS_Unpack, 3) { return to_raw(qjs_unpack(CONTEXT, POINTER(1), args[2])); }
EXPORT(QJS_Text, 2)
{
  JSContext *ctx = CONTEXT;
  size_t len;
  const char *str = qjs_display_string(ctx, &len, VALUE(1));
  return qjs_text(ctx, str, len, &args[1]);
}
EXPORT(QJS_TextOfAtom, 2)
{
  JSContext *ctx = CONTEXT;
  size_t len;
  const char *str = JS_AtomToCStringLen(ctx, &len, args[1]);
  return qjs_text(ctx, str, len, &args[1]);
}
EXPORT(QJS_TextOfJSON, 2)
{
  JSContext *ctx = CONTEXT;
  size_t len;
  JSValue json = JS_JSONStringify(ctx, VALUE(1), JS_NULL, JS_NULL);
  const char *str = JS_IsException(json) ? NULL : JS_ToCStringLen(ctx, &len, json);
  JS_FreeValue(ctx, json);
  return qjs_text(ctx, str, len, &args[1]);
}
EXPORT(QJS_FreeText, 2) { JS_FreeCString(CONTEXT, POINTER(1)); return 0; }
