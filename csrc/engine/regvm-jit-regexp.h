/* Regexp literals, and test and exec, in machine code. Included by regvm-jit-ops.h.

   A literal makes a new object each time it runs, which is mostly dropped after one call of test or
   exec. The place of a literal keeps the object it made first. Nobody else has it when its reference
   count is 1 and it has no weak reference, and when it is as the literal made it, it is the next new
   object too. */

static uint32_t jit_rare(Jit *j, uint32_t end, const uint8_t *ip, int op, int d);

typedef struct JRegExp {
    JSString *pattern, *bytecode; /* constants of the function */
} JRegExp;

/* a new regexp for the literal, or NULL */
static JSObject *jl_regexp(const JRegExp *s, uint64_t unused, JSContext *ctx)
{
    JSValue v;
    BOOL old = ctx->rt->in_out_of_memory;
    if (jit_fault())
        return NULL;
    /* no exception here */
    ctx->rt->in_out_of_memory = TRUE;
    v = JS_NewRegexp(ctx, JS_DupValue(ctx, JS_MKPTR(JS_TAG_STRING, s->pattern)),
                     JS_DupValue(ctx, JS_MKPTR(JS_TAG_STRING, s->bytecode)));
    ctx->rt->in_out_of_memory = old;
    return JS_IsException(v) ? NULL : JS_VALUE_GET_OBJ(v);
}

/* REGEXP: d a b, a the pattern and b its bytecode: always the two constants loaded just before */
static int jit_regexp(Jit *j, uint32_t end, const uint8_t *ip)
{
    const int32_t flags = offsetof(JSObject, weakref_count) - 4;
    int d = (int8_t)ip[0] + j->base, a = (int8_t)ip[1] + j->base, b = (int8_t)ip[2] + j->base, i, r;
    const JSValue *ha = jhint(j, a), *hb = jhint(j, b);
    size_t gc = j->rt->malloc_gc_threshold;
    uint32_t other[6], done;
    JRegExp *s;
    JSObject *p;
    JSValue h;

    if (!ha || !hb)
        return J_LATER;
    if (JS_VALUE_GET_TAG(*ha) != JS_TAG_STRING || JS_VALUE_GET_TAG(*hb) != JS_TAG_STRING ||
        j->depth >= 2 || j->f->objects >= JIT_OBJECTS)
        return jit_rare(j, end, ip, RV_REGEXP, d);
    s = jit_alloc(j, sizeof(*s));
    s->pattern = JS_VALUE_GET_STRING(*ha);
    s->bytecode = JS_VALUE_GET_STRING(*hb);
    j->rt->malloc_gc_threshold = -1;
    p = jl_regexp(s, 0, j->ctx);
    j->rt->malloc_gc_threshold = gc;
    if (!p)
        return jit_rare(j, end, ip, RV_REGEXP, d);
    j->f->objects++;
    h = JS_MKPTR(JS_TAG_OBJECT, p);
    jit_pin(j, JS_MKPTR(JIT_PIN_STRONG, p));

    /* the new object can start a collection. Strings are not part of one. */
    for (i = 0; i < j->total; i++) {
        if (i != a && i != b)
            jit_settle1(j, i);
    }
    r = jit_galloc(j);
    e_ptr(j, r, p);
    e_alumi(j, 0, X_CMP, r, -1, -4, 1);
    other[0] = e_jcc(j, CC_NE);
    e_movi(j, JR_X, get_u64((uint8_t *)p + flags));
    e_cmpm(j, 1, JR_X, r, flags);
    other[1] = e_jcc(j, CC_NE);
    e_alumi(j, 0, X_CMP, r, -1, offsetof(JSObject, shape), jit_shape_id(j, p->shape));
    other[2] = e_jcc(j, CC_NE);
    e_ptr(j, JR_X, s->bytecode);
    e_cmpm(j, 1, JR_X, r, offsetof(JSObject, u.regexp.bytecode));
    other[3] = e_jcc(j, CC_NE);
    /* lastIndex */
    e_load(j, 1, JR_X, r, offsetof(JSObject, prop));
    e_alumi(j, 0, X_CMP, JR_X, -1, 8, JS_TAG_INT);
    other[4] = e_jcc(j, CC_NE);
    e_stim(j, 1, JR_X, -1, 0, 0);
    jit_incref(j, r);
    done = e_jmp(j);
    for (i = 0; i < 5; i++)
        e_patch(j, other[i], j->p - j->buf);
    jit_leaf(j, jl_regexp, -1, -1, (uintptr_t)s, r);
    jit_no_memory(j, r);
    e_patch(j, done, j->p - j->buf);
    j->pin |= 1u << r;
    jit_consume(j, a);
    jit_consume(j, b);
    jit_assign(j, d, (JV){ .type = T_OBJ, .kind = K_REG, .reg = r, .x = jit_shape_id(j, p->shape) }, &h);
    return end;
}
_Static_assert(offsetof(JSObject, class_id) == 18 && offsetof(JSObject, weakref_count) == 20 &&
               offsetof(JSObject, shape) == 24, "the flags, the class and the weak references are one word");

/* Whether the regexp p, which has the shape of a new one, matches str: js_regexp_test_string. 2 when
   the call in C has to be made, for an exception too: nothing is done then. */
static uint64_t jl_regexp_exec(JSObject *p, JSString *str, JSContext *ctx)
{
    const uint8_t *bc = p->u.regexp.bytecode->u.str8;
    JSValue *last = &p->prop[0].u.value;
    BOOL moves = (lre_get_flags(bc) & (LRE_FLAG_GLOBAL | LRE_FLAG_STICKY)) != 0;
    JSRuntime *rt = ctx->rt;
    int32_t *pos;
    int rc = 0, from;
    if (JS_VALUE_GET_TAG(*last) != JS_TAG_INT || rt->call_depth >= rt->max_call_depth ||
        js_stack_short(rt, rt->call_frame) || jit_fault())
        return 2;
    from = moves ? max_int(JS_VALUE_GET_INT(*last), 0) : 0;
    if (from <= str->len) {
        rc = lre_exec_pos(&pos, bc, str->u.str8, from, str->len, LRE_POS(str->is_wide_char, 1), ctx);
        if (unlikely(rc < 0))
            return 2;
    }
    if (moves)
        *last = JS_NewInt32(ctx, rc ? pos[1] : 0);
    return rc;
}

/* the same for a call of test */
static uint64_t jl_regexp_test(JSObject *p, JSString *str, JSContext *ctx)
{
    return js_regexp_exec_is_own(ctx, p) ? jl_regexp_exec(p, str, ctx) : 2;
}
