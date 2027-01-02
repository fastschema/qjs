/* The API of quickjs-ng on top of the engine, for the C code of this package and
 * for quickjs-libc.c. */
#ifndef QJS_COMPAT_H
#define QJS_COMPAT_H

#include <stdbool.h>
#include <string.h>
#include "engine/ext.h"

#define JS_LIBC_EXTERN
#define JS_HAVE_THREADS 0

#define JS_IsArray(v) qjs_is_array(v)
#define JS_IsError(v) qjs_is_error(v)
#define JS_IsBigInt(v) (JS_VALUE_GET_TAG(v) == JS_TAG_BIG_INT || JS_VALUE_GET_TAG(v) == JS_TAG_SHORT_BIG_INT)
#define JS_IsSameValue JS_SameValue
#define JS_IsStrictEqual JS_StrictEq
#define JS_ToObject qjs_to_object
#define JS_GetPropertyInt64 qjs_get_property_int64
#define JS_FreeRuntime qjs_free_runtime
/* The buffer is always allocated with js_malloc, and never shared. */
#define JS_NewUint8Array(ctx, buf, len, realloc_func, opaque, is_shared) qjs_new_uint8_array(ctx, buf, len)
#define JS_SetImmutableArrayBuffer(obj, immutable) ((void)(obj))
#define JS_SetCanBlock(rt, can_block) ((void)(rt))
/* Flags of quickjs-ng that make the output of JS_WriteObject smaller. The engine has no such
 * flags and ignores them. */
#define JS_WRITE_OBJ_STRIP_SOURCE (1 << 4)
#define JS_WRITE_OBJ_STRIP_DEBUG (1 << 5)
#define JS_CGETSET_DEF2(name, fgetter, fsetter, prop_flags) \
  {name, prop_flags, JS_DEF_CGETSET, 0, .u = {.getset = {.get = {.getter = fgetter}, .set = {.setter = fsetter}}}}

#endif
