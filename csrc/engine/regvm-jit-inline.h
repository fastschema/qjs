/* Functions as a part of the code of their caller. Included by regvm-jit-ops.h.

   A function that is known where it is called, and that is not large, goes on in the code of the caller
   (jit_push), and at its return the caller goes on (jit_inline_ret). Jit.v has the slots of all these frames
   then: the frame of the function is where a call would have it, which is above the slots of the caller that
   are in use. So the arguments are there already, values stay in their registers, and a parameter can be a
   copy of a local of the caller (K_ALIAS). JR_F is the frame of the function that runs.

   What the compiler knows of a function here is for this one place of a call: it has a JFunc of its own,
   with versions of its own, whose JFunc.up is the one of the caller. That can be such a function too.

   Nobody writes the headers of these frames. Before something looks at the frames, or can leave the code,
   each of them gets an entry on the machine stack as if it had been called (jit_virt). */

#ifndef JIT_INLINE_CODE
#define JIT_INLINE_CODE 400   /* the code of one */
#endif
#ifndef JIT_INLINE_ALL
#define JIT_INLINE_ALL 3000   /* and of all in one function */
#endif
/* how often a small function can be in the chain: constructors of several classes can have one bytecode */
#define JIT_INLINE_SAME 3
#define JIT_INLINE_ARGS 12
#define JIT_INLINE_SLOTS 256  /* on the stack, from the window of the first one on */

/* whether rf calls anything on one of its ways */
static BOOL jit_calls(RVFunc *rf)
{
    const uint8_t *bc = rf->b->byte_code_buf;
    int i, op;
    for (i = 0; i < rf->b->byte_code_len; i += short_opcode_info(op).size) {
        op = bc[i];
        switch (op) {
        case OP_call: case OP_call0: case OP_call1: case OP_call2: case OP_call3:
        case OP_call_method: case OP_tail_call: case OP_tail_call_method:
        case OP_call_constructor: case OP_apply: case OP_init_ctor:
            return TRUE;
        }
    }
    return FALSE;
}

#ifdef JIT_STATS
#define NOT(why) return WHY(why), (JFunc *)NULL
#else
#define NOT(why) return NULL
#endif
/* The function rf for the call with the window at slot fi of j->f and argc arguments, when it is to be a part
   of its code. res: the slot of the result, or -1. apply: the call is made by Function.prototype.apply. */
static JFunc *jit_inlined(Jit *j, uint32_t end, int fi, RVFunc *rf, int res, int argc, BOOL apply)
{
    JFunc *f, *g, *top, *f2;
    uint32_t nver;
    size_t size;
    int shift, same = 0;
    for (f = j->f->kids; f; f = f->sib) {
        if (f->end == end && f->rf == rf && f->win == fi && f->res == res && f->argc == argc)
            return f;
    }
    if (rf->vr_heap)
        NOT("captured locals");
    for (top = j->f; top->up; top = top->up)
        ;
    if (!top->hot)
        NOT("not hot");
    if (rf->code_len > JIT_INLINE_CODE || rf->fofs > 60)
        NOT("large");
    if (j->data > JIT_DATA / 4 * 3)
        NOT("memory");
    if (argc > JIT_INLINE_ARGS || rf->b->func_kind != JS_FUNC_NORMAL)
        NOT("kind");
    shift = jit_shift(rf, argc);
    if (j->f->level == JIT_LEVELS || fi + shift + rf->fofs + rf->fsize > JIT_SLOTS)
        NOT("level");
    for (f = j->f; f; f = f->up) {
        if (f->rf == rf && (++same >= JIT_INLINE_SAME || rf->code_len > JIT_INLINE_CODE / 4))
            NOT("recursion");
        if (f->limit && fi + shift + rf->room_b / 16 > f->limit)
            NOT("stack");
    }
    if (top->inlined + rf->code_len > JIT_INLINE_ALL || !(f2 = jit_func_of(j, rf)))
        NOT("all");
    nver = rf->code_len / 16 + 4;
    size = sizeof(*g) + nver * sizeof(JVer *) + rf->code_len;
    g = jit_realloc(j, NULL, 0, size);
#ifdef JIT_STATS
    j->used_by[2] += size;
#endif
    if (!g)
        return NULL;
    memset(g, 0, size);
    g->size = size;
    g->rf = rf;
    JS_DupValueRT(j->rt, JS_MKPTR(JS_TAG_FUNCTION_BYTECODE, rf->b));
    g->ver = (JVer **)(g + 1);
    g->nver = nver;
    g->made = (uint8_t *)(g->ver + nver);
    g->ops = f2->ops;
    g->marks = f2->marks;
#ifdef JIT_STATS
    g->no = f2->no;
    g->off = f2->off;
#endif
    g->next = j->funcs;
    j->funcs = g;
    g->up = j->f;
    g->sib = j->f->kids;
    j->f->kids = g;
    g->end = end;
    g->win = fi;
    g->lo = fi + shift;
    g->argc = argc;
    g->res = res;
    g->dst = (res < 0 ? RV_DST_DROP : (uint16_t)(res - j->base)) | (shift ? RV_DST_EXTRA : 0) |
        (apply ? RV_DST_APPLY : 0);
    g->level = j->f->level + 1;
    g->limit = j->f->limit;
    top->inlined += rf->code_len;
    return g;
}

/* The check that there is room on the stack for f and all that it can have in it. The other way is the
   cold part c. A small function that calls nothing needs none. */
static BOOL jit_inline_room(Jit *j, JFunc *f)
{
    if (f->up->limit)
        return FALSE;
    /* This call was compiled before, for another state: each way to it has the check. */
    if (f->limit)
        return TRUE;
    if (f->rf->room_b <= RV_SLACK * (int)sizeof(JSValue) && !jit_calls(f->rf))
        return FALSE;
    f->limit = f->win + JIT_INLINE_SLOTS;
    return TRUE;
}
static void jit_inline_check(Jit *j, int fi, int c)
{
    e_lea(j, 1, JR_Y, JR_F, HOME(fi) + JIT_INLINE_SLOTS * 16);
    e_cmpm(j, 1, JR_Y, JR_RT, offsetof(JSRuntime, rv_end));
    jit_jcc(j, CC_A, c);
}

/* the value of slot from goes to slot to, which is free */
static void jit_shift_slot(Jit *j, int to, int from)
{
    JV v = j->v[from];
    if (from == to)
        return;
    j->pin = j->xpin = 0;
    if (v.kind == K_MEM && !(v.flags & JF_DIRTY)) {
        if (v.type == T_UNK) {
            jit_moveups(j, SLOT(from), SLOT(to));
        } else {
            (void)(v.type == T_F64 ? jit_x(j, from) : jit_g(j, from));
            v = j->v[from];
        }
    }
    if (v.kind == K_REG)
        (v.type == T_F64 ? j->xmap : j->gmap)[v.reg] = to + 1;
    if (v.kind != K_ALIAS && v.kind != K_VIRT && v.type != T_UNK)
        v.flags = (v.flags & ~JF_TAG) | JF_DIRTY;
    j->v[to] = v;
    j->hint[to] = j->hint[from];
    j->hinted[to] = j->hinted[from];
    memset(&j->v[from], 0, sizeof(JV));
    j->hinted[from] = 0;
    j->change++;
}

/* The code goes on in f, whose window is in its place. func is known to be the function there, or its
   bytecode is. this: the slot with it, or -1 for undefined. nt: new.target is the function. */
static void jit_push(Jit *j, JFunc *f, int argc, JSObject *func, BOOL known, int this, BOOL nt)
{
    RVFunc *rf = f->rf;
    int fi = f->win, lo = f->lo, ti = lo + 1 + rf->arg_count, base = lo + rf->fofs, i, n = fi + 1 + argc;
    BOOL lend = jit_borrows(rf);
    int made = func ? -1 : jit_vfunc(j, fi); /* the header of a function that is not made */

    jit_low_end(j);
    j->pin = j->xpin = 0;
    if (j->f->rf->var_ref_count && !jit_lazy(j, j->f)) {
        /* the function can read and write the locals of this one */
        for (i = j->base + RV_HDR; i < j->total; i++) {
            if (j->v[i].kind == K_ALIAS && jit_captured(j, j->v[i].x)) {
                jit_own_copy(j, i, FALSE);
                j->pin = j->xpin = 0;
            }
        }
        for (i = j->lo; i < j->base; i++) {
            jit_store(j, i);
            jit_settle1(j, i);
        }
    }
    for (i = this >= 0 ? min_int(this, fi) : fi; i < fi + 1 + argc; i++) {
        if (j->v[i].kind != K_ALIAS || (known && i == fi && this != fi))
            continue;
        /* nothing writes to func and this. An argument that is no parameter is a temp of the caller. */
        if (!jit_lends(j, j->v[i].x, LEND_ARGS) ||
            !(lend || i == this || i == fi || (lo > fi && i > fi + rf->arg_count))) {
            jit_own_copy(j, i, FALSE);
            j->pin = j->xpin = 0;
        }
    }
    for (i = n; i < j->total; i++)
        jit_drop(j, i);
    if (known && this != fi)
        jit_unneeded(j, fi, func);
    if (this >= 0)
        jit_shift_slot(j, ti, this);
    if (lo > fi) {
        if (made >= 0)
            jit_drop(j, fi);
        for (i = 0; i < rf->arg_count; i++)
            jit_shift_slot(j, lo + 1 + i, fi + 1 + i);
        if (!known && made < 0)
            jit_shift_slot(j, fi + rf->arg_count, fi);
        n = lo + 1 + rf->arg_count;
    }
    jit_func(j, f);
    if (lo > fi && !known && made < 0) {
        /* as below: it is there, and the frame has it from there */
        i = jroot(j, fi + rf->arg_count);
        j->v[lo] = (JV){ .kind = K_ALIAS, .x = i };
    } else if (lo > fi) {
        /* the function under the other arguments too: rv_free_extra */
        j->v[fi + rf->arg_count] = (JV){ .type = T_OBJ, .flags = JF_FUN | JF_DIRTY | JF_OWED,
                                         .x = jit_low(func) };
        if (made >= 0)
            j->v[fi + rf->arg_count] = (JV){ .type = T_OBJ, .kind = K_VIRT, .x = made };
        j->hinted[fi + rf->arg_count] = 0;
    }
    for (i = n; i < j->total; i++) {
        if (i == ti && this >= 0)
            continue;
        memset(&j->v[i], 0, sizeof(JV));
        j->hinted[i] = 0;
        if (i < base)
            j->v[i] = (JV){ .type = T_UNDEF, .kind = K_IMM, .flags = JF_DIRTY };
    }
    if (rf->var_ref_count)
        j->v[jit_lazy_slot(f)] = JIT_LAZY;
    if (known) {
        j->v[lo] = (JV){ .type = T_OBJ, .flags = JF_FUN | JF_LENT | JF_DIRTY, .x = jit_low(func) };
        j->hint[lo] = JS_MKPTR(JS_TAG_OBJECT, func);
        j->hinted[lo] = 1;
    }
    if (made >= 0 && lo > fi)
        j->v[lo] = (JV){ .type = T_OBJ, .kind = K_VIRT, .x = made };
    if (nt)
        j->v[base - rf->var_count] = j->v[lo];
    j->func = j->funcs_of[f->level] = func;
    j->frame = NULL;
    j->pin = j->xpin = 0;
    j->change++;
    e_alui(j, 1, X_ADD, JR_F, (base - f->up->lo - f->up->rf->fofs) * 16);
#ifdef JIT_STATS
    j->inlined++;
#endif
}

/* The return of an inlined function: the slot f->res of the caller gets the value, everything else that the
   function has is given back, and the code of the caller goes on. */
static void jit_store_locals(Jit *j);
static void jl_close(JSValue *F, uint64_t rf, JSContext *ctx, int ret);
static int jit_inline_ret(Jit *j, const uint8_t *ip, int kind, BOOL closes)
{
    JFunc *f = j->f, *up = f->up;
    RVFunc *rf = f->rf;
    JOp o = { .i = -1, .t = T_UNDEF };
    const JSValue *h = NULL;
    JTaken k;
    JV r = { .type = T_UNDEF, .kind = K_IMM };
    JSValue hv;
    int i, n = -1, tag = -1, lo = j->lo, total = j->total, hb = j->base - up->lo - up->rf->fofs,
        alias = -1;

    if (kind < 2)
        o = jop(j, (int8_t)ip[0]);
    else if (kind == 2)
        o = jopk(j, ip[0]);
    if (o.k) {
        o.t = jt_of(*o.k);
    } else if (kind < 2 && f->res >= 0) {
        if (!jop_need(j, &o))
            o.t = T_UNK;
    } else if (kind < 2) {
        /* nobody wants it */
        jit_consume(j, o.i);
        o = (JOp){ .i = -1, .t = T_UNDEF };
    }
    if (closes) {
        /* it looks at the counts */
        jit_settle(j);
        jit_store_locals(j);
        i = o.i >= 0 ? jroot(j, o.i) : 0;
        jit_leaf4(j, jl_close, JR_F, -1, (uintptr_t)rf, -1, i < lo || i >= j->base ? 0 : -SLOT(i));
    }
    jit_low_end(j);
    r.type = o.t;
    if (o.k) {
        h = o.k;
        if (o.t == T_F64) {
            r.x = jit_dbl(j, o.k->u.uint64);
        } else if (o.t == T_INT || o.t == T_BOOL) {
            r.x = (uint32_t)o.k->u.uint64;
        } else if (o.t != T_NULL && o.t != T_UNDEF) {
            k = jit_take(j, &o);
            r.kind = K_REG;
            r.reg = k.r;
            tag = k.tag;
        }
    } else if (o.i >= 0) {
        n = jroot(j, o.i);
        h = jhint(j, n);
        if (n >= JIT_SLOTS || (n < lo && !IS_TEMP(n))) {
            alias = n;
            n = -1;
        } else if (j->v[n].kind == K_VIRT) {
            r = j->v[n];
        } else if (o.t == T_UNK) {
            if (n >= lo && !IS_TEMP(n) && !(j->v[n].flags & JF_HELD)) {
                k.r = jit_galloc(j);
                k.tag = jit_galloc(j);
                e_load(j, 1, k.r, JR_F, HOME(n));
                e_load(j, 1, k.tag, JR_F, HOME(n) + 8);
            } else {
                k = jit_take(j, &o);
                n = n >= lo && IS_TEMP(n) ? n : -1;
            }
            r.kind = K_REG;
            r.reg = k.r;
            tag = k.tag;
        } else if (o.t == T_F64 && j->v[n].kind != K_IMM) {
            r.kind = K_REG;
            r.reg = jit_x(j, n);
        } else if (o.t != T_NULL && o.t != T_UNDEF) {
            if (j->v[n].kind == K_IMM) {
                r.x = j->v[n].x;
            } else {
                r.kind = K_REG;
                r.reg = jit_g(j, n);
            }
        }
        if (n >= 0 && n < lo) {
            /* a temp of the caller keeps it: a register for the copy */
            if (r.kind == K_REG) {
                int from = r.reg;
                r.reg = r.type == T_F64 ? jit_xalloc(j) : jit_galloc(j);
                if (r.type == T_F64)
                    e_movaps(j, r.reg, from);
                else
                    e_mov(j, 1, r.reg, from);
                if (r.type >= T_OBJ) {
                    jit_incref(j, r.reg);
                    r.flags = j->v[n].flags & JF_ARR;
                    r.x = jit_x_of(&j->v[n]);
                    r.n = j->v[n].n;
                }
            }
            n = -1;
        }
    }
    if (h) {
        hv = *h;
        h = &hv;
    }
    for (i = j->base + RV_HDR; i < total; i++) {
        if (i != n)
            jit_drop(j, i);
    }
    /* what has no reference first: it does not get one for the releases */
    for (i = lo + 1; i < j->base; i++) {
        if (i != n && (j->v[i].kind == K_ALIAS || (j->v[i].flags & JF_HELD))) {
            jit_drop(j, i);
            j->v[i] = (JV){ .type = T_UNDEF, .kind = K_IMM };
        }
    }
    for (i = j->base - 1; i >= lo; i--) {
        JV *v = &j->v[i];
        if (i == n)
            continue;
        if (v->kind != K_ALIAS && !(v->flags & JF_HELD)) {
            if (i == lo)
                v->type = T_OBJ;
            if (i == lo && (v->flags & JF_FUN)) {
                jit_ref_const(j, v, 0);
            } else if (T_IS_REF(v->type)) {
                jit_settle_but(j, i);
                jit_release(j, i);
            }
        }
        jit_drop(j, i);
    }
    if (n >= 0) {
        JV *v = &j->v[n];
        if (o.t >= T_OBJ && r.kind != K_VIRT) {
            r.flags = (v->flags & JF_ARR) | (v->flags & JF_HELD ? JF_OWED : 0);
            r.x = jit_x_of(v);
            r.n = v->n;
        }
        jit_drop(j, n);
    }
    e_alui(j, 1, X_SUB, JR_F, hb * 16);
    if (j->frame)
        j->frame -= hb;
    if (r.kind == K_REG && r.type >= T_OBJ && f->win < lo)
        jit_own(j, &r);
    jit_func(j, up);
    /* what is above the slots of the function can be from another compilation */
    for (i = lo; i < total || i < j->total; i++) {
        j->v[i] = (JV){ 0 };
        j->hinted[i] = 0;
    }
    j->func = j->funcs_of[up->level];
    j->change++;
    /* the function and the arguments that are no parameters. What is below them has moved up. */
    for (i = f->win + rf->arg_count; i < lo; i++)
        jit_consume(j, i);
    if (f->dst & RV_DST_APPLY) {
        /* the built-in apply. Another way to here can have a reference for it. */
        if (!(j->v[f->win - 1].flags & JF_LENT))
            jit_consume(j, f->win - 1);
        jit_drop(j, f->win - 1);
    }
    if (f->res >= 0) {
        if (alias >= 0) {
            j->v[f->res] = (JV){ .kind = K_ALIAS, .x = alias };
            j->change++;
        } else if (r.type == T_UNK) {
            jit_assign2(j, f->res, r.reg, tag, h);
        } else {
            jit_assign(j, f->res, r, h);
        }
    }
    /* The ways of the function meet here, but the first ones go on alone: they know more. */
    j->merge = up->made[f->end] >= JIT_COPIES / 4;
    return f->end;
}
