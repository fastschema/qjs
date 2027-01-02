/* for...in over an object whose keys are those of its shape. Included by regvm-jit-ops.h.

   The JIT holds the shapes that it knows, and a shape in the table of shapes does not change. So its keys
   are constants here: a step is a check that the object still has the shape of the start of the loop, and
   the string of the next key, which needs no reference, as the shape has one. */

/* whether the keys of a loop over p are just all keys of its shape, each one a string that is listed, and no
   prototype has one to list. The prototypes stay so as long as the epoch is the same. */
static BOOL jit_forin_plain(JSRuntime *rt, JSObject *p)
{
    JSShape *sh = p->shape;
    JSPropertyEnum *tab;
    uint32_t len;
    int i;
    if (!sh->is_hashed || !js_for_in_keys_ok(sh->for_in_keys) || p->is_exotic)
        return FALSE;
    for (i = 0; i < sh->prop_count; i++) {
        const JSShapeProperty *prs = &get_shape_prop(sh)[i];
        if (!js_for_in_shape_key(rt, prs) || !(prs->flags & JS_PROP_ENUMERABLE))
            return FALSE;
    }
    for (p = jit_up(sh); p; p = jit_up(p->shape)) {
        if (!js_for_in_no_enum(p, &tab, &len))
            return FALSE;
    }
    return TRUE;
}

/* build_for_in_iterator for an object p whose keys are those of its shape. It takes no reference of p:
   the one of the iterator is for the caller to give. NULL when there is no memory. */
static JSObject *jl_for_in(JSObject *p, uint64_t unused, JSContext *ctx)
{
    JSRuntime *rt = ctx->rt;
    BOOL old = rt->in_out_of_memory;
    JSForInIterator *it = NULL;
    JSValue v;
    if (jit_fault())
        return NULL;
    if (likely(rt->for_in_spare)) {
        JSObject *o = rt->for_in_spare;
        rt->for_in_spare = NULL;
        it = o->u.for_in_iterator;
        it->obj = JS_MKPTR(JS_TAG_OBJECT, p);
        it->idx = 0;
        it->atom_count = p->shape->prop_count;
        it->sh = js_dup_shape(p->shape);
        return o;
    }
    /* no exception here */
    rt->in_out_of_memory = TRUE;
    v = JS_NewObjectFromShape(ctx, js_dup_shape(ctx->class_shapes[JS_CLASS_FOR_IN_ITERATOR]),
                              JS_CLASS_FOR_IN_ITERATOR, NULL);
    if (!JS_IsException(v)) {
        it = js_for_in_room(ctx);
        if (!it) {
            /* as it was, with nothing in it yet */
            JS_VALUE_GET_OBJ(v)->class_id = JS_CLASS_OBJECT;
            JS_FreeValue(ctx, v);
        }
    }
    rt->in_out_of_memory = old;
    if (!it)
        return NULL;
    *it = (JSForInIterator){ .obj = JS_MKPTR(JS_TAG_OBJECT, p), .atom_count = p->shape->prop_count,
                             .sh = js_dup_shape(p->shape) };
    JS_VALUE_GET_OBJ(v)->u.for_in_iterator = it;
    return JS_VALUE_GET_OBJ(v);
}

/* the same for an object of any kind, NULL when its keys are not those of its shape */
static JSObject *jl_for_in_any(JSObject *p, uint64_t unused, JSContext *ctx)
{
    return p->shape->is_hashed && js_for_in_keys_of_shape(ctx, p) ? jl_for_in(p, 0, ctx) : NULL;
}
/* whether the iterator o just goes to the next key of the shape */
static JSShapeProperty *jit_for_in_step(JSRuntime *rt, JSObject *o)
{
    JSForInIterator *it = o->u.for_in_iterator;
    JSShapeProperty *prs;
    if (o->class_id != JS_CLASS_FOR_IN_ITERATOR || !it->sh || it->idx >= it->atom_count ||
        JS_VALUE_GET_OBJ(it->obj)->shape != it->sh)
        return NULL;
    prs = &get_shape_prop(it->sh)[it->idx];
    return js_for_in_shape_key(rt, prs) && (prs->flags & JS_PROP_ENUMERABLE) ? prs : NULL;
}
/* FINEXT for any shape: the next key, without a reference, or NULL when it takes more, as at the end */
static JSString *jl_for_in_step(JSObject *o, uint64_t unused, JSContext *ctx)
{
    JSShapeProperty *prs = jit_for_in_step(ctx->rt, o);
    if (!prs)
        return NULL;
    o->u.for_in_iterator->idx++;
    return ctx->rt->atom_array[prs->atom];
}

/* the end of a loop: a reference of the iterator o less. It is kept for the next loop, as an iterator over nothing
   that the runtime has the reference of. */
static void jl_for_in_end(JSObject *o, uint64_t unused, JSContext *ctx)
{
    JSRuntime *rt = ctx->rt;
    JSForInIterator *it = o->u.for_in_iterator;
    JSValue v;
    if (o->class_id != JS_CLASS_FOR_IN_ITERATOR || js_rc(o)->ref_count != 1 || rt->for_in_spare ||
        rt->gc_phase != JS_GC_PHASE_NONE || !it->sh || it->is_array || it->in_prototype_chain ||
        o->shape->prop_count || o->weakref_count) {
        JS_FreeValueRT(rt, JS_MKPTR(JS_TAG_OBJECT, o));
        return;
    }
    rt->for_in_spare = o;
    js_free_shape(rt, it->sh);
    it->sh = NULL;
    v = it->obj;
    it->obj = JS_UNDEFINED;
    JS_FreeValueRT(rt, v);
}
/* jl_for_in(p) with the shape sh for the object in g, to r: with the spare iterator, and out of the way without it */
static void jit_forin_take(Jit *j, int g, JSShape *sh, int r)
{
    const int32_t obj = offsetof(JSForInIterator, obj), spare = offsetof(JSRuntime, for_in_spare);
    int x = jit_galloc(j), y = jit_galloc(j), c;
    c = jit_cold_leaf(j, jl_for_in, g, -1, 0, r, -1);
    e_load(j, 1, r, JR_RT, spare);
    e_alu(j, 1, X_TEST, r, r);
    jit_jcc(j, CC_E, c);
    e_stim(j, 1, JR_RT, -1, spare, 0);
    e_load(j, 1, x, r, offsetof(JSObject, u.for_in_iterator));
    e_ptr(j, y, sh);
    e_store(j, 1, g, x, obj);
    e_stim(j, 1, x, -1, obj + 8, JS_TAG_OBJECT);
    e_stim(j, 0, x, -1, offsetof(JSForInIterator, idx), 0);
    e_stim(j, 0, x, -1, offsetof(JSForInIterator, atom_count), sh->prop_count);
    e_store(j, 1, y, x, offsetof(JSForInIterator, sh));
    jit_incref(j, y);
    j->cold[c].back = j->p - j->buf;
}
/* jl_for_in_end(g) */
static void jit_forin_give(Jit *j, int g, int x, int y)
{
    const int32_t obj = offsetof(JSForInIterator, obj), spare = offsetof(JSRuntime, for_in_spare),
        sh = offsetof(JSForInIterator, sh);
    int c = jit_cold_leaf(j, jl_for_in_end, g, -1, 0, -1, -1);
    e_cmp16(j, g, offsetof(JSObject, class_id), JS_CLASS_FOR_IN_ITERATOR);
    jit_jcc(j, CC_NE, c);
    e_alumi(j, 0, X_CMP, g, -1, -4, 1);
    jit_jcc(j, CC_NE, c);
    e_alumi(j, 1, X_CMP, JR_RT, -1, spare, 0);
    jit_jcc(j, CC_NE, c);
    e_load(j, 1, x, g, offsetof(JSObject, u.for_in_iterator));
    _Static_assert(offsetof(JSForInIterator, is_array) == offsetof(JSForInIterator, in_prototype_chain) + 1, "flags");
    e_cmp16(j, x, offsetof(JSForInIterator, in_prototype_chain), 0);
    jit_jcc(j, CC_NE, c);
    e_load(j, 1, y, x, sh);
    e_alu(j, 1, X_TEST, y, y);
    jit_jcc(j, CC_E, c);
    /* not the last reference of the shape */
    e_alumi(j, 0, X_CMP, y, -1, -4, 1);
    jit_jcc(j, CC_LE, c);
    e_decm(j, y, -4);
    e_stim(j, 1, x, -1, sh, 0);
    e_load(j, 1, y, x, obj);
    e_stim(j, 1, x, -1, obj + 8, JS_TAG_UNDEFINED);
    e_store(j, 1, g, JR_RT, spare);
    jit_decref(j, y, JS_TAG_OBJECT, -1);
    j->cold[c].back = j->p - j->buf;
}
/* FREE of slot i. FALSE when it has no iterator of for in: nothing is done then. */
static BOOL jit_forin_end(Jit *j, int i)
{
    const JSValue *h;
    int g, x, y;
    if (!IS_TEMP(i) || j->v[i].type != T_OBJ || !(h = jhint(j, i)) ||
        JS_VALUE_GET_TAG(*h) != JS_TAG_OBJECT || JS_VALUE_GET_OBJ(*h)->class_id != JS_CLASS_FOR_IN_ITERATOR)
        return FALSE;
    jit_unalias(j, i);
    if (!jit_owns(j, i))
        return FALSE;
    jit_settle(j);
    g = jit_g(j, i);
    x = jit_galloc(j);
    y = jit_galloc(j);
    jit_drop(j, i);
    jit_forin_give(j, g, x, y);
    return TRUE;
}

/* W_FOR_IN_START: the object in slot i becomes its iterator */
static int jit_forin_start(Jit *j, uint32_t end, const uint8_t *ip, int i)
{
    int t = jit_need(j, i), g, r;
    const JSValue *h = jhint(j, i);
    JSObject *p;
    BOOL any = j->depth >= jit_guesses(j);
    if (t < 0 || !h)
        return J_LATER;
    if (t != T_OBJ || j->depth >= JIT_DEPTH + 4 || !j->ctx->class_shapes[JS_CLASS_FOR_IN_ITERATOR])
        goto slow;
    p = JS_VALUE_GET_OBJ(*h);
    if (jit_shape_now(j, i, p) != p->shape || !p->shape->is_hashed || !js_for_in_keys_of_shape(j->ctx, p))
        goto slow;
    g = jit_g(j, i);
    if (!any)
        jit_shape(j, i, g, p->shape);
    jit_settle(j);
    g = jit_g(j, i);
    r = jit_galloc(j);
    if (any) {
        jit_leaf(j, jl_for_in_any, g, -1, 0, r);
        e_alu(j, 1, X_TEST, r, r);
        jit_jcc(j, CC_E, jit_fail(j));
    } else {
        jit_forin_take(j, g, p->shape, r);
        jit_no_memory(j, r);
    }
    if (!jit_owns(j, i))
        jit_incref(j, g);
    jit_drop(j, i);
    jit_assign(j, i, (JV){ .type = T_OBJ, .kind = K_REG, .reg = r }, NULL);
    return end;
 slow:
    return jit_rare(j, end, ip, RV_W_FOR_IN_START, -1);
}

/* the iterator in slot i, which is as it now, has the shape sh. Its JSForInIterator goes to a register. */
static int jit_forin_it(Jit *j, int i, JSShape *sh)
{
    int g = jit_g(j, i), r = jit_galloc(j);
    e_cmp16(j, g, offsetof(JSObject, class_id), JS_CLASS_FOR_IN_ITERATOR);
    jit_jcc(j, CC_NE, jit_fail(j));
    e_load(j, 1, r, g, offsetof(JSObject, u.for_in_iterator));
    e_alumi(j, 0, X_CMP, r, -1, offsetof(JSForInIterator, sh), jit_shape_id(j, sh));
    jit_jcc(j, CC_NE, jit_fail(j));
    return r;
}
static JSForInIterator *jit_forin_of(const JSValue *h)
{
    if (JS_VALUE_GET_TAG(*h) != JS_TAG_OBJECT || JS_VALUE_GET_OBJ(*h)->class_id != JS_CLASS_FOR_IN_ITERATOR)
        return NULL;
    return JS_VALUE_GET_OBJ(*h)->u.for_in_iterator;
}
/* the string of the key with the number r of sh goes to r */
static void jit_forin_key(Jit *j, JSShape *sh, int r)
{
    e_ptr(j, JR_X, &get_shape_prop(sh)->atom);
    e_index(j, JR_Y, r, 3);
    _Static_assert(sizeof(JSShapeProperty) == 8, "shift");
    e_loadx(j, 0, r, JR_X, JR_Y, 0);
    e_load(j, 1, JR_X, JR_RT, offsetof(JSRuntime, atom_array));
    e_index(j, JR_Y, r, 3);
    e_loadx(j, 1, r, JR_X, JR_Y, 0);
}

/* FINEXT: the next key goes to slot d, above the iterator, and it goes on at taken. At the end it goes on at
   end, with undefined there. */
static int jit_finext(Jit *j, uint32_t end, uint32_t taken, const uint8_t *ip, int d)
{
    int i = d - 1, t = jit_need(j, i), r, x, c;
    const JSValue *h = jhint(j, i);
    const JSValue undef = JS_UNDEFINED;
    JSValue key;
    JSForInIterator *it;
    JSObject *p;
    JSShape *sh;

    JV v;
    uint32_t at;
    JCond cond = { JC_FLAGS, 0, CC_NE, 1 };
    if (t < 0 || !h)
        return J_LATER;
    if (t != T_OBJ || j->depth >= jit_guesses(j) - 1 || !(it = jit_forin_of(h)) || !(sh = it->sh))
        goto slow;
    p = JS_VALUE_GET_OBJ(it->obj);
    if (p->shape != sh || !jit_forin_plain(j->rt, p))
        goto slow;
    r = jit_forin_it(j, i, sh);
    e_load(j, 1, JR_X, r, offsetof(JSForInIterator, obj));
    e_alumi(j, 0, X_CMP, JR_X, -1, offsetof(JSObject, shape), jit_shape_id(j, sh));
    jit_jcc(j, CC_NE, jit_fail(j));
    x = jit_galloc(j);
    e_load(j, 0, x, r, offsetof(JSForInIterator, idx));
    e_alui(j, 0, X_CMP, x, sh->prop_count);
    at = e_jcc(j, CC_B);
    /* the end */
    jit_epoch(j);
    jit_drop(j, d);
    jit_drop(j, d + 1);
    v = j->v[d];
    j->v[d] = (JV){ .type = T_UNDEF, .kind = K_IMM, .flags = JF_DIRTY };
    c = jit_later(j, end);
    j->v[d] = v;
    j->change++;
    jit_jmp(j, c);
    e_patch(j, at, j->p - j->buf);
    jit_set_epoch(j, FALSE);
    e_alumi(j, 0, X_ADD, r, -1, offsetof(JSForInIterator, idx), 1);
    jit_forin_key(j, sh, x);
    if (it->idx < sh->prop_count)
        key = JS_MKPTR(JS_TAG_STRING, j->rt->atom_array[get_shape_prop(sh)[it->idx].atom]);
    jit_assign(j, d, (JV){ .type = T_STR, .kind = K_REG, .reg = x, .flags = JF_OWED },
               it->idx < sh->prop_count ? &key : NULL);
    return taken;
 slow:
    if (t == T_OBJ && JS_VALUE_GET_TAG(*h) == JS_TAG_OBJECT && j->depth < JIT_DEPTH + 4) {
        it = jit_forin_of(h);
        if (it && it->sh && !it->is_array && !it->in_prototype_chain) {
            JSShapeProperty *prs = jit_for_in_step(j->rt, JS_VALUE_GET_OBJ(*h));
            r = jit_g(j, i);
            x = jit_galloc(j);
            jit_leaf(j, jl_for_in_step, r, -1, 0, x);
            e_alu(j, 1, X_TEST, x, x);
            /* the end, and what takes more, have the last version */
            c = jit_cold(j, S_NEXT);
            j->cold[c].depth = JIT_DEPTH + 4;
            jit_jcc(j, CC_E, c);
            if (prs)
                key = JS_MKPTR(JS_TAG_STRING, j->rt->atom_array[prs->atom]);
            jit_assign(j, d, (JV){ .type = T_STR, .kind = K_REG, .reg = x, .flags = JF_OWED }, prs ? &key : NULL);
            return taken;
        }
    }
    jit_rare(j, end, ip, RV_FINEXT, -1);
    e_alu(j, 0, X_TEST, JR_X, JR_X);
    return jit_branch(j, cond, 1, taken, end);
}

/* GETELE: o[k] in a loop over the keys k of o, which are in the slots at ip with the iterator */
static int jit_getele(Jit *j, uint32_t end, const uint8_t *ip, int op)
{
    int d = (int8_t)ip[0] + j->base, o = (int8_t)ip[1] + j->base, k = (int8_t)ip[2] + j->base,
        i = (int8_t)ip[3] + j->base, n, r, x, g, kg;
    const JSValue *ho = jhint(j, o), *hk = jhint(j, k), *hi = jhint(j, i);
    JSValue val;
    JSForInIterator *it;
    JSObject *p;
    JSShape *sh;
    if (!ho || !hk || !hi || jit_need(j, o) < 0 || jit_need(j, k) < 0 || jit_need(j, i) < 0)
        return J_LATER;
    if (j->depth >= jit_guesses(j) - 1 || jit_need(j, o) != T_OBJ || jit_need(j, k) != T_STR ||
        jit_need(j, i) != T_OBJ || !(it = jit_forin_of(hi)) || !(sh = it->sh) || !sh->is_hashed)
        goto slow;
    p = JS_VALUE_GET_OBJ(*ho);
    if (p->is_exotic || p->shape != sh || jit_shape_now(j, o, p) != sh || !it->idx ||
        it->idx > sh->prop_count)
        goto slow;
    for (n = 0; n < sh->prop_count; n++) {
        const JSShapeProperty *prs = &get_shape_prop(sh)[n];
        if (!js_for_in_shape_key(j->rt, prs) || (prs->flags & JS_PROP_TMASK) || prs->atom == JS_ATOM_stack)
            goto slow;
    }
    if (JS_VALUE_GET_PTR(*hk) != j->rt->atom_array[get_shape_prop(sh)[it->idx - 1].atom])
        goto slow;
    val = p->prop[it->idx - 1].u.value;
    jit_shape(j, o, jit_g(j, o), sh);
    r = jit_forin_it(j, i, sh);
    kg = jit_g(j, k);
    x = jit_galloc(j);
    /* an iterator with a key has made a step: this is not below 0 */
    e_load(j, 0, r, r, offsetof(JSForInIterator, idx));
    e_alui(j, 0, X_SUB, r, 1);
    jit_jcc(j, CC_B, jit_fail(j));
    e_mov(j, 0, x, r);
    jit_forin_key(j, sh, x);
    e_alu(j, 1, X_CMP, x, kg);
    jit_jcc(j, CC_NE, jit_fail(j));
    g = jit_g(j, o);
    e_load(j, 1, JR_X, g, offsetof(JSObject, prop));
    e_index(j, JR_Y, r, 4);
    _Static_assert(sizeof(JSProperty) == 16, "shift");
    jit_read(j, d, op == RV_GETELET ? o : -1, -1, JR_X, JR_Y, 0, &val);
    return end;
 slow:
    if (jit_need(j, o) == T_OBJ && jit_need(j, k) == T_STR) {
        JOp key = jop(j, (int8_t)ip[2]);
        if (jop_need(j, &key) && jit_mega_getel(j, d, o, &key, op == RV_GETELET, -1))
            return end;
    }
    return jit_rare(j, end, ip, op, d);
}
