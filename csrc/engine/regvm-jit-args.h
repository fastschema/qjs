/* The rest array and the spread of it in machine code. Included by regvm-jit-ops.h.

   As long as the array is not made (rv_lazy_rest), its elements are the slot of the rest parameter and the
   arguments in front of the frame. CALLR hands them to the function that it calls. */


/* r[key] of a rest parameter r whose array is not made, for a key that is k now and a frame with argc
   arguments. As jit_argget. */
static BOOL jit_restget(Jit *j, int d, int ki, JOp *key, int k, int argc, BOOL *later)
{
    RVFunc *rf = j->f->rf;
    JSObject *proto = j->ctx->array_shape->proto;
    int first = rf->lazy_first, n = max_int(argc - first, 0), g = -1, i;
    int32_t at;
    JSValue v;
    *later = FALSE;
    if (j->depth >= jit_guesses(j))
        return FALSE;
    if (!jop_imm(j, key, &at)) {
        g = jop_g(j, key);
        at = -1;
    }
    if (k >= n) {
        /* past the end, where the prototype has nothing */
        if (!js_proto_no_elements(proto))
            return FALSE;
        jit_no_elements(j, proto);
        if (at < 0) {
            /* a negative one is the name of a property */
            e_alui(j, 0, X_CMP, g, n);
            jit_jcc(j, CC_L, jit_fail(j));
        }
        if (ki >= 0)
            jit_consume(j, ki);
        jit_assign(j, d, (JV){ .type = T_UNDEF, .kind = K_IMM }, NULL);
        return TRUE;
    }
    /* before anything is done */
    i = jit_arg_at(j, first + k, argc);
    if (i < 0 ? !j->frame : !k || at >= 0 ? jit_need(j, i) < 0 : !jhint(j, i)) {
        *later = TRUE;
        return FALSE;
    }
    if (at < 0) {
        /* the first one is not next to the others */
        if (!k) {
            e_alu(j, 0, X_TEST, g, g);
            jit_jcc(j, CC_NE, jit_fail(j));
        } else {
            e_lea(j, 0, JR_Y, g, -1);
            e_alui(j, 0, X_CMP, JR_Y, n - 1);
            jit_jcc(j, CC_AE, jit_fail(j));
        }
    }
    if (i >= 0 && (!k || at >= 0)) {
        if (ki >= 0)
            jit_consume(j, ki);
        jit_copy(j, 0, d, i);
        return TRUE;
    }
    v = i < 0 ? rv_arg_at(j->frame, rf, argc, first + k) : *jhint(j, i);
    /* those that are slots of a caller here go into the frame */
    for (i = max_int(j->lo - argc + rf->arg_count, 0); i < j->lo && j->f->up; i++) {
        jit_own_copy(j, i, TRUE);
        jit_store(j, i);
    }
    if (at < 0)
        e_index(j, JR_Y, g, 4);
    jit_read(j, d, -1, ki, JR_F, at < 0 ? JR_Y : -1, (-rf->fofs - n + (at < 0 ? 0 : at)) * 16, &v);
    return TRUE;
}

/* the length of the object that was made, in slot a. J_NOT: a helper reads it. */
static int jit_lazy_length(Jit *j, uint32_t end, int d, int a)
{
    const JSValue *h = jhint(j, a);
    JSObject *p;
    JSProperty *pr;
    JSShapeProperty *prs;
    int g;
    if (!h)
        return J_LATER;
    p = JS_VALUE_GET_OBJ(*h);
    if (jit_shape_now(j, a, p) != p->shape)
        return J_LATER;
    prs = find_own_property(&pr, p, JS_ATOM_length);
    if (!p->shape->is_hashed || !prs || (prs->flags & JS_PROP_TMASK) || j->depth >= jit_guesses(j))
        return J_NOT;
    g = jit_g(j, a);
    jit_shape(j, a, g, p->shape);
    e_load(j, 1, JR_X, g, offsetof(JSObject, prop));
    jit_read(j, d, -1, -1, JR_X, -1, (pr - p->prop) * 16, &pr->u.value);
    return end;
}

/* ARGS of a rest parameter that is the argument first: a new array of it and those after it. FALSE: a helper does
   it, and nothing is done. */
static BOOL jit_rest(Jit *j, int d, int first)
{
    RVFunc *rf = j->f->rf;
    int argc = jit_argc(j), n = max_int(argc - first, 0), obj, b, i;

    if (argc < 0 || n > 32)
        return FALSE;
    jit_settle(j);
    obj = jit_galloc(j);
    jit_new_array(j, n, obj, NULL);
    jit_no_memory(j, obj);
    if (n) {
        b = jit_galloc(j);
        e_load(j, 1, b, obj, offsetof(JSObject, u.array.u.values));
        for (i = 0; i < n; i++) {
            int at = jit_arg_at(j, first + i, argc), t = jit_arg_type(j, first + i, argc);
            j->pin = 1u << obj | 1u << b;
            j->xpin = 0;
            if (at >= 0) {
                JOp o = { .i = at, .t = t, .keep = TRUE };
                JTaken k = jit_take(j, &o);
                jit_put(j, &k, b, -1, i * 16);
            } else {
                e_movups_load(j, 0, JR_F, -1, HOME(at));
                e_movups_store(j, 0, b, -1, i * 16);
                jit_incref_at(j, SLOT(at), t);
            }
        }
    }
    jit_assign(j, d, (JV){ .type = T_OBJ, .kind = K_REG, .reg = obj, .flags = JF_ARR,
                           .x = jit_shape_id(j, j->ctx->array_shape) }, NULL);
    return TRUE;
}

/* element k of the array in the register g goes to slot to from F, with a reference */
static void jit_element(Jit *j, int g, int k, int to)
{
    e_load(j, 1, JR_Y, g, offsetof(JSObject, u.array.u.values));
    e_movups_load(j, 0, JR_Y, -1, k * 16);
    e_movups_store(j, 0, JR_F, -1, to * 16);
    jit_incref_at(j, to, T_UNK);
}

/* The arguments of a CALLR, CALLV or INITCTOR for a function that goes on in this code: after the n in the window
   at slot fi, rest of them as in jit_rest_frame. What there is more of goes away. */
static void jit_spread_args(Jit *j, int fi, int n, int rest, JSObject *from, int a)
{
    int first = j->f->rf->lazy_first, argc = rest > 0 && !from ? jit_argc(j) : 0, g = -1, i, to;
    uint32_t keep = 0, xkeep = 0;
    JV v;
    for (; rest < 0; rest++)
        jit_consume(j, fi + n--);
    j->pin = j->xpin = 0;
    if (from)
        g = jit_g(j, a);
    for (; j->total < fi + 1 + n + rest; j->total++) {
        memset(&j->v[j->total], 0, sizeof(JV));
        j->hinted[j->total] = 0;
    }
    if (from) {
        j->pin = 1u << g;
        for (i = 0; i < rest; i++)
            jit_element(j, g, i, SLOT(fi + 1 + n + i));
        jit_consume(j, a);
    }
    for (i = 0; i < rest; i++) {
        to = fi + 1 + n + i;
        jit_drop(j, to);
        if (from) {
            j->hint[to] = from->u.array.u.values[i];
            j->hinted[to] = 1;
            continue;
        }
        g = jit_arg_at(j, first + i, argc);
        if (g >= 0) {
            j->v[to] = (JV){ .kind = K_ALIAS, .x = jroot(j, g) };
            continue;
        }
        keep = xkeep = 0;
        v = jit_give_below(j, SLOT(g), jit_arg_type(j, first + i, argc), FALSE, to, &keep, &xkeep);
        j->v[to] = v;
        if (v.kind == K_REG)
            (v.type == T_F64 ? j->xmap : j->gmap)[v.reg] = to + 1;
    }
    j->pin = j->xpin = 0;
    j->change++;
}

/* The frame of a CALLR with its window at slot fi, as jit_callee1 makes that of a call: after the n arguments
   there, rest elements of the array of this frame, or for CALLV of the array in slot a, which is from now. With
   more than rf has parameters everything is in the frame, and nothing of the window is given back yet. */
static void jit_rest_frame(Jit *j, uint32_t end, int fi, int n, int rest, JSObject *from, int a, RVFunc *rf,
                           JSObject *func, int this, int obj, uint32_t objx, int dst, int ret, const JTarget *nt)
{
    RVFunc *me = j->f->rf;
    int w = SLOT(fi), ti = 1 + rf->arg_count, argc = n + rest, up = jit_shift(rf, argc), i, g = -1;
    int mine = from ? 0 : jit_argc(j); /* how many arguments this frame has */
    BOOL lend = jit_borrows(rf);
    uint32_t keep = obj >= 0 ? 1u << obj : 0, xkeep = 0, types = 0;
    JFrame f;

    if (nt && !nt->q)
        keep |= 1u << nt->r;
    if (from) {
        j->pin = keep;
        j->xpin = 0;
        g = jit_g(j, a);
        j->pin = keep | 1u << g;
    }
    jit_frame_init(&f, rf, argc, dst);
    f.w = w + up;
    f.v[0] = (JV){ .type = T_OBJ, .flags = JF_FUN | JF_LENT | JF_DIRTY };
    if (up) {
        f.dst |= RV_DST_EXTRA;
        /* those with a parameter, and then the others, which go over the places of these */
        for (i = 0; i < min_int(n, rf->arg_count); i++) {
            JV *v = &j->v[fi + 1 + i];
            jit_moveups(j, w + 1 + i, f.w + 1 + i);
            f.v[1 + i] = (JV){ .type = v->type, .flags = v->flags & JF_ARR };
            f.hint[1 + i] = j->hint[fi + 1 + i];
            f.hinted[1 + i] = j->hinted[fi + 1 + i];
        }
        for (i = 0; i < argc; i++) {
            int m = me->lazy_first + i - n, t;
            if (i < n) {
                t = j->v[fi + 1 + i].type;
            } else if (from) {
                t = T_UNK;
                jit_element(j, g, i - n, i < rf->arg_count ? f.w + 1 + i : w + 1 + i);
                if (i < rf->arg_count) {
                    f.v[1 + i] = (JV){ .type = T_UNK };
                    f.hint[1 + i] = from->u.array.u.values[i - n];
                    f.hinted[1 + i] = 1;
                }
            } else {
                int to = i < rf->arg_count ? f.w + 1 + i : w + 1 + i, at = jit_arg_at(j, m, mine);
                t = jit_arg_type(j, m, mine);
                jit_moveups(j, SLOT(at), to);
                jit_incref_at(j, to, t);
                if (i < rf->arg_count) {
                    f.v[1 + i].type = t;
                    f.v[1 + i].kind = K_MEM;
                    f.v[1 + i].flags = 0;
                    if (at >= 0 && jhint(j, at)) {
                        f.hint[1 + i] = *jhint(j, at);
                        f.hinted[1 + i] = 1;
                    }
                }
            }
            if (i >= rf->arg_count && i < rf->arg_count + 8)
                types |= (uint32_t)t << (i - rf->arg_count) * 4;
        }
        if (types)
            f.v[rf->fofs + 1] = (JV){ .flags = JF_FUN, .x = types };
        if (from) {
            /* before the slot of the function, which can be its own, is written */
            j->pin = keep | 1u << g;
            jit_consume(j, a);
        }
        e_ptr(j, JR_X, func);
        e_store(j, 1, JR_X, JR_F, (w + rf->arg_count) * 16);
        e_stim(j, 1, JR_F, -1, (w + rf->arg_count) * 16 + 8, JS_TAG_OBJECT);
        e_incm(j, JR_X, -4);
    } else {
        if (from) {
            for (i = n; i < argc && i < rf->arg_count; i++) {
                jit_element(j, g, i - n, w + 1 + i);
                f.v[1 + i] = (JV){ .type = T_UNK };
                f.hint[1 + i] = from->u.array.u.values[i - n];
                f.hinted[1 + i] = 1;
            }
            j->pin = keep | 1u << g;
            jit_consume(j, a);
            argc = min_int(argc, n);
        }
        for (i = 0; i < argc && i < rf->arg_count; i++) {
            int to = fi + 1 + i, m = me->lazy_first + i - n, s = to, at = i < n ? 0 : jit_arg_at(j, m, mine);
            JV v;
            j->pin = keep;
            j->xpin = xkeep;
            if (at < 0) {
                f.v[1 + i] = jit_give_below(j, SLOT(at), jit_arg_type(j, m, mine), lend, to, &keep, &xkeep);
                continue;
            }
            if (i >= n) {
                /* the slot of the function is free */
                s = fi;
                j->v[s] = (JV){ .kind = K_ALIAS, .x = jroot(j, at) };
            }
            f.hinted[1 + i] = jhint(j, s) != NULL;
            if (f.hinted[1 + i])
                f.hint[1 + i] = *jhint(j, s);
            v = jit_pass(j, s, lend ? LEND_ARGS : LEND_NO, to);
            f.v[1 + i] = jit_passed(j, v, to, &keep, &xkeep);
            if (i >= n)
                jit_drop(j, s);
        }
    }
    if (this >= 0) {
        f.hinted[ti] = jhint(j, this) != NULL;
        if (f.hinted[ti])
            f.hint[ti] = *jhint(j, this);
        if (up) {
            f.v[ti] = (JV){ .type = j->v[this].type, .flags = j->v[this].flags & JF_ARR };
            jit_moveups(j, SLOT(this), f.w + ti);
        } else {
            JV v;
            j->pin = keep;
            j->xpin = xkeep;
            v = jit_pass(j, this, lend, fi + ti);
            f.v[ti] = jit_passed(j, v, fi + ti, &keep, &xkeep);
        }
    } else if (obj >= 0) {
        f.v[ti] = (JV){ .type = T_OBJ, .kind = K_REG, .reg = obj, .x = objx,
                        .flags = JF_DIRTY | (lend ? JF_LENT : 0) };
        if (!lend)
            jit_incref(j, obj);
    }
    if (nt && rf->nt)
        f.v[rf->fofs - rf->var_count] =
            jit_give_target(j, rf, nt, fi + up + rf->fofs - rf->var_count, &keep, &xkeep);
    jit_enter(j, end, rf, func, TRUE, &f, ret);
}

/* the spread of an array only reads its elements, now and as long as nothing it uses changes */
static void jit_spread_plain(Jit *j)
{
    JSObject *proto = j->ctx->array_shape->proto;
    JSObject *iter = JS_VALUE_GET_OBJ(j->ctx->class_proto[JS_CLASS_ARRAY_ITERATOR]);
    JSProperty *pv, *pn;

    jit_rely(proto); /* their properties stay where they are */
    jit_rely(iter);
    find_own_property(&pv, proto, JS_ATOM_Symbol_iterator);
    find_own_property(&pn, iter, JS_ATOM_next);
    jit_known(j, JS_VALUE_GET_OBJ(pn->u.value));
    jit_epoch(j);
    jit_still(j, &pv->u.value, JS_VALUE_GET_OBJ(j->ctx->array_proto_values));
    jit_still(j, &pn->u.value, JS_VALUE_GET_OBJ(pn->u.value));
}

/* the call of CALLR or CALLV with the function p, once its arguments are known to be what they are */
static int jit_spread_call(Jit *j, uint32_t end, int w, int n, int kind, int rest, JSObject *from, JSObject *p,
                           RVFunc *rf)
{
    int fi = w + j->base, lo = fi - (kind == RV_CALLR_METHOD), i, c, up, ret;
    JFunc *f;

    jit_same(j, fi, p);
    i = n + rest;
    f = fi + 2 + i >= JIT_SLOTS ? NULL :
        jit_inlined(j, end, fi, rf, lo, rf->args ? i : min_int(i, rf->arg_count), FALSE);
    if (f) {
        c = jit_cold(j, C_EXIT);
        if (jit_inline_room(j, f) || !f->limit)
            jit_inline_check(j, fi, c);
        jit_spread_args(j, fi, n, f->argc - n, from, fi + 1 + n);
        jit_push(j, f, f->argc, p, TRUE, kind == RV_CALLR_METHOD ? lo : -1, FALSE);
        return 0;
    }
    up = jit_shift(rf, n + rest);
    if (up)
        jit_flush(j);
    else
        jit_flush_below(j, lo, fi, fi);
    c = jit_cold(j, C_EXIT);
    jit_room(j, fi, up, rf, c);
    /* the arguments that nobody reads */
    for (i = n; i > rf->arg_count && !rf->args; i--)
        jit_consume(j, fi + i);
    ret = jit_return_point(j, end, lo, lo, FALSE);
    jit_unneeded(j, fi, p);
    jit_rest_frame(j, end, fi, n, rest, from, fi + 1 + n, rf, p, kind == RV_CALLR_METHOD ? lo : -1, -1, 0, SLOT(lo), ret,
                   NULL);
    return 0;
}

/* CALLR: w n kind. What comes after it makes the array and the call when this does not. */
static int jit_callr(Jit *j, uint32_t end, int w, int n, int kind)
{
    int fi = w + j->base, skip = end + (kind == RV_CALLR_NEW ? 5 : 3), rest, t, c;
    const JSValue *h;
    JSObject *p;
    RVFunc *rf;

    t = jit_need(j, fi);
    c = jit_need(j, j->f->rf->lazy + j->base);
    if (t < 0 || c < 0 || (kind != RV_CALLR_PLAIN && jit_need(j, kind == RV_CALLR_NEW ? fi + 1 : fi - 1) < 0))
        return J_LATER;
    h = jhint(j, fi);
    if (t == T_OBJ && !h)
        return J_LATER;
    if (t != T_OBJ || c != T_UNDEF || j->depth >= 2 || j->f->objects >= JIT_OBJECTS)
        return skip;
    p = JS_VALUE_GET_OBJ(*h);
    if (p->class_id != JS_CLASS_BYTECODE_FUNCTION || !(rf = jit_rf(j, p)) || !rv_spread_plain(j->ctx) ||
        (rest = jit_lazy_len(j)) < 0 || n + rest > 16)
        return skip;
    if (kind == RV_CALLR_NEW && (j->v[jroot(j, fi + 1)].type != T_OBJ || !jhint(j, fi + 1)))
        return skip;
    jit_spread_plain(j);
    if (kind == RV_CALLR_NEW) {
        t = jit_new_class(j, end, w, n, rest, NULL);
        return t == J_NOT ? skip : t;
    }
    return jit_spread_call(j, end, w, n, kind, rest, NULL, p, rf);
}

/* CALLV of a function that is not entered here, with an array that can be spread */
static int jh_callv(JSContext *ctx, JSValue *F, const uint8_t *ip)
{
    return rv_callv_c(ctx, F, ip, ip + 3);
}

/* The array in slot a and in g has as many elements as its length says: count, or when that is negative at most
   RV_CALLV_MAX. */
static void jit_spreadable(Jit *j, int a, int g, int count)
{
    jit_shape(j, a, g, j->ctx->array_shape);
    jit_array(j, a, g);
    e_alumi(j, 0, X_CMP, g, -1, offsetof(JSObject, u.array.count), count < 0 ? RV_CALLV_MAX : count);
    jit_jcc(j, count < 0 ? CC_A : CC_NE, jit_fail(j));
    e_load(j, 1, JR_X, g, offsetof(JSObject, prop));
    e_alumi(j, 0, X_CMP, JR_X, -1, 8, JS_TAG_INT);
    jit_jcc(j, CC_NE, jit_fail(j));
    if (count < 0) {
        e_load(j, 0, JR_X, JR_X, 0);
        e_cmpm(j, 0, JR_X, g, offsetof(JSObject, u.array.count));
    } else {
        e_alumi(j, 0, X_CMP, JR_X, -1, 0, count);
    }
    jit_jcc(j, CC_NE, jit_fail(j));
}

/* CALLV: w n kind. As CALLR for an array in the temp after the arguments. */
static int jit_callv(Jit *j, uint32_t end, const uint8_t *ip, int w, int n, int kind)
{
    int fi = w + j->base, skip = end + (kind == RV_CALLR_NEW ? 5 : 3), lo = fi - (kind == RV_CALLR_METHOD);
    int a = fi + 1 + n + (kind == RV_CALLR_NEW), t, ta, count, g, i;
    const JSValue *h, *ha;
    JSObject *p, *pa;
    RVFunc *rf = NULL;
    BOOL known;

    t = jit_need(j, fi);
    ta = jit_need(j, a);
    if (t < 0 || ta < 0 || (kind != RV_CALLR_PLAIN && jit_need(j, kind == RV_CALLR_NEW ? fi + 1 : fi - 1) < 0))
        return J_LATER;
    if (t != T_OBJ || ta != T_OBJ || j->depth >= jit_guesses(j))
        return skip;
    h = jhint(j, fi);
    ha = jhint(j, a);
    if (!h || !ha)
        return J_LATER;
    p = JS_VALUE_GET_OBJ(*h);
    pa = JS_VALUE_GET_OBJ(*ha);
    if (!rv_callv_array(j->ctx, *ha) || jit_shape_now(j, a, pa) != pa->shape)
        return skip;
    count = pa->u.array.count;
    if (p->class_id == JS_CLASS_BYTECODE_FUNCTION)
        rf = jit_rf(j, p);
    /* the code for a length */
    known = rf && j->depth < 2 && j->f->objects < JIT_OBJECTS && n + count <= 16;
    if (kind == RV_CALLR_NEW ?
        !known || j->v[jroot(j, fi + 1)].type != T_OBJ || !jhint(j, fi + 1) :
        !known && p->class_id != JS_CLASS_C_FUNCTION && p->class_id != JS_CLASS_BYTECODE_FUNCTION)
        return skip;
    if (!known) {
        /* one that can be called */
        i = jit_g(j, fi);
        j->pin = 1u << i;
        e_cmp16(j, i, offsetof(JSObject, class_id), p->class_id);
        jit_jcc(j, CC_NE, jit_fail(j));
    }
    g = jit_g(j, a);
    jit_spreadable(j, a, g, known ? count : -1);
    jit_spread_plain(j);
    if (!known) {
        jit_help(j, end, jh_callv, (uintptr_t)j->f->rf->code + (ip - j->f->ops), 0, 0);
        for (i = lo; i < j->total; i++)
            jit_drop(j, i);
        return end;
    }
    if (kind == RV_CALLR_NEW) {
        t = jit_new_class(j, end, w, n, count, pa);
        return t == J_NOT ? skip : t;
    }
    return jit_spread_call(j, end, w, n, kind, count, pa, p, rf);
}
