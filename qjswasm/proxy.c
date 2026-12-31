#include "qjs.h"

/*
 * References to Go values.
 *
 * Go keeps the values that scripts can use in a registry. A QJS_GO_VALUE object
 * holds the ID of one entry, and Go removes the entry when the object is freed.
 * Scripts can not read or create the ID.
 */
static JSClassID go_value_class_id;
/* Hidden property that ties a Go value to the lifetime of an object. */
static JSAtom go_value_atom;
/* Prototype of the QJS_PROXY_VALUE objects. */
static JSValue proxy_value_proto = JS_UNDEFINED;

static void go_value_finalizer(JSRuntime *rt, JSValueConst val)
{
  uint64_t *id = JS_GetOpaque(val, go_value_class_id);
  if (id)
  {
    jsReleaseGoValue(*id);
    free(id);
  }
}

static const JSClassDef go_value_class = {
    "QJS_GO_VALUE",
    .finalizer = go_value_finalizer,
};

int qjs_init_go_values(JSContext *ctx)
{
  JSRuntime *rt = JS_GetRuntime(ctx);

  JS_NewClassID(rt, &go_value_class_id);
  if (JS_NewClass(rt, go_value_class_id, &go_value_class) < 0)
    return -1;

  go_value_atom = JS_NewAtom(ctx, "__go_value");
  return go_value_atom == JS_ATOM_NULL ? -1 : 0;
}

void qjs_free_go_values(JSContext *ctx)
{
  JS_FreeAtom(ctx, go_value_atom);
  JS_FreeValue(ctx, proxy_value_proto);
  proxy_value_proto = JS_UNDEFINED;
  qjs_free_go_functions(ctx);
  qjs_free_module_loader(ctx);
}

bool qjs_is_go_value_atom(JSAtom atom)
{
  return atom == go_value_atom;
}

/* Returns true for an instance of QJS_PROXY_VALUE. */
bool qjs_is_proxy_value(JSContext *ctx, JSValueConst obj)
{
  /* A trap of a proxy would run a script. */
  if (!JS_IsObject(obj) || JS_IsProxy(obj))
    return false;

  JSValue proto = JS_GetPrototype(ctx, obj);
  bool result = JS_IsObject(proto) && JS_VALUE_GET_PTR(proto) == JS_VALUE_GET_PTR(proxy_value_proto);
  JS_FreeValue(ctx, proto);
  return result;
}

/* Creates a reference. It owns the ID, also when an exception is returned. */
JSValue qjs_new_go_value(JSContext *ctx, uint64_t id)
{
  uint64_t *opaque = malloc(sizeof(*opaque));
  JSValue ref = opaque ? JS_NewObjectClass(ctx, go_value_class_id) : JS_ThrowOutOfMemory(ctx);
  if (JS_IsException(ref))
  {
    free(opaque);
    jsReleaseGoValue(id);
    return ref;
  }

  *opaque = id;
  JS_SetOpaque(ref, opaque);
  return ref;
}

/* Returns the ID of a reference, or 0, which is never registered. */
uint64_t qjs_go_value_id(JSValueConst ref)
{
  uint64_t *id = JS_GetOpaque(ref, go_value_class_id);
  return id ? *id : 0;
}

/* Keeps a Go value for as long as obj exists. The property is not enumerable, so
 * copies of the object and JSON do not have it. Consumes ref. */
int qjs_attach_go_value(JSContext *ctx, JSValueConst obj, JSValue ref)
{
  if (JS_IsException(ref))
    return -1;

  return JS_DefinePropertyValue(ctx, obj, go_value_atom, ref, 0);
}

int QJS_AttachGoValue(JSContext *ctx, JSValue obj, uint64_t id)
{
  int result = qjs_attach_go_value(ctx, obj, qjs_new_go_value(ctx, id));
  if (result < 0)
    qjs_drop_exception(ctx);
  return result;
}

/* Returns the ID of the Go value that obj was created from, or 0. */
uint64_t QJS_GetGoValueID(JSContext *ctx, JSValue obj)
{
  JSPropertyDescriptor desc;

  /* A trap of a proxy would run a script. */
  if (!JS_IsObject(obj) || JS_IsProxy(obj))
    return 0;

  uint64_t func_id = qjs_go_function_id(obj);
  if (func_id)
    return func_id;

  int result = JS_GetOwnProperty(ctx, &desc, obj, go_value_atom);
  if (result < 0)
    qjs_drop_exception(ctx);
  if (result <= 0)
    return 0;

  uint64_t id = qjs_go_value_id(desc.value);
  JS_FreeValue(ctx, desc.value);
  JS_FreeValue(ctx, desc.getter);
  JS_FreeValue(ctx, desc.setter);
  return id;
}

// toString method for QJS_PROXY_VALUE class
static JSValue qjs_proxy_value_toString(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
  JSValue proxy_id = JS_GetPropertyStr(ctx, this_val, "proxyId");
  if (JS_IsException(proxy_id))
    return proxy_id;

  const char *proxy_id_str = JS_ToCString(ctx, proxy_id);
  JS_FreeValue(ctx, proxy_id);

  if (!proxy_id_str)
    return JS_EXCEPTION;

  char buffer[256];
  snprintf(buffer, sizeof(buffer), "[object QJS_PROXY_VALUE(proxyId: %s)]", proxy_id_str);
  JS_FreeCString(ctx, proxy_id_str);

  return JS_NewString(ctx, buffer);
}

// Constructor function for QJS_PROXY_VALUE class
static JSValue qjs_proxy_value_constructor(JSContext *ctx, JSValueConst new_target, int argc, JSValueConst *argv)
{
  JSValue obj;
  JSValue proto;

  if (JS_IsUndefined(new_target))
  {
    // Called as function, not constructor
    return JS_ThrowTypeError(ctx, "QJS_PROXY_VALUE must be called with new");
  }

  // Get prototype from new_target
  proto = JS_GetPropertyStr(ctx, new_target, "prototype");
  if (JS_IsException(proto))
    return proto;

  // Create object with proper prototype
  obj = JS_NewObjectProto(ctx, proto);
  JS_FreeValue(ctx, proto);

  if (JS_IsException(obj))
    return obj;

  // Set the proxyId property
  if (argc > 0)
  {
    if (JS_SetPropertyStr(ctx, obj, "proxyId", JS_DupValue(ctx, argv[0])) < 0)
    {
      JS_FreeValue(ctx, obj);
      return JS_EXCEPTION;
    }
  }
  else
  {
    if (JS_SetPropertyStr(ctx, obj, "proxyId", JS_UNDEFINED) < 0)
    {
      JS_FreeValue(ctx, obj);
      return JS_EXCEPTION;
    }
  }

  return obj;
}

// Initialize QJS_PROXY_VALUE class and add it to global object
int init_qjs_proxy_value_class(JSContext *ctx)
{
  JSValue global_obj = JS_GetGlobalObject(ctx);

  // Create prototype object with toString method
  JSValue proto = JS_NewObject(ctx);
  JSValue toString_func = JS_NewCFunction(ctx, qjs_proxy_value_toString, "toString", 0);
  if (JS_SetPropertyStr(ctx, proto, "toString", toString_func) < 0)
  {
    JS_FreeValue(ctx, proto);
    JS_FreeValue(ctx, global_obj);
    return -1;
  }

  // Create the constructor function
  JSValue ctor = JS_NewCFunction2(ctx, qjs_proxy_value_constructor, "QJS_PROXY_VALUE", 1, JS_CFUNC_constructor, 0);

  // Set proto.constructor and ctor.prototype using QuickJS helper
  JS_SetConstructor(ctx, ctor, proto);
  proxy_value_proto = proto;

  // Add the constructor to the global object
  if (JS_SetPropertyStr(ctx, global_obj, "QJS_PROXY_VALUE", ctor) < 0)
  {
    JS_FreeValue(ctx, global_obj);
    return -1;
  }

  JS_FreeValue(ctx, global_obj);
  return 0;
}

// Create a new QJS_PROXY_VALUE instance directly in C for better performance
JSValue QJS_NewProxyValue(JSContext *ctx, int64_t proxyId)
{
  // Get the QJS_PROXY_VALUE constructor from global object
  JSValue global_obj = JS_GetGlobalObject(ctx);
  JSValue ctor = JS_GetPropertyStr(ctx, global_obj, "QJS_PROXY_VALUE");
  JS_FreeValue(ctx, global_obj);

  if (JS_IsException(ctor) || JS_IsUndefined(ctor))
  {
    JS_FreeValue(ctx, ctor);
    jsReleaseGoValue((uint64_t)proxyId);
    return JS_ThrowReferenceError(ctx, "QJS_PROXY_VALUE is not defined");
  }

  // Create argument for the constructor (proxyId)
  JSValue arg = JS_NewInt64(ctx, proxyId);
  JSValue args[1] = {arg};

  // Call the constructor with 'new'
  JSValue result = JS_CallConstructor(ctx, ctor, 1, args);

  // Clean up
  JS_FreeValue(ctx, ctor);
  JS_FreeValue(ctx, arg);

  JSValue ref = qjs_new_go_value(ctx, (uint64_t)proxyId);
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
