/* More built-in functions called from machine code without a frame: of numbers, of a place in a string, of dates, and
   searches in arrays. Included by regvm-jit-ops.h. As regvm-jit-strcall.h: what is not simple is left to the call. */

static JSValue js_math_imul(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_string_fromCharCode(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_global_isNaN(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_global_isFinite(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_number_isNaN(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_number_isFinite(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_number_isInteger(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_number_isSafeInteger(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_object_isSealed(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv, int is_frozen);
static JSValue js_date_getTime(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue get_date_field(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv, int magic);
static JSValue js_array_lastIndexOf(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);

static uint64_t jl_is_nan(uint64_t d, uint64_t unused, JSContext *ctx) { return isnan(uint64_as_float64(d)); }
static uint64_t jl_is_finite(uint64_t d, uint64_t unused, JSContext *ctx) { return !!isfinite(uint64_as_float64(d)); }
static uint64_t jl_is_integer(uint64_t u, uint64_t unused, JSContext *ctx)
{
    double d = uint64_as_float64(u);
    return isfinite(d) && trunc(d) == d;
}
static uint64_t jl_is_safe(uint64_t u, uint64_t unused, JSContext *ctx)
{
    double d = uint64_as_float64(u);
    return fabs(d) <= MAX_SAFE_INTEGER && trunc(d) == d;
}
/* parseInt of a number, when it is an int: js_parseInt */
static uint64_t jl_trunc(uint64_t u, uint64_t unused, JSContext *ctx)
{
    double d = uint64_as_float64(u);
    int32_t i;
    if (!(fabs(d) >= 1e-6 && fabs(d) < 2147483648.0))
        return d == 0 ? 0 : JL_NO;
    i = (int32_t)d;
    /* -0 */
    return !i && d < 0 ? JL_NO : (uint32_t)i;
}

static JSString *jl_from_code(int32_t c, uint64_t unused, JSContext *ctx)
{
    return jl_made(ctx, JL_QUIET(ctx, js_new_string_char(ctx, c & 0xffff)));
}
static uint64_t jl_unit(JSString *p, uint32_t i, JSContext *ctx) { return i < p->len ? string_get(p, i) : JL_NO; }
static uint64_t jl_point(JSString *p, uint32_t i, JSContext *ctx)
{
    int at = i;
    return i < p->len ? (uint32_t)string_getc(p, &at) : JL_NO;
}
/* charAt (at 0) and at (1) */
static JSString *jl_char_at(JSString *p, int32_t i, JSContext *ctx, int at)
{
    if (i < 0 && at)
        i += p->len;
    if ((uint32_t)i < p->len)
        return jl_char_string(p, i, ctx);
    return at ? NULL : jl_same(ctx->rt->atom_array[JS_ATOM_empty_string], 0, ctx);
}

static uint64_t jl_date_time(JSObject *p, uint64_t unused, JSContext *ctx)
{
    return p->class_id == JS_CLASS_DATE && JS_IsNumber(p->u.object_data) ? jl_as(p->u.object_data, TRUE) : JL_NO;
}
static uint64_t jl_date_field(JSObject *p, uint64_t magic, JSContext *ctx)
{
    if (p->class_id != JS_CLASS_DATE || !JS_IsNumber(p->u.object_data))
        return JL_NO;
    return jl_as(get_date_field(ctx, JS_MKPTR(JS_TAG_OBJECT, p), 0, NULL, magic), FALSE);
}
static uint64_t jl_is_sealed(JSObject *p, uint64_t unused, JSContext *ctx)
{
    /* an object that is extensible is neither sealed nor frozen */
    return p->class_id != JS_CLASS_PROXY && p->extensible ? 0 : JL_NO;
}

/* Where the array p has the value k: an int, or a string or an object by the type in how. It is JL_NO for an array with
   keys or a length of its own, or a long one. */
enum { JL_HAS = 16, JL_LAST = 32 };
static uint64_t jl_array_find(JSObject *p, uint64_t k, JSContext *ctx, int how)
{
    const JSValue *v;
    JSString *s = (JSString *)(uintptr_t)k;
    int n, i, step = how & JL_LAST ? -1 : 1, t = how & 15;
    if (p->class_id != JS_CLASS_ARRAY || !p->fast_array || p->u.array.count >= JL_SHORT ||
        JS_VALUE_GET_TAG(p->prop[0].u.value) != JS_TAG_INT ||
        JS_VALUE_GET_INT(p->prop[0].u.value) != p->u.array.count || (t == T_STR && s->len >= JL_SHORT))
        return JL_NO;
    v = p->u.array.u.values;
    n = p->u.array.count;
    for (i = step > 0 ? 0 : n - 1; i >= 0 && i < n; i += step) {
        int tag = JS_VALUE_GET_TAG(v[i]);
        if (t == T_INT) {
            if (tag == JS_TAG_INT ? JS_VALUE_GET_INT(v[i]) == (int32_t)k :
                JS_TAG_IS_FLOAT64(tag) && JS_VALUE_GET_FLOAT64(v[i]) == (int32_t)k)
                break;
        } else if (t == T_OBJ) {
            if (tag == JS_TAG_OBJECT && JS_VALUE_GET_PTR(v[i]) == s)
                break;
        } else if (tag == JS_TAG_STRING) {
            JSString *q = JS_VALUE_GET_STRING(v[i]);
            if (q == s || (q->len == s->len && js_string_eq(ctx, q, s)))
                break;
        } else if (tag == JS_TAG_STRING_ROPE) {
            return JL_NO;
        }
    }
    if (i < 0 || i >= n)
        i = -1;
    return how & JL_HAS ? i >= 0 : (uint32_t)i;
}

/* the number in slot i, of the type t, as an int32 in a new register */
static int jit_num32(Jit *j, int i, int t)
{
    JOp o = { .i = i, .t = t };
    return jit_int32(j, &o);
}

/* The call of p in slot w + j->base, as jit_str_call: 0 when it is none of these, and nothing is done then. */
static int jit_num_call(Jit *j, uint32_t end, int w, int argc, int this, BOOL drop, JSObject *p)
{
    enum { NONE, IMUL, CODE, TEST, SAME, FIRST, PLACE, DATE, FIND } k = NONE;
    int fi = w + j->base, a0 = fi + 1, magic = p->u.cfunc.magic, to = fi - (this != 0), x, y = -1, r, i;
    int ts = T_UNK, t0 = T_UNDEF, t1 = T_UNDEF, type = T_INT;
    void *fn = (void *)p->u.cfunc.c_function.generic;
    const JCallOut out = { end, w, argc, this, drop };
    const void *leaf = NULL;
    uint64_t kb = 0, kc = 0;
    BOOL yes = TRUE;
    JSValue h;
    JV v;

    if (p->u.cfunc.realm != j->ctx || j->depth >= JIT_DEPTH || j->f->objects >= JIT_OBJECTS || argc > 2)
        return 0;
    if (!jit_args_known(j, fi, argc, this))
        return J_LATER;
    if (this)
        ts = jt_of(*jhint(j, fi - 1));
    if (argc > 0)
        t0 = jt_of(*jhint(j, a0));
    if (argc > 1)
        t1 = jt_of(*jhint(j, a0 + 1));

    if (argc == 2) {
        if (fn == js_math_imul && T_IS_NUM(t0) && T_IS_NUM(t1))
            k = IMUL;
    } else if (argc == 1 && fn == js_string_fromCharCode) {
        if (t0 == T_INT && jit_chars(j))
            k = CODE;
    } else if (argc == 1 && (fn == js_global_isNaN || fn == js_global_isFinite || fn == js_number_isNaN ||
                             fn == js_number_isFinite || fn == js_number_isInteger || fn == js_number_isSafeInteger)) {
        leaf = fn == js_global_isNaN || fn == js_number_isNaN ? jl_is_nan :
            fn == js_number_isInteger ? jl_is_integer : fn == js_number_isSafeInteger ? jl_is_safe : jl_is_finite;
        yes = leaf != jl_is_nan;
        type = T_BOOL;
        if (T_IS_NUM(t0))
            k = TEST;
    } else if (argc == 1 && (fn == js_parseInt || fn == js_parseFloat || fn == js_number_constructor) && T_IS_NUM(t0)) {
        leaf = jl_trunc;
        k = t0 == T_F64 && fn == js_parseInt ? FIRST : SAME;
        /* the string of -0 is "0" */
        if (t0 == T_F64 && fn == js_parseFloat)
            k = NONE;
    } else if (argc == 1 && fn == js_object_isSealed && t0 == T_OBJ) {
        leaf = jl_is_sealed;
        type = T_BOOL;
        k = FIRST;
    } else if (argc == 1 && ts == T_STR && t0 == T_INT &&
               (fn == js_string_charCodeAt || fn == js_string_codePointAt || fn == js_string_charAt)) {
        k = PLACE;
        leaf = fn == js_string_charCodeAt ? (const void *)jl_unit : fn == js_string_codePointAt ?
            (const void *)jl_point : (const void *)jl_char_at;
        if (fn == js_string_charAt) {
            type = T_STR;
            kc = magic;
        }
    } else if (argc == 0 && ts == T_OBJ && JS_VALUE_GET_OBJ(*jhint(j, fi - 1))->class_id == JS_CLASS_DATE) {
        if (fn == js_date_getTime) {
            k = DATE;
            leaf = jl_date_time;
            type = T_F64;
        } else if (fn == get_date_field && !(magic & 15)) {
            k = DATE;
            leaf = jl_date_field;
            kb = magic;
        }
    } else if (argc == 1 && ts == T_OBJ && (t0 == T_INT || t0 == T_STR || t0 == T_OBJ) &&
               (fn == js_array_indexOf || fn == js_array_lastIndexOf || fn == js_array_includes)) {
        k = FIND;
        leaf = jl_array_find;
        kc = t0 | (fn == js_array_includes ? JL_HAS : fn == js_array_lastIndexOf ? JL_LAST : 0);
        if (fn == js_array_includes)
            type = T_BOOL;
    }
    /* a result that is not used: some programs have parseInt(x) as a statement */
    if (k == NONE || (drop && k != SAME && k != TEST && leaf != jl_trunc))
        return 0;
    if ((argc > 0 && jit_need(j, a0) != t0) || (argc > 1 && jit_need(j, a0 + 1) != t1) ||
        ((k == PLACE || k == DATE || k == FIND) && jit_need(j, fi - 1) != ts))
        return 0;

    jit_same(j, fi, p);
    j->pin = j->xpin = 0;
    v = (JV){ .type = type, .kind = K_REG };
    if (drop)
        k = NONE;
    switch (k) {
    case NONE:
        break;
    case IMUL:
        v.reg = jit_num32(j, a0, t0);
        y = jit_num32(j, a0 + 1, t1);
        e_mul(j, v.reg, y);
        break;
    case CODE:
        x = jit_g(j, a0);
        r = jit_galloc(j);
        if ((JS_VALUE_GET_INT(*jhint(j, a0)) & 0xffff) < 256 && j->depth < 2) {
            e_alui(j, 0, X_CMP, x, 256);
            jit_or_call(j, CC_AE, &out);
            e_mov(j, 0, r, x);
            v = jit_char(j, r);
        } else {
            jit_leaf(j, jl_from_code, x, -1, 0, r);
            e_alu(j, 1, X_TEST, r, r);
            jit_or_call(j, CC_E, &out);
            v = (JV){ .type = T_STR, .kind = K_REG, .reg = r };
        }
        break;
    case SAME:
        v.type = t0;
        if (t0 == T_INT) {
            x = jit_g(j, a0);
            v.reg = jit_galloc(j);
            e_mov(j, 0, v.reg, x);
        } else {
            x = jit_x(j, a0);
            v.reg = jit_xalloc(j);
            e_movaps(j, v.reg, x);
        }
        break;
    case TEST:
        if (t0 == T_INT) {
            v = (JV){ .type = T_BOOL, .kind = K_IMM, .x = yes };
            break;
        }
        /* fall through */
    case FIRST:
        if (t0 == T_F64) {
            i = jit_x(j, a0);
            x = jit_galloc(j);
            e_movq_rx(j, x, i);
        } else {
            x = jit_g(j, a0);
        }
        v.reg = jit_galloc(j);
        jit_leaf(j, leaf, x, -1, 0, v.reg);
        break;
    default:
        x = jit_g(j, fi - 1);
        if (argc)
            y = jit_g(j, a0);
        v.reg = jit_galloc(j);
        jit_leaf_c(j, leaf, x, y, kb, -1, kc, v.reg);
        break;
    }
    if (k >= FIRST) {
        if (type == T_STR)
            e_alu(j, 1, X_TEST, v.reg, v.reg);
        else
            e_alui(j, 1, X_CMP, v.reg, -1);
        jit_or_call(j, CC_E, &out);
        if (type == T_F64) {
            r = v.reg;
            v.reg = jit_xalloc(j);
            e_movq_xr(j, v.reg, r);
        }
    }
    h = v.type == T_STR ? JS_MKPTR(JS_TAG_STRING, j->rt->atom_array[JS_ATOM_empty_string]) :
        v.type == T_F64 ? JS_MKVAL(JS_TAG_FLOAT64, 0) : v.type == T_BOOL ? JS_FALSE : JS_MKVAL(JS_TAG_INT, 0);
    jit_unneeded(j, fi, p);
    for (i = 0; i < argc; i++)
        jit_consume(j, a0 + i);
    if (this)
        jit_consume(j, fi - 1);
    if (!drop)
        jit_assign(j, to, v, &h);
    return end;
}
