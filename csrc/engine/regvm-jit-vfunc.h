/* Functions that are not made. Included by regvm-jit-ops.h after regvm-jit-virtual.h.

   A closure that is only called by code compiled into the function that makes it needs no object. It is V_FUNC,
   with a field for each of its closure variables. The JVKind has its JClosure in the place of the shape.

   A field is the value of a variable that is captured by value. Any other variable is a T_CATCH, which is no
   value: x is the slot of the local when it is one of a frame that is here, or else the JSVarRef, which a function
   that the code knows has (all are in the 4 GB of the runtime, and the slots are below all of them).

   A frame with such a local in such a function has no closure state yet (jit_lazy): reads and writes of the
   function go to the slot. The function is made when the frame gets its state, and the other way round. */

static void jit_closure_shape(Jit *j, JClosure *q, JSFunctionBytecode *b);

static const JClosure *jit_vclosure(Jit *j, int h)
{
    const JVKind *k = jit_vkind_of(j, h);
    return k->type == V_FUNC ? (const JClosure *)k->sh : NULL;
}
/* the bytecode of the function h */
static JSValue jit_vcode(Jit *j, int h) { return jit_vclosure(j, h)->f; }
/* the header of the function that slot i has, or -1 */
static int jit_vfunc(Jit *j, int i)
{
    i = jit_vof(j, i);
    return i >= 0 && jit_vclosure(j, i) ? i : -1;
}
/* the slot of the local that the field f is, or -1 */
static int jit_vslot(Jit *j, int f)
{
    const JV *v = &j->v[f];
    return v->kind == K_IMM && v->type == T_CATCH && v->x < JIT_SLOTS ? (int)v->x : -1;
}
/* the variable that the field f is, when it is none of the frames here */
static JSVarRef *jit_vref(Jit *j, int f)
{
    const JV *v = &j->v[f];
    return v->kind == K_IMM && v->type == T_CATCH && v->x >= JIT_SLOTS ?
        (JSVarRef *)((uintptr_t)j->rt >> 32 << 32 | v->x) : NULL;
}
/* the closure variable idx of the function of the frame, which is known or not made */
static JSVarRef *jit_vr(Jit *j, int idx)
{
    return j->func ? j->func->u.func.var_refs[idx] : jit_vref(j, jit_vfunc(j, j->lo) + 1 + idx);
}

/* a function in used that has one of the slots from lo to hi, or -1 */
static int jit_vuser(Jit *j, const uint8_t *used, int lo, int hi)
{
    int h, i, s;
    for (h = JIT_SLOTS + 1; h < JIT_SLOTS + j->nv; h++) {
        if (j->v[h].kind != K_HEAD || !used[h - JIT_SLOTS] || !jit_vclosure(j, h))
            continue;
        for (i = h + 1; i <= h + jit_vkind_of(j, h)->n; i++) {
            s = jit_vslot(j, i);
            if (s >= lo && s < hi)
                return h;
        }
    }
    return -1;
}
/* a function that the slots from 0 to end have, and that has one of the slots from lo to hi, or -1 */
static int jit_vuser_below(Jit *j, int end, int res, int lo, int hi)
{
    uint8_t used[JIT_VSLOTS];
    int i;
    if (j->nv <= 1)
        return -1;
    memset(used, 0, sizeof(used));
    for (i = 0; i < end; i++) {
        if (jit_vof(j, i) >= 0)
            jit_vmark(j, jit_vof(j, i), used);
    }
    if (res >= 0 && jit_vof(j, res) >= 0)
        jit_vmark(j, jit_vof(j, res), used);
    return jit_vuser(j, used, lo, hi);
}
/* all functions with locals of f are made. f has its closure state. */
static void jit_vusers_real(Jit *j, JFunc *f)
{
    int h;
    while ((h = jit_vuser_below(j, j->total, -1, f->lo, f->lo + f->rf->fofs)) >= 0)
        jit_vmake(j, h);
}
/* before the object h is made: the frames whose locals it has in it get their closure state. It can be made then. */
static void jit_vframes(Jit *j, int h)
{
    uint8_t used[JIT_VSLOTS];
    JFunc *f;
    memset(used, 0, sizeof(used));
    jit_vmark(j, h, used);
    for (f = j->f; f && j->v[h].kind == K_HEAD; f = f->up) {
        if (jit_lazy(j, f) && jit_vuser(j, used, f->lo, f->lo + f->rf->fofs) >= 0)
            jit_frame_real(j, f);
    }
}
/* before the return of the function of the frame, with the value in slot res: what is left and has its locals is
   made, and the closures are closed then */
static void jit_vescape(Jit *j, int res)
{
    JFunc *f = j->f;
    if (jit_lazy(j, f) && jit_vuser_below(j, f->up ? f->lo : 0, res, f->lo, j->base) >= 0)
        jit_frame_real(j, f);
}

/* whether the code of this frame can call a function that is not made: jit_opt would make it before a loop */
static BOOL jit_vcalls(Jit *j)
{
    int i;
    for (i = j->lo; i < j->total && j->nv > 1; i++) {
        if (jit_vfunc(j, i) >= 0)
            return TRUE;
    }
    return FALSE;
}

/* ---- making one ---- */

static JSObject *jl_vclosure(JSContext *ctx, const JClosure *q)
{
    JSFunctionBytecode *b = JS_VALUE_GET_PTR(q->f);
    JSValue v = js_new_function_object(ctx, js_dup_shape(q->sh), JS_CLASS_BYTECODE_FUNCTION, b);
    JSObject *p;
    if (JS_IsException(v))
        return NULL;
    p = JS_VALUE_GET_OBJ(v);
    p->prop[0].u.value = JS_NewInt32(ctx, b->defined_arg_count);
    p->prop[1].u.value = JS_DupValue(ctx, q->name);
    if (b->has_prototype) {
        p->is_constructor = TRUE;
        p->prop[2].u.init.realm_and_id = (uintptr_t)JS_DupContext(ctx) | JS_AUTOINIT_ID_PROTOTYPE;
        p->prop[2].u.init.opaque = NULL;
    }
    p->u.func.function_bytecode = b;
    js_rc(b)->ref_count++;
    js_func_rv(p) = b->rv;
    p->u.func.home_object = NULL;
    return p;
}

/* The variable of the local at F + s, for a closure: without a reference for the caller. The frame has its closure
   state, but perhaps not its function yet. There must be one, as in jl_vnew. */
static JSVarRef *jl_vref(JSValue *F, uint64_t s, JSContext *ctx)
{
    RVFunc *rf = ((RVHeader *)F)->rf;
    JSStackFrame *sf = RV_SF(F);
    JSHeap *heap = &ctx->rt->malloc_ctx.heap;
    BOOL old = ctx->rt->in_out_of_memory, arg = (int)s < 1 - rf->fofs + rf->arg_count;
    size_t limit = heap->limit, set = heap->limit_set;
    int idx = arg ? (int)s + rf->fofs - 1 : (int)s - rf->xvars + rf->var_count;
    JSValue func = sf->cur_func;
    JSObject o;
    JSVarRef *r;
    o.u.func.function_bytecode = rf->b;
    sf->cur_func = JS_MKPTR(JS_TAG_OBJECT, &o);
    ctx->rt->in_out_of_memory = TRUE;
    r = jit_fault() ? NULL : get_var_ref(ctx, sf, idx, arg);
    if (!r) {
        heap->limit = heap->limit_set = (size_t)-1;
        r = get_var_ref(ctx, sf, idx, arg);
        heap->limit = limit;
        heap->limit_set = set;
        if (heap->count > limit)
            ctx->rt->poll_left = 0;
    }
    ctx->rt->in_out_of_memory = old;
    sf->cur_func = func;
    if (!r)
        abort();
    js_rc(r)->ref_count--;
    return r;
}
/* where the frame of f has the JSVarRef of its slot s */
static int32_t jit_vref_at(JFunc *f, int s)
{
    RVFunc *rf = f->rf;
    JSFunctionBytecode *b = rf->b;
    int a = s - f->lo - 1;
    if (a >= rf->arg_count)
        a = b->arg_count + s - (f->lo + rf->fofs) - rf->xvars + rf->var_count;
    return RV_HDR * 16 + (int)sizeof(JSStackFrame) + b->vardefs[a].var_ref_idx * (int)sizeof(JSVarRef *);
}

/* the function h is made in the register obj */
static void jit_vfunc_new(Jit *j, int h, int obj)
{
    const JClosure *q = jit_vclosure(j, h);
    JSFunctionBytecode *b = JS_VALUE_GET_PTR(q->f);
    int i, s, t;
    int32_t refs = sizeof(JSFuncObject) + q->sh->prop_size * (int)sizeof(JSProperty), at;
    int32_t cell = refs + b->closure_var_count * (int)sizeof(JSVarRef *);
    uint32_t some, done = 0;
    JSVarRef *vr;
    JFunc *g;

    ((JClosure *)q)->made++;
    some = jit_closure_block(j, q, obj);
    if (some) {
        done = e_jmp(j);
        e_patch(j, some, j->p - j->buf);
    }
    jit_leaf(j, jl_vnew, -1, -1, (uintptr_t)jit_vkind_of(j, h), obj);
    if (done)
        e_patch(j, done, j->p - j->buf);
    if (!b->closure_var_count) {
        e_stim(j, 1, obj, -1, offsetof(JSObject, u.func.var_refs), 0);
        return;
    }
    e_lea(j, 1, JR_X, obj, refs);
    e_store(j, 1, JR_X, obj, offsetof(JSObject, u.func.var_refs));
    t = jit_galloc(j);
    for (i = 0; i < b->closure_var_count; i++, refs += sizeof(JSVarRef *)) {
        vr = jit_vref(j, h + 1 + i);
        if (b->closure_var[i].by_value) {
            if (vr) {
                e_ptr(j, JR_X, vr->pvalue);
                jit_copy_value(j, JR_X, 0, obj, cell);
            } else {
                jit_vfill(j, h + 1 + i, obj, cell);
            }
            e_lea(j, 1, JR_X, obj, cell);
            e_store(j, 1, JR_X, obj, cell + offsetof(JSValueCell, ref_pvalue));
            e_alui(j, 1, X_SUB, JR_X, JS_CELL_REF_OFS);
            e_store(j, 1, JR_X, obj, refs);
            cell += sizeof(JSValueCell);
            continue;
        }
        if (vr) {
            e_ptr(j, t, vr);
        } else {
            s = jit_vslot(j, h + 1 + i);
            g = jit_owner(j, s);
            at = (g->lo + g->rf->fofs - j->base) * 16;
            e_load(j, 1, t, JR_F, at + jit_vref_at(g, s));
            e_alu(j, 1, X_TEST, t, t);
            some = e_jcc(j, CC_NE);
            e_lea(j, 1, t, JR_F, at);
            jit_leaf(j, jl_vref, t, -1, (uint64_t)(int64_t)(s - g->lo - g->rf->fofs), t);
            e_patch(j, some, j->p - j->buf);
        }
        e_incm(j, t, -4);
        e_store(j, 1, t, obj, refs);
    }
}

/* ---- a new one ---- */

/* what FCLOS makes of the function f in code of rf. A kind has the same one. */
static JClosure *jit_closure_of(Jit *j, RVFunc *rf, JSValue f)
{
    JClosure *c;
    int i;
    for (i = 0; i < j->nvkind; i++) {
        c = (JClosure *)j->vkind[i].sh;
        if (j->vkind[i].type == V_FUNC && c->rf == rf && JS_VALUE_GET_PTR(c->f) == JS_VALUE_GET_PTR(f))
            return c;
    }
    c = jit_alloc(j, sizeof(*c));
    c->rf = rf;
    c->f = f;
    c->used = c->made = 0;
    jit_closure_shape(j, c, JS_VALUE_GET_PTR(f));
    return c;
}

/* FCLOS: slot d gets the function of c. J_NOT when it is to be made. */
static int jit_vfclos(Jit *j, uint32_t end, JClosure *c, int d)
{
    JSFunctionBytecode *b = JS_VALUE_GET_PTR(c->f), *up = j->f->rf->b;
    RVFunc *rf = j->f->rf;
    int from[JIT_CLOSURE_VARS], i, h, own, n = b->closure_var_count;
    JSVarRef *vr;
    JFunc *top;
#ifdef RV_CBV_CHECK
    return J_NOT;
#endif
    for (top = j->f; top->up; top = top->up)
        ;
    /* nothing is inlined otherwise. One that is made all the same each time is better made at once. */
    if (!top->hot || !c->sh || n > JIT_CLOSURE_VARS || rf->vr_heap || up->func_kind != JS_FUNC_NORMAL ||
        (c->made > 1 && c->made >= c->used))
        return J_NOT;
    own = j->func ? -1 : jit_vfunc(j, j->lo);
    for (i = 0; i < n; i++) {
        const JSClosureVar *cv = &b->closure_var[i];
        if (cv->closure_type == JS_CLOSURE_LOCAL || cv->closure_type == JS_CLOSURE_ARG) {
            if (!cv->by_value && !jit_lazy(j, j->f))
                return J_NOT;
            from[i] = cv->closure_type == JS_CLOSURE_ARG ? j->lo + 1 + cv->var_idx :
                j->base + rf->xvars - rf->var_count + cv->var_idx;
            continue;
        }
        if (own >= 0) {
            from[i] = own + 1 + cv->var_idx;
            vr = jit_vref(j, from[i]);
            if (vr ? cv->by_value != up->closure_var[cv->var_idx].by_value :
                !cv->by_value && jit_vslot(j, from[i]) < 0)
                return J_NOT;
            continue;
        }
        if (!j->func || cv->by_value != up->closure_var[cv->var_idx].by_value ||
            !j->func->u.func.var_refs[cv->var_idx] || !jit_fun(j))
            return J_NOT;
        from[i] = -1;
    }
    h = jit_vnew(j, (JVKind){ .type = V_FUNC, .n = n, .sh = (JSShape *)c }, n);
    if (h < 0)
        return J_NOT;
    c->used++;
    for (i = 0; i < n; i++) {
        const JSClosureVar *cv = &b->closure_var[i];
        JV *v = &j->v[h + 1 + i];
        int s = from[i];
        if (s < 0) {
            *v = (JV){ .type = T_CATCH, .kind = K_IMM, .flags = JF_DIRTY,
                       .x = jit_low(j->func->u.func.var_refs[cv->var_idx]) };
            continue;
        }
        if (s >= JIT_SLOTS && j->v[s].kind == K_IMM && j->v[s].type == T_CATCH) {
            if (jit_vref(j, s) || !cv->by_value) {
                *v = j->v[s];
                continue;
            }
            s = jit_vslot(j, s);
        }
        if (cv->by_value)
            jit_vput(j, h + 1 + i, s);
        else
            *v = (JV){ .type = T_CATCH, .kind = K_IMM, .flags = JF_DIRTY, .x = s };
    }
    j->change++;
    jit_vset(j, d, h);
    return end;
}

/* ---- calls ---- */

/* whether a slot of the window of a method call has something that is not made */
static BOOL jit_vwindow(Jit *j, int w, int argc)
{
    int i;
    for (i = -1; i <= argc && j->nv > 1; i++) {
        if (jit_vof(j, w + j->base + i) >= 0)
            return TRUE;
    }
    return FALSE;
}

/* a call of the function that slot fi has, which is not made: into this code, or it is made for the call */
static int jit_vcall(Jit *j, uint32_t end, int w, int argc, int this, BOOL drop)
{
    int fi = w + j->base, lo = fi - (this != 0), n = argc, c;
    JSFunctionBytecode *b = JS_VALUE_GET_PTR(jit_vclosure(j, jit_vfunc(j, fi))->f);
    RVFunc *rf = b->rv;
    JFunc *f = NULL;
    if (rf == RV_UNCONVERTED)
        rf = rv_convert(j->ctx, b);
    if (rf->arg_count >= 0 && rf->realm == j->ctx && !jit_big(rf) && !jit_cool_here(j, rf)) {
        if (n > rf->arg_count && !rf->args)
            n = rf->arg_count;
        f = jit_inlined(j, end, fi, rf, drop ? -1 : lo, n, FALSE);
    }
    if (!f) {
        jit_vreal(j, fi);
        return J_LATER;
    }
    jit_low_end(j);
    for (; argc > n; argc--)
        jit_consume(j, fi + argc);
    if (jit_inline_room(j, f)) {
        c = jit_cold(j, C_CALL);
        j->cold[c].end = end;
        j->cold[c].w = (w & 0xff) | argc << 8 | (this != 0) << 16 | drop << 17;
        j->cold[c].d = lo;
        j->cold[c].argc = -1;
        jit_inline_check(j, fi, c);
    }
    jit_push(j, f, argc, NULL, FALSE, this ? fi - 1 : -1, FALSE);
    return 0;
}

/* ---- closure variables in the code of one ---- */

/* The local in slot s, of this frame or one below it, gets the operand v. What has it, or its reference, gets its own
   first. */
static int jit_vwrite(Jit *j, uint32_t end, int s, const JOp *v, BOOL keep)
{
    int i;
    j->pin = j->xpin = 0;
    jit_low_end(j);
    for (i = 0; i < j->total; i++) {
        if (j->v[i].kind == K_ALIAS && (int)j->v[i].x == s)
            jit_own_copy(j, i, FALSE);
        else if (i > s && (j->v[i].flags & JF_LENT) && !(j->v[i].flags & JF_FUN))
            jit_unlend1(j, i);
        j->pin = j->xpin = 0;
    }
    if (v->k)
        return jit_const(j, end, s, v->kx);
    if (IS_TEMP(v->i) && !keep)
        return jit_move(j, end, s, v->i);
    return jit_copy(j, end, s, v->i);
}

/* An instruction with a closure variable in the code of a function that is not made, or that was made only after it
   was called. J_NOT for what jit_op does. */
static int jit_vvar(Jit *j, uint32_t pc)
{
    const uint8_t *ip = j->f->ops + pc + 1;
    int op = ip[-1], h, f, s, n, d;
    uint8_t ip3[3] = { 0, ip[0], ip[1] };
    JOp a, b;
    switch (op) {
    case RV_GETVR: case RV_GETVRL: case RV_GETVRC: case RV_GETVAR: case RV_GETVARU: case RV_PUTVAR: case RV_PUTVARI:
    case RV_PUTVR: case RV_SETVR: case RV_SETVRK: case RV_PUTVRC:
        n = get_u16(ip + 1);
        break;
    case RV_ADDVR: case RV_ADDVRC:
        n = get_u16(ip + 2);
        break;
    default:
        return J_NOT;
    }
    h = jit_vfunc(j, j->lo);
    if (h < 0)
        return J_LATER;
    f = h + 1 + n;
    if (jit_vref(j, f))
        return J_NOT;
    s = jit_vslot(j, f);
    d = (int8_t)ip[0] + j->base;
    if (op == RV_GETVRC || op == RV_PUTVRC || op == RV_ADDVR || op == RV_ADDVRC) {
        /* a local that is not initialized has no type */
        n = jit_need(j, s >= 0 ? s : f);
        if (n < 0)
            return J_LATER;
        if (n == T_UNK)
            goto real;
    }
    if (op == RV_GETVR || op == RV_GETVRL || op == RV_GETVRC)
        return s >= 0 ? jit_copy(j, pc + 4, d, s) : jit_vread(j, pc + 4, d, -1, f, FALSE);
    if (s < 0 || op == RV_GETVAR || op == RV_GETVARU || op == RV_PUTVAR || op == RV_PUTVARI)
        goto real;
    if (op != RV_ADDVR && op != RV_ADDVRC) {
        a = op == RV_SETVRK ? jopk(j, ip[0]) : jop(j, (int8_t)ip[0]);
        if (!jop_need(j, &a))
            return J_LATER;
        return jit_vwrite(j, pc + 4, s, &a, op == RV_SETVR);
    }
    a = jop(j, (int8_t)ip[0]);
    b = jop(j, (int8_t)ip[1]);
    if (!jop_need(j, &a) || !jop_need(j, &b))
        return J_LATER;
    d = IS_TEMP(a.i) ? a.i : b.i;
    if (!T_IS_NUM(a.t) || !T_IS_NUM(b.t) || !T_IS_NUM(n) || !IS_TEMP(d) || j->depth >= 2)
        goto real;
    ip3[0] = SLOT(d);
    n = jit_arith(j, pc + 5, ip3, OP_add, 0);
    if (n < 0)
        return n;
    a = jop(j, SLOT(d));
    return jit_vwrite(j, pc + 5, s, &a, FALSE);
 real:
    jit_vmake(j, h);
    return J_LATER;
}

/* ---- leaving the code ---- */

static JSValue jit_vbuild(Jit *j, JSValue *F, int h, JSValue *made, int *n);
/* the value of the field f, with a reference */
static JSValue jit_vvalue(Jit *j, JSValue *F, int f, JSValue *made, int *n)
{
    const JV *v = &j->v[f];
    JSValue r;
    if (v->kind == K_VIRT)
        return JS_DupValueRT(j->rt, jit_vbuild(j, F, v->x, made, n));
    r = jit_actual(j, F, f);
    return v->flags & JF_OWED ? JS_DupValueRT(j->rt, r) : r;
}
/* the closure variables of the function p, which jit_vbuild makes of h. The frames have their closure state. */
static void jit_vbuild_vars(Jit *j, JSValue *F, int h, JSObject *p, JSValue *made, int *n)
{
    JSFunctionBytecode *b = p->u.func.function_bytecode;
    JSVarRef **refs, *vr;
    JSValueCell *c;
    JFunc *g;
    int i, s;
    if (!b->closure_var_count) {
        p->u.func.var_refs = NULL;
        return;
    }
    refs = p->u.func.var_refs = (JSVarRef **)(p->prop + p->shape->prop_size);
    c = js_value_cells(b, refs);
    for (i = 0; i < b->closure_var_count; i++) {
        vr = jit_vref(j, h + 1 + i);
        if (b->closure_var[i].by_value) {
            c->value = vr ? JS_DupValueRT(j->rt, *vr->pvalue) : jit_vvalue(j, F, h + 1 + i, made, n);
            c->ref_pvalue = &c->value;
            refs[i] = js_value_cell_ref(c++);
            continue;
        }
        if (!vr) {
            s = jit_vslot(j, h + 1 + i);
            g = jit_owner(j, s);
            vr = jl_vref(F + g->lo + g->rf->fofs - j->base, s - g->lo - g->rf->fofs, j->ctx);
        }
        js_rc(vr)->ref_count++;
        refs[i] = vr;
    }
}
