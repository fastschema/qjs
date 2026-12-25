#include "qjs.h"
#include <string.h>

/* Arguments before those of the script: function, context ID, async flag, promise. */
#define PROXY_ARGS 4

int qjs_host_depth;

JSValue InvokeFunctionProxy(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
  if (argc < PROXY_ARGS)
    return JS_ThrowInternalError(ctx, "InvokeFunctionProxy: insufficient arguments");

  JSValue stack_args[16];
  JSValue *args = stack_args;
  if (argc > (int)(sizeof(stack_args) / sizeof(stack_args[0])))
  {
    args = js_malloc(ctx, argc * sizeof(*args));
    if (!args)
      return JS_EXCEPTION;
  }

  /* Go reads the arguments as raw 64-bit values, so pass the IDs as integers. */
  int64_t ctx_id = 0;
  if (JS_IsNumber(argv[1]))
    JS_ToInt64(ctx, &ctx_id, argv[1]);
  args[0] = (JSValue)qjs_go_value_id(argv[0]);
  args[1] = (JSValue)ctx_id;
  args[2] = argv[2];

  /* The Go function can keep these values after it returns. An async function
   * always does, so it also needs its own reference to `this`. */
  for (int i = PROXY_ARGS - 1; i < argc; i++)
    args[i] = JS_DupValue(ctx, argv[i]);
  if (JS_VALUE_GET_TAG(argv[2]) == JS_TAG_INT && JS_VALUE_GET_INT(argv[2]) != 0)
    JS_DupValue(ctx, this_val);

  qjs_host_depth++;
  JSValue result = jsFunctionProxy(ctx, this_val, argc, args);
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

/* The factories create a function that passes `this` and its arguments, together
 * with the captured values, to the proxy handler. */
static const char sync_factory_source[] =
    "(proxy, fnHandler, ctx, is_async) => function QJS_FunctionProxy (...args) { "
    "  if (typeof proxy !== 'function') throw new TypeError('proxy is not a function'); "
    "  return proxy.call(this, fnHandler, ctx, is_async, undefined, ...args); "
    "}";

static const char async_factory_source[] =
    "(proxy, fnHandler, ctx, is_async) => async function QJS_AsyncFunctionProxy (...args) {"
    "	if (typeof proxy !== 'function') throw new TypeError('proxy is not a function'); "
    "	let resolve, reject;"
    "	const promise = new Promise((resolve_, reject_) => {"
    "		resolve = resolve_;"
    "		reject = reject_;"
    "	});"
    "	promise.resolve = resolve;"
    "	promise.reject = reject;"
    ""
    "	proxy.call(this, fnHandler, ctx, is_async, promise,  ...args);"
    "	return await promise;"
    "}";

/* Compiled when they are needed for the first time. 0 is not a valid object. */
static JSValue factories[2];

void qjs_free_function_factories(JSContext *ctx)
{
  for (int i = 0; i < 2; i++)
  {
    if (factories[i])
      JS_FreeValue(ctx, factories[i]);
    factories[i] = 0;
  }
}

/* Creates a function that calls the Go function with the given ID. The function
 * owns the ID. */
JSValue QJS_CreateFunctionProxy(JSContext *ctx, uint64_t func_id, uint64_t ctx_id, uint64_t is_async)
{
  JSValue ref = qjs_new_go_value(ctx, func_id);
  if (JS_IsException(ref))
    return ref;

  JSValue *factory = &factories[is_async != 0];
  if (!*factory)
  {
    const char *source = is_async ? async_factory_source : sync_factory_source;
    JSValue func = JS_Eval(ctx, source, strlen(source), "<proxy_factory>", JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(func))
    {
      JS_FreeValue(ctx, ref);
      return func;
    }
    *factory = func;
  }

  JSValue proxy = JS_NewCFunction(ctx, InvokeFunctionProxy, "proxyHandler", 0);
  if (JS_IsException(proxy))
  {
    JS_FreeValue(ctx, ref);
    return proxy;
  }

  JSValue args[4] = {proxy, ref, JS_NewInt64(ctx, ctx_id), JS_NewInt64(ctx, is_async)};
  JSValue result = JS_Call(ctx, *factory, JS_UNDEFINED, 4, args);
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
