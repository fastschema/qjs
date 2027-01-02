#include "qjs.h"
#include <unistd.h>


JSContext *New_QJSContext(JSRuntime *rt)
{
  JSContext *ctx;
  ctx = JS_NewContext(rt);
  if (!ctx || qjs_add_builtins(ctx) < 0)
    return NULL;
  js_init_module_std(ctx, "qjs:std");
  js_init_module_os(ctx, "qjs:os");
  js_init_module_bjson(ctx, "qjs:bjson");
  js_set_global_objs(ctx);

  return ctx;
}

static void set_limits(JSRuntime *runtime, size_t memory_limit, size_t max_stack_size, size_t gc_threshold)
{
  if (memory_limit > 0)
    JS_SetMemoryLimit(runtime, memory_limit);

  if (gc_threshold > 0)
    JS_SetGCThreshold(runtime, gc_threshold);

  /* The engine must report an overflow before the C stack itself runs out. A frame
   * needs more stack than in earlier versions, for which the option was made. */
  if (max_stack_size == 0 || max_stack_size > MAX_JS_STACK)
    max_stack_size = MAX_JS_STACK;
  max_stack_size *= STACK_FACTOR;
  JS_SetMaxStackSize(runtime, max_stack_size);
}

/* Nothing in here depends on options, the time or random numbers: Go starts other runtimes with a copy of
 * the memory, see template.go. */
QJSRuntime *New_QJS(void)
{
  JSRuntime *runtime;
  JSContext *ctx;

  malloc_init();
  STATE->stack_trace_limit = 10;
  STATE->go_module_loader = STATE->async_factory = STATE->map_for_each = STATE->set_for_each = JS_UNDEFINED;
  STATE->proxy_value_proto = STATE->other_builtins = JS_UNDEFINED;
  STATE->stack_trace_limit_value = STATE->prepare_stack_trace = JS_UNDEFINED;

  runtime = JS_NewRuntime(0, 1);

  if (!runtime)
    return NULL;

  set_limits(runtime, 0, 0, 0);

  /* setup the the worker context */
  js_std_set_worker_new_context_func(New_QJSContext);
  /* initialize the standard objects */
  js_std_init_handlers(runtime);
  /* loader for ES6 modules */
  JS_SetModuleLoaderFunc(runtime, NULL, QJS_ModuleLoader, NULL);
  /* exit on unhandled promise rejections */
  // JS_SetHostPromiseRejectionTracker(runtime, js_std_promise_rejection_tracker, NULL);

  ctx = New_QJSContext(runtime);
  if (!ctx)
  {
    JS_FreeRuntime(runtime);
    return NULL;
  }

  // Initialize the classes for Go values
  if (qjs_init_go_values(ctx) < 0 || qjs_init_go_functions(ctx) < 0 || init_qjs_proxy_value_class(ctx) < 0 || qjs_init_collections(ctx) < 0)
  {
    JS_FreeContext(ctx);
    JS_FreeRuntime(runtime);
    return NULL;
  }

  QJSRuntime *qjs = (QJSRuntime *)malloc(sizeof(QJSRuntime));
  if (!qjs)
  {
    JS_FreeContext(ctx);
    JS_FreeRuntime(runtime);
    return NULL;
  }

  qjs->runtime = runtime;
  qjs->context = ctx;

  return qjs;
}

/* Makes a runtime that New_QJS has created, or the copy of one, ready for use. Returns false if the limit does
 * not even allow the built-in objects. */
bool QJS_Start(
    QJSRuntime *qjs,
    size_t memory_limit,
    size_t max_stack_size,
    size_t max_execution_time,
    size_t gc_threshold)
{
  /* Math.random starts with the seed. */
  uint64_t seed;
  if (getentropy(&seed, sizeof(seed)) != 0 || qjs_start(qjs->context, seed) < 0)
    return false;

  set_limits(qjs->runtime, memory_limit, max_stack_size, gc_threshold);
  if (memory_limit > 0 && JS_GetMemorySize(qjs->runtime) > memory_limit)
    return false;

  qjs_set_execution_timeout(qjs->runtime, max_execution_time);
  return true;
}

void QJS_FreeValue(JSContext *ctx, JSValue val)
{
  JS_FreeValue(ctx, val);
}

void QJS_Free(QJSRuntime *qjs)
{
  qjs_free_go_values(qjs->context);
  qjs_free_collections(qjs->context);
  qjs_free_builtins(qjs->context);
  JS_FreeContext(qjs->context);
  JS_FreeRuntime(qjs->runtime);
  free(qjs);
}

JSValue QJS_CloneValue(JSContext *ctx, JSValue val)
{
  return JS_DupValue(ctx, val);
}

JSContext *QJS_GetContext(QJSRuntime *qjs)
{
  return qjs->context;
}
