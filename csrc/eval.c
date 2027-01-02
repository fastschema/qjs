#include "qjs.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdbool.h>

/* Detect and load source code from a file or memory.
 * For file input, returns an allocated buffer (caller must free).
 * For in-memory input, returns the provided buffer.
 */
static uint8_t *detect_buf(JSContext *ctx, QJSEvalOptions *opts, size_t *buf_len, bool is_file)
{
    // If the input is a file, load the file into a buffer.
    // The buffer will be freed by the caller.
    // buf_len will be set to the length of the buffer.
    if (is_file)
    {
        if (!opts->filename || opts->filename[0] == '\0')
            return NULL;

        opts->filename = detect_entry_point((char *)opts->filename);
        return js_load_file(ctx, buf_len, opts->filename);
    }
    // If the input is in-memory, return the provided buffer
    // and set the buffer length
    if (opts->buf)
    {
        *buf_len = opts->buf_len;
        if (!opts->filename || opts->filename[0] == '\0')
            opts->filename = "<input>";

        return (uint8_t *)opts->buf;
    }
    // If the input is bytecode, return the provided buffer
    // and set the buffer length
    if (opts->bytecode_buf)
    {
        *buf_len = opts->bytecode_len;
        return (uint8_t *)opts->bytecode_buf;
    }

    return NULL;
}

/* Returns a thrown exception for an empty buffer.
 * If buf is non-NULL, this function returns JS_NULL.
 */
static JSValue buf_empty_error(JSContext *ctx, bool is_file, QJSEvalOptions *opts)
{
    if (JS_HasException(ctx))
        return JS_Throw(ctx, JS_GetException(ctx));

    if (errno != 0)
        return JS_ThrowReferenceError(ctx, "%s: %s", strerror(errno), opts->filename);

    if (is_file)
    {
        if (!opts->filename || opts->filename[0] == '\0')
            return JS_ThrowReferenceError(ctx, "filename is required for file evaluation");
        else
            return JS_ThrowReferenceError(ctx, "could not load file: %s", opts->filename);
    }

    return JS_ThrowReferenceError(ctx, "in-memory buffer/bytecode is required for evaluation");
}

static void release_bytecode(JSRuntime *rt, uint64_t id) { jsReleaseGoValue(id); }

static JSValue read_bytecode(JSContext *ctx, const QJSEvalOptions *opts)
{
    if (opts->shared_id)
        return JS_ReadCheckedBytecode(ctx, opts->bytecode_buf, opts->bytecode_len, release_bytecode, opts->shared_id);

    JSValue code = JS_ReadObject(ctx, opts->bytecode_buf, opts->bytecode_len, JS_READ_OBJ_BYTECODE);
    int tag = JS_VALUE_GET_TAG(code);
    if (opts->result)
        opts->result->checked = tag == JS_TAG_FUNCTION_BYTECODE || tag == JS_TAG_MODULE;
    return code;
}

/* Compiles source code, and gives the bytecode to Go too. */
static JSValue compile_shared(JSContext *ctx, const char *code, size_t len, const char *filename, int flags,
                              QJSEvalResult *result)
{
    JSValue compiled = JS_Eval(ctx, code, len, filename, flags | JS_EVAL_FLAG_COMPILE_ONLY);
    if (JS_IsException(compiled))
        return compiled;

    size_t size;
    uint8_t *bytecode = JS_WriteObject(ctx, &size, compiled, JS_WRITE_OBJ_BYTECODE);
    if (bytecode)
    {
        result->bytecode = address_of(bytecode);
        result->bytecode_len = size;
        result->checked = true;
    }
    else
        /* There is too little memory, but maybe enough for the script. */
        JS_FreeValue(ctx, JS_GetException(ctx));
    return compiled;
}

static JSValue load_buf(JSContext *ctx, QJSEvalOptions opts, int flags, bool eval)
{
    bool is_file = input_is_file(opts);
    size_t buf_len = 0;
    uint8_t *buf = detect_buf(ctx, &opts, &buf_len, is_file);
    if (buf == NULL)
        return buf_empty_error(ctx, is_file, &opts);

    JSValue value;
    /* The value is code that is not evaluated yet. */
    bool is_code = true;
    if (opts.bytecode_buf != NULL)
        value = read_bytecode(ctx, &opts);
    else if (opts.result && opts.result->want_bytecode)
        value = compile_shared(ctx, (const char *)buf, buf_len, opts.filename, flags, opts.result);
    else
    {
        value = JS_Eval(ctx, (const char *)buf, buf_len, opts.filename, flags);
        is_code = false;
    }

    if (is_file)
        js_free(ctx, buf);
    if (eval && is_code && !JS_IsException(value))
        value = JS_EvalFunction(ctx, value);
    return value;
}

/* Compiles the source code of a module. The code must end with a NUL byte. */
static JSModuleDef *compile_module(JSContext *ctx, const char *code, size_t len, const char *module_name, bool is_file)
{
    JSValue func_val = JS_Eval(ctx, code, len, module_name, JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
    if (JS_IsException(func_val))
        return NULL;

    if (js_module_set_import_meta(ctx, func_val, is_file, false) < 0)
    {
        JS_FreeValue(ctx, func_val);
        return NULL;
    }

    /* The context keeps the module. */
    JSModuleDef *m = JS_VALUE_GET_PTR(func_val);
    JS_FreeValue(ctx, func_val);
    return m;
}

/* Create a JSON module with the parsed JSON as default export */
static JSModuleDef *compile_json_module(JSContext *ctx, const char *json, size_t len, const char *module_name, bool is_file)
{
    JSModuleDef *m;
    JSValue json_val;

    /* Parse the JSON content */
    json_val = JS_ParseJSON(ctx, json, len, module_name);
    if (JS_IsException(json_val))
        return NULL;

    /* Create a synthetic module source that exports the JSON */
    const char *module_source_template =
        "const __json_data__ = %s;\n"
        "export default __json_data__;\n";

    /* Convert JSON to string */
    JSValue json_str = JS_JSONStringify(ctx, json_val, JS_NULL, JS_NULL);
    if (JS_IsException(json_str))
    {
        JS_FreeValue(ctx, json_val);
        return NULL;
    }

    const char *json_string = JS_ToCString(ctx, json_str);
    if (!json_string)
    {
        JS_FreeValue(ctx, json_val);
        JS_FreeValue(ctx, json_str);
        return NULL;
    }

    /* Create the module source */
    size_t source_len = strlen(module_source_template) + strlen(json_string) + 1;
    char *module_source = malloc(source_len);
    if (!module_source)
    {
        JS_FreeCString(ctx, json_string);
        JS_FreeValue(ctx, json_str);
        JS_FreeValue(ctx, json_val);
        return NULL;
    }
    snprintf(module_source, source_len, module_source_template, json_string);

    m = compile_module(ctx, module_source, strlen(module_source), module_name, is_file);

    /* Cleanup */
    free(module_source);
    JS_FreeCString(ctx, json_string);
    JS_FreeValue(ctx, json_str);
    JS_FreeValue(ctx, json_val);

    return m;
}

static JSModuleDef *js_module_loader_json(JSContext *ctx, const char *module_name)
{
    size_t buf_len;
    uint8_t *buf = js_load_file(ctx, &buf_len, module_name);
    if (!buf)
    {
        JS_ThrowReferenceError(ctx, "could not load JSON module filename '%s'", module_name);
        return NULL;
    }

    JSModuleDef *m = compile_json_module(ctx, (char *)buf, buf_len, module_name, true);
    js_free(ctx, buf);
    return m;
}

/* The Go function that returns the source code of modules. */

/* Sets the function that is asked for modules before the file system. It takes the
 * name, and returns undefined for a module that it does not know. */
void QJS_SetModuleLoader(JSContext *ctx, JSValue loader)
{
    qjs_free_module_loader(ctx);
    STATE->go_module_loader = JS_DupValue(ctx, loader);
}

void qjs_free_module_loader(JSContext *ctx)
{
    JS_FreeValue(ctx, STATE->go_module_loader);
    STATE->go_module_loader = JS_UNDEFINED;
}

/* Loads a module from Go. Returns false if Go does not know it. The module is NULL
 * when there is an exception. */
static bool load_go_module(JSContext *ctx, const char *module_name, JSModuleDef **module)
{
    *module = NULL;
    JSValue name = JS_NewString(ctx, module_name);
    if (JS_IsException(name))
        return true;

    JSValue source = JS_Call(ctx, STATE->go_module_loader, JS_UNDEFINED, 1, &name);
    JS_FreeValue(ctx, name);
    if (JS_IsUndefined(source))
        return false;
    if (JS_IsException(source))
        return true;

    size_t len;
    const char *code = JS_ToCStringLen(ctx, &len, source);
    JS_FreeValue(ctx, source);
    if (!code)
        return true;

    *module = has_suffix(module_name, ".json")
                  ? compile_json_module(ctx, code, len, module_name, false)
                  : compile_module(ctx, code, len, module_name, false);
    JS_FreeCString(ctx, code);
    return true;
}

/* Module loader with support for appending common suffixes and JSON modules */
JSModuleDef *QJS_ModuleLoader(JSContext *ctx, const char *module_name, void *opaque)
{
    JSModuleDef *go_module;
    if (!JS_IsUndefined(STATE->go_module_loader) && load_go_module(ctx, module_name, &go_module))
        return go_module;

    module_name = detect_entry_point((char *)module_name);
    if (!module_name)
        return NULL;

    /* Check if it's a JSON module */
    if (has_suffix(module_name, ".json"))
    {
        return js_module_loader_json(ctx, module_name);
    }

    JSModuleDef *mod = js_module_loader(ctx, module_name, opaque, JS_UNDEFINED);
    return mod;
}

/* Loads a module, compiles it (with import.meta support), and resolves it */
JSValue QJS_Load(JSContext *ctx, QJSEvalOptions opts)
{
    if ((opts.eval_flags & JS_EVAL_TYPE_MASK) != JS_EVAL_TYPE_MODULE)
        return JS_ThrowTypeError(ctx, "load only supports module evaluation");

    int eval_flags = (opts.eval_flags ? opts.eval_flags : JS_EVAL_TYPE_MODULE);
    eval_flags |= JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY;

    JSValue module_val = load_buf(ctx, opts, eval_flags, false);
    if (JS_IsException(module_val))
        return JS_Throw(ctx, JS_GetException(ctx));

    if (JS_VALUE_GET_TAG(module_val) != JS_TAG_MODULE)
        return JS_ThrowTypeError(ctx, "is not a module");

    if (JS_ResolveModule(ctx, module_val) != 0)
    {
        JSValue ex = JS_HasException(ctx) ? JS_Throw(ctx, JS_GetException(ctx))
                                          : JS_ThrowTypeError(ctx, "resolve module failed");
        JS_FreeValue(ctx, module_val);
        return ex;
    }

    if (js_module_set_import_meta(ctx, module_val, input_is_file(opts), true) < 0)
    {
        JSValue ex = JS_Throw(ctx, JS_GetException(ctx));
        JS_FreeValue(ctx, module_val);
        return ex;
    }

    return module_val;
}

/* Evaluates a module with support for promises. Returns the default export, or an
 * object with all exports if the options ask for it. */
static JSValue qjs_eval_module(JSContext *ctx, QJSEvalOptions opts)
{
    JSValue module_val = QJS_Load(ctx, opts);
    if (JS_IsException(module_val))
        return module_val;

    JSValue result = JS_EvalFunction(ctx, module_val);
    if (JS_IsPromise(result))
        result = QJS_Await(ctx, result);

    qjs_loop(ctx);
    if (JS_IsException(result))
        return JS_Throw(ctx, JS_GetException(ctx));

    JSModuleDef *module_def = JS_VALUE_GET_PTR(module_val);
    JSValue ns = JS_GetModuleNamespace(ctx, module_def);
    if (opts.exports || JS_IsException(ns))
    {
        JS_FreeValue(ctx, result);
        return ns;
    }

    JSAtom default_atom = JS_NewAtom(ctx, "default");
    JSValue default_export = JS_GetProperty(ctx, ns, default_atom);
    JS_FreeAtom(ctx, default_atom);
    JS_FreeValue(ctx, ns);

    if (!JS_IsUndefined(default_export))
    {
        JS_FreeValue(ctx, result);
        return default_export;
    }

    JS_FreeValue(ctx, default_export);
    return result;
}

/* Evaluates code (as a module or global script) with promise handling */
JSValue QJS_Eval(JSContext *ctx, QJSEvalOptions opts)
{
    bool is_module = (opts.eval_flags & JS_EVAL_TYPE_MASK) == JS_EVAL_TYPE_MODULE;
    bool is_compile_only = (opts.eval_flags & JS_EVAL_FLAG_COMPILE_ONLY) > 0;
    JSValue result;

    /* An exception that an earlier call left behind has nothing to do with this
     * script. In a Go function it belongs to the script that called the function. */
    if (STATE->host_depth == 0)
        qjs_drop_exception(ctx);

    // compile_only always uses qjs_eval_global
    if (!is_module || is_compile_only)
        result = load_buf(ctx, opts, opts.eval_flags, !is_compile_only);
    else
        result = qjs_eval_module(ctx, opts);
    qjs_end_job(JS_GetRuntime(ctx));

    if (JS_IsException(result))
        return result;

    if (JS_IsPromise(result))
        result = QJS_Await(ctx, result);

    qjs_loop(ctx);
    if (JS_HasException(ctx))
    {
        JS_FreeValue(ctx, result);
        return JS_EXCEPTION;
    }

    // If the eval is ran in GLOBAL mode with flag JS_EVAL_FLAG_ASYNC
    // The result will be an object of: { value: <result> }
    // We need to extract the value from the object
    bool is_global = (opts.eval_flags & JS_EVAL_TYPE_MASK) == JS_EVAL_TYPE_GLOBAL;
    bool is_async = (opts.eval_flags & JS_EVAL_FLAG_ASYNC) > 0;
    bool is_async_global = is_global && is_async;
    if (is_async_global && !is_compile_only)
    {
        // JSValue result_json = JS_JSONStringify(ctx, result, JS_NULL, JS_NULL);
        // printf("result is: %s\n", JS_ToCString(ctx, result_json));
        JSAtom value_atom = JS_NewAtom(ctx, "value");
        JSValue value = JS_GetProperty(ctx, result, value_atom);
        JS_FreeAtom(ctx, value_atom);
        JS_FreeValue(ctx, result);
        result = value;
    }

    return result;
}

/*
 * Compiles code (as a module or global script) to bytecode
 * if return value is NULL, an error occurred,
 * use JS_GetException() to retrieve error details.
 */
unsigned char *QJS_Compile(JSContext *c, QJSEvalOptions opts, size_t *outSize)
{
    opts.eval_flags = opts.eval_flags ? opts.eval_flags : JS_EVAL_TYPE_GLOBAL;
    opts.eval_flags |= JS_EVAL_FLAG_COMPILE_ONLY;

    JSValue val = QJS_Eval(c, opts);
    if (JS_IsException(val))
        return NULL;

    size_t psize = 0; // Bytecode size
    unsigned char *tmp_buf = JS_WriteObject(c, &psize, val, JS_WRITE_OBJ_BYTECODE);
    JS_FreeValue(c, val);

    // Validate the output:
    // ensure a positive bytecode size and a valid buffer pointer.
    if (tmp_buf == NULL || (int)psize <= 0)
    {
        if (tmp_buf != NULL)
            js_free(c, tmp_buf);
        return NULL;
    }

    unsigned char *result = (unsigned char *)malloc(psize);
    if (result == NULL)
    {
        js_free(c, tmp_buf);
        return NULL;
    }

    memcpy(result, tmp_buf, psize);
    js_free(c, tmp_buf);
    *outSize = psize;
    return result;
}

/**
 * Compiles code (as a module or global script) to bytecode and returns a packed uint64_t value
 * containing both the bytecode's memory address (high 32 bits) and length (low 32 bits).
 *
 * Returns NULL on error.
 * NOTE: The caller must free both the returned uint64_t pointer and the bytecode memory it points to.
 */
uint64_t *QJS_Compile2(JSContext *ctx, QJSEvalOptions opts)
{
    size_t bytecode_len = 0;
    unsigned char *bytecode = QJS_Compile(ctx, opts, &bytecode_len);
    if (!bytecode)
    {
        return NULL;
    }

    uint64_t *result = malloc(sizeof(uint64_t));
    if (!result)
    {
        free(bytecode);
        return NULL; // Allocation failure
    }

    // Store the address of the bytecode in the high 32 bits and the length in the low 32 bits
    *result = ((uint64_t)address_of(bytecode) << 32) | (uint32_t)bytecode_len;
    return result;
}

QJSEvalOptions *QJS_CreateEvalOption(void *buf, size_t buf_len, uint8_t *bytecode_buf, size_t bytecode_len, char *filename, int eval_flags,
                                     uint64_t shared_id, bool want_bytecode)
{
    QJSEvalOptions *opts = (QJSEvalOptions *)malloc(sizeof(QJSEvalOptions));
    if (opts == NULL)
    {
        // Memory allocation failed - return NULL so caller can handle the error
        return NULL;
    }

    opts->buf = buf;
    opts->buf_len = buf_len;
    opts->bytecode_buf = bytecode_buf;
    opts->bytecode_len = bytecode_len;
    opts->filename = filename;
    opts->eval_flags = eval_flags & ~QJS_EVAL_FLAG_EXPORTS;
    /* Only a function of a script can call eval directly. */
    if ((eval_flags & JS_EVAL_TYPE_MASK) == JS_EVAL_TYPE_DIRECT)
        opts->eval_flags |= JS_EVAL_TYPE_INDIRECT;
    opts->exports = (eval_flags & QJS_EVAL_FLAG_EXPORTS) != 0;
    opts->shared_id = shared_id;
    opts->own_result = (QJSEvalResult){.want_bytecode = want_bytecode};
    opts->result = &opts->own_result;

    return opts;
}

void QJS_FreeEvalOption(JSContext *ctx, QJSEvalOptions *opts)
{
    if (opts->own_result.bytecode)
        js_free(ctx, pointer_to(opts->own_result.bytecode));
    free(opts);
}
