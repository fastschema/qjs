/* Generators in machine code. Included by regvm-jit-ops.h.

   A step of for...of over a generator, and a call of its next(), enter the frame of the generator above
   the one of the caller, as a call does, in place of a run of its own. The frame has RV_DST_GEN in its
   dst, and three slots below its function:

     W[-3]  the JSGeneratorData and its JSAsyncFunctionState, two pointers
     W[-2]  the generator
     W[-1]  the function next that was called, or undefined for a step of for...of

   For a step of for...of the caller has the generator in its iterator slot, and W[-2] has no reference.
   For a call W[-2] and W[-1] have the references of the window of the caller. For a yield* the caller
   keeps them (RV_DST_KEPT).

   A yield returns to the caller: the frame is in the heap again then, and RV_DST_YIELDED is set when the
   value is one of a yield. That is all for a for...of. At any other return rv_gen_end does the rest: the
   end of the generator, the object of a yield*, the result object of next(). The loop knows such frames
   too: RV_SUSP, the return, which always calls rv_gen_end, and the unwinding (rv_gen_thrown).

   Where the kind of generator and its place are known, jit_gen_go makes the frame, and the code after the
   yield follows at once. Else jh_gen_begin does it in C. */

#define RV_GEN_BELOW 3

static JSValue js_generator_next(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv,
                                 BOOL *pdone, int magic);
static const uint8_t *rv_gen_enter(JSContext *ctx, JSAsyncFunctionState *s, JSValue *F, int x);
static void rv_gen_suspend(JSContext *ctx, JSAsyncFunctionState *s, JSValue *F, int n, const uint8_t *pc);
static JSValue *rv_frame_end(JSValue *F);

static BOOL jit_is_gen_next(JSValueConst f)
{
    JSObject *p;
    if (JS_VALUE_GET_TAG(f) != JS_TAG_OBJECT)
        return FALSE;
    p = JS_VALUE_GET_OBJ(f);
    return p->class_id == JS_CLASS_C_FUNCTION && p->u.cfunc.cproto == JS_CFUNC_iterator_next &&
        p->u.cfunc.c_function.iterator_next == js_generator_next && !p->u.cfunc.magic;
}

/* The frame of the generator gen above F, which goes on at pc with the result in dst. Returns the machine
   code for it, or 0 when the function in C must do it: nothing has changed then. When it is not 0, arg is
   taken, and so are gen and next when next is not undefined. */
static uint64_t jh_gen_begin(JSContext *ctx, JSValue *F, const uint8_t *pc, JSValueConst gen, JSValue next,
                             JSValue arg, int dst)
{
    JSRuntime *rt = ctx->rt;
    JSObject *p = JS_VALUE_GET_OBJ(gen);
    JSGeneratorData *s;
    JSAsyncFunctionState *st;
    JSStackFrame *hs;
    JSValue *W = rt->rv_top + RV_GEN_BELOW, *Fn;
    const uint8_t *to;
    JSGeneratorStateEnum state;
    RVHeader *h;
    RVFunc *rf;
    uint32_t at;
    int n;

    if (p->class_id != JS_CLASS_GENERATOR || !(s = p->u.generator_data) ||
        s->state > JS_GENERATOR_STATE_SUSPENDED_YIELD_STAR)
        return 0;
    st = s->func_state;
    hs = &st->frame;
    rf = JS_VALUE_GET_OBJ(hs->cur_func)->u.func.function_bytecode->rv;
    if (rf == RV_UNCONVERTED || rf->arg_count < 0 || rf->realm != ctx || rf->vr_heap || jit_big(rf) ||
        hs->cur_pc == rf->b->byte_code_buf || (uint8_t *)W + rf->room_b > (uint8_t *)rt->rv_end ||
        rt->call_depth >= rt->max_call_depth || rt->interrupt_flag || js_uncatchable_pending(rt))
        return 0;
    state = s->state;
    if (state != JS_GENERATOR_STATE_SUSPENDED_START) {
        /* as js_generator_next */
        hs->cur_sp[-1] = arg;
        hs->cur_sp[0] = JS_NewInt32(ctx, 0);
        hs->cur_sp++;
    }
    st->throw_flag = FALSE;
    n = hs->cur_sp - (hs->var_buf + rf->var_count);
    Fn = W + rf->fofs;
    to = rv_gen_enter(ctx, st, Fn, 0);
    h = (RVHeader *)Fn;
    h->caller = F;
    h->retpc = pc;
    h->dst = (uint16_t)dst | RV_DST_GEN;
    s->state = JS_GENERATOR_STATE_EXECUTING;
    rt->jit->F = Fn;
    at = jit_entry(rt->jit, Fn, to - rf->code);
    if (unlikely(!at)) {
        rv_gen_suspend(ctx, st, Fn, n, to);
        if (state != JS_GENERATOR_STATE_SUSPENDED_START)
            *--hs->cur_sp = JS_UNDEFINED, hs->cur_sp[-1] = JS_UNDEFINED;
        s->state = state;
        return 0;
    }
    if (state == JS_GENERATOR_STATE_SUSPENDED_START)
        JS_FreeValue(ctx, arg);
    ((void **)&W[-3])[0] = s;
    ((void **)&W[-3])[1] = st;
    W[-2] = (JSValue)gen;
    W[-1] = next;
    rt->call_depth++;
    return (uintptr_t)JIT_AT(rt->jit, at);
}

/* the suspension of such a frame by the SUSP with the operands at ip. The value is in Jit.ret. */
static void jl_gen_yield(JSValue *F, const uint8_t *ip, JSContext *ctx)
{
    RVHeader *h = (RVHeader *)F;
    JSValue *W = F - h->rf->fofs, *sp;
    JSGeneratorData *s = JS_VALUE_GET_OBJ(W[-2])->u.generator_data;
    rv_gen_suspend(ctx, s->func_state, F, ip[1], ip + 2);
    sp = s->func_state->frame.cur_sp;
    ctx->rt->jit->ret = sp[-1];
    sp[-1] = JS_UNDEFINED;
    if (ip[0] == FUNC_RET_YIELD_STAR) {
        s->state = JS_GENERATOR_STATE_SUSPENDED_YIELD_STAR;
        return;
    }
    s->state = JS_GENERATOR_STATE_SUSPENDED_YIELD;
    h->dst |= RV_DST_YIELDED;
}

/* the function of the generator s is done, as rv_gen_resume and js_generator_next end it */
static void rv_gen_over(JSContext *ctx, JSGeneratorData *s)
{
    JSAsyncFunctionState *st = s->func_state;
    JSStackFrame *hs = &st->frame;
    RVFunc *rf = JS_VALUE_GET_OBJ(hs->cur_func)->u.func.function_bytecode->rv;
    int i;
    st->is_completed = TRUE;
    for (i = rf->arg_count; i < hs->arg_count; i++)
        JS_FreeValue(ctx, hs->arg_buf[i]);
    JS_FreeValue(ctx, hs->cur_func);
    JS_FreeValue(ctx, st->this_val);
    s->state = JS_GENERATOR_STATE_SUSPENDED_YIELD;
    free_generator_stack_rt(ctx->rt, s);
}

/* the iterator of the W_FOR_OF_NEXT that ends at pc, which has its value in slot d of F, is done */
static void rv_gen_no_iter(JSContext *ctx, JSValue *F, const uint8_t *pc, int d)
{
    JSValue v = F[d - 3 - pc[-1]];
    F[d - 3 - pc[-1]] = JS_UNDEFINED;
    JS_FreeValue(ctx, v);
}

/* the frame with the header h returned the value in Jit.ret, and its slots are free: what the caller gets.
   0 for an exception, which is one of the caller. */
static uint64_t rv_gen_end(JSContext *ctx, RVHeader *h)
{
    JSRuntime *rt = ctx->rt;
    JSStackFrame *sf = rt->current_stack_frame;
    JSValue *F = h->caller, *W = (JSValue *)h - h->rf->fofs, gen = W[-2], next = W[-1];
    JSValue v = rt->jit->ret, r = JS_UNDEFINED;
    const uint8_t *pc = h->retpc;
    JSGeneratorData *s = JS_VALUE_GET_OBJ(gen)->u.generator_data;
    int dst = RV_DST_SLOT(h->dst);
    BOOL done = FALSE, star = FALSE, kept = (h->dst & RV_DST_KEPT) != 0;

    sf->cur_pc = pc;
    sf->cur_sp = F;
    rt->rv_top = rv_frame_end(F);
    if (s->func_state->frame.cur_sp) {
        star = !(h->dst & RV_DST_YIELDED);
    } else {
        rv_gen_over(ctx, s);
        done = TRUE;
    }
    if (!JS_IsUndefined(next)) {
        if (!star && dst != RV_DST_DROP)
            v = js_create_iterator_result(ctx, v, done);
        if (!kept) {
            JS_FreeValue(ctx, next);
            JS_FreeValue(ctx, gen);
        }
        if (JS_IsException(v))
            return 0;
        if (dst == RV_DST_DROP)
            JS_FreeValue(ctx, v);
        else
            F[dst] = v;
        return 1;
    }
    if (star) {
        /* as JS_IteratorNext */
        r = JS_GetProperty(ctx, v, JS_ATOM_done);
        if (!JS_IsException(r)) {
            done = JS_ToBoolFree(ctx, r);
            r = done ? JS_UNDEFINED : JS_GetProperty(ctx, v, JS_ATOM_value);
        }
        JS_FreeValue(ctx, v);
    } else if (done) {
        JS_FreeValue(ctx, v);
    } else {
        r = v;
    }
    if (done || JS_IsException(r))
        rv_gen_no_iter(ctx, F, pc, dst);
    if (JS_IsException(r))
        return 0;
    F[dst] = r;
    F[dst + 1] = JS_NewBool(ctx, done);
    return 1;
}

/* an exception left the frame with the header h, whose slots are free */
static void rv_gen_thrown(JSContext *ctx, RVHeader *h)
{
    JSValue *W = (JSValue *)h - h->rf->fofs, gen = W[-2], next = W[-1];
    rv_gen_over(ctx, JS_VALUE_GET_OBJ(gen)->u.generator_data);
    if (JS_IsUndefined(next)) {
        rv_gen_no_iter(ctx, h->caller, h->retpc, RV_DST_SLOT(h->dst));
        return;
    }
    if (h->dst & RV_DST_KEPT)
        return;
    JS_FreeValue(ctx, next);
    JS_FreeValue(ctx, gen);
}

/* The frame F of a generator is in the next() of a yield* over another one, which has yielded: so this one
   yields the same value, in the SUSP with the operands at ip. The object that next() would have given is
   one that nothing else sees. */
static void jl_gen_star(JSValue *F, const uint8_t *ip, JSContext *ctx)
{
    RVHeader *h = (RVHeader *)F;
    JSGeneratorData *s = ((JSGeneratorData **)(F - h->rf->fofs - 3))[0];
    rv_gen_suspend(ctx, s->func_state, F, ip[1], ip + 2);
    s->func_state->frame.cur_sp[-1] = JS_UNDEFINED;
    s->state = JS_GENERATOR_STATE_SUSPENDED_YIELD_STAR;
    h->dst |= RV_DST_YIELDED;
}

/* the W_FOR_OF_NEXT that ends at pc */
static uint64_t jh_gen_step(JSContext *ctx, JSValue *F, const uint8_t *pc)
{
    JSValue *sp = F + (int8_t)pc[-2], *it = sp - 3 - pc[-1];
    uint64_t to;
    if (JS_VALUE_GET_TAG(it[0]) == JS_TAG_OBJECT && jit_is_gen_next(it[1]) &&
        (to = jh_gen_begin(ctx, F, pc, it[0], JS_UNDEFINED, JS_UNDEFINED, sp - F))) {
        return to;
    }
    return rv_w_for_of_next(ctx, F, pc - 2) ? 0 : 1;
}

/* a call of the next of generators with one argument at most, what as for jh_call */
static uint64_t jh_gen_next(JSContext *ctx, JSValue *F, const uint8_t *pc, int what)
{
    JSValue *W = F + (int8_t)what;
    uint64_t to;
    if (JS_VALUE_GET_TAG(W[-1]) == JS_TAG_OBJECT && jit_is_gen_next(W[0]) &&
        (to = jh_gen_begin(ctx, F, pc, W[-1], W[0], what >> 8 & 0xff ? W[1] : JS_UNDEFINED,
                           what >> 17 & 1 ? RV_DST_DROP : (int8_t)what - 1)))
        return to;
    return jh_call(ctx, F, pc, what);
}

/* fn(ctx, F, end, what) gives the code of the frame of a generator. Everything is in the frame. What goes
   on after this is for a result that is in the frame, and ret, when it is not negative, for the value of a
   yield in JR_X and JR_TAG. */
static void jit_gen_call(Jit *j, const void *fn, uint32_t end, int what, int ret)
{
    uint8_t *at;
    uint32_t over;
    int c;
    JSite s = { .argc = -1 };
#ifdef JIT_STATS
    jit_count(j, j->helped);
#endif
    jit_sync(j, end);
    e_movp(j, JR_A0, j->ctx);
    e_mov(j, 1, JR_A1, JR_F);
    e_ptr(j, JR_A2, j->f->rf->code + end);
    e_movi(j, JR_A3, (uint32_t)what);
    jit_help_call(j, fn);
    e_alu(j, 1, X_TEST, JR_X, JR_X);
    c = jit_cold(j, C_EXC);
    j->cold[c].end = end;
    jit_jcc(j, CC_E, c);
    e_alui(j, 1, X_CMP, JR_X, 1);
    over = e_jcc(j, CC_E);
    jit_virt(j, TRUE, TRUE);
    jit_site_slots(j, &s, j->f, j->total);
    e_site(j, jit_site_new(j, s) + JSITE_DONE);
    e_mov(j, 1, JR_Y, JR_X);
    e_movp(j, JR_X, &j->F);
    e_load(j, 1, JR_F, JR_X, 0);
    e_call_y(j);
    e_site_gone(j);
    jit_virt_gone(j);
    if (ret >= 0) {
        e_testm(j, JR_F, offsetof(RVHeader, dst), RV_DST_YIELDED);
        at = e_jcc8(j, CC_E);
        e_load(j, 1, JR_F, JR_F, offsetof(RVHeader, caller));
        jit_jmp(j, ret);
        e_here8(j, at);
    }
    e_movp(j, JR_Y, &j->ret);
    e_store(j, 1, JR_X, JR_Y, 0);
    e_store(j, 1, JR_TAG, JR_Y, 8);
    e_mov(j, 1, JR_A1, JR_F);
    e_load(j, 1, JR_F, JR_F, offsetof(RVHeader, caller));
    e_movp(j, JR_A0, j->ctx);
    jit_help_call(j, rv_gen_end);
    e_alu(j, 1, X_TEST, JR_X, JR_X);
    c = jit_cold(j, C_EXC);
    j->cold[c].end = end;
    jit_jcc(j, CC_E, c);
    e_patch(j, over, j->p - j->buf);
}

/* the state of the caller when a step is done: the value comes to slot d, and slot d + 1 says that there
   is one */
static int jit_gen_point(Jit *j, uint32_t end, int d)
{
    JV old[2] = { j->v[d], j->v[d + 1] };
    int ret, i;
    JSnap *s;
    memset(&j->v[d], 0, 2 * sizeof(JV));
    j->v[d + 1].type = T_BOOL;
    ret = jit_return_point(j, end, d + 2, d, FALSE);
    j->v[d] = old[0];
    j->v[d + 1] = old[1];
    s = j->cold[ret].s;
    for (i = 0; i < s->n; i++) {
        if (s->e[i].slot == d + 1)
            s->e[i] = (JV){ .type = T_BOOL, .kind = K_IMM, .flags = JF_DIRTY, .slot = d + 1 };
    }
    return ret;
}

/* after something that can run any code, with nothing known of the temps: a jump for it */
static int jit_gen_after(Jit *j, uint32_t end)
{
    JV v[countof(j->v)];
    int i, c;
    memcpy(v, j->v, sizeof(v));
    for (i = j->base + RV_HDR; i < j->total; i++)
        memset(&j->v[i], 0, sizeof(JV));
    jit_forget(j);
    c = jit_cold(j, S_NEXT);
    j->cold[c].pc = end;
    memcpy(j->v, v, sizeof(v));
    j->change++;
    return c;
}

/* a value of a frame in the heap, at disp from the register base, for slot to of the frame above */
typedef struct JGenSlot { int to, base, disp, t; const JSValue *v; } JGenSlot;
#define JIT_GEN_SLOTS 24

/* The frame of the generator in slot gi, p now, as jh_gen_begin makes it, and its code goes on here. next:
   the slot of the function that was called, or -1 for a step of for...of. arg: the slot of its argument or
   -1. star: for a yield*, the pc of the SUSP after it, or 0. Returns the pc where the generator goes on, or
   -1 when this is not for it: everything is in the frame then, and nothing else is done. */
static int jit_gen_go(Jit *j, uint32_t end, int gi, JSObject *p, int next, int arg, int d, int dst,
                      uint32_t star)
{
    JSGeneratorData *s = p->u.generator_data;
    JSAsyncFunctionState *st;
    JSStackFrame *hs;
    RVFunc *rf, *rf1 = j->f->rf;
    JFunc *f2;
    JGenSlot m[JIT_GEN_SLOTS];
    JV v[JIT_GEN_SLOTS];
    JV fv, sent = { .type = T_UNDEF, .kind = K_IMM, .flags = JF_DIRTY };
    JSObject *func;
    int n, k = 0, i, to, g, sr, tr, vr = -1, w = rf1->fsize + RV_GEN_BELOW, hb, ret = -1, exc, after, ng = 0;
    uint32_t at, pin;
    BOOL start;

    if (!s || s->state > JS_GENERATOR_STATE_SUSPENDED_YIELD_STAR || j->depth >= jit_guesses(j) - 1)
        goto no;
    start = s->state == JS_GENERATOR_STATE_SUSPENDED_START;
    st = s->func_state;
    hs = &st->frame;
    func = JS_VALUE_GET_OBJ(hs->cur_func);
    rf = func->u.func.function_bytecode->rv;
    if (rf == RV_UNCONVERTED || rf->arg_count < 0 || rf->realm != j->ctx || rf->var_ref_count || rf->args ||
        jit_big(rf) || hs->cur_pc == rf->b->byte_code_buf || (start && arg >= 0) || j->f->up ||
        !(f2 = jit_func_of(j, rf)))
        goto no;
    n = hs->cur_sp - (hs->var_buf + rf->var_count);
    if (rf->arg_count + 1 + rf->var_count + n > JIT_GEN_SLOTS) {
    no:
        jit_flush(j);
        jit_noregs(j);
        return -1;
    }
    to = hs->cur_pc - rf->code;
    dst = (uint16_t)dst | RV_DST_GEN | (star ? RV_DST_KEPT : 0);
    hb = (w + rf->fofs) * 16;

    /* which generator it is, and that there is room */
    g = jit_g(j, gi);
    e_cmp16(j, g, offsetof(JSObject, class_id), JS_CLASS_GENERATOR);
    jit_jcc(j, CC_NE, jit_fail(j));
    sr = jit_galloc(j);
    e_load(j, 1, sr, g, offsetof(JSObject, u.generator_data));
    e_alu(j, 1, X_TEST, sr, sr);
    jit_jcc(j, CC_E, jit_fail(j));
    e_alumi(j, 0, X_CMP, sr, -1, offsetof(JSGeneratorData, state), s->state);
    jit_jcc(j, CC_NE, jit_fail(j));
    tr = jit_galloc(j);
    e_load(j, 1, tr, sr, offsetof(JSGeneratorData, func_state));
    e_ptr(j, JR_X, hs->cur_pc);
    e_cmpm(j, 1, JR_X, tr, offsetof(JSAsyncFunctionState, frame.cur_pc));
    jit_jcc(j, CC_NE, jit_fail(j));
    j->change++; /* a jit_fail of its own, which has place for the jumps of jit_room */
    jit_room(j, j->base + w, 0, rf, jit_fail(j));

    /* the values, by the types they have now */
    for (i = 0; i < rf->arg_count; i++)
        m[k++] = (JGenSlot){ 1 + i, tr, sizeof(*st) + i * 16, 0, &hs->arg_buf[i] };
    m[k++] = (JGenSlot){ 1 + rf->arg_count, tr, offsetof(JSAsyncFunctionState, this_val), 0, &st->this_val };
    if (rf->var_count + n - !start > 0) {
        vr = jit_galloc(j);
        e_load(j, 1, vr, tr, offsetof(JSAsyncFunctionState, frame.var_buf));
    }
    for (i = 0; i < rf->var_count; i++)
        m[k++] = (JGenSlot){ rf->fofs - rf->var_count + i, vr, i * 16, 0, &hs->var_buf[i] };
    for (i = 0; i < n - !start; i++)
        m[k++] = (JGenSlot){ rf->fofs + rf->temp0 + i, vr, (rf->var_count + i) * 16, 0,
                             &hs->var_buf[rf->var_count + i] };
    for (i = 0; i < k; i++) {
        m[i].t = j->depth < 2 ? jt_of(*m[i].v) : T_UNK;
        if (m[i].t == T_UNK)
            continue;
        e_alumi(j, 0, X_CMP, m[i].base, -1, m[i].disp + 8, jt_tag[m[i].t]);
        jit_jcc(j, CC_NE, jit_fail(j));
    }

    /* It runs. Not before this: CALLML puts the generator under its window again after a check that fails,
       so nothing may have a reference there yet. */
    pin = 1u << g | 1u << sr | 1u << tr | (vr >= 0 ? 1u << vr : 0);
    jit_flush(j);
    jit_noregs(j);
    j->pin = pin;
    exc = jit_cold(j, C_EXC);
    j->cold[exc].end = end;
    after = jit_gen_after(j, end);
    if (next < 0)
        ret = jit_gen_point(j, end, d);
    e_stim(j, 0, sr, -1, offsetof(JSGeneratorData, state), JS_GENERATOR_STATE_EXECUTING);
    e_stim(j, 0, tr, -1, offsetof(JSAsyncFunctionState, throw_flag), FALSE);
    e_stim(j, 1, tr, -1, offsetof(JSAsyncFunctionState, frame.cur_sp), 0);
    e_store(j, 1, sr, JR_F, (w - 3) * 16);
    e_store(j, 1, tr, JR_F, (w - 3) * 16 + 8);
    e_store(j, 1, g, JR_F, (w - 2) * 16);
    e_stim(j, 1, JR_F, -1, (w - 2) * 16 + 8, JS_TAG_OBJECT);
    if (next >= 0) {
        e_load(j, 1, JR_X, JR_F, HOME(next));
        e_store(j, 1, JR_X, JR_F, (w - 1) * 16);
    }
    e_stim(j, 1, JR_F, -1, (w - 1) * 16 + 8, next >= 0 ? JS_TAG_OBJECT : JS_TAG_UNDEFINED);
    e_ptr(j, JR_X, rf);
    e_store(j, 1, JR_X, JR_F, hb + offsetof(RVHeader, rf));
    e_stim(j, 0, JR_F, -1, hb + offsetof(RVHeader, dst), dst);
    if (arg >= 0) {
        int at1 = (w + rf->fofs + rf->temp0 + n - 1) * 16;
        sent = (JV){ .type = j->v[arg].type };
        e_load(j, 1, JR_X, JR_F, HOME(arg));
        e_load(j, 1, JR_Y, JR_F, HOME(arg) + 8);
        e_store(j, 1, JR_X, JR_F, at1);
        e_store(j, 1, JR_Y, JR_F, at1 + 8);
    }
    /* the function and this belong to the frame in the heap as long as this runs */
    fv = (JV){ .type = T_OBJ, .kind = K_REG, .flags = JF_DIRTY | JF_LENT, .reg = jit_galloc(j) };
    e_load(j, 1, fv.reg, tr, offsetof(JSAsyncFunctionState, frame.cur_func));
    for (i = 0; i < k; i++) {
        int t = m[i].t, lent = m[i].to == 1 + rf->arg_count ? JF_LENT : 0;
        v[i] = (JV){ .type = t, .flags = lent };
        if (t == T_NULL || t == T_UNDEF) {
            v[i].kind = K_IMM;
            v[i].flags = JF_DIRTY;
        } else if (t == T_F64 && i < 10) {
            v[i].kind = K_REG;
            v[i].flags = JF_DIRTY;
            v[i].reg = jit_xalloc(j);
            e_movsd_load(j, v[i].reg, m[i].base, -1, m[i].disp);
        } else if (t != T_UNK && t != T_F64 && ng < 4) {
            ng++;
            v[i].kind = K_REG;
            v[i].flags |= JF_DIRTY;
            v[i].reg = jit_galloc(j);
            e_load(j, t >= T_OBJ, v[i].reg, m[i].base, m[i].disp);
        } else {
            e_load(j, 1, JR_X, m[i].base, m[i].disp);
            e_load(j, 1, JR_Y, m[i].base, m[i].disp + 8);
            e_store(j, 1, JR_X, JR_F, (w + m[i].to) * 16);
            e_store(j, 1, JR_Y, JR_F, (w + m[i].to) * 16 + 8);
        }
    }
    e_site(j, jit_site_new(j, (JSite){ .rf = rf, .retpc = rf1->code + end, .hb = hb,
                                       .dst = dst, .argc = -1, .lent = jit_lent(j, j->lo, j->total) }));
    e_alui(j, 1, X_ADD, JR_F, hb);
    at = e_call_over(j);
    e_site_gone(j);
    if (next < 0) {
        uint8_t *other;
        e_testm(j, JR_F, offsetof(RVHeader, dst), RV_DST_YIELDED);
        other = e_jcc8(j, CC_E);
        e_alui(j, 1, X_SUB, JR_F, hb);
        jit_jmp(j, ret);
        e_here8(j, other);
    }
    e_movp(j, JR_Y, &j->ret);
    e_store(j, 1, JR_X, JR_Y, 0);
    e_store(j, 1, JR_TAG, JR_Y, 8);
    if (star) {
        /* this frame yields it too, when it has a caller in this run */
        uint32_t no, no1;
        JV v1[countof(j->v)];
        e_testm(j, JR_F, offsetof(RVHeader, dst), RV_DST_YIELDED);
        no = e_jcc(j, CC_E);
        e_testm(j, JR_F, offsetof(RVHeader, dst) - hb, RV_DST_GEN);
        no1 = e_jcc(j, CC_E);
        e_alui(j, 1, X_SUB, JR_F, hb);
        memcpy(v1, j->v, sizeof(v1));
        jit_unlend(j);
        memcpy(j->v, v1, sizeof(v1));
        jit_leaf(j, jl_gen_star, JR_F, -1, (uintptr_t)rf1->code + star + 1, -1);
        e_movp(j, JR_Y, &j->ret);
        e_load(j, 1, JR_X, JR_Y, 0);
        e_load(j, 1, JR_TAG, JR_Y, 8);
        e_ret(j);
        e_patch(j, no, j->p - j->buf);
        e_patch(j, no1, j->p - j->buf);
    }
    e_mov(j, 1, JR_A1, JR_F);
    e_alui(j, 1, X_SUB, JR_F, hb);
    e_store(j, 1, JR_F, JR_A1, offsetof(RVHeader, caller));
    e_ptr(j, JR_X, rf1->code + end);
    e_store(j, 1, JR_X, JR_A1, offsetof(RVHeader, retpc));
    e_movp(j, JR_A0, j->ctx);
    jit_help_call(j, rv_gen_end);
    e_alu(j, 1, X_TEST, JR_X, JR_X);
    jit_jcc(j, CC_E, exc);
    jit_jmp(j, after);
    e_called(j, at);

    /* as jit_enter */
    jit_func(j, f2);
    j->func = j->funcs_of[0] = func;
    j->frame = NULL;
    memset(j->v, 0, sizeof(JV) * j->total);
    /* the room for virtual objects was checked for the other frame */
    memset(j->v + JIT_SLOTS, 0, sizeof(JV) * JIT_VSLOTS);
    j->nv = 0;
    memset(j->kstr, 0, sizeof(j->kstr));
    memset(j->hinted, 0, sizeof(j->hinted));
    memset(j->gmap, 0, sizeof(j->gmap));
    memset(j->xmap, 0, sizeof(j->xmap));
    jit_no_facts(j);
    jit_set_epoch(j, FALSE);
    j->v[0] = fv;
    j->hint[0] = hs->cur_func;
    j->hinted[0] = 1;
    for (i = 0; i < k; i++) {
        j->v[m[i].to] = v[i];
        j->hint[m[i].to] = *m[i].v;
        j->hinted[m[i].to] = 1;
    }
    if (!start) {
        i = rf->fofs + rf->temp0 + n - 1;
        j->v[i] = sent;
        j->v[i + 1] = (JV){ .type = T_INT, .kind = K_IMM, .flags = JF_DIRTY };
        if (arg < 0)
            j->hint[i] = JS_UNDEFINED;
        j->hinted[i] = arg < 0;
        j->hint[i + 1] = JS_NewInt32(j->ctx, 0);
        j->hinted[i + 1] = 1;
    }
    for (i = 0; i < j->total; i++) {
        if (j->v[i].kind == K_REG)
            (j->v[i].type == T_F64 ? j->xmap : j->gmap)[j->v[i].reg] = i + 1;
    }
    j->pin = j->xpin = 0;
    j->change++;
    /* other steps come here too */
    rf->labels[to >> 3] |= 1 << (to & 7);
    return to;
}

/* the check that the object in slot i is the next of generators */
static void jit_gen_is_next(Jit *j, int i)
{
    int k = jit_g(j, i);
    e_cmp16(j, k, offsetof(JSObject, class_id), JS_CLASS_C_FUNCTION);
    jit_jcc(j, CC_NE, jit_fail(j));
    e_movp(j, JR_Y, js_generator_next);
    e_cmpm(j, 1, JR_Y, k, offsetof(JSObject, u.cfunc.c_function));
    jit_jcc(j, CC_NE, jit_fail(j));
    e_cmp16(j, k, offsetof(JSObject, u.cfunc.magic), 0);
    jit_jcc(j, CC_NE, jit_fail(j));
}

/* the step of for...of over the generator p, with its value in slot d and the generator in slot i */
static int jit_gen_step(Jit *j, uint32_t end, int d, int i, JSObject *p)
{
    int ret;
    if (p && (ret = jit_gen_go(j, end, i, p, -1, -1, d, SLOT(d), 0)) >= 0)
        return ret;
    WHY("generator");
    jit_flush(j);
    jit_noregs(j);
    ret = jit_gen_point(j, end, d);
    jit_gen_call(j, jh_gen_step, end, 0, ret);
    jit_jmp(j, jit_gen_after(j, end));
    return J_END;
}

/* The call of the built-in p in slot w + j->base as jit_call has it, when p is the next of generators and
   this is one. 0 when it is not: nothing is done then. Else 1 more than the next pc, J_END or J_LATER. */
static int jit_gen_next(Jit *j, uint32_t end, int w, int argc, BOOL drop, JSObject *p)
{
    int fi = w + j->base, to;
    const JSValue *h = jhint(j, fi - 1);
    JSObject *q;
    if (!jit_is_gen_next(JS_MKPTR(JS_TAG_OBJECT, p)) || argc > 1 || j->depth >= jit_guesses(j) - 1 ||
        j->f->objects >= JIT_OBJECTS)
        return 0;
    if (!h)
        return J_LATER;
    if (JS_VALUE_GET_TAG(*h) != JS_TAG_OBJECT || jit_need(j, fi - 1) != T_OBJ)
        return 0;
    q = JS_VALUE_GET_OBJ(*h);
    if (q->class_id != JS_CLASS_GENERATOR)
        return 0;
    jit_same(j, fi, p);
    to = jit_gen_go(j, end, fi - 1, q, fi, argc ? fi + 1 : -1, fi - 1, drop ? RV_DST_DROP : w - 1,
                    0);
    if (to >= 0)
        return to + 1;
    WHY("generator");
    jit_gen_call(j, jh_gen_next, end, (w & 0xff) | argc << 8 | 1 << 16 | drop << 17, -1);
    jit_jmp(j, jit_gen_after(j, end));
    return J_END;
}

/* W_GEN w sub flags: a step of a yield* over a generator */
static int jit_w_gen(Jit *j, uint32_t end, const uint8_t *ip)
{
    int w = (int8_t)ip[0] + j->base, gi = w - 4, to;
    const JSValue *h, *hn;
    const uint8_t *ops = j->f->ops + end;
    JSObject *q;
    if (ip[1] == RV_G_ITERATOR_CHECK_OBJECT && jit_need(j, w - 1) == T_OBJ)
        return end;
    if (ip[1] != RV_G_ITERATOR_NEXT || j->depth >= jit_guesses(j) - 1 || j->f->up)
        goto slow;
    h = jhint(j, gi);
    hn = jhint(j, gi + 1);
    if (!h || !hn)
        return J_LATER;
    if (JS_VALUE_GET_TAG(*h) != JS_TAG_OBJECT || !jit_is_gen_next(*hn) || jit_need(j, gi) != T_OBJ ||
        jit_need(j, gi + 1) != T_OBJ || jit_need(j, w - 1) != T_UNDEF)
        goto slow;
    q = JS_VALUE_GET_OBJ(*h);
    /* what the parser makes: the check, GETF of done, JT, SUSP */
    if (q->class_id != JS_CLASS_GENERATOR || end + 26 > j->f->rf->code_len || ops[0] != RV_W_GEN ||
        ops[2] != RV_G_ITERATOR_CHECK_OBJECT || ops[4] != RV_GETF || get_u32(ops + 7) != JS_ATOM_done ||
        ops[19] != RV_JT || ops[23] != RV_SUSP || ops[24] != FUNC_RET_YIELD_STAR)
        goto slow;
    jit_gen_is_next(j, gi + 1);
    to = jit_gen_go(j, end, gi, q, gi + 1, -1, w - 1, SLOT(w - 1), end + 23);
    if (to >= 0)
        return to;
 slow:
    return jit_rare(j, end, ip, RV_W_GEN, -1);
}

/* the value of slot i, which is no alias, to the frame in the heap */
static void jit_gen_out(Jit *j, int i, int base, int disp)
{
    const JV *v = &j->v[i];
    if (v->kind == K_REG) {
        if (v->type == T_F64)
            e_movsd_store(j, v->reg, base, -1, disp);
        else
            e_store(j, 1, v->reg, base, disp);
    } else if (v->kind == K_IMM && v->type == T_F64) {
        e_movi(j, JR_X, j->dbl[v->x]);
        e_store(j, 1, JR_X, base, disp);
    } else if (v->kind == K_IMM) {
        e_stim(j, 1, base, -1, disp, v->x);
    } else {
        jit_mem_to(j, i, JR_X);
        e_store(j, 1, JR_X, base, disp);
    }
    if (v->type == T_UNK) {
        e_load(j, 1, JR_X, JR_F, HOME(i) + 8);
        e_store(j, 1, JR_X, base, disp + 8);
    } else {
        e_stim(j, 1, base, -1, disp + 8, jt_tag[v->type]);
    }
}

/* SUSP: a return when the frame has a caller in this run. Else the loop or jit_resume does it. */
static int jit_susp(Jit *j, uint32_t end, const uint8_t *ip)
{
    RVFunc *rf = j->f->rf;
    int c, i, n = ip[1], top = j->base + rf->temp0 + n - 1, s, st, vb;
    const JV *v;
    if (ip[0] != FUNC_RET_YIELD && ip[0] != FUNC_RET_YIELD_STAR)
        return jit_leave(j, end);
    for (i = j->base + RV_HDR; i < j->total; i++)
        jit_own_copy(j, i, FALSE);
    jit_settle(j);
    c = jit_cold(j, C_EXIT);
    j->cold[c].pc = j->pc;
    e_testm(j, JR_F, offsetof(RVHeader, dst), RV_DST_GEN);
    jit_jcc(j, CC_E, c);
    jit_mark(j->f, end);
    if (ip[0] == FUNC_RET_YIELD_STAR || rf->var_ref_count) {
        jit_flush(j);
        jit_unlend(j);
        jit_noregs(j);
        jit_leaf(j, jl_gen_yield, JR_F, -1, (uintptr_t)rf->code + j->pc + 1, -1);
        e_movp(j, JR_Y, &j->ret);
        e_load(j, 1, JR_X, JR_Y, 0);
        e_load(j, 1, JR_TAG, JR_Y, 8);
        e_ret(j);
        return J_END;
    }
    /* as rv_gen_suspend */
    s = jit_galloc(j);
    st = jit_galloc(j);
    vb = jit_galloc(j);
    e_load(j, 1, s, JR_F, (-rf->fofs - 3) * 16);
    e_load(j, 1, st, JR_F, (-rf->fofs - 3) * 16 + 8);
    e_load(j, 1, vb, st, offsetof(JSAsyncFunctionState, frame.var_buf));
    for (i = 0; i < rf->arg_count; i++)
        jit_gen_out(j, 1 + i, st, sizeof(JSAsyncFunctionState) + i * 16);
    for (i = 0; i < rf->var_count; i++)
        jit_gen_out(j, j->base - rf->var_count + i, vb, i * 16);
    for (i = 0; i < n - 1; i++)
        jit_gen_out(j, j->base + rf->temp0 + i, vb, (rf->var_count + i) * 16);
    e_stim(j, 1, vb, -1, (rf->var_count + n - 1) * 16 + 8, JS_TAG_UNDEFINED);
    e_lea(j, 1, JR_X, vb, (rf->var_count + n) * 16);
    e_store(j, 1, JR_X, st, offsetof(JSAsyncFunctionState, frame.cur_sp));
    e_ptr(j, JR_X, rf->code + end);
    e_store(j, 1, JR_X, st, offsetof(JSAsyncFunctionState, frame.cur_pc));
    e_stim(j, 0, s, -1, offsetof(JSGeneratorData, state), JS_GENERATOR_STATE_SUSPENDED_YIELD);
    e_alumi(j, 0, X_OR, JR_F, -1, offsetof(RVHeader, dst), RV_DST_YIELDED);
    /* never the last references: the frame in the heap has its own */
    jit_release(j, 0);
    jit_release(j, 1 + rf->arg_count);
    v = &j->v[top];
    if (v->kind == K_REG && v->type == T_F64)
        e_movq_rx(j, JR_X, v->reg);
    else if (v->kind == K_REG)
        e_mov(j, 1, JR_X, v->reg);
    else if (v->kind == K_IMM)
        e_movi(j, JR_X, v->type == T_F64 ? j->dbl[v->x] : v->x);
    else
        jit_mem_to(j, top, JR_X);
    if (v->type == T_UNK)
        e_load(j, 1, JR_TAG, JR_F, HOME(top) + 8);
    else
        e_movi(j, JR_TAG, (int64_t)jt_tag[v->type]);
    e_ret(j);
    return J_END;
}
