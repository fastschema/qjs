/* qjs: calls of functions that are not known in machine code, see regvm-jit.h.

   One instruction gets code for a few functions. In a large program many calls see more, as those of a
   function that gets another function. Then the machine code makes the call as jh_call does, without C: each
   function that was called so has an entry for any caller, RVFunc.any, which makes its frame from the window.
   It gets
     A1      the window: the function, its arguments, and room for the frame
     A0      the first argument that is missing
     A2, A4  this
   and writes of the header what the caller does not know, which are its caller and rf. jit_headers does the rest
   when something looks, as for other calls. The function goes on in a version where its locals are undefined. */

#define JIT_ANY_CALLS 64

static void jit_hints(Jit *j, JSValue *F);
static uint32_t jit_compile(Jit *j, uint32_t pc, int depth, int kind, int d, BOOL label);

/* The entry of the function of the frame F, which C has just made in the same way. Returns where F goes on, or 0. */
static uint32_t jit_any_make(Jit *j, JSValue *F)
{
    RVFunc *rf = ((RVHeader *)F)->rf;
    JFunc *f = jit_func_of(j, rf);
    int i, hb = rf->fofs * 16, this = (1 + rf->arg_count) * 16;
    uint32_t at, loop, done;
    uint8_t *p;
    /* it costs the code of a version, which few calls do not give back */
    if (!f || f->any > JIT_ANY_CALLS || f->any++ < JIT_ANY_CALLS)
        return 0;
    jit_func(j, f);
    jit_state(j, NULL);
    j->v[0].type = T_OBJ;
    for (i = 2 + rf->arg_count; i < rf->fofs; i++)
        j->v[i] = (JV){ .type = T_UNDEF, .kind = K_IMM, .flags = JF_DIRTY };
    jit_hints(j, F);
    jit_unlock();
    at = jit_compile(j, 0, 0, S_NEXT, 0, TRUE);
    if (!at || !jit_ready(j)) {
        jit_lock();
        return at;
    }
    p = j->p;
    e_store(j, 1, JR_F, JR_A1, hb + offsetof(RVHeader, caller));
    e_ptr(j, JR_X, rf);
    e_store(j, 1, JR_X, JR_A1, hb + offsetof(RVHeader, rf));
    if (rf->arg_count) {
        e_lea(j, 1, JR_X, JR_A1, this);
        loop = j->p - j->buf;
        e_alu(j, 1, X_CMP, JR_A0, JR_X);
        done = e_jcc(j, CC_AE);
        e_stim(j, 1, JR_A0, -1, 0, 0);
        e_stim(j, 1, JR_A0, -1, 8, JS_TAG_UNDEFINED);
        e_alui(j, 1, X_ADD, JR_A0, 16);
        e_jmp_to(j, loop);
        e_patch(j, done, j->p - j->buf);
    }
    e_store(j, 1, JR_A2, JR_A1, this);
    e_store(j, 1, JR_A4, JR_A1, this + 8);
    e_lea(j, 1, JR_F, JR_A1, hb);
    e_jmp_to(j, at);
    e_flush(j, p - j->buf, j->p - p);
    jit_lock();
    rf->any = (uintptr_t)p;
    return at;
}

/* as jh_frame, for a frame without anything special */
static uint64_t jh_any_frame(Jit *j, JSValue *F)
{
    RVHeader *h = (RVHeader *)F;
    uint32_t at;
    if (h->rf->any || h->rf->args || jit_big(h->rf) || (h->dst & (RV_DST_SEG | RV_DST_EXTRA)) ||
        !(at = jit_any_make(j, F)))
        return jh_frame(j, F);
    j->F = F;
    return (uintptr_t)JIT_AT(j, at);
}

/* gives back the arguments of the call of f in the window W that are no parameters */
static void jl_extra_args(JSValue *W, int64_t argc, JSContext *ctx, JSObject *f)
{
    int n = f->u.func.function_bytecode->rv->arg_count;
    for (; argc > n; argc--)
        JS_FreeValue(ctx, W[argc]);
}

/* The call of what is in slot fi when it is a function with an entry for any caller. Everything is in the frame.
   Else the code after this does it. call: the built-in call is in slot fi, as jit_same checked, the function is below
   it, and its this is the first argument. */
static void jit_any_call(Jit *j, uint32_t end, int fi, int argc, BOOL this, int dst, int ret, JSObject *call)
{
    JSite s = { .retpc = j->f->rf->code + end, .dst = (uint16_t)dst };
    uint32_t slow[8];
    int n = 0, i = call ? fi - 1 : fi, w = call ? fi + 1 : fi;
    const JSValue *h = jhint(j, i);
    BOOL extra;
    argc -= call != NULL;
    s.argc = argc;
    /* the arguments that are no parameters are given back first, where a function has come that does not know them */
    extra = h && JS_VALUE_GET_TAG(*h) == JS_TAG_OBJECT &&
        JS_VALUE_GET_OBJ(*h)->class_id == JS_CLASS_BYTECODE_FUNCTION &&
        JS_VALUE_GET_OBJ(*h)->u.func.function_bytecode->arg_count < argc;
    if (j->v[jroot(j, i)].type != T_OBJ) {
        e_alumi(j, 0, X_CMP, JR_F, -1, HOME(i) + 8, JS_TAG_OBJECT);
        slow[n++] = e_jcc(j, CC_NE);
    }
    e_load(j, 1, JR_Y, JR_F, HOME(i));
    e_cmp16(j, JR_Y, offsetof(JSObject, class_id), JS_CLASS_BYTECODE_FUNCTION);
    slow[n++] = e_jcc(j, CC_NE);
    e_load(j, 1, JR_Y, JR_Y, offsetof(JSObject, u.func.function_bytecode));
    e_load(j, 1, JR_Y, JR_Y, offsetof(JSFunctionBytecode, rv));
    if (!extra) {
        e_alumi(j, 0, X_CMP, JR_Y, -1, offsetof(RVFunc, arg_count), argc);
        slow[n++] = e_jcc(j, CC_L);
    }
    e_movp(j, JR_X, j->ctx);
    e_cmpm(j, 1, JR_X, JR_Y, offsetof(RVFunc, realm));
    slow[n++] = e_jcc(j, CC_NE);
    e_load(j, 0, JR_X, JR_Y, offsetof(RVFunc, room_b));
    e_load(j, 1, JR_Y, JR_Y, offsetof(RVFunc, any));
    e_alu(j, 1, X_TEST, JR_Y, JR_Y);
    slow[n++] = e_jcc(j, CC_E);
    e_lea(j, 1, JR_A1, JR_F, HOME(w));
    e_alu(j, 1, X_ADD, JR_X, JR_A1);
    e_cmpm(j, 1, JR_X, JR_RT, offsetof(JSRuntime, rv_end));
    slow[n++] = e_jcc(j, CC_A);
    e_cmpm(j, 1, JR_SP, JR_RT, offsetof(JSRuntime, jit_sp));
    slow[n++] = e_jcc(j, CC_LE);
    if (extra) {
        uint32_t none;
        e_load(j, 1, JR_X, JR_F, HOME(i));
        e_load(j, 1, JR_X, JR_X, offsetof(JSObject, u.func.function_bytecode));
        e_load(j, 1, JR_X, JR_X, offsetof(JSFunctionBytecode, rv));
        e_alumi(j, 0, X_CMP, JR_X, -1, offsetof(RVFunc, arg_count), argc);
        none = e_jcc(j, CC_GE);
        /* nothing is in a register here */
        e_lea(j, 1, JR_A0, JR_F, HOME(w));
        e_movi(j, JR_A1, argc);
        e_movp(j, JR_A2, j->ctx);
        e_load(j, 1, JR_A3, JR_F, HOME(i));
        e_call(j, jl_extra_args);
        e_load(j, 1, JR_Y, JR_F, HOME(i));
        e_load(j, 1, JR_Y, JR_Y, offsetof(JSObject, u.func.function_bytecode));
        e_load(j, 1, JR_Y, JR_Y, offsetof(JSFunctionBytecode, rv));
        e_load(j, 1, JR_Y, JR_Y, offsetof(RVFunc, any));
        e_lea(j, 1, JR_A1, JR_F, HOME(w));
        e_patch(j, none, j->p - j->buf);
    }

    jit_virt(j, TRUE, FALSE);
    jit_site_slots(j, &s, j->f, j->total);
    if (call) {
        /* the JIT has a reference of the built-in too */
        e_ptr(j, JR_X, call);
        e_decm(j, JR_X, -4);
        e_load(j, 1, JR_X, JR_A1, -32);
        e_load(j, 1, JR_A2, JR_A1, 0);
        e_load(j, 1, JR_A4, JR_A1, 8);
        e_store(j, 1, JR_X, JR_A1, 0);
        e_stim(j, 1, JR_A1, -1, 8, JS_TAG_OBJECT);
    }
    e_lea(j, 1, JR_A0, JR_A1, 16 + argc * 16);
    if (call) {
        /* done */
    } else if (this) {
        e_load(j, 1, JR_A2, JR_A1, -16);
        e_load(j, 1, JR_A4, JR_A1, -8);
    } else {
        e_movi(j, JR_A2, 0);
        e_movi(j, JR_A4, JS_TAG_UNDEFINED);
    }
    e_site(j, jit_site_new(j, s));
    e_call_y(j);
    e_site_gone(j);
    jit_virt_gone(j);
    e_load(j, 1, JR_F, JR_F, offsetof(RVHeader, caller));
    jit_jmp(j, ret);
    while (n)
        e_patch(j, slow[--n], j->p - j->buf);
}
