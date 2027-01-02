/* Built-in functions of strings and numbers, called from machine code. Included by regvm-jit-ops.h.

   A call of a built-in costs more than most of them do: a frame, copies of the arguments, checks of what they
   are. Here the types are known, and a C function gets the values in registers and gives the result in one. It runs
   no JavaScript, throws nothing and changes nothing that a script can see. What it can not do, as for a long string,
   where the real function looks whether the program has to stop, is left to the call of the real one. */

static JSValue js_number_toFixed(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_parseInt(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_parseFloat(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_number_toString(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv, int magic);
static JSValue js_number_constructor(JSContext *ctx, JSValueConst new_target, int argc, JSValueConst *argv);
static JSValue js_string_slice(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_string_substring(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_string_substr(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_string_repeat(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_string_toString(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_string_localeCompare(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_string_pad(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv, int padEnd);
static JSValue js_string_trim(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv, int magic);
static JSValue js_string_toLowerCase(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv, int magic);
static inline int js_string_find(JSContext *ctx, JSString *p1, JSString *p2, int i, int stop, int inc);
static int js_ascii_case(uint8_t *d, const uint8_t *s, uint32_t n, int lower);

/* a shorter string needs no look at the interrupt flag */
#define JL_SHORT 4096
#define JL_NO UINT64_MAX /* no int32 and no bits of a number: the call must be made */

static JSString *jl_same(JSString *p, uint64_t unused, JSContext *ctx)
{
    js_rc(p)->ref_count++;
    return p;
}
static JSValueConst jl_str(const JSString *p) { return JS_MKPTR(JS_TAG_STRING, (void *)p); }

/* A string that a function of the engine makes, or NULL. There is no exception after it: x is the call. */
#define JL_QUIET(ctx, x) ({ \
    BOOL old_ = (ctx)->rt->in_out_of_memory; \
    JSValue v_; \
    (ctx)->rt->in_out_of_memory = TRUE; \
    v_ = jit_fault() ? JS_EXCEPTION : (x); \
    (ctx)->rt->in_out_of_memory = old_; \
    v_; })
static JSString *jl_made(JSContext *ctx, JSValue v)
{
    if (JS_VALUE_GET_TAG(v) == JS_TAG_STRING)
        return JS_VALUE_GET_STRING(v);
    JS_FreeValue(ctx, v);
    return NULL;
}

/* the part of p from a to b, as js_cut_string */
static force_inline JSString *jl_cut(JSContext *ctx, JSString *p, uint32_t a, uint32_t b)
{
    uint32_t n = b - a;
    JSString *q;
    if (n == p->len)
        return jl_same(p, 0, ctx);
    if (n >= JS_CUT_MIN || n >= JL_SHORT)
        return NULL;
    if (n <= 1 || p->is_wide_char)
        return jl_made(ctx, JL_QUIET(ctx, js_sub_string(ctx, p, a, b)));
    q = jl_string(ctx, n, 0);
    if (q)
        js_bytes(q->u.str8, p->u.str8 + a, n);
    return q;
}
static force_inline uint32_t jl_clamp(int32_t a, uint32_t len) { return a < 0 ? 0 : min_uint32(a, len); }
static force_inline uint32_t jl_clamp_end(int32_t a, uint32_t len) { return jl_clamp(a < 0 ? a + (int32_t)len : a, len); }

static JSString *jl_slice(JSString *p, int32_t a, JSContext *ctx, int32_t b)
{
    uint32_t start = jl_clamp_end(a, p->len), end = jl_clamp_end(b, p->len);
    return jl_cut(ctx, p, start, max_uint32(start, end));
}
static JSString *jl_substring(JSString *p, int32_t a, JSContext *ctx, int32_t b)
{
    uint32_t x = jl_clamp(a, p->len), y = jl_clamp(b, p->len);
    return jl_cut(ctx, p, min_uint32(x, y), max_uint32(x, y));
}
static JSString *jl_substr(JSString *p, int32_t a, JSContext *ctx, int32_t n)
{
    uint32_t start = jl_clamp_end(a, p->len);
    return jl_cut(ctx, p, start, start + jl_clamp(n, p->len - start));
}

static force_inline JSString *jl_recase(JSContext *ctx, JSString *p, int lower)
{
    uint32_t n = p->len;
    JSString *q;
    int r;
    if (p->is_wide_char || n >= JL_SHORT || !(r = js_ascii_case(NULL, p->u.str8, n, lower)))
        return NULL;
    if (r == 1)
        return jl_same(p, 0, ctx);
    q = jl_string(ctx, n, 0);
    if (q) {
        js_ascii_case(q->u.str8, p->u.str8, n, lower);
        q->u.str8[n] = '\0';
    }
    return q;
}
static JSString *jl_upper(JSString *p, uint64_t unused, JSContext *ctx) { return jl_recase(ctx, p, 0); }
static JSString *jl_lower(JSString *p, uint64_t unused, JSContext *ctx) { return jl_recase(ctx, p, 1); }

static JSString *jl_trim(JSString *p, uint64_t magic, JSContext *ctx)
{
    uint32_t a = 0, b = p->len;
    if (b >= JL_SHORT)
        return NULL;
    if (magic & 1) {
        while (a < b && lre_is_space(string_get(p, a)))
            a++;
    }
    if (magic & 2) {
        while (b > a && lre_is_space(string_get(p, b - 1)))
            b--;
    }
    return jl_cut(ctx, p, a, b);
}

static force_inline uint64_t jl_look(JSString *p, JSString *q, int32_t pos, int kind)
{
    JSValueConst argv[2] = { jl_str(q), JS_MKVAL(JS_TAG_INT, pos) };
    int r = js_string_find_quiet(jl_str(p), 2, argv, kind);
    return r == -2 ? JL_NO : (uint32_t)r;
}
static uint64_t jl_index(JSString *p, JSString *q, JSContext *ctx, int32_t pos) { return jl_look(p, q, pos, 0); }
static uint64_t jl_includes(JSString *p, JSString *q, JSContext *ctx, int32_t pos) { return jl_look(p, q, pos, 1); }
static uint64_t jl_starts(JSString *p, JSString *q, JSContext *ctx, int32_t pos) { return jl_look(p, q, pos, 2); }
static uint64_t jl_ends(JSString *p, JSString *q, JSContext *ctx, int32_t pos) { return jl_look(p, q, pos, 3); }
static int js_latin1_compare(const JSString *p, const JSString *q);
static uint64_t jl_locale(JSString *p, JSString *q, JSContext *ctx, int32_t unused)
{
    return p->is_wide_char || q->is_wide_char || p->len >= JL_SHORT ? JL_NO : (uint32_t)js_latin1_compare(p, q);
}
static uint64_t jl_last(JSString *p, JSString *q, JSContext *ctx, int32_t pos)
{
    int r = -1;
    if (p->len >= JL_SHORT)
        return JL_NO;
    if (q->len <= p->len)
        r = js_string_find(NULL, p, q, min_uint32(pos < 0 ? 0 : pos, p->len - q->len), 0, -1);
    return r == -2 ? JL_NO : (uint32_t)r;
}

static force_inline JSString *jl_pad(JSContext *ctx, JSString *p, int32_t n, const JSString *fill, BOOL end)
{
    uint32_t len = p->len, i, k, more;
    uint8_t *d;
    JSString *q;
    if (n <= (int64_t)len || !fill->len)
        return jl_same(p, 0, ctx);
    if (n >= JL_SHORT || p->is_wide_char || fill->is_wide_char || !(q = jl_string(ctx, n, 0)))
        return NULL;
    more = n - len;
    js_bytes(q->u.str8 + (end ? 0 : more), p->u.str8, len);
    d = q->u.str8 + (end ? len : 0);
    for (i = k = 0; i < more; i++) {
        d[i] = fill->u.str8[k];
        if (++k == fill->len)
            k = 0;
    }
    return q;
}
static JSString *jl_pad_start(JSString *p, int32_t n, JSContext *ctx, const JSString *f) { return jl_pad(ctx, p, n, f, FALSE); }
static JSString *jl_pad_end(JSString *p, int32_t n, JSContext *ctx, const JSString *f) { return jl_pad(ctx, p, n, f, TRUE); }

static JSString *jl_repeat(JSString *p, int32_t n, JSContext *ctx)
{
    uint32_t len = p->len, i, all;
    JSString *q;
    if (n < 0 || n >= JL_SHORT || len >= JL_SHORT || p->is_wide_char || (all = n * len) >= JL_SHORT)
        return NULL;
    if (n == 1 || !len)
        return jl_same(p, 0, ctx);
    if (!n)
        return jl_cut(ctx, p, 0, 0);
    q = jl_string(ctx, all, 0);
    for (i = 0; q && i < all; i += len)
        js_bytes(q->u.str8 + i, p->u.str8, len);
    return q;
}

static JSString *jl_int_string(int32_t v, uint64_t unused, JSContext *ctx)
{
    uint32_t n = jl_int_len(v);
    JSString *p;
    if (n == 1)
        return jl_made(ctx, JL_QUIET(ctx, js_new_string_char(ctx, '0' + v)));
    p = jl_string(ctx, n, 0);
    if (p)
        jl_digits(p->u.str8, v, n);
    return p;
}
static JSString *jl_num_string(uint64_t d, uint64_t unused, JSContext *ctx)
{
    return jl_made(ctx, JL_QUIET(ctx, js_number_to_string(ctx, __JS_NewFloat64(ctx, uint64_as_float64(d)))));
}
static JSString *jl_radix(int32_t v, int32_t radix, JSContext *ctx)
{
    char buf[70];
    if (radix < 2 || radix > 36)
        return NULL;
    return jl_made(ctx, JL_QUIET(ctx, js_new_string8_len(ctx, buf, i64toa_radix(buf, v, radix))));
}
static JSString *jl_fixed(uint64_t d, int32_t digits, JSContext *ctx)
{
    JSValueConst v = JS_MKVAL(JS_TAG_INT, digits);
    if (digits < 0 || digits > 100)
        return NULL;
    return jl_made(ctx, JL_QUIET(ctx, js_number_toFixed(ctx, __JS_NewFloat64(ctx, uint64_as_float64(d)), 1, &v)));
}

/* the number in the string p: kind 0 as parseInt with the radix, 1 as parseFloat, 2 as Number */
static force_inline JSValue jl_number(JSContext *ctx, JSString *p, int32_t radix, int kind)
{
    JSValueConst argv[2] = { jl_str(p), JS_MKVAL(JS_TAG_INT, radix) };
    if (p->len >= JL_SHORT)
        return JS_EXCEPTION;
    return JL_QUIET(ctx, kind == 0 ? js_parseInt(ctx, JS_UNDEFINED, 2, argv) :
                    kind == 1 ? js_parseFloat(ctx, JS_UNDEFINED, 1, argv) : JS_ToNumberFree(ctx, JS_DupValue(ctx, argv[0])));
}
/* an int, or JL_NO for all others, or the bits of a double */
static force_inline uint64_t jl_as(JSValue v, BOOL num)
{
    if (JS_VALUE_GET_TAG(v) == JS_TAG_INT)
        return num ? float64_as_uint64(JS_VALUE_GET_INT(v)) : (uint32_t)JS_VALUE_GET_INT(v);
    return num && JS_TAG_IS_FLOAT64(JS_VALUE_GET_TAG(v)) ? float64_as_uint64(JS_VALUE_GET_FLOAT64(v)) : JL_NO;
}
static uint64_t jl_int_i(JSString *p, int32_t radix, JSContext *ctx) { return jl_as(jl_number(ctx, p, radix, 0), FALSE); }
static uint64_t jl_int_d(JSString *p, int32_t radix, JSContext *ctx) { return jl_as(jl_number(ctx, p, radix, 0), TRUE); }
static uint64_t jl_float_i(JSString *p, int32_t radix, JSContext *ctx) { return jl_as(jl_number(ctx, p, radix, 1), FALSE); }
static uint64_t jl_float_d(JSString *p, int32_t radix, JSContext *ctx) { return jl_as(jl_number(ctx, p, radix, 1), TRUE); }
static uint64_t jl_number_i(JSString *p, int32_t radix, JSContext *ctx) { return jl_as(jl_number(ctx, p, radix, 2), FALSE); }
static uint64_t jl_number_d(JSString *p, int32_t radix, JSContext *ctx) { return jl_as(jl_number(ctx, p, radix, 2), TRUE); }

/* fn(a, b, ctx, c): a and b as for jit_leaf, c a register, or the constant kc when it is negative */
static void jit_leaf_c(Jit *j, const void *fn, int a, int b, uint64_t k, int c, uint64_t kc, int res)
{
    jit_leaf_facts(j);
    jit_leaf_keep(j, fn, a, b, k, res, c >= 0 ? JIT_ARG3 + c : JIT_ARG3K, jit_live_g(j), jit_live_x(j), kc);
}

/* The call of p in slot w + j->base, as jit_builtin: 0 when it is none of these, and nothing is done then. */
static int jit_str_call(Jit *j, uint32_t end, int w, int argc, int this, BOOL drop, JSObject *p)
{
    int fi = w + j->base, a0 = fi + 1, magic = p->u.cfunc.magic, to = fi - (this != 0), x, b = -1, c = -1, r, i;
    /* of this, or of the first argument of a function that is called without one, and of the other arguments */
    int t0, t1 = T_UNDEF, t2 = T_UNDEF, s0 = this ? fi - 1 : a0, s1 = this ? a0 : a0 + 1, n = argc - !this;
    void *fn = (void *)p->u.cfunc.c_function.generic;
    const JCallOut out = { end, w, argc, this, drop };
    enum { STR, INT, BOOLEAN, NUM } to_t = STR;
    const void *leaf = NULL;
    const JSValue *h0;
    uint64_t kb = 0, kc = 0;
    JSValue h = JS_UNDEFINED;
    JV v;

    if (drop || p->u.cfunc.realm != j->ctx || j->depth >= JIT_DEPTH || j->f->objects >= JIT_OBJECTS || n < 0 || n > 2)
        return 0;
    if (!jit_args_known(j, fi, argc, this))
        return J_LATER;
    h0 = jhint(j, s0);
    if (!h0)
        return 0;
    t0 = jt_of(*h0);
    if ((n > 0 && !jhint(j, s1)) || (n > 1 && !jhint(j, s1 + 1)))
        return 0;
    if (n > 0)
        t1 = jt_of(*jhint(j, s1));
    if (n > 1)
        t2 = jt_of(*jhint(j, s1 + 1));
    if (this && t0 == T_STR) {
        BOOL wide = JS_VALUE_GET_STRING(*h0)->is_wide_char;
        if (fn == js_string_slice || fn == js_string_substring || fn == js_string_substr) {
            leaf = fn == js_string_slice ? jl_slice : fn == js_string_substr ? jl_substr : jl_substring;
            if (t1 != T_INT || (n > 1 && t2 != T_INT))
                return 0;
            kc = INT32_MAX;
        } else if (fn == js_string_indexOf) {
            leaf = magic ? (const void *)jl_last : (const void *)jl_index;
            to_t = INT;
            if (t1 != T_STR || (n > 1 && t2 != T_INT))
                return 0;
            kc = magic ? INT32_MAX : 0;
        } else if (fn == js_string_includes) {
            leaf = magic == 0 ? jl_includes : magic == 1 ? jl_starts : jl_ends;
            to_t = BOOLEAN;
            if (t1 != T_STR || (n > 1 && t2 != T_INT))
                return 0;
            kc = magic == 2 ? INT32_MAX : 0;
        } else if (fn == js_string_localeCompare && n == 1 && t1 == T_STR && !wide && !JS_VALUE_GET_STRING(*jhint(j, s1))->is_wide_char) {
            leaf = jl_locale;
            to_t = INT;
        } else if (fn == js_string_toLowerCase && magic < 2 && !n && !wide) {
            leaf = magic ? jl_lower : jl_upper;
        } else if (fn == js_string_trim && !n) {
            leaf = jl_trim;
            kb = magic;
        } else if (fn == js_string_pad && !wide && t1 == T_INT && jit_chars(j)) {
            leaf = magic ? jl_pad_end : jl_pad_start;
            if (n > 1 && t2 != T_STR)
                return 0;
            kc = (uintptr_t)j->rt->chars[' '];
        } else if (fn == js_string_repeat && !wide && n == 1 && t1 == T_INT) {
            leaf = jl_repeat;
        } else if (fn == js_string_toString && !n) {
            leaf = jl_same;
        }
    } else if (this && T_IS_NUM(t0)) {
        if (fn == js_number_toFixed && n == 1 && t1 == T_INT)
            leaf = jl_fixed;
        else if (fn == js_number_toString && !magic && !n)
            leaf = t0 == T_INT ? (const void *)jl_int_string : (const void *)jl_num_string;
        else if (fn == js_number_toString && !magic && n == 1 && t0 == T_INT && t1 == T_INT)
            leaf = jl_radix;
    } else if (!this && fn == js_string_constructor && !n) {
        leaf = t0 == T_STR ? (const void *)jl_same : t0 == T_INT ? (const void *)jl_int_string :
            t0 == T_F64 ? (const void *)jl_num_string : NULL;
    } else if (!this && t0 == T_STR && !JS_VALUE_GET_STRING(*h0)->is_wide_char) {
        int kind = fn == js_parseInt ? 0 : fn == js_parseFloat ? 1 : fn == js_number_constructor ? 2 : 3;
        int32_t radix = n > 0 && t1 == T_INT ? JS_VALUE_GET_INT(*jhint(j, s1)) : 0;
        if (kind < 3 && (!n || (kind == 0 && n == 1 && t1 == T_INT))) {
            static const void *const fns[3][2] = { { jl_int_i, jl_int_d }, { jl_float_i, jl_float_d },
                                                   { jl_number_i, jl_number_d } };
            h = jl_number(j->ctx, JS_VALUE_GET_STRING(*h0), radix, kind);
            to_t = JS_VALUE_GET_TAG(h) == JS_TAG_INT && !j->depth ? INT : NUM;
            leaf = fns[kind][to_t == NUM];
            if (JS_IsException(h))
                return 0;
        }
    }
    if (!leaf)
        return 0;
    if (jit_need(j, s0) != t0 || (n > 0 && jit_need(j, s1) != t1) || (n > 1 && jit_need(j, s1 + 1) != t2))
        return 0;

    jit_same(j, fi, p);
    j->pin = j->xpin = 0;
    if (t0 == T_F64 || leaf == jl_fixed) {
        i = jit_x(j, s0);
        x = jit_galloc(j);
        e_movq_rx(j, x, i);
    } else {
        x = jit_g(j, s0);
    }
    if (n > 0)
        b = jit_g(j, s1);
    if (n > 1)
        c = jit_g(j, s1 + 1);
    r = jit_galloc(j);
    jit_leaf_c(j, leaf, x, b, kb, c, kc, r);
    if (to_t == STR) {
        e_alu(j, 1, X_TEST, r, r);
        jit_or_call(j, CC_E, &out);
        v = (JV){ .type = T_STR, .kind = K_REG, .reg = r };
        /* the best that is known of it */
        if (t0 == T_STR)
            h = *h0;
    } else {
        e_alui(j, 1, X_CMP, r, -1);
        if (to_t == INT && !this)
            jit_jcc(j, CC_E, jit_fail(j));
        else
            jit_or_call(j, CC_E, &out);
        v = (JV){ .type = to_t == INT ? T_INT : to_t == BOOLEAN ? T_BOOL : T_F64, .kind = K_REG, .reg = r };
        if (to_t == NUM) {
            v.reg = jit_xalloc(j);
            e_movq_xr(j, v.reg, r);
            if (JS_VALUE_GET_TAG(h) == JS_TAG_INT)
                h = __JS_NewFloat64(j->ctx, JS_VALUE_GET_INT(h));
        } else if (this) {
            h = to_t == INT ? JS_MKVAL(JS_TAG_INT, 0) : JS_FALSE;
        }
    }
    jit_unneeded(j, fi, p);
    for (i = 0; i < argc; i++)
        jit_consume(j, a0 + i);
    if (this)
        jit_consume(j, fi - 1);
    jit_assign(j, to, v, JS_IsUndefined(h) ? NULL : &h);
    return end;
}
