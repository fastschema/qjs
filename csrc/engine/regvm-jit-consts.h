/* Fields of an object that is a constant of machine code (jit_const_var): enum-like objects, namespaces and static
   members of functions. Their values are constants too until they are written, as long as the epoch is the same.

   Such an object gets a shape of its own, out of the shape hash table. Machine code writes without a look only to
   objects of a shape in the table, so each write to this one comes to js_const_value, or is compiled here. A new, lost or
   changed key of it changes the epoch, as for a prototype (JSShape.jit_own). A field that is written ends that
   once (JSShape.jit_consts, jit_written) and is an ordinary one from then on. */

static BOOL jit_is_const(Jit *j, int i);
static void jit_const_obj(Jit *j, int d, JSObject *p);

/* the object in slot o when it is a constant that can have such fields, or NULL */
static JSObject *jit_const_holder(Jit *j, int o)
{
    JSObject *p;
    o = jroot(j, o);
    if (!jit_is_const(j, o) || j->depth >= jit_guesses(j))
        return NULL;
    p = (JSObject *)((uintptr_t)j->rt >> 32 << 32 | j->v[o].x);
    if (p->is_exotic || (p->class_id != JS_CLASS_BYTECODE_FUNCTION &&
        (p->class_id != JS_CLASS_OBJECT || (p->shape->proto &&
         p->shape->proto != JS_VALUE_GET_OBJ(j->ctx->class_proto[JS_CLASS_OBJECT])))))
        return NULL;
    return p;
}

/* p leaves the shapes of the table. Only for the first instruction of what is compiled (j->now): code before it that
   has the old shape from a check that ran already would write to p without a look. */
static BOOL jit_own_shape(Jit *j, JSObject *p)
{
    uint32_t x = jit_low(p->shape);
    int i;
    if (js_shape_prepare_update(j->ctx, p, NULL) < 0) {
        JS_FreeValue(j->ctx, JS_GetException(j->ctx));
        return FALSE;
    }
    p->shape->jit_own = !p->is_proto;
    jit_rely(p);
    /* what the code that came here knew of it is no longer so */
    jit_set_epoch(j, FALSE);
    jit_no_facts(j);
    for (i = 0; jit_each(j, &i); i++) {
        JV *v = &j->v[i];
        if (v->type == T_OBJ && v->kind < K_ALIAS && !(v->flags & JF_FUN) && v->x == x)
            v->x = 0;
    }
    j->change++;
    return TRUE;
}

/* GETF of atom from the object in slot o into d. J_NOT: this is no way for it. */
static int jit_const_field(Jit *j, uint32_t end, int d, int o, JSAtom atom, BOOL temp)
{
    JSObject *p = jit_const_holder(j, o);
    JSProperty *pr;
    JSShapeProperty *prs = p ? find_own_property(&pr, p, atom) : NULL;
    JSValue v;
    JV r = { .kind = K_IMM };
    uint32_t at;
    int t;
    if (!prs || (prs->flags & JS_PROP_TMASK) || (at = pr - p->prop) >= 64 || (p->shape->jit_written >> at & 1) ||
        j->f->objects >= JIT_OBJECTS || j->rt->jit_var_ends >= JIT_VAR_ENDS)
        return J_NOT;
    v = pr->u.value;
    t = jt_of(v);
    if (t == T_UNK || (t == T_OBJ && !IS_TEMP(d)))
        return J_NOT;
    if (p->shape->is_hashed) {
        if (atom == JS_ATOM_prototype || atom == JS_ATOM_name || atom == JS_ATOM_length)
            return J_NOT;
        if (!j->now)
            return J_LATER;
        if (!jit_own_shape(j, p))
            return J_NOT;
    } else if (!p->is_proto) {
        return J_NOT;
    }
    jit_rely(p);
    jit_epoch(j);
    p->shape->jit_const = TRUE;
    p->shape->jit_consts |= 1ull << at;
#ifdef JIT_FACT_CHECK
    jit_check_const(j, &pr->u.value);
#endif
    if (t == T_OBJ) {
        if (temp)
            jit_consume(j, o);
        jit_const_obj(j, d, JS_VALUE_GET_OBJ(v));
        return end;
    }
    r.type = t;
    if (t == T_F64) {
        r.x = jit_dbl(j, v.u.uint64);
    } else if (t < T_OBJ) {
        r.x = t == T_INT || t == T_BOOL ? (uint32_t)v.u.uint64 : 0;
    } else {
        jit_pin(j, JS_DupValueRT(j->rt, v));
        j->f->objects++;
        r.kind = K_REG;
        r.reg = jit_galloc(j);
        r.flags = JF_OWED;
        e_movi(j, r.reg, v.u.uint64);
        if (t == T_STR)
            j->kstr[r.reg] = JS_VALUE_GET_STRING(v);
    }
    if (temp)
        jit_consume(j, o);
    jit_assign(j, d, r, &v);
    return end;
}

/* PUTF of v to such an object with a shape of its own: a store to the one place where the field is */
static BOOL jit_const_putf(Jit *j, int o, JSAtom atom, JOp *v)
{
    JSObject *p = jit_const_holder(j, o);
    JSProperty *pr;
    JSShapeProperty *prs;
    uint32_t at;
    int32_t disp;
    int b;
    if (!p || p->shape->is_hashed || !p->is_proto || !(prs = find_own_property(&pr, p, atom)) ||
        (prs->flags & (JS_PROP_TMASK | JS_PROP_WRITABLE | JS_PROP_LENGTH)) != JS_PROP_WRITABLE ||
        (at = pr - p->prop) >= 64)
        return FALSE;
    /* it is no constant from here on, also no method that is one */
    js_const_value(j->ctx, p, pr);
    p->shape->jit_written |= 1ull << at;
    jit_set_epoch(j, FALSE);
    jit_rely(p);
    jit_epoch(j);
    b = e_at(j, &pr->u.value, &disp);
    if (b == JR_X) {
        b = jit_galloc(j);
        e_mov(j, 1, b, JR_X);
    }
    jit_no_facts(j);
    jit_write(j, v, b, -1, disp, &pr->u.value);
    jit_consume(j, o);
    return TRUE;
}
