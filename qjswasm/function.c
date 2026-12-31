#include "qjs.h"
#include "./quickjs/libregexp.h"
#include <string.h>

/* Arguments before those of the script: function, context ID, async flag, promise. */
#define PROXY_ARGS 4

int qjs_host_depth;

/* Calls the Go function with the given ID. Go owns the promise. */
static JSValue call_go_function(JSContext *ctx, JSValueConst this_val, uint64_t func_id, uint64_t ctx_id,
                                bool is_async, JSValueConst promise, int argc, JSValueConst *argv)
{
  JSValue stack_args[16];
  JSValue *args = stack_args;
  if (argc > (int)countof(stack_args) - PROXY_ARGS)
  {
    args = js_malloc(ctx, (argc + PROXY_ARGS) * sizeof(*args));
    if (!args)
      return JS_EXCEPTION;
  }

  /* Go reads the arguments as raw 64-bit values, so pass the IDs as integers. */
  args[0] = (JSValue)func_id;
  args[1] = (JSValue)ctx_id;
  args[2] = JS_NewInt32(ctx, is_async);

  /* The Go function can keep these values after it returns. An async function
   * always does, so it also needs its own reference to `this`. */
  args[3] = JS_DupValue(ctx, promise);
  for (int i = 0; i < argc; i++)
    args[PROXY_ARGS + i] = JS_DupValue(ctx, argv[i]);
  if (is_async)
    JS_DupValue(ctx, this_val);

  qjs_host_depth++;
  JSValue result = jsFunctionProxy(ctx, this_val, argc + PROXY_ARGS, args);
  qjs_host_depth--;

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
} GoFunction;

static JSClassID go_function_class_id;
static JSAtom prototype_atom;

static void go_function_finalizer(JSRuntime *rt, JSValueConst val)
{
  GoFunction *func = JS_GetOpaque(val, go_function_class_id);
  if (func)
  {
    jsReleaseGoValue(func->func_id);
    free(func);
  }
}

static JSValue go_function_call(JSContext *ctx, JSValueConst func_obj, JSValueConst this_val,
                                int argc, JSValueConst *argv, int flags)
{
  GoFunction *func = JS_GetOpaque(func_obj, go_function_class_id);
  bool is_new = (flags & JS_CALL_FLAG_CONSTRUCTOR) != 0;
  JSValue self;

  /* QuickJS checks this only for its own functions. */
  if (lre_check_stack_overflow(ctx, 0))
    return JS_ThrowRangeError(ctx, "Maximum call stack size exceeded");

  if (is_new)
  {
    /* this_val is new.target. */
    JSValue proto = JS_GetProperty(ctx, this_val, prototype_atom);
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

  JSValue result = call_go_function(ctx, self, func->func_id, func->ctx_id, false, JS_UNDEFINED, argc, argv);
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
  if (prop != prototype_atom || !JS_IsExtensible(ctx, obj))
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

static JSClassExoticMethods go_function_exotic = {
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

  JS_NewClassID(rt, &go_function_class_id);
  if (JS_NewClass(rt, go_function_class_id, &go_function_class) < 0)
    return -1;
  JS_SetClassProto(ctx, go_function_class_id, JS_GetFunctionProto(ctx));

  prototype_atom = JS_NewAtom(ctx, "prototype");
  return prototype_atom == JS_ATOM_NULL ? -1 : 0;
}

/* Returns the ID of a sync function, or 0 for any other value. */
uint64_t qjs_go_function_id(JSValueConst val)
{
  GoFunction *func = JS_GetOpaque(val, go_function_class_id);
  return func ? func->func_id : 0;
}

static JSValue new_go_function(JSContext *ctx, uint64_t func_id, uint64_t ctx_id)
{
  GoFunction *func = malloc(sizeof(*func));
  JSValue obj = func ? JS_NewObjectClass(ctx, go_function_class_id) : JS_ThrowOutOfMemory(ctx);
  if (JS_IsException(obj))
  {
    free(func);
    jsReleaseGoValue(func_id);
    return obj;
  }

  func->func_id = func_id;
  func->ctx_id = ctx_id;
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

  return call_go_function(ctx, this_val, qjs_go_value_id(argv[0]), ctx_id, true, argv[2], argc - 3, argv + 3);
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

/* Compiled when it is needed for the first time. 0 is not a valid object. */
static JSValue async_factory;

void qjs_free_go_functions(JSContext *ctx)
{
  JS_FreeAtom(ctx, prototype_atom);
  if (async_factory)
    JS_FreeValue(ctx, async_factory);
  async_factory = 0;
}

static JSValue new_async_go_function(JSContext *ctx, uint64_t func_id, uint64_t ctx_id)
{
  JSValue ref = qjs_new_go_value(ctx, func_id);
  if (JS_IsException(ref))
    return ref;

  if (!async_factory)
  {
    JSValue factory = JS_Eval(ctx, async_factory_source, strlen(async_factory_source), "<proxy_factory>", JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(factory))
    {
      JS_FreeValue(ctx, ref);
      return factory;
    }
    async_factory = factory;
  }

  JSValue proxy = JS_NewCFunction(ctx, call_async_function, "proxyHandler", 0);
  if (JS_IsException(proxy))
  {
    JS_FreeValue(ctx, ref);
    return proxy;
  }

  JSValue args[3] = {proxy, ref, JS_NewInt64(ctx, ctx_id)};
  JSValue result = JS_Call(ctx, async_factory, JS_UNDEFINED, 3, args);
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
JSValue QJS_CreateFunctionProxy(JSContext *ctx, uint64_t func_id, uint64_t ctx_id, uint64_t is_async)
{
  return is_async ? new_async_go_function(ctx, func_id, ctx_id) : new_go_function(ctx, func_id, ctx_id);
}
