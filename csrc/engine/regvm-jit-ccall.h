/* qjs: calls of C functions that machine code has nothing of its own for, see regvm-jit.h.

   Machine code knows which function it is, so its helper needs none of the questions of jh_call, and the code goes on
   after it as after any helper, without a version for the return. */

/* fn: what the register loop has for it, see rv_fast_fns, or NULL */
static force_inline int jh_c_in(JSContext *ctx, JSValue *F, const uint8_t *pc, int what, RVFastFn *fn)
{
    JSRuntime *rt = ctx->rt;
    JSStackFrame *sf = rt->current_stack_frame;
    JSValue *W = F + (int8_t)what, this_v = JS_UNDEFINED, v;
    int n = what >> 8 & 0xff, i;

    jit_check(rt, "call of C");
    if (what >> 16 & 1)
        this_v = W[-1];
    rt->rv_top = W + 1 + n;
    sf->cur_pc = pc;
    sf->cur_sp = F;
    if (!fn || JS_IsUninitialized(v = fn(ctx, W, n, this_v))) {
        if (likely(js_call_c_direct_ok(rt, W[0])))
            v = js_call_c_direct(ctx, W[0], this_v, n, W + 1);
        else
            v = JS_CallInternal(ctx, W[0], this_v, JS_UNDEFINED, n, W + 1, 0);
    }
    for (i = 0; i <= n; i++)
        JS_FreeValue(ctx, W[i]);
    JS_FreeValue(ctx, this_v);
    jit_late_end(rt, JS_IsException(v));
    if (unlikely(JS_IsException(v)))
        return -1;
    if (what >> 17 & 1)
        JS_FreeValue(ctx, v);
    else
        W[-(what >> 16 & 1)] = v;
    return 0;
}
static int jh_c(JSContext *ctx, JSValue *F, const uint8_t *pc, int what)
{
    return jh_c_in(ctx, F, pc, what, NULL);
}
static int jh_c_builtin(JSContext *ctx, JSValue *F, const uint8_t *pc, int what)
{
    return jh_c_in(ctx, F, pc, what, rv_fast_builtin);
}
static int jh_c_quick(JSContext *ctx, JSValue *F, const uint8_t *pc, int what)
{
    int k = JS_VALUE_GET_OBJ(F[(int8_t)what])->rv_fast;
    return jh_c_in(ctx, F, pc, what, (what >> 17 & 1 ? rv_fast_drop_fns : rv_fast_fns)[k]);
}

/* f.call(o, ...): the window of f is the one above, and its result goes to where f was */
static int jh_c_via(JSContext *ctx, JSValue *F, const uint8_t *pc, int what)
{
    JSValue *W = F + (int8_t)what, v;
    int n = (what >> 8 & 0xff) - 1, k = JS_VALUE_GET_OBJ(W[-1])->rv_fast, r;
    JS_FreeValue(ctx, W[0]);
    W[0] = W[1];
    W[1] = W[-1];
    W[-1] = JS_UNDEFINED;
    r = jh_c_in(ctx, F, pc, ((what & 0xff) + 1) | n << 8 | 1 << 16 | (what & 1 << 17),
                (what >> 17 & 1 ? rv_fast_drop_fns : rv_fast_fns)[k]);
    if (!r && !(what >> 17 & 1)) {
        v = W[0];
        W[-1] = v;
    }
    return r;
}

/* the call of a bound function without arguments of its own */
static int jh_c_bound(JSContext *ctx, JSValue *F, const uint8_t *pc, int what)
{
    JSValue *W = F + (int8_t)what, f = W[0], v;
    JSBoundFunction *bf;
    JSObject *p = JS_VALUE_GET_OBJ(f);
    int r;
    if (p->class_id != JS_CLASS_BOUND_FUNCTION || (bf = p->u.bound_function)->argc ||
        JS_VALUE_GET_TAG(bf->func_obj) != JS_TAG_OBJECT ||
        JS_VALUE_GET_OBJ(bf->func_obj)->class_id != JS_CLASS_C_FUNCTION || !(what >> 16 & 1))
        return jh_c_in(ctx, F, pc, what, NULL);
    v = W[-1];
    W[-1] = JS_DupValue(ctx, bf->this_val);
    W[0] = JS_DupValue(ctx, bf->func_obj);
    JS_FreeValue(ctx, v);
    JS_FreeValue(ctx, f);
    r = JS_VALUE_GET_OBJ(W[0])->rv_fast;
    return jh_c_in(ctx, F, pc, what, r == RV_FAST_CALL ? NULL : (what >> 17 & 1 ? rv_fast_drop_fns : rv_fast_fns)[r]);
}

/* The call of p, which is in slot w of the frame. FALSE when it is not one for this. */
static BOOL jit_c_call(Jit *j, uint32_t end, int w, int argc, BOOL this, BOOL drop, JSObject *p)
{
    const void *fn = p->rv_fast == RV_FAST_NONE ? (const void *)jh_c :
        rv_fast_fns[p->rv_fast] == rv_fast_builtin ? (const void *)jh_c_builtin : (const void *)jh_c_quick;
    int fi = w + j->base;
    const JSValue *h;
    if (p->class_id == JS_CLASS_BOUND_FUNCTION && this && !p->u.bound_function->argc &&
        j->depth < JIT_DEPTH + 4 && !j->f->rf->hosted &&
        JS_VALUE_GET_TAG(p->u.bound_function->func_obj) == JS_TAG_OBJECT &&
        JS_VALUE_GET_OBJ(p->u.bound_function->func_obj)->class_id == JS_CLASS_C_FUNCTION) {
        /* often another one each time, as of x.push.bind(x) */
        int g = jit_g(j, fi);
        e_cmp16(j, g, offsetof(JSObject, class_id), JS_CLASS_BOUND_FUNCTION);
        jit_jcc(j, CC_NE, jit_fail(j));
        jit_flush(j);
        jit_help(j, end, jh_c_bound, (uintptr_t)j->f->rf->code + end, (w & 0xff) | argc << 8 | 1 << 16 | drop << 17, 0);
        jit_window_gone(j, fi - 1);
        return TRUE;
    }
    if (p->rv_fast == RV_FAST_CALL && p->class_id == JS_CLASS_C_FUNCTION && this && argc && w < 126 && j->depth < 2 &&
        j->f->objects < JIT_OBJECTS && !j->f->rf->hosted && (h = jhint(j, fi - 1)) &&
        JS_VALUE_GET_TAG(*h) == JS_TAG_OBJECT && JS_VALUE_GET_OBJ(*h)->class_id == JS_CLASS_C_FUNCTION &&
        JS_VALUE_GET_OBJ(*h)->rv_fast != RV_FAST_CALL && jit_need(j, fi - 1) == T_OBJ) {
        jit_same(j, fi, p);
        jit_same(j, fi - 1, JS_VALUE_GET_OBJ(*h));
        jit_flush(j);
        jit_help(j, end, jh_c_via, (uintptr_t)j->f->rf->code + end, (w & 0xff) | argc << 8 | 1 << 16 | drop << 17, 0);
        jit_window_gone(j, fi - 1);
        return TRUE;
    }
    /* what call calls can be a function of the script */
    if (p->class_id != JS_CLASS_C_FUNCTION || p->rv_fast == RV_FAST_CALL || j->depth >= 2 ||
        j->f->objects >= JIT_OBJECTS || j->f->rf->hosted)
        return FALSE;
    jit_same(j, fi, p);
    jit_flush(j);
    jit_help(j, end, fn, (uintptr_t)j->f->rf->code + end,
             (w & 0xff) | argc << 8 | this << 16 | drop << 17, 0);
    jit_window_gone(j, fi - this);
    return TRUE;
}
