/* Classes in machine code: constructors of derived classes, super(...) and super.name. Included by
   regvm-jit-ops.h.

   A derived constructor starts without an object, and its super(...) is a NEW whose new.target is not the
   function that is called. That NEW makes the object, with the prototype that new.target has, when its
   function is a base class. Else it hands new.target on. Which object new.target is, is mostly a constant:
   the class after new is one where it is called, and a derived constructor that gets a constant has a
   version for it. A base class does not need to know it.

   A class that extends null, a built-in, a proxy or a bound function is left to the helpers. */

static uint32_t jit_rare(Jit *j, uint32_t end, const uint8_t *ip, int op, int d);
static int jit_argc(Jit *j);
static int jit_extra_type(Jit *j, int k);

/* whether the object in slot i is a constant here */
static BOOL jit_is_const(Jit *j, int i)
{
    const JV *v = &j->v[jroot(j, i)];
    return v->type == T_OBJ && (v->flags & JF_FUN) != 0;
}

/* whether it can be one: it is checked to be p, which it is now. FALSE when there were too many. */
static BOOL jit_const_now(Jit *j, int i, JSObject *p)
{
    if (!jit_is_const(j, i)) {
        if (j->depth >= 2 || j->f->objects >= JIT_OBJECTS)
            return FALSE;
        jit_same(j, i, p);
    }
    return TRUE;
}

/* the temp d gets the object p, a constant that something else keeps alive as long as the epoch is the same */
static void jit_const_obj(Jit *j, int d, JSObject *p)
{
    JSValue h = JS_MKPTR(JS_TAG_OBJECT, p);
    jit_known(j, p);
    jit_set_fun(j, d, (JV){ .type = T_OBJ, .flags = JF_FUN | JF_OWED | JF_DIRTY, .x = jit_low(p) }, &h);
}

/* a local of a frame without captured ones gets a constant that the frame has: its function and new.target,
   which a constructor copies. A pin has the reference. */
static BOOL jit_copy_const(Jit *j, int d, int s)
{
    JSValue h;
    uint32_t x = j->v[s].x;
    if (IS_TEMP(d) || IS_TEMP(s) || !jit_is_const(j, s) || d - j->lo >= 64 ||
        j->f->rf->var_ref_count || j->f->rf->b->func_kind != JS_FUNC_NORMAL)
        return FALSE;
    h = JS_MKPTR(JS_TAG_OBJECT, (void *)((uintptr_t)j->rt >> 32 << 32 | x));
    jit_assign(j, d, (JV){ .type = T_UNDEF, .kind = K_IMM }, NULL);
    jit_set_fun(j, d, (JV){ .type = T_OBJ, .flags = JF_FUN | JF_LENT | JF_DIRTY, .x = x }, &h);
    return TRUE;
}

/* ---- super ---- */

/* the object p has no prototype that code can answer for */
static BOOL jit_odd_proto(const JSObject *p) { return p->is_exotic && p->class_id != JS_CLASS_ARRAY; }

/* get_super: the object in the temp i becomes its prototype */
static int jit_super(Jit *j, uint32_t end, int i)
{
    int t = jit_need(j, i);
    const JSValue *h = jhint(j, i);
    JSObject *p, *q;
    if (t < 0 || (t == T_OBJ && !h))
        return J_LATER;
    if (t != T_OBJ)
        return J_NOT;
    p = JS_VALUE_GET_OBJ(*h);
    q = p->shape->proto;
    if (!q || jit_odd_proto(p) || !jit_const_now(j, i, p))
        return J_NOT;
    jit_rely(p); /* another prototype of it changes the epoch */
    jit_epoch(j);
    jit_consume(j, i);
    jit_const_obj(j, i, q);
    return end;
}

/* the property atom of the object p, a constant, goes to the temp d. o: a slot that a temp gives back, or -1.
   J_NOT when it is an accessor. */
static int jit_const_get(Jit *j, uint32_t end, int d, int o, JSObject *p, JSAtom atom)
{
    JSObject *q;
    JSProperty *pr = NULL;
    JSShapeProperty *prs = NULL;
    for (q = p; q; q = jit_up(q->shape)) {
        if (jit_odd_proto(q) && !goasm_field_goes_on(q, atom))
            return J_NOT;
        prs = find_own_property(&pr, q, atom);
        if (prs)
            break;
    }
    if (!prs || (prs->flags & JS_PROP_TMASK))
        return J_NOT;
    jit_rely(p);
    jit_epoch(j);
    if (!q->shape->is_hashed && JS_VALUE_GET_TAG(pr->u.value) == JS_TAG_OBJECT &&
        j->f->objects < JIT_OBJECTS &&
        (JS_VALUE_GET_OBJ(pr->u.value)->class_id == JS_CLASS_BYTECODE_FUNCTION ||
         JS_VALUE_GET_OBJ(pr->u.value)->class_id == JS_CLASS_C_FUNCTION) && js_const_func(q, pr)) {
        /* as in jit_getf */
        if (o >= 0)
            jit_consume(j, o);
        jit_const_obj(j, d, JS_VALUE_GET_OBJ(pr->u.value));
        return end;
    }
    e_movp(j, JR_X, &pr->u.value);
    jit_read(j, d, o, -1, JR_X, -1, 0, &pr->u.value);
    return end;
}

/* the atom of a constant that is a name, or JS_ATOM_NULL */
static JSAtom jit_name_of(const JSValue *k)
{
    return k && JS_VALUE_GET_TAG(*k) == JS_TAG_STRING ? JS_VALUE_GET_STRING(*k)->key_atom : JS_ATOM_NULL;
}

/* GETELK and GETELKT of super.name(): the object in slot o is a prototype that jit_super found */
static int jit_super_method(Jit *j, uint32_t end, int d, int o, const JSValue *key, BOOL temp)
{
    JSAtom atom = jit_name_of(key);
    const JSValue *h = jhint(j, o);
    if (atom == JS_ATOM_NULL || atom == JS_ATOM_stack || !h || !jit_is_const(j, o) || !IS_TEMP(d) ||
        j->depth >= jit_guesses(j))
        return J_NOT;
    return jit_const_get(j, end, d, temp ? o : -1, JS_VALUE_GET_OBJ(*h), atom);
}

/* get_super_value: this, the prototype and the key in the temps from i on become the value */
static int jit_super_value(Jit *j, uint32_t end, int i)
{
    const JSValue *h = jhint(j, i + 1), *k = jhint(j, i + 2);
    JSAtom atom = jit_name_of(k);
    JSString *s;
    int r;
    if (atom == JS_ATOM_NULL || atom == JS_ATOM_stack || !h || !jit_is_const(j, i + 1) ||
        j->depth >= 2 || j->f->objects >= JIT_OBJECTS || jit_need(j, i + 2) != T_STR || jit_need(j, i) < 0)
        return J_NOT;
    s = JS_VALUE_GET_STRING(*k);
    jit_pin(j, JS_DupValue(j->ctx, *k));
    j->f->objects++;
    r = jit_g(j, i + 2);
    e_cmp_id(j, r, jit_low(s));
    jit_jcc(j, CC_NE, jit_fail(j));
    r = jit_const_get(j, end, i + 1, i + 1, JS_VALUE_GET_OBJ(*h), atom);
    if (r < 0)
        return r;
    jit_consume(j, i + 2);
    jit_consume(j, i);
    return jit_move(j, end, i, i + 1);
}

/* ---- this ---- */

/* PUTLCI: the local d, which has no value yet, gets the value of slot s */
static int jit_put_this(Jit *j, uint32_t end, int d, int s)
{
    if (jit_need(j, s) < 0)
        return J_LATER;
    if (j->v[d].type != T_UNK || j->depth >= jit_guesses(j) || (j->hinted[d] && !JS_IsUninitialized(j->hint[d])))
        return J_NOT;
    e_alumi(j, 0, X_CMP, JR_F, -1, HOME(d) + 8, JS_TAG_UNINITIALIZED);
    jit_jcc(j, CC_NE, jit_fail(j));
    /* there is nothing to give back */
    j->v[d] = (JV){ .type = T_UNDEF };
    j->change++;
    return IS_TEMP(s) ? jit_move(j, end, d, s) : jit_copy(j, end, d, s);
}

/* ---- the temps a and b change places ---- */

static int jit_swap(Jit *j, uint32_t end, int a, int b)
{
    int i, s[2] = { a, b };
    BOOL mem[2];
    JV v;
    JSValue h;
    uint8_t n;
    if (a == b)
        return end;
    for (i = 0; i < 2; i++) {
        JV *w = &j->v[s[i]];
        if (w->kind == K_ALIAS)
            continue;
        jit_unalias(j, s[i]);
        if (w->type == T_NULL || w->type == T_UNDEF)
            w->kind = K_IMM;
        else if (w->kind == K_VIRT)
            continue;
        else if (w->kind == K_MEM && w->type != T_UNK && !(w->flags & JF_FUN))
            (void)(w->type == T_F64 ? jit_x(j, s[i]) : jit_g(j, s[i]));
    }
    /* The value of a slot that is a copy of the other one. jit_unalias has made that one a value. */
    for (i = 0; i < 2; i++) {
        JV *w = &j->v[s[i]];
        mem[i] = w->kind == K_MEM && !(w->flags & JF_FUN);
        if (mem[i])
            e_movups_load(j, i, JR_F, -1, HOME(s[i]));
    }
    for (i = 0; i < 2; i++) {
        if (mem[i])
            e_movups_store(j, i, JR_F, -1, HOME(s[1 - i]));
    }
    v = j->v[a];
    j->v[a] = j->v[b];
    j->v[b] = v;
    h = j->hint[a];
    j->hint[a] = j->hint[b];
    j->hint[b] = h;
    n = j->hinted[a];
    j->hinted[a] = j->hinted[b];
    j->hinted[b] = n;
    for (i = 0; i < 2; i++) {
        JV *w = &j->v[s[i]];
        if (w->kind == K_REG)
            (w->type == T_F64 ? j->xmap : j->gmap)[w->reg] = s[i] + 1;
        if (w->kind != K_ALIAS && w->kind != K_VIRT && !mem[1 - i])
            w->flags = (w->flags | JF_DIRTY) & ~JF_TAG;
    }
    j->change++;
    return end;
}

/* ---- new.target ---- */

/* the prototype that new of q gives, when it is a plain property of q, or NULL */
static JSObject *jit_plain_proto(JSObject *q)
{
    JSProperty *pr;
    JSShapeProperty *prs;
    if (q->class_id != JS_CLASS_BYTECODE_FUNCTION)
        return NULL;
    prs = find_own_property(&pr, q, JS_ATOM_prototype);
    if (!prs || (prs->flags & JS_PROP_TMASK) || JS_VALUE_GET_TAG(pr->u.value) != JS_TAG_OBJECT)
        return NULL;
    return JS_VALUE_GET_OBJ(pr->u.value);
}

/* a new object for new.target q, or NULL */
static JSObject *jl_new_of(JSObject *q, uint64_t unused, JSContext *ctx)
{
    JSObject *proto = jit_plain_proto(q);
    BOOL old = ctx->rt->in_out_of_memory;
    JSShape *sh;
    JSValue v;
    if (!proto || jit_fault())
        return NULL;
    sh = find_hashed_shape_proto(ctx->rt, proto);
    if (sh)
        return jl_new(sh, 0, ctx, sh->prop_size);
    /* no exception here */
    ctx->rt->in_out_of_memory = TRUE;
    v = JS_NewObjectProtoClass(ctx, JS_MKPTR(JS_TAG_OBJECT, proto), JS_CLASS_OBJECT);
    ctx->rt->in_out_of_memory = old;
    return JS_IsException(v) ? NULL : JS_VALUE_GET_OBJ(v);
}

/* What is known of new.target, which is in slot i and an object. *nt is the object when it is a constant,
   NULL when any can come. base: *sh is the shape of the object to make, if that is known. FALSE: a helper
   must do it. */
static BOOL jit_new_target(Jit *j, int i, BOOL base, JSObject **nt, JSShape **sh)
{
    JSObject *q = JS_VALUE_GET_OBJ(*jhint(j, i)), *proto;
    *sh = NULL;
    *nt = jit_const_now(j, i, q) ? q : NULL;
    if (!base)
        return TRUE;
    proto = jit_plain_proto(q);
    if (!proto)
        return FALSE;
    if (!*nt)
        return TRUE;
    if (!j->depth && !jit_proto_used(j->rt, proto)) {
        /* as in jit_new */
        int32_t *left = jit_alloc(j, sizeof(*left)), disp;
        int b;
        *left = 2;
        b = e_at(j, left, &disp);
        e_decm(j, b, disp);
        jit_jcc(j, CC_S, jit_fail(j));
        return FALSE;
    }
    *sh = jit_root_shape(j, jit_ctor_proto(j, q));
    return TRUE;
}

/* the new object in the register obj: of the shape sh, or for the new.target in the register nt */
static void jit_new_object(Jit *j, JSShape *sh, int nt, int obj)
{
    if (sh) {
        jit_object(j, sh, sh->prop_size, obj, NULL);
        return;
    }
    jit_leaf(j, jl_new_of, nt, -1, 0, obj);
    jit_no_memory(j, obj);
}

/* new.target for the frame of rf, whose slot for it is slot to here. The value in a register is owned, or the
   frame of the caller keeps it: a frame with captured locals needs its own reference, as in jit_borrows. */
static JV jit_give_target(Jit *j, RVFunc *rf, const JTarget *t, int to, uint32_t *keep, uint32_t *xkeep)
{
    BOOL lend = rf->fofs - rf->var_count < 64 && !rf->var_ref_count, owned = t->owned;
    JV v = { .type = T_OBJ, .kind = K_REG, .flags = JF_DIRTY };
    if (t->q && rf->b->is_derived_class_constructor && lend)
        return (JV){ .type = T_OBJ, .flags = JF_FUN | JF_LENT | JF_DIRTY, .x = jit_low(t->q) };
    if (t->q) {
        /* a base class has no versions for it */
        j->pin = *keep;
        v.reg = jit_galloc(j);
        e_ptr(j, v.reg, t->q);
        owned = FALSE;
    } else {
        v.reg = t->r;
    }
    if (lend && !owned)
        v.flags |= JF_LENT;
    else if (!owned)
        jit_incref(j, v.reg);
    return jit_passed(j, v, to, keep, xkeep);
}

static void jit_rest_frame(Jit *j, uint32_t end, int fi, int n, int rest, JSObject *from, int a, RVFunc *rf,
                           JSObject *func, int this,
                           int obj, uint32_t objx, int dst, int ret, const JTarget *nt);

static void jit_spread_args(Jit *j, int fi, int n, int rest, JSObject *from, int a);

/* The constructor rf goes on in this code: its JFunc for the window at slot fi, or NULL. */
static JFunc *jit_ctor_inlined(Jit *j, uint32_t end, int fi, RVFunc *rf, int res, int argc, const JSObject *nt)
{
    if ((rf->nt && !nt) || rf->fofs - rf->var_count >= 64 || fi + 2 + argc >= JIT_SLOTS)
        return NULL;
    return jit_inlined(j, end, fi, rf, res, rf->args ? argc : min_int(argc, rf->arg_count), FALSE);
}

/* It does, once its arguments are in the window. The slot this has the new object, when base. */
static void jit_ctor_push(Jit *j, JFunc *f, JSObject *p, JSObject *nt, BOOL base, int this)
{
    RVFunc *rf = f->rf;
    jit_push(j, f, f->argc, p, TRUE, -1, FALSE);
    if (rf->nt)
        j->v[j->base - rf->var_count] =
            (JV){ .type = T_OBJ, .flags = JF_FUN | JF_LENT | JF_DIRTY, .x = jit_low(nt) };
    /* the slot keeps the object as long as the function runs */
    if (base)
        j->v[j->lo + 1 + rf->arg_count] = (JV){ .kind = K_ALIAS, .x = this };
    j->change++;
}

/* the slot i gets the new object: in the register obj, or not made with the header h, or undefined for a derived
   class */
static void jit_ctor_this(Jit *j, int i, int obj, const JSShape *sh, int h)
{
    if (h >= 0) {
        j->v[i] = (JV){ .type = T_OBJ, .kind = K_VIRT, .x = h };
    } else if (obj < 0) {
        j->v[i] = (JV){ .type = T_UNDEF, .kind = K_IMM, .flags = JF_DIRTY };
    } else {
        j->v[i] = (JV){ .type = T_OBJ, .kind = K_REG, .reg = obj, .flags = JF_DIRTY, .x = sh ? jit_low(sh) : 0 };
        j->gmap[obj] = i + 1;
    }
    j->hinted[i] = 0;
    j->change++;
}

/* NEW of a derived class, or of any for another new.target, as super(...) has it. J_NOT: a helper, or jit_new,
   does it. rest: -1, or for CALLR and CALLV of any class, how many elements of the rest array, or of the array
   from after them, come after the argc arguments of the window. */
static int jit_new_class(Jit *j, uint32_t end, int w, int argc, int rest, JSObject *from)
{
    int fi = w + j->base, c, up, ret, obj = -1, r = -1, a = fi + 2 + argc, h = -1;
    JSObject *p = JS_VALUE_GET_OBJ(*jhint(j, fi)), *q = JS_VALUE_GET_OBJ(*jhint(j, fi + 1)), *nt;
    BOOL base, owned = FALSE;
    JSShape *sh;
    RVFunc *rf;
    JFunc *f;

    if (p->class_id != JS_CLASS_BYTECODE_FUNCTION || !p->is_constructor)
        return J_NOT;
    base = !p->u.func.function_bytecode->is_derived_class_constructor;
    if ((base && p == q && rest < 0) || !(rf = jit_rf(j, p)) || !jit_const_now(j, fi, p) ||
        !jit_new_target(j, fi + 1, base, &nt, &sh))
        return J_NOT;
    f = jit_ctor_inlined(j, end, fi + 1, rf, fi + 1, argc + max_int(rest, 0), nt);
    if (f) {
        /* a new object can start a collection, which frees */
        jit_settle(j);
        c = jit_cold(j, C_EXIT);
        if (jit_inline_room(j, f) || (rest > 0 && !f->limit))
            jit_inline_check(j, fi + 1, c);
        j->pin = j->xpin = 0;
        if (!nt)
            r = jit_g(j, fi + 1);
        if (base && sh)
            h = jit_vnew_plain(j, sh, sh);
        if (base && h < 0) {
            obj = jit_galloc(j);
            jit_new_object(j, sh, r, obj);
        }
        jit_unneeded(j, fi, p);
        jit_ctor_this(j, fi, obj, sh, h);
        if (nt)
            jit_unneeded(j, fi + 1, nt);
        else
            jit_consume(j, fi + 1);
        j->v[fi + 1] = (JV){ .type = T_OBJ, .flags = JF_FUN | JF_DIRTY | JF_OWED, .x = jit_low(p) };
        jit_spread_args(j, fi + 1, argc, f->argc - argc, from, a);
        jit_ctor_push(j, f, p, nt, base, fi);
        return 0;
    }
    up = jit_shift(rf, argc + max_int(rest, 0));
    if (up)
        jit_flush(j);
    else
        jit_flush_below(j, fi, fi, fi + 1);
    c = jit_cold(j, rest < 0 ? C_CALL : C_EXIT);
    j->cold[c].end = end;
    j->cold[c].w = w;
    j->cold[c].d = fi;
    j->cold[c].mode = 1;
    jit_room(j, fi + 1, up, rf, c);
    j->pin = j->xpin = 0;
    if (!nt)
        r = jit_g(j, fi + 1);
    if (base) {
        obj = jit_galloc(j);
        jit_new_object(j, sh, r, obj);
    }
    /* the arguments that nobody reads */
    for (; argc > rf->arg_count && !rf->args; argc--)
        jit_consume(j, fi + 1 + argc);

    /* the object, which the caller has too, is in the slot of the function: see CRES */
    jit_unneeded(j, fi, p);
    if (base)
        e_store(j, 1, obj, JR_F, HOME(fi));
    e_stim(j, 1, JR_F, -1, HOME(fi) + 8, base ? JS_TAG_OBJECT : JS_TAG_UNDEFINED);
    if (nt) {
        jit_unneeded(j, fi + 1, nt);
    } else if (rf->nt) {
        owned = jit_owns(j, fi + 1);
        jit_drop(j, fi + 1);
    } else {
        jit_consume(j, fi + 1);
    }
    if (up && rest < 0) {
        e_ptr(j, JR_X, p);
        e_store(j, 1, JR_X, JR_F, HOME(fi + 1));
        e_stim(j, 1, JR_F, -1, HOME(fi + 1) + 8, JS_TAG_OBJECT);
        e_incm(j, JR_X, -4);
    }
    j->v[fi] = base ? (JV){ .type = T_OBJ } : (JV){ .type = T_UNDEF, .kind = K_IMM };
    ret = jit_return_point(j, end, fi + 1, fi + 1, FALSE);
    if (rest >= 0) {
        jit_rest_frame(j, end, fi + 1, argc, rest, from, a, rf, p, -1, obj, sh ? jit_low(sh) : 0, SLOT(fi + 1),
                       ret, &(JTarget){ .q = nt, .r = r, .owned = owned });
        return 0;
    }
    j->cold[c].argc = ret;
    jit_callee1(j, end, fi + 1, argc, rf, p, TRUE, -1, obj, sh ? jit_low(sh) : 0, SLOT(fi + 1), ret,
                &(JTarget){ .q = nt, .r = r, .owned = owned });
    return 0;
}

/* ---- arguments below the frame ---- */

/* the type of the extra argument k of this frame, when its caller knew it */
static int jit_extra_type(Jit *j, int k)
{
    const JV *t = &j->v[j->base + 1];
    return (t->flags & JF_FUN) && k < 8 ? t->x >> k * 4 & 15 : T_UNK;
}

/* one more reference of the value at slot i from F, which has the type t */
static void jit_incref_at(Jit *j, int i, int t)
{
    uint8_t *at = NULL;
    if (!T_IS_REF(t))
        return;
    if (t == T_UNK) {
        e_alumi(j, 0, X_CMP, JR_F, -1, i * 16 + 8, 0);
        at = e_jcc8(j, CC_GE);
    }
    e_load(j, 1, JR_X, JR_F, i * 16);
    jit_incref(j, JR_X);
    if (at)
        e_here8(j, at);
}

/* The value at slot from, a place that nothing changes as long as this frame runs, for a slot of a callee that
   is slot to here. */
static JV jit_give_below(Jit *j, int from, int t, BOOL lend, int to, uint32_t *keep, uint32_t *xkeep)
{
    JV v = { .type = t, .flags = T_IS_REF(t) && lend ? JF_LENT : 0 };
    j->pin = *keep;
    j->xpin = *xkeep;
    if (t == T_UNK) {
        jit_moveups(j, from, SLOT(to));
        if (!lend)
            jit_incref_at(j, from, t);
        return v;
    }
    v.flags |= JF_DIRTY;
    if (t == T_NULL || t == T_UNDEF) {
        v.kind = K_IMM;
        return v;
    }
    v.kind = K_REG;
    if (t == T_F64) {
        v.reg = jit_xalloc(j);
        e_movsd_load(j, v.reg, JR_F, -1, from * 16);
    } else {
        v.reg = jit_galloc(j);
        e_load(j, t >= T_OBJ, v.reg, JR_F, from * 16);
        if (t >= T_OBJ && !lend)
            jit_incref(j, v.reg);
    }
    return jit_passed(j, v, to, keep, xkeep);
}

/* INITCTOR: d s. The parent of the function of this frame gets the arguments of the frame, which has no
   parameters. The window of the parent is above the temps. */
static int jit_init_ctor(Jit *j, uint32_t end, const uint8_t *ip)
{
    int d = (int8_t)ip[0] + j->base, s = (int8_t)ip[1] + j->base, wi = j->total;
    int c, n, up, ret, obj = -1, r = -1, h = -1;
    JSObject *me = j->func, *p, *nt;
    BOOL base;
    JSShape *sh;
    RVFunc *rf;
    JFunc *f;

    c = jit_need(j, s);
    if (c < 0 || (c == T_OBJ && !jhint(j, s)))
        return J_LATER;
    if (c != T_OBJ || !jit_fun(j))
        goto slow;
    p = me->shape->proto;
    if (!p || p->class_id != JS_CLASS_BYTECODE_FUNCTION || !p->is_constructor || !(rf = jit_rf(j, p)) ||
        (n = jit_argc(j)) < 0 || n > 16 || j->f->objects >= JIT_OBJECTS || wi + 2 + n >= JIT_SLOTS)
        goto slow;
    base = !rf->b->is_derived_class_constructor;
    jit_rely(me); /* as in jit_super */
    jit_epoch(j);
    jit_known(j, p);
    if (!jit_new_target(j, s, base, &nt, &sh))
        goto slow;
    f = jit_ctor_inlined(j, end, wi, rf, d + 1, n, nt);
    if (f) {
        /* as in jit_new_class */
        jit_settle(j);
        c = jit_cold(j, C_EXIT);
        if (jit_inline_room(j, f) || !f->limit)
            jit_inline_check(j, wi, c);
    } else {
        if (n > rf->arg_count && !rf->args)
            n = rf->arg_count;
        up = jit_shift(rf, n);
        if (up)
            jit_flush(j);
        else
            jit_flush_below(j, d, d, d);
        c = jit_cold(j, C_EXIT);
        jit_room(j, wi, up, rf, c);
    }
    j->pin = j->xpin = 0;
    if (!nt)
        r = jit_g(j, s);
    if (f && base && sh)
        h = jit_vnew_plain(j, sh, sh);
    if (base && h < 0) {
        obj = jit_galloc(j);
        jit_new_object(j, sh, r, obj);
    }
    jit_drop(j, d);
    jit_drop(j, d + 1);
    if (f) {
        jit_ctor_this(j, d, obj, sh, h);
        memset(&j->v[j->total], 0, sizeof(JV));
        j->hinted[j->total++] = 0;
        j->v[wi] = (JV){ .type = T_OBJ, .flags = JF_FUN | JF_DIRTY | JF_OWED, .x = jit_low(p) };
        jit_spread_args(j, wi, 0, f->argc, NULL, -1);
        jit_ctor_push(j, f, p, nt, base, d);
        return 0;
    }
    if (base)
        e_store(j, 1, obj, JR_F, HOME(d));
    e_stim(j, 1, JR_F, -1, HOME(d) + 8, base ? JS_TAG_OBJECT : JS_TAG_UNDEFINED);
    j->v[d] = base ? (JV){ .type = T_OBJ } : (JV){ .type = T_UNDEF, .kind = K_IMM };
    ret = jit_return_point(j, end, d + 1, d + 1, FALSE);
    jit_rest_frame(j, end, wi, 0, n, NULL, -1, rf, p, -1, obj, sh ? jit_low(sh) : 0, SLOT(d + 1), ret,
                   &(JTarget){ .q = nt, .r = r });
    return 0;
 slow:
    /* past the CRES after it */
    return jit_rare(j, end, ip, RV_INITCTOR, d) + 2;
}

/* OLD with an instruction of classes, or J_NOT */
static int jit_class_op(Jit *j, uint32_t end, const uint8_t *ip)
{
    int w = (int8_t)ip[1] + j->base;
    switch (ip[2]) {
    case OP_get_super: return jit_super(j, end, w - 1);
    case OP_get_super_value: return jit_super_value(j, end, w - 3);
    }
    return J_NOT;
}
