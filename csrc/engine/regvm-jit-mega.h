/* qjs: properties of objects of many kinds in machine code, see regvm-jit.h.

   One instruction gets code for a few shapes. In a large program many of them see more, as node.type in
   the walk of a tree. Then the machine code looks into the table Jit.finds itself, with the id of the
   shape and the atom, and only when the property is not there it calls jl_find, which does the whole
   search. Nothing leaves the registers for that. An object that takes more, as a getter, goes to the
   helper as before: the version for it is the last one. */

/* the value of a property of p that one can write to, else NULL */
static JSValue *jl_find_put(JSObject *p, uint64_t atom, JSContext *ctx)
{
    JSProperty *pr;
    JSShapeProperty *prs = find_own_property(&pr, p, atom);
    uint32_t id = js_find_id(ctx->rt, p->shape);
    if (!prs || (prs->flags & (JS_PROP_TMASK | JS_PROP_WRITABLE | JS_PROP_LENGTH)) != JS_PROP_WRITABLE ||
        jit_error_stack(atom, prs))
        return NULL;
    /* a value of a shape out of the table can be a constant of machine code */
    if (id && p->shape->is_hashed)
        ctx->rt->jit->finds[JIT_FIND_AT(id, atom)] = (JFind){ id, atom, JIT_FIND_PUT, pr - p->prop };
    else
        js_const_value(ctx, p, pr);
    return &pr->u.value;
}

/* whether p can get the new property atom without more */
static BOOL jit_can_get(JSObject *p, JSAtom atom)
{
    JSProperty *pr;
    return !__JS_AtomIsTaggedInt(atom) && jit_can_add(p, p->shape) && !find_own_property(&pr, p, atom) &&
        jit_plain_chain(p, atom);
}
/* A new property of p, which is undefined by now. NULL when that takes more or there is no memory:
   nothing was changed then. */
static JSValue *jl_new_prop(JSObject *p, uint64_t atom, JSContext *ctx)
{
    JSShape *sh = p->shape, *sh1;
    JSProperty *pr;
    if (!jit_can_get(p, atom))
        return NULL;
    sh1 = find_hashed_shape_prop(ctx->rt, sh, atom, JS_PROP_C_W_E);
    if (!sh1) {
        BOOL old = ctx->rt->in_out_of_memory;
        /* no exception */
        ctx->rt->in_out_of_memory = TRUE;
        pr = jit_fault() ? NULL : add_property(ctx, p, atom, JS_PROP_C_W_E);
        ctx->rt->in_out_of_memory = old;
        if (!pr)
            return NULL;
        pr->u.value = JS_UNDEFINED;
        return &pr->u.value;
    }
    if ( sh1->prop_size < sh->prop_size || !jl_grow(p, jit_low(sh1), ctx))
        return NULL;
    js_dup_shape(sh1);
    js_shape_found(ctx);
    p->shape = sh1;
    js_shape_release(ctx, sh1, sh);
    pr = &p->prop[sh1->prop_count - 1];
    pr->u.value = JS_UNDEFINED;
    return &pr->u.value;
}

/* the value to write over: of a property that is there, or of a new one */
static JSValue *jl_put_at(JSObject *p, uint64_t atom, JSContext *ctx)
{
    JSValue *v = jl_find_put(p, atom, ctx);
    return v ? v : jl_new_prop(p, atom, ctx);
}
/* the shape of an object is not known now, and any slot can have it */
static void jit_shapes_gone(Jit *j)
{
    int i;
    for (i = 0; jit_each(j, &i); i++) {
        if (j->v[i].type == T_OBJ && j->v[i].kind < K_ALIAS && !(j->v[i].flags & JF_FUN))
            j->v[i].x = 0;
    }
    j->change++;
}

/* The address of the value of a property of the object in g, in a register. The name is atom, or what the
   register a has when that is not negative. Fails when the property takes more than that. */
static int jit_mega(Jit *j, int g, JSAtom atom, int a, BOOL put)
{
    int b = jit_galloc(j), s = jit_galloc(j), i;
    uint32_t miss[3], over;
    e_load(j, 1, s, g, offsetof(JSObject, shape));
    e_load(j, 0, s, s, offsetof(JSShape, find_id));
    if (a < 0) {
        e_movi(j, JR_X, JIT_FIND_AT(0, atom));
    } else {
        e_mov(j, 0, JR_X, a);
        e_shl4(j, JR_X);
        e_alu(j, 0, X_ADD, JR_X, a);
    }
    e_alu(j, 0, X_ADD, JR_X, s);
    e_alui(j, 0, X_AND, JR_X, JIT_FINDS - 1);
    e_shl4(j, JR_X);
    e_movp(j, b, j->finds);
    e_alu(j, 1, X_ADD, b, JR_X);
    e_cmpm(j, 0, s, b, offsetof(JFind, id));
    miss[0] = e_jcc(j, CC_NE);
    if (a < 0)
        e_alumi(j, 0, X_CMP, b, -1, offsetof(JFind, atom), atom);
    else
        e_cmpm(j, 0, a, b, offsetof(JFind, atom));
    miss[1] = e_jcc(j, CC_NE);
    /* JIT_FIND_OWN is above the other, which is for both */
    e_alumi(j, 0, X_CMP, b, -1, offsetof(JFind, epoch), (int32_t)JIT_FIND_PUT);
    miss[2] = e_jcc(j, put ? CC_NE : CC_B);
    e_load(j, 0, JR_X, b, offsetof(JFind, x));
    e_shl4(j, JR_X);
    e_load(j, 1, b, g, offsetof(JSObject, prop));
    e_alu(j, 1, X_ADD, b, JR_X);
    over = e_jmp(j);
    for (i = 0; i < 3; i++)
        e_patch(j, miss[i], j->p - j->buf);
    jit_leaf(j, put ? (const void *)jl_put_at : (const void *)jl_find, g, a, atom, b);
    e_alu(j, 1, X_TEST, b, b);
    jit_jcc(j, CC_E, jit_fail(j));
    e_patch(j, over, j->p - j->buf);
    return b;
}

/* the hint of slot o when this is the way for it: the version that is made when it failed is for an
   object that takes more */
static JSObject *jit_mega_for(Jit *j, int o)
{
    const JSValue *h = jhint(j, o);
    return h && JS_VALUE_GET_TAG(*h) == JS_TAG_OBJECT && j->depth < JIT_DEPTH + 4 ? JS_VALUE_GET_OBJ(*h) : NULL;
}

/* GETF. FALSE when the helper has to do it. */
static BOOL jit_mega_getf(Jit *j, int d, int o, JSAtom atom, int temp)
{
    JSObject *p = jit_mega_for(j, o);
    JSValue *v;
    if (!p || !(v = jl_find(p, atom, j->ctx)))
        return FALSE;
    jit_read(j, d, temp ? o : -1, -1, jit_mega(j, jit_g(j, o), atom, -1, FALSE), -1, 0, v);
    return TRUE;
}

/* the atom that the string key has now, if it has one, and a register with the one it has when this runs, or -1
   for a constant */
static JSAtom jit_mega_key(Jit *j, JOp *key)
{
    const JSValue *k = jop_hint(j, key);
    return k && JS_VALUE_GET_TAG(*k) == JS_TAG_STRING ? JS_VALUE_GET_STRING(*k)->key_atom : JS_ATOM_NULL;
}
static int jit_mega_atom(Jit *j, JOp *key)
{
    int a;
    if (key->k)
        return -1;
    a = jit_galloc(j);
    e_load(j, 0, a, jop_g(j, key), offsetof(JSString, key_atom));
    e_alu(j, 0, X_TEST, a, a);
    jit_jcc(j, CC_E, jit_fail(j));
    return a;
}

/* GETEL with a string that is the name of a property. gone: the slot of a temp with the key, or -1. */
static BOOL jit_mega_getel(Jit *j, int d, int o, JOp *key, int temp, int gone)
{
    JSObject *p = jit_mega_for(j, o);
    JSAtom atom = jit_mega_key(j, key);
    JSValue *v;
    int a, g, gt;
    JV r;
    if (!p || atom == JS_ATOM_NULL || !(v = jl_find(p, atom, j->ctx)))
        return FALSE;
    g = jit_g(j, o);
    a = jit_mega_atom(j, key);
    a = jit_mega(j, g, atom, a, FALSE);
    /* as jit_read, but the key has a reference to give back */
    if (jit_load(j, a, -1, 0, v, &r)) {
        if (gone >= 0)
            jit_consume(j, gone);
        jit_loaded(j, d, temp ? o : -1, r, v);
        return TRUE;
    }
    jit_load2(j, a, -1, 0, &g, &gt);
    if (gone >= 0)
        jit_consume(j, gone);
    if (temp)
        jit_consume(j, o);
    jit_assign2(j, d, g, gt, v);
    return TRUE;
}
/* PUTEL */
static BOOL jit_mega_putel(Jit *j, int o, JOp *key, JOp *v)
{
    JSObject *p = jit_mega_for(j, o);
    JSAtom atom = jit_mega_key(j, key);
    JSValue *old;
    int a, g;
    JSValue none = JS_UNDEFINED;
    if (!p || atom == JS_ATOM_NULL)
        return FALSE;
    old = jl_find_put(p, atom, j->ctx);
    if (!old && !jit_can_get(p, atom))
        return FALSE;
    /* which field it is is not known */
    jit_no_facts(j);
    g = jit_g(j, o);
    a = jit_mega_atom(j, key);
    jit_write(j, v, jit_mega(j, g, atom, a, TRUE), -1, 0, old ? old : &none);
    jit_shapes_gone(j);
    jit_consume(j, key->i);
    jit_consume(j, o);
    return TRUE;
}

/* PUTF, the same */
static BOOL jit_mega_putf(Jit *j, int o, JSAtom atom, JOp *v)
{
    JSObject *p = jit_mega_for(j, o);
    JSValue *old, none = JS_UNDEFINED;
    if (!p)
        return FALSE;
    /* which field it is is not known */
    jit_no_facts(j);
    old = jl_find_put(p, atom, j->ctx);
    if (!old && !jit_can_get(p, atom))
        return FALSE;
    jit_write(j, v, jit_mega(j, jit_g(j, o), atom, -1, TRUE), -1, 0, old ? old : &none);
    jit_shapes_gone(j);
    jit_consume(j, o);
    return TRUE;
}
