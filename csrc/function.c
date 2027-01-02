#include "qjs.h"
#include <string.h>

/* Arguments before those of the script: function, context ID, async flag, promise. */
#define PROXY_ARGS 4


/* What kind of function it is. Keep it in sync with proxy.go. */
enum
{
  GO_FUNCTION_ASYNC = 1,
  /* The function only uses the arguments until it returns, so Go does not own them. */
  GO_FUNCTION_BORROWS = 2,
};

/* Calls the Go function with the given ID. Go owns the promise. */
static JSValue call_go_function(JSContext *ctx, JSValueConst this_val, uint64_t func_id, uint64_t ctx_id,
                                uint32_t kind, JSValueConst promise, int argc, JSValueConst *argv)
{
  RawValue stack_args[16];
  RawValue *args = stack_args;
  if (argc > (int)countof(stack_args) - PROXY_ARGS)
  {
    args = js_malloc(ctx, (argc + PROXY_ARGS) * sizeof(*args));
    if (!args)
      return JS_EXCEPTION;
  }

  /* Go reads the arguments as raw 64-bit values, so pass the IDs as integers. */
  args[0] = func_id;
  args[1] = ctx_id;
  args[2] = kind;

  /* The Go function can keep these values after it returns. An async function
   * always does, so it also needs its own reference to `this`. */
  args[3] = to_raw(JS_DupValue(ctx, promise));
  for (int i = 0; i < argc; i++)
    args[PROXY_ARGS + i] = to_raw(kind & GO_FUNCTION_BORROWS ? argv[i] : JS_DupValue(ctx, argv[i]));
  if (kind & GO_FUNCTION_ASYNC)
    JS_DupValue(ctx, this_val);

  STATE->host_depth++;
  JSValue result = from_raw(jsFunctionProxy(to_raw(this_val), argc + PROXY_ARGS, args));
  STATE->host_depth--;

  if (args != stack_args)
    js_free(ctx, args);

  /* A Go function can also throw with the methods of Context. */
  if (!JS_IsException(result) && JS_HasException(ctx))
  {
    JS_FreeValue(ctx, result);
    return JS_EXCEPTION;
  }

  return result;
}

/*
 * Sync functions.
 *
 * They are objects of an own class, so that a script calls them without a wrapper
 * in JavaScript. They behave like a function that a script in sloppy mode has
 * declared: `this` is always an object, and `new` works.
 */
typedef struct GoFunction
{
  uint64_t func_id;
  uint64_t ctx_id;
  uint32_t kind;
} GoFunction;


static void go_function_finalizer(JSRuntime *rt, JSValueConst val)
{
  GoFunction *func = JS_GetOpaque(val, STATE->go_function_class_id);
  if (func)
  {
    jsReleaseGoValue(func->func_id);
    free(func);
  }
}

static JSValue go_function_call(JSContext *ctx, JSValueConst func_obj, JSValueConst this_val,
                                int argc, JSValueConst *argv, int flags)
{
  GoFunction *func = JS_GetOpaque(func_obj, STATE->go_function_class_id);
  bool is_new = (flags & JS_CALL_FLAG_CONSTRUCTOR) != 0;
  JSValue self;

  /* QuickJS checks this only for its own functions. */
  if (qjs_stack_short(ctx))
    return JS_ThrowRangeError(ctx, "Maximum call stack size exceeded");

  if (is_new)
  {
    /* this_val is new.target. */
    JSValue proto = JS_GetProperty(ctx, this_val, STATE->prototype_atom);
    if (JS_IsException(proto))
      return proto;
    self = JS_IsObject(proto) ? JS_NewObjectProto(ctx, proto) : JS_NewObject(ctx);
    JS_FreeValue(ctx, proto);
  }
  else if (JS_IsObject(this_val))
    self = JS_DupValue(ctx, this_val);
  else if (JS_IsUndefined(this_val) || JS_IsNull(this_val))
    self = JS_GetGlobalObject(ctx);
  else
    self = JS_ToObject(ctx, this_val);
  if (JS_IsException(self))
    return self;

  JSValue result = call_go_function(ctx, self, func->func_id, func->ctx_id, func->kind, JS_UNDEFINED, argc, argv);
  if (is_new && !JS_IsException(result) && !JS_IsObject(result))
  {
    JS_FreeValue(ctx, result);
    return self;
  }

  JS_FreeValue(ctx, self);
  return result;
}

/* Creates the prototype when it is used for the first time. It refers to the
 * function, so only the garbage collector could free a function that has one. */
static int go_function_get_own_property(JSContext *ctx, JSPropertyDescriptor *desc, JSValueConst obj, JSAtom prop)
{
  if (prop != STATE->prototype_atom || !JS_IsExtensible(ctx, obj))
    return 0;

  JSValue proto = JS_NewObject(ctx);
  if (JS_IsException(proto))
    return -1;

  if (JS_DefinePropertyValueStr(ctx, proto, "constructor", JS_DupValue(ctx, obj), JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE) < 0 ||
      JS_DefinePropertyValue(ctx, obj, prop, JS_DupValue(ctx, proto), JS_PROP_WRITABLE) < 0)
  {
    JS_FreeValue(ctx, proto);
    return -1;
  }

  if (!desc)
  {
    JS_FreeValue(ctx, proto);
    return 1;
  }

  desc->flags = JS_PROP_WRITABLE;
  desc->value = proto;
  desc->getter = JS_UNDEFINED;
  desc->setter = JS_UNDEFINED;
  return 1;
}

static const JSClassExoticMethods go_function_exotic = {
    .get_own_property = go_function_get_own_property,
};

static const JSClassDef go_function_class = {
    "Function",
    .finalizer = go_function_finalizer,
    .call = go_function_call,
    .exotic = &go_function_exotic,
};

int qjs_init_go_functions(JSContext *ctx)
{
  JSRuntime *rt = JS_GetRuntime(ctx);

  JS_NewClassID(rt, &STATE->go_function_class_id);
  if (JS_NewClass(rt, STATE->go_function_class_id, &go_function_class) < 0)
    return -1;
  JS_SetClassProto(ctx, STATE->go_function_class_id, JS_GetFunctionProto(ctx));

  STATE->prototype_atom = JS_NewAtom(ctx, "prototype");
  return STATE->prototype_atom == JS_ATOM_NULL ? -1 : 0;
}

/* Returns the ID of a sync function, or 0 for any other value. */
uint64_t qjs_go_function_id(JSValueConst val)
{
  GoFunction *func = JS_GetOpaque(val, STATE->go_function_class_id);
  return func ? func->func_id : 0;
}

static JSValue new_go_function(JSContext *ctx, uint64_t func_id, uint64_t ctx_id, uint32_t kind)
{
  GoFunction *func = malloc(sizeof(*func));
  JSValue obj = func ? JS_NewObjectClass(ctx, STATE->go_function_class_id) : JS_ThrowOutOfMemory(ctx);
  if (JS_IsException(obj))
  {
    free(func);
    jsReleaseGoValue(func_id);
    return obj;
  }

  func->func_id = func_id;
  func->ctx_id = ctx_id;
  func->kind = kind;
  JS_SetOpaque(obj, func);
  JS_SetConstructorBit(ctx, obj, true);

  if (JS_DefinePropertyValueStr(ctx, obj, "length", JS_NewInt32(ctx, 0), JS_PROP_CONFIGURABLE) < 0 ||
      JS_DefinePropertyValueStr(ctx, obj, "name", JS_NewString(ctx, "QJS_FunctionProxy"), JS_PROP_CONFIGURABLE) < 0)
  {
    JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
  }

  return obj;
}

/*
 * Async functions.
 */

/* Called by the function of the factory with the function, the context ID, the
 * promise and the arguments of the script. */
static JSValue call_async_function(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
  if (argc < 3)
    return JS_ThrowInternalError(ctx, "call_async_function: insufficient arguments");

  int64_t ctx_id = 0;
  if (JS_IsNumber(argv[1]))
    JS_ToInt64(ctx, &ctx_id, argv[1]);

  return call_go_function(ctx, this_val, qjs_go_value_id(argv[0]), ctx_id, GO_FUNCTION_ASYNC, argv[2], argc - 3, argv + 3);
}

/* Creates a function that passes `this`, a promise and its arguments, together
 * with the captured values, to call_async_function. */
static const char async_factory_source[] =
    "(proxy, fnHandler, ctx) => async function QJS_AsyncFunctionProxy (...args) {"
    "	if (typeof proxy !== 'function') throw new TypeError('proxy is not a function'); "
    "	let resolve, reject;"
    "	const promise = new Promise((resolve_, reject_) => {"
    "		resolve = resolve_;"
    "		reject = reject_;"
    "	});"
    "	promise.resolve = resolve;"
    "	promise.reject = reject;"
    ""
    "	proxy.call(this, fnHandler, ctx, promise, ...args);"
    "	return await promise;"
    "}";


void qjs_free_go_functions(JSContext *ctx)
{
  JS_FreeAtom(ctx, STATE->prototype_atom);
  JS_FreeValue(ctx, STATE->async_factory);
  STATE->async_factory = JS_UNDEFINED;
}

static JSValue new_async_go_function(JSContext *ctx, uint64_t func_id, uint64_t ctx_id)
{
  JSValue ref = qjs_new_go_value(ctx, func_id);
  if (JS_IsException(ref))
    return ref;

  if (JS_IsUndefined(STATE->async_factory))
  {
    JSValue factory = JS_Eval(ctx, async_factory_source, strlen(async_factory_source), "<proxy_factory>", JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(factory))
    {
      JS_FreeValue(ctx, ref);
      return factory;
    }
    STATE->async_factory = factory;
  }

  JSValue proxy = JS_NewCFunction(ctx, call_async_function, "proxyHandler", 0);
  if (JS_IsException(proxy))
  {
    JS_FreeValue(ctx, ref);
    return proxy;
  }

  JSValue args[3] = {proxy, ref, JS_NewInt64(ctx, ctx_id)};
  JSValue result = JS_Call(ctx, STATE->async_factory, JS_UNDEFINED, 3, args);
  JS_FreeValue(ctx, proxy);

  if (JS_IsException(result))
  {
    JS_FreeValue(ctx, ref);
    return result;
  }

  if (qjs_attach_go_value(ctx, result, ref) < 0)
  {
    JS_FreeValue(ctx, result);
    return JS_EXCEPTION;
  }

  return result;
}

/* Creates a function that calls the Go function with the given ID. The function
 * owns the ID. */
JSValue QJS_CreateFunctionProxy(JSContext *ctx, uint64_t func_id, uint64_t ctx_id, uint64_t kind)
{
  return kind & GO_FUNCTION_ASYNC ? new_async_go_function(ctx, func_id, ctx_id) : new_go_function(ctx, func_id, ctx_id, kind);
}
