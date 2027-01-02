/* get, has, set and add of Map, Set, WeakMap and WeakSet. Included by regvm-jit-ops.h.

   C functions do the search, but without what a call of a built-in costs: no frame of it, no copies of the
   arguments, and the map and the result stay in registers. What they can not do, as a search that is long
   enough to look whether the program has to stop, is left to the call. */

static JSValue js_map_set(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv, int magic);
static BOOL map_find_record_quiet(JSContext *ctx, JSMapState *s, JSValueConst key, JSMapRecord **pmr);
static BOOL map_find_record_hash(JSContext *ctx, JSMapState *s, JSValueConst key, JSMapRecord **pmr, uint32_t *ph);
static JSMapRecord *map_add_record_at(JSContext *ctx, JSMapState *s, JSValueConst key, uint32_t h);
static JSValueConst map_normalize_key_const(JSContext *ctx, JSValueConst key);

#define JL_NOT_DONE 1 /* no address of a record */
#define MAP_OF(p) ((p)->u.map_state)

/* the record for the key at k, NULL or JL_NOT_DONE */
static uintptr_t jl_map_find(const JSValue *k, JSObject *p, JSContext *ctx)
{
    JSMapRecord *mr;
    if (!map_find_record_quiet(ctx, MAP_OF(p), map_normalize_key_const(ctx, *k), &mr))
        return JL_NOT_DONE;
    return (uintptr_t)mr;
}
/* the same for a key of one type */
static uintptr_t jl_map_int(int32_t k, JSObject *p, JSContext *ctx)
{
    JSMapRecord *mr;
    map_find_record_hash(ctx, MAP_OF(p), JS_MKVAL(JS_TAG_INT, k), &mr, &(uint32_t){ 0 });
    return (uintptr_t)mr;
}
static uintptr_t jl_map_object(JSObject *k, JSObject *p, JSContext *ctx)
{
    JSMapRecord *mr;
    map_find_record_quiet(ctx, MAP_OF(p), JS_MKPTR(JS_TAG_OBJECT, k), &mr);
    return (uintptr_t)mr;
}
static uintptr_t jl_map_string(JSString *k, JSObject *p, JSContext *ctx)
{
    JSMapRecord *mr;
    if (!map_find_record_quiet(ctx, MAP_OF(p), JS_MKPTR(JS_TAG_STRING, k), &mr))
        return JL_NOT_DONE;
    return (uintptr_t)mr;
}
/* The key at k, and the value after it when p is a Map, go into p, with their references. This can free
   the value from before. FALSE when nothing was done. */
static BOOL jl_map_set(JSValue *k, JSObject *p, JSContext *ctx)
{
    JSMapRecord *mr;
    JSValueConst key = map_normalize_key_const(ctx, *k);
    JSValue old = JS_UNDEFINED;
    uint32_t h;
    if (jit_fault() || !map_find_record_hash(ctx, MAP_OF(p), key, &mr, &h))
        return FALSE;
    if (!mr) {
        BOOL o = ctx->rt->in_out_of_memory;
        /* no exception here */
        ctx->rt->in_out_of_memory = TRUE;
        mr = map_add_record_at(ctx, MAP_OF(p), key, h);
        ctx->rt->in_out_of_memory = o;
        if (!mr)
            return FALSE;
    }
    if (p->class_id == JS_CLASS_MAP || p->class_id == JS_CLASS_WEAKMAP) {
        old = mr->value;
        mr->value = k[1];
    }
    JS_FreeValue(ctx, *k);
    JS_FreeValue(ctx, old);
    return TRUE;
}

/* The call of p in slot w + j->base, as jit_builtin: 0 when it is none of these, and nothing is done then. */
static int jit_map_call(Jit *j, uint32_t end, int w, int argc, int this, BOOL drop, JSObject *p)
{
    int fi = w + j->base, a0 = fi + 1, magic = p->u.cfunc.magic, g, k, r, i, t;
    void *fn = (void *)p->u.cfunc.c_function.generic;
    BOOL set = fn == js_map_set, get = fn == js_map_get;
    const JCallOut out = { end, w, argc, this, drop };
    JSMapRecord *mr = NULL;
    const JSValue *h;
    JSObject *q;
    JV v;

    if (!(set || get || fn == js_map_has) || !this || p->u.cfunc.realm != j->ctx || j->depth >= JIT_DEPTH ||
        j->f->objects >= JIT_OBJECTS || argc != 1 + (set && !(magic & MAGIC_SET)) ||
        (!set && drop))
        return 0;
    if (jit_too_early(j) || !jit_args_known(j, fi, argc, this))
        return J_LATER;
    h = jhint(j, fi - 1);
    if (JS_VALUE_GET_TAG(*h) != JS_TAG_OBJECT || jit_need(j, fi - 1) != T_OBJ)
        return 0;
    q = JS_VALUE_GET_OBJ(*h);
    if (q->class_id != JS_CLASS_MAP + magic || !MAP_OF(q))
        return 0;
    for (i = 0; i < argc; i++) {
        if (jit_need(j, a0 + i) < 0)
            return J_LATER;
    }
    t = jit_need(j, a0);
    /* other keys of a weak map can be refused */
    if (set && (magic & MAGIC_WEAK) && t != T_OBJ)
        return 0;
    if (get && !map_find_record_quiet(j->ctx, MAP_OF(q), map_normalize_key_const(j->ctx, *jhint(j, a0)), &mr))
        return 0;

    jit_same(j, fi, p);
    j->pin = j->xpin = 0;
    g = jit_g(j, fi - 1);
    e_cmp16(j, g, offsetof(JSObject, class_id), q->class_id);
    jit_jcc(j, CC_NE, jit_fail(j));
    if (set) {
        for (i = 0; i < argc; i++) {
            jit_own_copy(j, a0 + i, TRUE);
            jit_store(j, a0 + i);
        }
        jit_settle(j);
    }
    if (set || (t != T_INT && t != T_OBJ && t != T_STR)) {
        k = jroot(j, a0);
        jit_store(j, k);
        g = jit_g(j, fi - 1);
        r = jit_galloc(j);
        e_lea(j, 1, r, JR_F, HOME(k));
        jit_leaf(j, set ? (const void *)jl_map_set : (const void *)jl_map_find, r, g, 0, r);
    } else {
        k = jit_g(j, a0);
        g = jit_g(j, fi - 1);
        r = jit_galloc(j);
        jit_leaf(j, t == T_INT ? (const void *)jl_map_int : t == T_OBJ ? (const void *)jl_map_object :
                 (const void *)jl_map_string, k, g, 0, r);
    }
    if (set) {
        e_alu(j, 0, X_TEST, r, r);
        jit_or_call(j, CC_E, &out);
        jit_unneeded(j, fi, p);
        for (i = 0; i < argc; i++)
            jit_drop(j, a0 + i);
        if (drop)
            jit_consume(j, fi - 1);
        return end;
    }
    if (t != T_INT && t != T_OBJ) {
        e_alui(j, 1, X_CMP, r, JL_NOT_DONE);
        jit_or_call(j, CC_E, &out);
    }
    h = NULL;
    if (!get) {
        e_alu(j, 1, X_TEST, r, r);
        e_set(j, CC_NE);
        e_mov(j, 0, r, JR_X);
        e_alui(j, 0, X_AND, r, 1);
        v = (JV){ .type = T_BOOL, .kind = K_REG, .reg = r };
    } else if (j->depth >= 2) {
        /* any value, and undefined when there is none */
        JSValue *none = jit_alloc(j, sizeof(*none));
        uint32_t there;
        int tag;
        *none = JS_UNDEFINED;
        e_alu(j, 1, X_TEST, r, r);
        there = e_jcc(j, CC_NE);
        e_ptr(j, r, (uint8_t *)none - offsetof(JSMapRecord, value));
        e_patch(j, there, j->p - j->buf);
        jit_load2(j, r, -1, offsetof(JSMapRecord, value), &g, &tag);
        jit_unneeded(j, fi, p);
        jit_consume(j, a0);
        jit_consume(j, fi - 1);
        jit_assign2(j, fi - 1, g, tag, mr ? &mr->value : none);
        return end;
    } else {
        e_alu(j, 1, X_TEST, r, r);
        jit_jcc(j, mr ? CC_E : CC_NE, jit_fail(j));
        v = (JV){ .type = T_UNDEF, .kind = K_IMM };
        if (mr) {
            h = &mr->value;
            if (!jit_load(j, r, -1, offsetof(JSMapRecord, value), h, &v)) {
                int tag;
                jit_load2(j, r, -1, offsetof(JSMapRecord, value), &g, &tag);
                jit_unneeded(j, fi, p);
                jit_consume(j, a0);
                jit_consume(j, fi - 1);
                jit_assign2(j, fi - 1, g, tag, h);
                return end;
            }
            jit_own(j, &v);
        }
    }
    jit_unneeded(j, fi, p);
    jit_consume(j, a0);
    jit_consume(j, fi - 1);
    jit_assign(j, fi - 1, v, h);
    return end;
}
#undef MAP_OF
