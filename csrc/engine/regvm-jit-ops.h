/* qjs: the instructions of the JIT, see regvm-jit.h. */

/* ---- what machine code calls. A negative result is an exception. ---- */

static uint32_t jit_entry(Jit *j, JSValue *F, uint32_t pc);
static int jit_vnew_plain(Jit *j, JSShape *sh, const JSShape *last);
static void jit_vreal(Jit *j, int i);
static void jit_frames_real(Jit *j);
static void jl_clinit(JSValue *F, uint64_t rf, JSContext *ctx);
static void jit_frame_real(Jit *j, JFunc *f);
static int jit_vof(Jit *j, int i);
static int jit_vfunc(Jit *j, int i);
static BOOL jit_vwindow(Jit *j, int w, int argc);
static void jit_vreal(Jit *j, int i);
static int jit_vcall(Jit *j, uint32_t end, int w, int argc, int this, BOOL drop);
static JSVarRef *jit_vr(Jit *j, int idx);
static void jit_vset(Jit *j, int i, int h);
static int jit_vnew_array(Jit *j, int n);
static void jit_rec_out(Jit *j, int i);
static void jit_still(Jit *j, const JSValue *pv, const JSObject *p);
/* a function with too many slots stays in the loop */
static BOOL jit_big(const RVFunc *rf)
{
    return rf->fofs + rf->fsize > JIT_SLOTS;
}

static void *jit_at(JSRuntime *rt, uint32_t low) { return (void *)((uintptr_t)rt >> 32 << 32 | low); }

static void jit_finds_gone(JSRuntime *rt)
{
    if (rt->jit)
        memset(rt->jit->finds, 0, sizeof(rt->jit->finds));
}

/* whether this can be the stack of an error, which is made when it is read: it is not enumerable then */
static inline BOOL jit_error_stack(JSAtom atom, const JSShapeProperty *prs)
{
    return atom == JS_ATOM_stack && !(prs->flags & JS_PROP_ENUMERABLE);
}

/* Where the value of the property atom of p is, or undefined when it has none. NULL when it takes more to
   read it, as a getter. What it gives for none is jit_none. */
static const JSValue jit_none = { .tag = JS_TAG_UNDEFINED };
/* whether all names of p are in its shape: an Array has only its elements elsewhere */
static inline BOOL jit_by_shape(const JSObject *p, JSAtom atom)
{
    return !p->is_exotic || (p->class_id == JS_CLASS_ARRAY && !__JS_AtomIsTaggedInt(atom));
}
static JSValue *jl_find(JSObject *p, uint64_t name, JSContext *ctx)
{
    JSRuntime *rt = ctx->rt;
    JSAtom atom = name;
    JSObject *q = p;
    JSShapeProperty *prs;
    JSProperty *pr;
    uint32_t id = js_find_id(rt, p->shape);
    JFind *e = &rt->jit->finds[JIT_FIND_AT(id, atom)];
    if (likely(e->id == id && e->atom == atom && id)) {
        if (likely(e->epoch >= JIT_FIND_PUT))
            return &p->prop[e->x].u.value;
        if (e->epoch == rt->jit_proto_epoch && jit_by_shape(p, atom))
            return e->x ? &((JSProperty *)jit_at(rt, e->x))->u.value : (JSValue *)&jit_none;
    }
    for (;;) {
        prs = find_own_property(&pr, q, atom);
        if (prs) {
            if ((prs->flags & JS_PROP_TMASK) || jit_error_stack(atom, prs))
                return NULL;
            break;
        }
        if (q->is_exotic && !goasm_field_goes_on(q, atom))
            return NULL;
        q = jit_up(q->shape);
        if (!q)
            break;
    }
    if (id && q == p)
        *e = (JFind){ id, atom, JIT_FIND_OWN, pr - p->prop };
    else if (id && jit_by_shape(p, atom) && (!p->shape->exotic || p->class_id == JS_CLASS_ARRAY))
        *e = (JFind){ id, atom, rt->jit_proto_epoch, q ? jit_low(pr) : 0 };
    return q ? &pr->u.value : (JSValue *)&jit_none;
}
/* the value, which the caller gets no reference to, or uninitialized for NULL */
static inline JSValueConst jit_find(JSContext *ctx, JSObject *p, JSAtom atom)
{
    const JSValue *v = jl_find(p, atom, ctx);
    return v ? *v : JS_UNINITIALIZED;
}

/* What is done without the headers of the frames, as it runs no code and makes no exception: the thunks
   Jit.t_quick try these before the helper. 0: nothing was done. k is the address of the constants of the
   function, as the header of F may not be there. */
static int jq_getf(JSContext *ctx, JSValue *F, const uint8_t *ip, int temp, uint32_t k)
{
    JSValue obj = F[(int8_t)ip[1]], val;
    JSAtom atom = get_u32(ip + 2);
    JSObject *p = JS_VALUE_GET_TAG(obj) == JS_TAG_OBJECT ? JS_VALUE_GET_OBJ(obj) :
        goasm_field_proto(ctx, obj, atom);
    if (p) {
        val = jit_find(ctx, p, atom);
        if (JS_VALUE_GET_TAG(val) == JS_TAG_UNINITIALIZED)
            return 0;
        val = JS_DupValue(ctx, val);
    } else {
        int n = atom == JS_ATOM_length ? rv_str_length(obj) : -1;
        if (n < 0)
            return 0;
        val = JS_NewInt32(ctx, n);
    }
    rv_put(ctx, F, (int8_t)ip[0], val);
    if (temp)
        JS_FreeValue(ctx, obj);
    return 1;
}
static int jh_getf(JSContext *ctx, JSValue *F, const uint8_t *ip, int temp)
{
    return rv_getf_slow(ctx, F, ip, temp) ? -1 : 0;
}

/* a property that is there */
static int jq_putf(JSContext *ctx, JSValue *F, const uint8_t *ip, int unused, uint32_t k)
{
    JSValue obj = F[(int8_t)ip[0]];
    JSObject *p;
    JSProperty *pr;
    JSShapeProperty *prs;
    int flags = ip[2];
    if (JS_VALUE_GET_TAG(obj) != JS_TAG_OBJECT)
        return 0;
    p = JS_VALUE_GET_OBJ(obj);
    if (p->shape->id == get_u32(ip + 11) && get_u32(ip + 19) == ctx->rt->shape_step_epoch)
        return 0;
    prs = find_own_property(&pr, p, get_u32(ip + 3));
    if (!prs || (prs->flags & (JS_PROP_TMASK | JS_PROP_WRITABLE | JS_PROP_LENGTH)) != JS_PROP_WRITABLE)
        return 0;
    js_const_value(ctx, p, pr);
    set_value(ctx, &pr->u.value, flags & RV_PUT_VAL_K ?
              JS_DupValue(ctx, ((JSValue *)jit_at(ctx->rt, k))[ip[1]]) : rv_take(ctx, F, (int8_t)ip[1]));
    if (flags & RV_PUT_OBJ_TEMP)
        JS_FreeValue(ctx, obj);
    return 1;
}
static int jh_putf(JSContext *ctx, JSValue *F, const uint8_t *ip)
{
    JSValue obj = F[(int8_t)ip[0]];
    if (JS_VALUE_GET_TAG(obj) == JS_TAG_OBJECT) {
        JSObject *p = JS_VALUE_GET_OBJ(obj);
        JSShape *sh = p->shape;
        JSProperty *pr;
        if (sh->id == get_u32(ip + 11) && get_u32(ip + 19) == ctx->rt->shape_step_epoch) {
            JSShape *sh1 = (JSShape *)(uintptr_t)get_u64(ip + 23);
            if (sh1->id == get_u32(ip + 15) && p->extensible && !p->is_exotic &&
                p->class_id != JS_CLASS_GLOBAL_OBJECT)
                return rv_putf_step(ctx, F, ip, p, sh1) < 0 ? -1 : 0;
        }
        if (!find_own_property(&pr, p, get_u32(ip + 3))) {
            int r = rv_putf_atom(ctx, F, ip, p);
            if (r)
                return r < 0 ? -1 : 0;
        }
    }
    return rv_putf_slow(ctx, F, ip) ? -1 : 0;
}

/* mode: 1 the key is a constant, 2 a temp object is freed, 4 GETEL3 */
static int jq_getel(JSContext *ctx, JSValue *F, const uint8_t *ip, int mode, uint32_t k)
{
    JSValue obj = F[(int8_t)ip[1]], v = JS_UNINITIALIZED;
    JSValue key = mode & 1 ? ((JSValue *)jit_at(ctx->rt, k))[ip[2]] : F[(int8_t)ip[2]];
    JSObject *p;
    BOOL str = FALSE;
    if (JS_VALUE_GET_TAG(obj) != JS_TAG_OBJECT)
        return 0;
    p = JS_VALUE_GET_OBJ(obj);
    if (JS_VALUE_GET_TAG(key) == JS_TAG_INT) {
        uint32_t idx = JS_VALUE_GET_INT(key);
        if (p->class_id == JS_CLASS_ARRAY && idx < p->u.array.count)
            v = JS_DupValue(ctx, p->u.array.u.values[idx]);
        else if (rv_ta_num(p->class_id))
            v = rv_ta_get(ctx, p, idx);
    } else if (JS_VALUE_GET_TAG(key) == JS_TAG_STRING && !(mode & 4)) {
        JSAtom atom = JS_VALUE_GET_STRING(key)->key_atom;
        if (atom != JS_ATOM_NULL)
            v = JS_DupValue(ctx, jit_find(ctx, p, atom));
        str = TRUE;
    }
    if (JS_VALUE_GET_TAG(v) == JS_TAG_UNINITIALIZED)
        return !(mode & 5) && rv_getel_atom(ctx, F, ip, FALSE, !!(mode & 2));
    if (str && !(mode & 1) && rv_is_temp(F, (int8_t)ip[2]))
        JS_FreeValue(ctx, key);
    if (mode & 2)
        JS_FreeValue(ctx, obj);
    rv_put(ctx, F, (int8_t)ip[0], v);
    return 1;
}
static int jh_getel(JSContext *ctx, JSValue *F, const uint8_t *ip, int mode)
{
    if (mode & 4)
        return rv_getel3_slow(ctx, F, ip) ? -1 : 0;
    if ((mode & 1) && rv_getel_atom(ctx, F, ip, TRUE, !!(mode & 2)))
        return 0;
    return rv_getel_slow(ctx, F, ip, mode & 1, !!(mode & 2)) ? -1 : 0;
}

static int jh_putel(JSContext *ctx, JSValue *F, const uint8_t *ip)
{
    JSValue obj = F[(int8_t)ip[0]], key = F[(int8_t)ip[1]];
    if (JS_VALUE_GET_TAG(obj) == JS_TAG_OBJECT && JS_VALUE_GET_TAG(key) == JS_TAG_INT) {
        JSObject *p = JS_VALUE_GET_OBJ(obj);
        uint32_t idx = JS_VALUE_GET_INT(key);
        int t = JS_VALUE_GET_TAG(F[(int8_t)ip[2]]);
        if (rv_ta_num(p->class_id) && idx < p->u.array.count &&
            (t == JS_TAG_INT || JS_TAG_IS_FLOAT64(t))) {
            (void)js_set_fast_array_element_out_of_line(ctx, p, idx, F[(int8_t)ip[2]], 0);
            if (rv_is_temp(F, (int8_t)ip[0]))
                JS_FreeValue(ctx, obj);
            return 0;
        }
    }
    if (JS_VALUE_GET_TAG(key) == JS_TAG_STRING) {
        int r = rv_putel_atom(ctx, F, ip);
        if (r)
            return r < 0 ? -1 : 0;
    }
    return rv_putel_slow(ctx, F, ip) ? -1 : 0;
}

/* d a b, or d a k. k as in rv_binop_slow. */
static int jh_binop(JSContext *ctx, JSValue *F, const uint8_t *ip, int op, int k)
{
    if (op == OP_add && k < 4) {
        JSValue a = k & 2 ? ((RVHeader *)F)->k[ip[1]] : F[(int8_t)ip[1]];
        if (JS_IsString(a)) {
            int n = rv_add_str(ctx, F, ip, k);
            if (n <= 0)
                return n;
        }
    }
    return rv_binop_slow(ctx, F, ip, op, k, TRUE) < 0 ? -1 : 0;
}
static int jh_bin(JSContext *ctx, JSValue *F, const uint8_t *ip, int op, int k)
{
    return rv_bin_slow(ctx, F, ip, op, k) < 0 ? -1 : 0;
}
static int jh_cmp(JSContext *ctx, JSValue *F, const uint8_t *ip, int op, int k)
{
    return rv_binop_slow(ctx, F, ip, op, k, FALSE);
}
static int jh_un(JSContext *ctx, JSValue *F, const uint8_t *ip, int op)
{
    return rv_un_slow(ctx, F, ip, op) < 0 ? -1 : 0;
}
static int jh_addloc(JSContext *ctx, JSValue *F, const uint8_t *ip, int k)
{
    return rv_addloc_slow(ctx, F, ip, k) ? -1 : 0;
}
static int jh_getvar(JSContext *ctx, JSValue *F, const uint8_t *ip, int err)
{
    JSValue v = *RV_VREF(F, get_u16(ip + 1))->pvalue;
    if (!JS_IsUninitialized(v)) {
        rv_put(ctx, F, (int8_t)ip[0], JS_DupValue(ctx, v));
        return 0;
    }
    return rv_getvar_slow(ctx, F, ip, err) ? -1 : 0;
}
static int jh_putvar(JSContext *ctx, JSValue *F, const uint8_t *ip, int init)
{
    JSVarRef *var_ref = RV_VREF(F, get_u16(ip + 1));
    if (!JS_IsUninitialized(*var_ref->pvalue) && !var_ref->is_const) {
        js_var_written(ctx->rt, var_ref);
        set_value(ctx, var_ref->pvalue, rv_take(ctx, F, (int8_t)ip[0]));
        return 0;
    }
    return rv_putvar_slow(ctx, F, ip, init) ? -1 : 0;
}
static int jh_putvr(JSContext *ctx, JSValue *F, const uint8_t *ip, int k)
{
    js_var_written(ctx->rt, RV_VREF(F, get_u16(ip + 1)));
    set_value(ctx, RV_VREF(F, get_u16(ip + 1))->pvalue,
              k == RV_SETVRK ? JS_DupValue(ctx, ((RVHeader *)F)->k[ip[0]]) :
              k == RV_SETVR ? JS_DupValue(ctx, F[(int8_t)ip[0]]) : rv_take(ctx, F, (int8_t)ip[0]));
    return 0;
}
static int jh_thisc(JSContext *ctx, JSValue *F, const uint8_t *ip)
{
    return rv_thisc_slow(ctx, F, ip) ? -1 : 0;
}
static JSValue js_function_hasInstance(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
/* whether the prototype of the function f is one of the object p: 2 when it takes more to know that */
static int js_instof_quick(JSContext *ctx, JSObject *p, JSObject *f)
{
    JSObject *q, *proto;
    const JSValue *v = jl_find(f, JS_ATOM_Symbol_hasInstance, ctx);
    if (!v || JS_VALUE_GET_TAG(*v) != JS_TAG_OBJECT || f->class_id != JS_CLASS_BYTECODE_FUNCTION)
        return 2;
    q = JS_VALUE_GET_OBJ(*v);
    if (q->class_id != JS_CLASS_C_FUNCTION || q->u.cfunc.c_function.generic != js_function_hasInstance)
        return 2;
    v = jl_find(f, JS_ATOM_prototype, ctx);
    if (!v || JS_VALUE_GET_TAG(*v) != JS_TAG_OBJECT)
        return 2;
    proto = JS_VALUE_GET_OBJ(*v);
    while ((q = p->shape->proto)) {
        if (q == proto)
            return 1;
        p = q;
    }
    return p->is_exotic && !p->fast_array ? 2 : 0;
}
static int jq_instof(JSContext *ctx, JSValue *F, const uint8_t *ip, int unused, uint32_t k)
{
    JSValue a = F[(int8_t)ip[1]], b = F[(int8_t)ip[2]];
    int r = JS_VALUE_GET_TAG(b) != JS_TAG_OBJECT ? 2 : JS_VALUE_GET_TAG(a) != JS_TAG_OBJECT ? 2 :
        js_instof_quick(ctx, JS_VALUE_GET_OBJ(a), JS_VALUE_GET_OBJ(b));
    if (r == 2)
        return 0;
    if (rv_is_temp(F, (int8_t)ip[1]))
        JS_FreeValue(ctx, a);
    if (rv_is_temp(F, (int8_t)ip[2]))
        JS_FreeValue(ctx, b);
    rv_put(ctx, F, (int8_t)ip[0], JS_NewBool(ctx, r));
    return 1;
}
static int jq_in(JSContext *ctx, JSValue *F, const uint8_t *ip, int op, uint32_t k)
{
    JSValue key = op == RV_INK ? ((JSValue *)jit_at(ctx->rt, k))[ip[1]] : F[(int8_t)ip[1]], obj = F[(int8_t)ip[2]];
    JSAtom atom = JS_VALUE_GET_TAG(key) == JS_TAG_STRING ? JS_VALUE_GET_STRING(key)->key_atom :
        JS_VALUE_GET_TAG(key) == JS_TAG_SYMBOL ? js_symbol_to_atom(ctx, key) : JS_ATOM_NULL;
    const JSValue *v;
    if (atom == JS_ATOM_NULL || JS_VALUE_GET_TAG(obj) != JS_TAG_OBJECT ||
        !(v = jl_find(JS_VALUE_GET_OBJ(obj), atom, ctx)))
        return 0;
    if (op != RV_INK && rv_is_temp(F, (int8_t)ip[1]))
        JS_FreeValue(ctx, key);
    if (rv_is_temp(F, (int8_t)ip[2]))
        JS_FreeValue(ctx, obj);
    rv_put(ctx, F, (int8_t)ip[0], JS_NewBool(ctx, v != &jit_none));
    return 1;
}
static int jh_in(JSContext *ctx, JSValue *F, const uint8_t *ip, int op)
{
    return rv_obj2_slow(ctx, F, ip, op) ? -1 : 0;
}
static int jh_instof(JSContext *ctx, JSValue *F, const uint8_t *ip)
{
    return rv_obj2_slow(ctx, F, ip, RV_INSTOF) ? -1 : 0;
}
static int jh_typeis(JSContext *ctx, JSValue *F, int slot, uint32_t atom)
{
    JSValue v = F[slot];
    BOOL r = js_operator_typeof(ctx, v) == atom;
    if (rv_is_temp(F, slot))
        JS_FreeValue(ctx, v);
    return r;
}
static int jh_typeof(JSContext *ctx, JSValue *F, const uint8_t *ip)
{
    rv_typeof(ctx, F, ip);
    return 0;
}
static int jh_tobool(JSContext *ctx, JSValue *F, int slot, int keep)
{
    return keep ? JS_ToBool(ctx, F[slot]) : rv_tobool_slow(ctx, F, slot);
}
static int jh_window(JSContext *ctx, JSValue *F, const uint8_t *ip, int op)
{
    int r;
    switch (op) {
    case RV_W_OBJECT_LIT: {
        JSObjectLit *lit = &((RVHeader *)F)->rf->lits[get_u16(ip + 3)];
        JSShape *sh = lit->shape;
        if (likely(sh && !sh->inline_grew &&
                   offsetof(JSObject, u) + sizeof(JSProperty) * (size_t)sh->prop_size <=
                   JS_OBJ_INLINE_MAX_SIZE)) {
            JSValue *tab = F + (int8_t)ip[0] - get_u16(ip + 1);
            JSValue obj = js_new_object_inline(ctx, js_dup_shape(sh));
            JSObject *p;
            int i;
            if (unlikely(JS_IsException(obj))) {
                for (i = 0; i < lit->count; i++)
                    JS_FreeValue(ctx, tab[i]);
                return -1;
            }
            p = JS_VALUE_GET_OBJ(obj);
            for (i = 0; i < lit->count; i++)
                p->prop[i].u.value = tab[i];
            tab[0] = obj;
            return 0;
        }
        r = rv_w_object_lit(ctx, F, ip);
        break;
    }
    case RV_W_ARRAY_FROM: r = rv_w_array_from(ctx, F, ip); break;
    case RV_OBJ: {
        JSValue v = JS_NewObject(ctx);
        if (JS_IsException(v))
            return -1;
        rv_put(ctx, F, (int8_t)ip[0], v);
        return 0;
    }
    case RV_DEFF: r = rv_deff(ctx, F, ip, FALSE); break;
    case RV_DEFFK: r = rv_deff(ctx, F, ip, TRUE); break;
    case RV_W_SET_NAME: r = rv_w_set_name(ctx, F, ip); break;
    case RV_CLINIT: rv_clinit(F); return 0;
    case RV_FCLOS: r = rv_fclosure(ctx, F, ip); break;
    case RV_RETCT: rv_close_frame(ctx->rt, F); return 0;
    case RV_CLOSE: rv_close_loc(ctx, F, get_u16(ip)); return 0;
    case RV_SWAP: {
        JSValue v = F[(int8_t)ip[0]];
        F[(int8_t)ip[0]] = F[(int8_t)ip[1]];
        F[(int8_t)ip[1]] = v;
        return 0;
    }
    case RV_GETLC: case RV_GETLCT: {
        JSValue v = F[(int8_t)ip[1]];
        if (JS_IsUninitialized(v))
            goto check;
        rv_put(ctx, F, (int8_t)ip[0], JS_DupValue(ctx, v));
        return 0;
    }
    case RV_PUTLC: case RV_PUTLCI: {
        JSValue *q = &F[(int8_t)ip[0]], old = *q;
        if (JS_IsUninitialized(old) == (op == RV_PUTLC))
            goto check;
        *q = rv_take(ctx, F, (int8_t)ip[1]);
        JS_FreeValue(ctx, old);
        return 0;
    }
    case RV_GETVRC: {
        JSValue v = *RV_VREF(F, get_u16(ip + 1))->pvalue;
        if (JS_IsUninitialized(v))
            goto check;
        rv_put(ctx, F, (int8_t)ip[0], JS_DupValue(ctx, v));
        return 0;
    }
    case RV_PUTVRC: {
        JSValue *q = RV_VREF(F, get_u16(ip + 1))->pvalue, old = *q;
        if (JS_IsUninitialized(old))
            goto check;
        *q = rv_take(ctx, F, (int8_t)ip[0]);
        JS_FreeValue(ctx, old);
        return 0;
    }
    case RV_ADDVR: case RV_ADDVRC:
        if (op == RV_ADDVRC && JS_IsUninitialized(*RV_VREF(F, get_u16(ip + 2))->pvalue))
            return 1; /* the loop throws, from another place of the instruction */
        r = rv_addvr_slow(ctx, F, ip);
        break;
    case RV_CHKCTOR:
        if (!JS_IsUndefined(F[(int8_t)ip[0]]))
            return 0;
        rv_not_ctor_call(ctx);
        return -1;
    case RV_INITCTOR: r = rv_init_ctor(ctx, F, ip); break;
    case RV_CHKRET: {
        JSValue v = F[(int8_t)ip[1]];
        if (JS_VALUE_GET_TAG(v) != JS_TAG_OBJECT && !JS_IsUndefined(v)) {
            rv_chkret_throw(ctx, F);
            return -1;
        }
        F[(int8_t)ip[0]] = JS_NewBool(ctx, JS_IsUndefined(v));
        return 0;
    }
    case RV_THROW: JS_Throw(ctx, rv_take(ctx, F, (int8_t)ip[0])); return -1;
    case RV_THROWE: rv_throw_error(ctx, get_u32(ip), ip[4]); return -1;
    case RV_COPYR: r = rv_copy_rest(ctx, F, ip); break;
    case RV_COPYS: r = rv_copy_spread(ctx, F, ip); break;
    case RV_DSTART: r = rv_w_dstart(ctx, F, ip); break;
    case RV_DNEXT: {
        /* as in the loop */
        JSValue *it = F + (int8_t)ip[0] - 3 - ip[1];
        if (JS_VALUE_GET_TAG(it[2]) == JS_TAG_CATCH_OFFSET && JS_VALUE_GET_TAG(it[0]) == JS_TAG_OBJECT) {
            JSObject *p = JS_VALUE_GET_OBJ(it[0]);
            uint32_t n = -JS_VALUE_GET_INT(it[2]) - 1;
            if (p->fast_array && n < p->u.array.count && n < JS_DST_LAST) {
                it[2] = JS_DST_REC(n + 1);
                F[(int8_t)ip[0]] = JS_DupValue(ctx, p->u.array.u.values[n]);
                return 0;
            }
        }
        r = rv_w_for_of_next(ctx, F, ip);
        break;
    }
    case RV_W_GEN: r = rv_w_gen(ctx, F, ip); break;
    case RV_DEFEL: r = rv_defel(ctx, F, ip); break;
    case RV_DEFM: r = rv_defm(ctx, F, ip); break;
    case RV_REGEXP: case RV_IN: case RV_INK: r = rv_obj2_slow(ctx, F, ip, op); break;
    case RV_TOPK: {
        int tag = JS_VALUE_GET_TAG(F[(int8_t)ip[1]]);
        if (tag == JS_TAG_INT || tag == JS_TAG_STRING || tag == JS_TAG_SYMBOL) {
            rv_put(ctx, F, (int8_t)ip[0], rv_take(ctx, F, (int8_t)ip[1]));
            return 0;
        }
        r = rv_topk_slow(ctx, F, ip);
        break;
    }
    case RV_OLD: r = rv_old(ctx, F, ip); break;
    case RV_W_APPLY: r = rv_w_apply(ctx, F, ip); break;
    case RV_W_FOR_IN_START: r = rv_w_for_in_start(ctx, F, ip); break;
    case RV_W_FOR_IN_NEXT: r = rv_w_for_in_next(ctx, F, ip); break;
    case RV_W_FOR_OF_START: r = rv_w_for_of_start(ctx, F, ip); break;
    case RV_W_FOR_OF_NEXT: r = rv_w_for_of_next(ctx, F, ip); break;
    case RV_W_ITERATOR_CLOSE: r = rv_w_iterator_close(ctx, F, ip); break;
    case RV_W_TO_OBJECT: r = rv_w_to_object(ctx, F, ip); break;
    case RV_W_DELETE: r = rv_w_delete(ctx, F, ip); break;
    case RV_W_APPEND: r = rv_w_append(ctx, F, ip); break;
    case RV_W_COPY_DATA_PROPERTIES: r = rv_w_copy_data_properties(ctx, F, ip); break;
    case RV_GETELE: case RV_GETELET: {
        /* as in the loop */
        JSValue obj = F[(int8_t)ip[1]], key = F[(int8_t)ip[2]], itv = F[(int8_t)ip[3]];
        BOOL temp = op == RV_GETELET;
        if (JS_VALUE_GET_TAG(key) == JS_TAG_STRING && JS_VALUE_GET_STRING(key)->key_atom != JS_ATOM_NULL) {
            JSAtom atom = JS_VALUE_GET_STRING(key)->key_atom;
            if (JS_VALUE_GET_TAG(obj) == JS_TAG_OBJECT && JS_VALUE_GET_TAG(itv) == JS_TAG_OBJECT &&
                JS_VALUE_GET_OBJ(itv)->class_id == JS_CLASS_FOR_IN_ITERATOR) {
                JSForInIterator *it = JS_VALUE_GET_OBJ(itv)->u.for_in_iterator;
                JSObject *p = JS_VALUE_GET_OBJ(obj);
                if (p->shape == it->sh && it->idx != 0) {
                    JSShapeProperty *prs = &get_shape_prop(p->shape)[it->idx - 1];
                    JSValue v = p->prop[it->idx - 1].u.value;
                    if (prs->atom == atom && !(prs->flags & JS_PROP_TMASK) &&
                        !(atom == JS_ATOM_stack && JS_VALUE_GET_TAG(v) == JS_TAG_OBJECT)) {
                        rv_put(ctx, F, (int8_t)ip[0], JS_DupValue(ctx, v));
                        if (temp)
                            JS_FreeValue(ctx, obj);
                        return 0;
                    }
                }
            }
            if (rv_getel_atom(ctx, F, ip, FALSE, temp))
                return 0;
        }
        r = rv_getel_slow(ctx, F, ip, FALSE, temp);
        break;
    }
    case RV_FINEXT: {
        JSValue *w = &F[(int8_t)ip[0]];
        if (JS_VALUE_GET_TAG(w[-1]) == JS_TAG_OBJECT &&
            JS_VALUE_GET_OBJ(w[-1])->class_id == JS_CLASS_FOR_IN_ITERATOR) {
            JSForInIterator *it = JS_VALUE_GET_OBJ(w[-1])->u.for_in_iterator;
            JSShape *sh = it->sh;
            if (sh && it->idx < it->atom_count) {
                JSShapeProperty *prs = &get_shape_prop(sh)[it->idx];
                if (js_for_in_shape_key(ctx->rt, prs) && (prs->flags & JS_PROP_ENUMERABLE) &&
                    JS_VALUE_GET_OBJ(it->obj)->shape == sh) {
                    it->idx++;
                    *w = JS_DupValue(ctx, JS_MKPTR(JS_TAG_STRING, ctx->rt->atom_array[prs->atom]));
                    return 1;
                }
            }
        }
        if (rv_w_for_in_next(ctx, F, ip)) {
            *w = JS_UNDEFINED;
            return -1;
        }
        return !JS_VALUE_GET_BOOL(w[1]);
    }
    default: abort();
    }
    return r ? -1 : 0;
 check:
    rv_check_throw(ctx, F, ip);
    return -1;
}

/* the number of the case that RV_CASES goes to, or the number of cases for the default. One more: the
   loop must do it. */
static int jh_cases(JSContext *ctx, JSValue *F, const uint8_t *ip)
{
    JSValue v = F[(int8_t)ip[0]];
    const uint8_t *c = ip + 2;
    int n = ip[1] & 0x7f, i, res;
    if (ip[1] & 0x80) {
        int st = rv_case_table(v, c);
        c += 2 + (int)((sizeof(JSString *) + 1) << (c[0] & 15));
        if (st >= 0)
            return st;
    }
    for (i = 0; i < n; i++, c += 7) {
        res = goasm_case_atom(ctx->rt, v, get_u32(c));
        if (res < 0) {
            res = rv_case_slow(ctx, v, get_u32(c));
            if (res < 0) {
                JS_FreeValue(ctx, JS_GetException(ctx));
                return n + 1;
            }
        }
        if (res == c[4])
            break;
    }
    return i;
}

/* where a call goes on: 0 an exception, 1 it is done, else the machine code of the callee, whose
   frame is in Jit.F then. A frame that needs more at its return than machine code does is run
   from the loop, as one that there is no memory to compile. */
static uint64_t jh_frame(Jit *j, JSValue *Fn)
{
    RVHeader *h = (RVHeader *)Fn;
    uint32_t at;
    j->F = Fn;
    if ((h->dst & RV_DST_SEG) || jit_big(h->rf) || ((h->dst & RV_DST_EXTRA) && !h->rf->args))
        return (uintptr_t)j->buf + j->t_frame;
    at = jit_entry(j, Fn, 0);
    return (uintptr_t)JIT_AT(j, at ? at : j->t_frame);
}

#ifdef JIT_CHECK
static const char *jit_last = "";
extern int real_puts(const char *, size_t);
static int jit_nop;
static void jit_check(JSRuntime *rt, const char *where)
{
    int i, n = 0;
    JSShape *sh;
    char b[200];
    for (i = 0; i < rt->shape_hash_size; i++) {
        for (sh = rt->shape_hash[i]; sh; sh = sh->shape_hash_next) {
            if (++n > rt->shape_hash_count || js_rc(sh)->ref_count <= 0 || !sh->is_hashed ||
                get_shape_hash(sh->hash, rt->shape_hash_bits) != i) {
                real_puts(b, snprintf(b, sizeof(b), "BAD SHAPE at %s after %s: %d of %d rc %d hashed %d pinned %d props %d id %d op %d\n",
                    where, jit_last, n, rt->shape_hash_count, js_rc(sh)->ref_count, sh->is_hashed, sh->jit_pinned, sh->prop_count, sh->id, jit_nop));
                abort();
            }
        }
    }
    jit_last = where;
}
#else
#define jit_check(rt, where) ((void)0)
#endif

/* How many more calls of rf from machine code the loop does, as those of a built-in, before rf gets
   machine code. Much of a large program is called only a few times from a hot place. A long function
   takes more time to compile, and has to be called more often. */
static int jit_cool(RVFunc *rf)
{
    if (!JIT_TICKS || rf->hosted || (rf->jit && (rf->jit->hot || rf->jit->made[0])))
        return 0;
    return max_int(min_int(rf->code_len / 3, 250) - rf->heat, 0);
}
/* counts a call, and tells whether the loop does it */
static BOOL jit_cool_call(RVFunc *rf)
{
    if (!jit_cool(rf))
        return FALSE;
    rf->heat++;
    return TRUE;
}

#ifdef JIT_STATS
/* the functions that are called with a frame of C, by their name */
static struct { void *fn; int magic; uint32_t n; char name[40]; } jit_builtins[512];
static void jit_count_builtin(JSContext *ctx, JSObject *p)
{
    void *fn = p->class_id == JS_CLASS_C_FUNCTION ? (void *)p->u.cfunc.c_function.generic : (void *)(uintptr_t)p->class_id;
    int magic = p->class_id == JS_CLASS_C_FUNCTION ? p->u.cfunc.magic : 0, i;
    JSValue v;
    const char *s;
    for (i = 0; i < 511 && jit_builtins[i].n && (jit_builtins[i].fn != fn || jit_builtins[i].magic != magic); i++)
        ;
    if (!jit_builtins[i].n++) {
        jit_builtins[i].fn = fn;
        jit_builtins[i].magic = magic;
        v = JS_GetProperty(ctx, JS_MKPTR(JS_TAG_OBJECT, p), JS_ATOM_name);
        s = JS_ToCString(ctx, v);
        if (s)
            pstrcpy(jit_builtins[i].name, sizeof(jit_builtins[i].name), s);
        JS_FreeCString(ctx, s);
        JS_FreeValue(ctx, v);
    }
}
#endif
/* A helper that calls a C function does not write the headers, as Jit.t_late notes only where they are. This writes
   them: when something walks the frames (js_frame_enter), when machine code starts again above them, as that can
   note others, and when the helper fails. */
static void jit_late(JSRuntime *rt)
{
    Jit *j = rt->jit;
    JSValue *F;
    if (!j || !j->late.F)
        return;
    F = j->late.F;
    j->late.F = NULL;
    jit_headers(j, F, JIT_LATE_SP(j->late.sp));
    j->late.sp = NULL;
}
/* the helper is done. r: whether it failed */
static inline void jit_late_end(JSRuntime *rt, BOOL r)
{
    if (unlikely(r)) {
        jit_late(rt);
    } else {
        rt->jit->late.F = NULL;
        rt->jit->late.sp = NULL;
    }
}

static uint64_t jh_any_frame(Jit *j, JSValue *F);
static uint64_t jh_call(JSContext *ctx, JSValue *F, const uint8_t *pc, int what)
{
    JSRuntime *rt = ctx->rt;
    JSStackFrame *sf = rt->current_stack_frame;
    JSValue *W = F + (int8_t)what, this_v, v;
    int n = what >> 8 & 0xff, mode = what >> 16 & 1, drop = what >> 17 & 1, i;
    int dst = drop ? RV_DST_DROP : (int8_t)what - mode;
    JSObject *p;
    RVFunc *rf;

    jit_check(rt, "call");
    this_v = mode ? W[-1] : JS_UNDEFINED;
 again:
    if (JS_VALUE_GET_TAG(W[0]) == JS_TAG_OBJECT) {
        p = JS_VALUE_GET_OBJ(W[0]);
        if (p->class_id == JS_CLASS_BYTECODE_FUNCTION) {
            rf = p->u.func.function_bytecode->rv;
            if (rf == RV_UNCONVERTED)
                rf = rv_convert(ctx, p->u.func.function_bytecode);
            if (rf->arg_count >= 0 && rf->realm == ctx && rt->call_depth < rt->max_call_depth &&
                !js_uncatchable_pending(rt) && !jit_cool_call(rf)) {
                BOOL seg;
                jit_late(rt);
                for (; n > rf->arg_count && !rf->args; n--)
                    JS_FreeValue(ctx, W[n]);
                seg = (uint8_t *)(W + (n > rf->arg_count ? n + 1 : 0)) + rf->room_b >
                    (uint8_t *)rt->rv_end;
                if (seg) {
                    W = rv_seg_move(ctx, F, W, n, this_v, rf);
                    if (!W)
                        return 0;
                }
                rt->call_depth++;
                F = rv_enter_args(ctx, F, pc, W, n, this_v, dst);
                if (seg)
                    ((RVHeader *)F)->dst |= RV_DST_SEG;
                return jh_any_frame(rt->jit, F);
            }
        }
    }
#ifdef JIT_STATS
    if (JS_VALUE_GET_TAG(W[0]) == JS_TAG_OBJECT)
        jit_count_builtin(ctx, JS_VALUE_GET_OBJ(W[0]));
#endif
    rt->rv_top = W + 1 + n;
    sf->cur_pc = pc;
    sf->cur_sp = F;
    i = JS_VALUE_GET_TAG(W[0]) == JS_TAG_OBJECT ? JS_VALUE_GET_OBJ(W[0])->rv_fast : RV_FAST_NONE;
    if (i != RV_FAST_NONE &&
        !JS_IsUninitialized(v = (drop ? rv_fast_drop_fns : rv_fast_fns)[i](ctx, W, n, this_v)))
        ;
    else if (rv_unwrap_first(ctx, W[0], i == RV_FAST_CALL) &&
             (i = rv_unwrap_call(ctx, W, n, this_v)) >= 0 &&
             (n = i, this_v = rt->rv_unwrap_this, rv_unwrap_in_loop(W[0])))
        goto again;
    else if (js_call_c_direct_ok(rt, W[0]))
        v = js_call_c_direct(ctx, W[0], this_v, n, W + 1);
    else
        v = JS_CallInternal(ctx, W[0], this_v, JS_UNDEFINED, n, W + 1, 0);
    for (i = 0; i <= n; i++)
        JS_FreeValue(ctx, W[i]);
    JS_FreeValue(ctx, this_v);
    jit_late_end(rt, JS_IsException(v));
    if (JS_IsException(v))
        return 0;
    if (drop)
        JS_FreeValue(ctx, v);
    else
        F[dst] = v;
    return 1;
}

static uint64_t jh_new(JSContext *ctx, JSValue *F, const uint8_t *pc, int what)
{
    JSValue *W;
    jit_check(ctx->rt, "new");
    W = F + (int8_t)pc[-2];
    if (JS_VALUE_GET_TAG(W[0]) == JS_TAG_OBJECT &&
        JS_VALUE_GET_OBJ(W[0])->class_id == JS_CLASS_BYTECODE_FUNCTION &&
        jit_cool_call(JS_VALUE_GET_OBJ(W[0])->u.func.function_bytecode->rv))
        return !rv_new_slow(ctx, F, pc);
    W = rv_new_frame(ctx, F, pc);
    jit_check(ctx->rt, "new frame");
    if (W > RV_NEW_OUT)
        return jh_frame(ctx->rt->jit, W);
    if (!W || rv_new_slow(ctx, F, pc))
        return 0;
    return 1;
}

/* f.apply(t, arguments): pc is the end of the CALLM after it */
static uint64_t jh_callma(JSContext *ctx, JSValue *F, const uint8_t *pc, int what)
{
    JSValue *W = rv_callma(ctx, F, pc - 6, pc);
    if (!W)
        return 0;
    return W == F ? 1 : jh_frame(ctx->rt->jit, W);
}
static int jh_args(JSContext *ctx, JSValue *F, const uint8_t *ip, int op)
{
    switch (op) {
    case RV_ARGS: return rv_args(ctx, F, ip) ? -1 : 0;
    case RV_ARGMAT: return rv_argmat_slow(ctx, F, ip) ? -1 : 0;
    case RV_ARGLEN:
        return rv_arglen_slow(ctx, F, ip) ? -1 : 0;
    default:
        return rv_argget_slow(ctx, F, ip) ? -1 : 0;
    }
}

/* ---- the parts of instructions ---- */

/* what the code of an instruction gives in place of the next pc. J_NOT: another way must do it, and nothing is
   done but checks. */
enum { J_END = -1, J_LATER = -2, J_NOT = -3 };

/* the number of a new JSite. jit_ready has made sure that there is room. */
static int jit_site_new(Jit *j, JSite s)
{
    int i;
    for (i = j->nsite - 1; i >= 0 && i >= j->nsite - 12; i--) {
        const JSite *t = &j->sites[i];
        if (t->rf == s.rf && t->retpc == s.retpc && t->hb == s.hb && t->dst == s.dst && t->lent == s.lent &&
            t->argc == s.argc && t->ncopy == s.ncopy && !memcmp(t->copy, s.copy, s.ncopy * sizeof(s.copy[0])))
            return i;
    }
    if (j->nsite == j->csite) {
        jit_give_up(j);
        j->nsite--;
    }
    j->sites[j->nsite] = s;
    return j->nsite++;
}

/* what JSite has of the slots of the frame from lo to hi, which is the one of f */
static void jit_site_slots(Jit *j, JSite *s, JFunc *f, int hi)
{
    int i, base = f->lo + f->rf->fofs;
    s->lent = jit_lent(j, f->lo, hi);
    for (i = f->lo; i < base; i++) {
        if (j->v[i].kind != K_ALIAS)
            continue;
        if (s->ncopy == JSITE_COPIES) {
            JIT_BUG(j);
            return;
        }
        s->copy[s->ncopy].to = i - base;
        s->copy[s->ncopy++].from = j->v[i].x - base;
    }
}

/* The functions that the code is a part of get entries on the machine stack, as if they had been called:
   before something looks at the frames. lent: with what is lent, when the code can be left while the
   entries are there. done: the headers are written. They are taken off by jit_virt_gone. */
static void jit_virt1(Jit *j, JFunc *f, BOOL lent, BOOL done)
{
    JFunc *up = f->up;
    JSite s = { .rf = f->rf, .argc = f->rf->args ? f->argc : -1, .dst = f->dst };
    int n;
    if (!up)
        return;
    jit_virt1(j, up, lent, done);
    s.retpc = up->rf->code + f->end;
    s.hb = (f->lo + f->rf->fofs - up->lo - up->rf->fofs) * 16;
    if (lent)
        jit_site_slots(j, &s, up, f->lo);
    n = jit_site_new(j, s);
    e_virt(j, done ? n + JSITE_DONE : n);
}
static void jit_virt(Jit *j, BOOL lent, BOOL done) { jit_virt1(j, j->f, lent, done); }
static void jit_virt_gone(Jit *j)
{
    if (j->f->level)
        e_lea(j, 1, JR_SP, JR_SP, 16 * j->f->level);
}

/* Writes the headers of the frame F and of its callers in this run that have none yet. sp is the
   machine stack of F: the return address, then the number of the JSite. */
static void jit_headers(Jit *j, JSValue *F, int64_t *sp)
{
    for (; sp[1] >= 0; sp += 2) {
        JSite *s = &j->sites[sp[1]];
        RVHeader *h = (RVHeader *)F;
        /* see jit_any_call */
        JSValue *caller = s->hb ? (JSValue *)((uint8_t *)F - s->hb) : h->caller;
        RVFunc *rf = s->hb ? s->rf : h->rf;
        h->caller = caller;
        h->retpc = s->retpc;
        h->k = rf->k;
        h->var_refs = JS_VALUE_GET_OBJ(F[-rf->fofs])->u.func.var_refs;
        if (!rf->args || s->argc >= 0) {
            h->rf = rf;
            h->dst = s->dst;
        }
        if (s->argc >= 0)
            h->argc = s->argc;
        sp[1] += JSITE_DONE;
        F = caller;
    }
}

/* machine code is left in the frame F, for the loop */
static void jit_left(Jit *j, JSValue *F, int64_t *sp)
{
    int i;
    /* jit_to_loop has written the headers of these */
    for (i = j->virt; i > 0; i--)
        F = ((RVHeader *)F)->caller;
    jit_headers(j, F, sp);
    j->rt->call_depth = (int)((j->top + 8 - (uint64_t)sp) >> 4) + j->virt;
    j->virt = 0;
    for (; sp[1] != -1; sp += 2) {
        const JSite *s = &j->sites[sp[1] - JSITE_DONE];
        uint64_t m = s->lent;
        F = ((RVHeader *)F)->caller;
        for (i = 0; i < s->ncopy; i++)
            F[s->copy[i].to] = JS_DupValue(j->ctx, F[s->copy[i].from]);
        for (; m; m &= m - 1)
            JS_DupValue(j->ctx, F[__builtin_ctzll(m) - ((RVHeader *)F)->rf->fofs]);
    }
}

static void jit_sync(Jit *j, uint32_t end)
{
    e_movp(j, JR_X, j->f->rf->code + end);
    e_store(j, 1, JR_X, JR_SF, offsetof(JSStackFrame, cur_pc));
    e_store(j, 1, JR_F, JR_SF, offsetof(JSStackFrame, cur_sp));
    e_lea(j, 1, JR_X, JR_F, j->f->rf->fsize * 16);
    e_store(j, 1, JR_X, JR_RT, offsetof(JSRuntime, rv_top));
}

static void jit_exc(Jit *j, int cc, uint32_t end)
{
    int c = jit_cold(j, C_EXC);
    j->cold[c].end = end;
    jit_jcc(j, cc, c);
}

#ifdef JIT_STATS
static struct { uint32_t n; int f, pc, depth; const char *why; } jit_site_n[400000];
static int jit_nsite;
static const char *jit_why = "";
static void jit_count(Jit *j, uint32_t *by_op)
{
    int k = jit_nsite < 399999 ? jit_nsite++ : 399999;
    jit_site_n[k].f = j->f->no;
    jit_site_n[k].pc = j->pc;
    jit_site_n[k].depth = j->depth;
    jit_site_n[k].why = jit_why;
    jit_why = "";
    e_movp(j, JR_X, &by_op[j->f->ops[j->pc]]);
    e_incm(j, JR_X, 0);
    e_movp(j, JR_X, &jit_site_n[k].n);
    e_incm(j, JR_X, 0);
}
#define WHY(s) (jit_why = (s))
#else
#define WHY(s) ((void)0)
#endif

/* the call of a helper. All its arguments are there. */
static void jit_help_call(Jit *j, const void *fn)
{
    jit_virt(j, FALSE, FALSE);
    e_help(j, fn);
    jit_virt_gone(j);
}

/* a helper fn(ctx, F, a, b, c) with everything in the frame. It gives back what it reads. */
static void jit_help(Jit *j, uint32_t end, const void *fn, uint64_t a, int b, int c)
{
    jit_no_copies(j, j->total, j->lo);
    jit_flush1(j);
    jit_noregs(j);
    jit_sync(j, end);
#ifdef JIT_STATS
    jit_count(j, j->helped);
#endif
    e_movp(j, JR_A0, j->ctx);
    e_mov(j, 1, JR_A1, JR_F);
    e_movi(j, JR_A2, a);
    e_movi(j, JR_A3, (uint32_t)b);
    e_movi(j, JR_A4, (uint32_t)c);
    jit_help_call(j, fn);
    e_alu(j, 0, X_TEST, JR_X, JR_X);
    jit_exc(j, CC_S, end);
    jit_forget(j);
}
/* The same for a function fn(ctx, F, a, b) that runs no JavaScript and throws nothing: no one looks at the frames
   then. */
static void jit_quick_help(Jit *j, const void *fn, uint64_t a, int b)
{
    jit_no_copies(j, j->total, j->lo);
    jit_flush1(j);
    jit_noregs(j);
    e_movp(j, JR_A0, j->ctx);
    e_mov(j, 1, JR_A1, JR_F);
    e_movi(j, JR_A2, a);
    e_movi(j, JR_A3, (uint32_t)b);
    e_call(j, fn);
    jit_set_epoch(j, FALSE);
}
static void jit_gone(Jit *j, int i)
{
    if (i >= 0 && IS_TEMP(i))
        jit_drop(j, i);
}

/* the loop runs this instruction */
static BOOL jit_can(int op);
#ifdef JIT_STATS
extern char *real_env(const char *); extern int real_puts(const char *, size_t);
static int jit_num(const char *s, int d)
{
    int n = 0;
    if (!s || !*s)
        return d;
    for (; *s; s++)
        n = n * 10 + *s - '0';
    return n;
}
static int jit_nfunc, jit_lo = -1, jit_hi, jit_say, jit_maxop = 1 << 30;
static int jit_nop;
static void jit_named(Jit *j, JFunc *f)
{
    char b[200];
    if (jit_lo < 0) {
        jit_lo = jit_num(real_env("JLO"), 0);
        jit_hi = jit_num(real_env("JHI"), 1 << 30);
        jit_say = jit_num(real_env("JSAY"), 0);
        jit_maxop = jit_num(real_env("JN"), 1 << 30);
    }
    f->no = jit_nfunc++;
    f->off = f->no < jit_lo || f->no >= jit_hi;
    if (jit_say && !f->off) {
        const char *n = JS_AtomToCString(j->ctx, f->rf->b->func_name);
        real_puts(b, snprintf(b, sizeof(b), "[%d %s]\n", f->no, n));
    }
}
#endif
static void jit_mark(JFunc *f, uint32_t pc)
{
#ifdef JIT_STATS
    if (f->off || jit_nop >= jit_maxop)
        return;
#endif
    if (pc < (uint32_t)f->rf->code_len && jit_can(f->ops[pc])) {
        f->rf->code[pc] = RV_JIT;
        f->marks[pc >> 3] |= 1u << (pc & 7);
    }
}
static int jit_leave(Jit *j, uint32_t end)
{
#ifdef JIT_STATS
    jit_count(j, j->left);
#endif
    jit_flush(j);
    jit_unlend(j);
    jit_exit(j, j->pc, JIT_NEXT);
    if (end)
        jit_mark(j->f, end);
    return J_END;
}

/* a value in memory, as it is while this is compiled, checked and read. FALSE when its type is
   not known. */
static BOOL jit_load(Jit *j, int base, int index, int32_t disp, const JSValue *h, JV *r)
{
    int t = h ? jt_of(*h) : T_UNK;
    memset(r, 0, sizeof(*r));
    if (t == T_UNK || j->depth >= jit_guesses(j))
        return FALSE;
    e_alumi(j, 0, X_CMP, base, index, disp + 8, jt_tag[t]);
    jit_jcc(j, CC_NE, jit_fail(j));
    r->type = t;
    r->kind = K_REG;
    switch (t) {
    case T_NULL: case T_UNDEF:
        r->kind = K_IMM;
        break;
    case T_F64:
        r->reg = jit_xalloc(j);
        e_movsd_load(j, r->reg, base, index, disp);
        break;
    default:
        r->reg = jit_galloc(j);
        e_loadx(j, t >= T_OBJ, r->reg, base, index, disp);
        if (t >= T_OBJ)
            r->flags = JF_OWED;
    }
    return TRUE;
}

/* the same for any type, with a reference, into the slot d */
static void jit_load2(Jit *j, int base, int index, int32_t disp, int *g, int *gt)
{
    uint8_t *at;
    *g = jit_galloc(j);
    *gt = jit_galloc(j);
    e_loadx(j, 1, *g, base, index, disp);
    e_loadx(j, 1, *gt, base, index, disp + 8);
    e_alu(j, 0, X_TEST, *gt, *gt);
    at = e_jcc8(j, CC_NS);
    jit_incref(j, *g);
    e_here8(j, at);
}

/* the result of a read from the object in slot o, which a temp gives back */
static void jit_loaded(Jit *j, int d, int o, JV r, const JSValue *h)
{
    if (o >= 0 && IS_TEMP(o)) {
        if (jit_owns(j, o))
            jit_own(j, &r);
        jit_consume(j, o);
    }
    jit_assign(j, d, r, h);
}

/* key: a temp that is gone too, or -1. Not before the checks here: what they fail into needs it. */
static void jit_read(Jit *j, int d, int o, int key, int base, int index, int32_t disp,
                     const JSValue *h)
{
    JV r;
    int g, gt;
    if (jit_load(j, base, index, disp, h, &r)) {
        jit_gone(j, key);
        jit_loaded(j, d, o, r, h);
        return;
    }
    jit_load2(j, base, index, disp, &g, &gt);
    jit_gone(j, key);
    if (o >= 0)
        jit_consume(j, o);
    jit_assign2(j, d, g, gt, h);
}

static void jit_shape(Jit *j, int i, int g, JSShape *sh)
{
    uint32_t id = jit_shape_id(j, sh);
    i = jroot(j, i);
    if (jit_x_of(&j->v[i]) == id)
        return;
    e_alumi(j, 0, X_CMP, g, -1, offsetof(JSObject, shape), id);
    jit_jcc(j, CC_NE, jit_fail(j));
    if (!(j->v[i].flags & JF_FUN))
        j->v[i].x = id;
    j->change++;
    jit_found_out(j, i);
}
/* the shape that the object in slot i, now p, has once the code before this has run */
static JSShape *jit_shape_now(Jit *j, int i, JSObject *p)
{
    uint32_t x = jit_x_of(&j->v[jroot(j, i)]);
    return x ? (JSShape *)((uintptr_t)p >> 32 << 32 | x) : p->shape;
}
static BOOL jit_has(JSShape *sh, JSAtom atom)
{
    JSShapeProperty *prs = get_shape_prop(sh);
    uint32_t h = sh->hash_table[(uintptr_t)atom & sh->prop_hash_mask];
    while (h && prs[h - 1].atom != atom)
        h = prs[h - 1].hash_next;
    return h != 0;
}
static void jit_array(Jit *j, int i, int g)
{
    i = jroot(j, i);
    if (j->v[i].flags & JF_ARR)
        return;
    e_cmp16(j, g, offsetof(JSObject, class_id), JS_CLASS_ARRAY);
    jit_jcc(j, CC_NE, jit_fail(j));
    j->v[i].flags |= JF_ARR;
    j->change++;
    jit_found_out(j, i);
}

static void jit_epoch(Jit *j)
{
    if (j->v[FACT_EPOCH].type)
        return;
    e_alumi(j, 0, X_CMP, JR_RT, -1, offsetof(JSRuntime, jit_proto_epoch), j->rt->jit_proto_epoch);
    jit_jcc(j, CC_NE, jit_fail_epoch(j));
    jit_set_epoch(j, TRUE);
}

/* The object in slot o, which is in g and has the shape of p, is an array if p is one, and else one
   whose properties are all in its shape. Before jit_epoch: see js_shape_exotic. */
static void jit_plain_object(Jit *j, int o, int g, JSObject *p)
{
    if (p->is_exotic) {
        jit_array(j, o, g);
    } else if (!p->shape->exotic) {
        p->shape->jit_no_exotic = TRUE;
    } else {
        e_testm(j, g, jit_layout.at, jit_layout.exotic);
        jit_jcc(j, CC_NE, jit_fail(j));
    }
}

static RVFunc *jit_rf(Jit *j, JSObject *p);
/* The key x when the getter f is just function () { return this.x }, or the setter f is
   function (v) { this.x = v }. Else JS_ATOM_NULL. x can be the name of a private field: *name is that
   symbol then, else undefined. */
static JSAtom jit_accessor_key(Jit *j, JSObject *f, BOOL set, JSValue *name)
{
    enum { A_NONE, A_THIS, A_ARG, A_NAME, A_RESULT };
    uint8_t is[256] = { 0 };
    JFunc *f2;
    RVFunc *rf;
    const uint8_t *p;
    int i, op;
    JSAtom key = JS_ATOM_NULL;
#define SL(n) is[(uint8_t)(p[n] + rf->fofs)]
    *name = JS_UNDEFINED;
    if (!f || f->class_id != JS_CLASS_BYTECODE_FUNCTION)
        return JS_ATOM_NULL;
    rf = jit_rf(j, f);
    if (!rf || rf->arg_count != set || rf->fofs + rf->fsize > 100 || !(f2 = jit_func_of(j, rf)))
        return JS_ATOM_NULL;
    is[1 + rf->arg_count] = A_THIS;
    if (set)
        is[1] = A_ARG;
    for (i = 0, p = f2->ops; i < 8; i++) {
        op = p[0];
        switch (op) {
        case RV_THISC:
            SL(1) = A_THIS;
            p += 2;
            break;
        case RV_MOVL: case RV_MOV:
            SL(1) = SL(2);
            p += 3;
            break;
        case RV_GETVR:
            if (!JS_IsUndefined(*name))
                return JS_ATOM_NULL;
            *name = *f->u.func.var_refs[get_u16(p + 2)]->pvalue;
            if (JS_VALUE_GET_TAG(*name) != JS_TAG_SYMBOL)
                return JS_ATOM_NULL;
            SL(1) = A_NAME;
            p += 4;
            break;
        case RV_GETF: case RV_GETFT:
            if (set || key || SL(2) != A_THIS || !JS_IsUndefined(*name))
                return JS_ATOM_NULL;
            key = get_u32(p + 3);
            SL(1) = A_RESULT;
            p += 15;
            break;
        case RV_PUTF:
            if (!set || key || SL(1) != A_THIS || (p[3] & RV_PUT_VAL_K) || SL(2) != A_ARG ||
                !JS_IsUndefined(*name))
                return JS_ATOM_NULL;
            key = get_u32(p + 4);
            p += 32;
            break;
        case RV_OLD:
            op = (uint8_t)(p[2] + rf->fofs); /* the slot above its operands */
            if (key || op < 3 || JS_IsUndefined(*name) || is[op - 1] != A_NAME)
                return JS_ATOM_NULL;
            if (!set && p[3] == OP_get_private_field && is[op - 2] == A_THIS)
                is[op - 2] = A_RESULT;
            else if (!set || p[3] != OP_put_private_field || is[op - 2] != A_ARG || is[op - 3] != A_THIS)
                return JS_ATOM_NULL;
            key = js_symbol_to_atom(j->ctx, *name);
            p += 1 + p[1];
            break;
        default:
            if (op < RV_RETN || op >= RV_OP_COUNT ||
                (!set && (op >= RV_RETN + 2 * (RV_RETN_MAX + 1) || SL(1) != A_RESULT)))
                return JS_ATOM_NULL;
            return key;
        }
    }
    return JS_ATOM_NULL;
#undef SL
}

/* checks that the object in slot o, now p, has the accessor pr of q, itself or a prototype, with a
   function like f at the offset at in it. With a private name it is f itself: another one can have
   another name. */
static void jit_accessor(Jit *j, int o, JSObject *p, JSObject *q, JSProperty *pr, int at, JSObject *f,
                         JSValue name)
{
    int g = jit_g(j, o);
    jit_shape(j, o, g, p->shape);
    if (q == p) {
        e_load(j, 1, JR_X, g, offsetof(JSObject, prop));
        at += (pr - p->prop) * 16;
    } else {
        jit_plain_object(j, o, g, p);
        jit_epoch(j);
        e_movp(j, JR_X, &pr->u);
    }
    if (!JS_IsUndefined(name)) {
        jit_pin(j, JS_DupValue(j->ctx, JS_MKPTR(JS_TAG_OBJECT, f)));
        e_ptr(j, JR_Y, f);
        e_cmpm(j, 1, JR_Y, JR_X, at);
        jit_jcc(j, CC_NE, jit_fail(j));
        return;
    }
    /* any function with this bytecode, which the JFunc of it keeps */
    e_load(j, 1, JR_X, JR_X, at);
    e_alu(j, 1, X_TEST, JR_X, JR_X);
    jit_jcc(j, CC_E, jit_fail(j));
    e_ptr(j, JR_Y, f->u.func.function_bytecode);
    e_cmpm(j, 1, JR_Y, JR_X, offsetof(JSObject, u.func.function_bytecode));
    jit_jcc(j, CC_NE, jit_fail(j));
}

/* the temp d gets a function that is a constant */
static void jit_set_fun(Jit *j, int d, JV v, const JSValue *h)
{
    jit_unalias(j, d);
    jit_drop(j, d);
    j->v[d] = v;
    if (h) {
        j->hint[d] = *h;
        j->hinted[d] = 1;
    }
}

static BOOL jit_has(JSShape *sh, JSAtom atom);
/* The rest of a GETF of atom into slot d once the kind of the object is known: q is the prototype that has it at
   pr, or NULL. o is a temp to give back, or -1. */
static int jit_getf_from(Jit *j, uint32_t end, int d, int o, int key, JSAtom atom, JSObject *q, JSProperty *pr)
{
    const JSValue undef = JS_UNDEFINED;
    jit_epoch(j);
    if (!q) {
        jit_gone(j, key);
        jit_loaded(j, d, o, (JV){ .type = T_UNDEF, .kind = K_IMM }, &undef);
        return end;
    }
    if (!q->shape->is_hashed && IS_TEMP(d) && !__JS_AtomIsTaggedInt(atom) && j->f->objects < JIT_OBJECTS &&
        JS_VALUE_GET_TAG(pr->u.value) == JS_TAG_OBJECT &&
        (JS_VALUE_GET_OBJ(pr->u.value)->class_id == JS_CLASS_BYTECODE_FUNCTION ||
         JS_VALUE_GET_OBJ(pr->u.value)->class_id == JS_CLASS_C_FUNCTION) && js_const_func(q, pr)) {
        /* a method, as a constant: a write of another one changes the epoch (js_const_value) */
        JSValue f = pr->u.value;
        jit_known(j, JS_VALUE_GET_OBJ(f));
        jit_gone(j, key);
        if (o >= 0)
            jit_consume(j, o);
        jit_set_fun(j, d, (JV){ .type = T_OBJ, .flags = JF_FUN | JF_OWED | JF_DIRTY,
                                .x = jit_low(JS_VALUE_GET_OBJ(f)) }, &f);
        return end;
    }
    e_movp(j, JR_X, &pr->u.value);
    jit_read(j, d, o, key, JR_X, -1, 0, &pr->u.value);
    return end;
}

/* whether an object of the shape of p can have facts for its keys: the length of an array changes in other ways */
static BOOL jit_has_facts(const Jit *j, const JSObject *p)
{
    return j->facts && !p->is_exotic && p->class_id != JS_CLASS_GLOBAL_OBJECT;
}

/* the address of the properties of the object c, which is in the register g, in a register */
static int jit_props(Jit *j, uint32_t c, int g)
{
    int k = jit_fact(j, c, FACT_PROPS), r;
    if (k >= 0) {
        r = j->v[FACT_VAL(k)].reg;
        j->pin |= 1u << r;
        j->guse[r] = ++j->clock;
        return r;
    }
    r = jit_galloc(j);
    e_load(j, 1, r, g, offsetof(JSObject, prop));
    jit_learn(j, c, FACT_PROPS, (JV){ .type = T_INT, .kind = K_REG, .reg = r }, NULL);
    return r;
}

/* A read of the field at, now pv, of c: what jit_read does, but a fact tells what is there, and
   there is one after it. o: the slot of the object, which is in the register g, or -1 for a variable that is at
   base + disp. */
static void jit_read_known(Jit *j, int d, int o, BOOL temp, int g, int base, int32_t disp, uint32_t c, uint32_t at,
                           const JSValue *pv)
{
    int k = jit_fact(j, c, at), t;
    JSValue hv;
    const JSValue *h = pv;
    JV r;
    if (k >= 0) {
        r = j->v[FACT_VAL(k)];
        t = r.type;
        if (j->fhinted[k]) {
            hv = j->fhint[k];
            h = &hv;
        } else if (jt_of(*pv) != t) {
            h = NULL;
        }
        if (r.kind == K_REG) {
            uint16_t *map = t == T_F64 ? j->xmap : j->gmap;
            uint32_t *pin = t == T_F64 ? &j->xpin : &j->pin;
            *pin |= 1u << r.reg;
            if (map[r.reg]) {
                /* a slot has it, and this one needs its own */
                int from = r.reg;
                r.reg = t == T_F64 ? jit_xalloc(j) : jit_galloc(j);
                if (t == T_F64)
                    e_movaps(j, r.reg, from);
                else
                    e_mov(j, 1, r.reg, from);
            }
        } else if (r.kind == K_MEM && (t == T_NULL || t == T_UNDEF)) {
            r.kind = K_IMM;
        } else if (r.kind == K_MEM) {
            if (o >= 0) {
                base = jit_props(j, c, g);
                disp = at * 16;
            }
            r.kind = K_REG;
            if (t == T_F64) {
                r.reg = jit_xalloc(j);
                e_movsd_load(j, r.reg, base, -1, disp);
            } else {
                r.reg = jit_galloc(j);
                e_load(j, t >= T_OBJ, r.reg, base, disp);
            }
            jit_learn(j, c, at, r, h);
        }
        r.flags |= t >= T_OBJ ? JF_OWED : 0;
    } else {
        if (o >= 0) {
            base = jit_props(j, c, g);
            disp = at * 16;
        }
        if (!jit_load(j, base, -1, disp, h, &r)) {
            int gt;
            jit_load2(j, base, -1, disp, &g, &gt);
            if (temp)
                jit_consume(j, o);
            jit_assign2(j, d, g, gt, h);
            return;
        }
        if (r.type >= T_OBJ)
            r.n = jit_next_number(j);
        jit_learn(j, c, at, r, h);
    }
    if (temp && IS_TEMP(o)) {
        if (jit_owns(j, o) && T_IS_REF(r.type) && !jit_kept(j, r.n, o, 0))
            jit_own(j, &r);
        jit_consume(j, o);
    }
    jit_assign(j, d, r, h);
}

static BOOL jit_mega_getf(Jit *j, int d, int o, JSAtom atom, int temp);
static RVFunc *jit_rf(Jit *j, JSObject *p);
static int jit_copy(Jit *j, uint32_t end, int d, int s);
static int jit_call(Jit *j, uint32_t end, int w, int argc, int this, int t, BOOL drop);

/* A getter is called as a method is: with the object in the temp d, and itself in the next one. No other temp is above
   d. What a try of it has put there is nothing for the next try, or for the loop. */
static void jit_getter_undo(Jit *j, int d, int o)
{
    if (!IS_TEMP(d))
        return;
    if (d != o)
        jit_drop(j, d);
    if (d + 1 < j->total && d + 1 != o)
        jit_drop(j, d + 1);
}

static JSValue js_typed_array_get_length(JSContext *ctx, JSValueConst this_val);
static JSValue js_map_get_size(JSContext *ctx, JSValueConst this_val, int magic);
struct JTyped;
static const struct JTyped *jit_typed_of(JSObject *p);
/* o.length of a typed array, and o.size of a Map or a Set: getters that are C functions. o is an object, now p. J_NOT
   when it is another one: nothing is done then. */
static int jit_c_getter(Jit *j, uint32_t end, int d, int o, JSAtom atom, int temp, JSObject *p)
{
    BOOL size = atom == JS_ATOM_size && (p->class_id == JS_CLASS_MAP || p->class_id == JS_CLASS_SET);
    JSShapeProperty *prs = NULL;
    JSProperty *pr;
    JSObject *q, *f;
    JSValue h;
    int g, r;
    if ((!size && !(atom == JS_ATOM_length && jit_typed_of(p))) || !p->shape->is_hashed ||
        find_own_property(&pr, p, atom) || j->f->objects >= JIT_OBJECTS)
        return J_NOT;
    for (q = jit_up(p->shape); q && !(prs = find_own_property(&pr, q, atom)); q = jit_up(q->shape)) {
        if (q->is_exotic)
            return J_NOT;
    }
    if (!prs || (prs->flags & JS_PROP_TMASK) != JS_PROP_GETSET || !(f = pr->u.getset.getter) ||
        f->class_id != JS_CLASS_C_FUNCTION ||
        (size ? f->u.cfunc.c_function.getter_magic != js_map_get_size || f->u.cfunc.magic != p->class_id - JS_CLASS_MAP :
         f->u.cfunc.c_function.getter != js_typed_array_get_length))
        return J_NOT;
    g = jit_g(j, o);
    jit_shape(j, o, g, p->shape);
    e_cmp16(j, g, offsetof(JSObject, class_id), p->class_id);
    jit_jcc(j, CC_NE, jit_fail(j));
    jit_epoch(j);
    /* the getter of a property can change without a new epoch */
    jit_pin(j, JS_DupValue(j->ctx, JS_MKPTR(JS_TAG_OBJECT, f)));
    e_movp(j, JR_X, &pr->u);
    e_ptr(j, JR_Y, f);
    e_cmpm(j, 1, JR_Y, JR_X, offsetof(JSProperty, u.getset.getter));
    jit_jcc(j, CC_NE, jit_fail(j));
    r = jit_galloc(j);
    if (size) {
        e_load(j, 1, r, g, offsetof(JSObject, u.map_state));
        e_load(j, 0, r, r, offsetof(JSMapState, record_count));
        h = JS_NewInt32(j->ctx, p->u.map_state->record_count);
    } else {
        e_load(j, 0, r, g, offsetof(JSObject, u.array.count));
        h = JS_NewInt32(j->ctx, p->u.array.count);
    }
    jit_loaded(j, d, temp ? o : -1, (JV){ .type = T_INT, .kind = K_REG, .reg = r }, &h);
    return end;
}

/* key: the slot of a symbol that is the name, as jit_read has it: J_NOT when this is no way for it. Else -1. */
static int jit_get_atom(Jit *j, uint32_t end, int d, int o, JSAtom atom, int temp, int key)
{
    int t, g;
    JSAtom by = JS_ATOM_NULL;
    const JSValue *h;
    JSObject *p, *q;
    JSProperty *pr, *pr1;
    JSShapeProperty *prs;
    const JSValue undef = JS_UNDEFINED;
    JSValue name;
    JV r;

    if (key < 0)
        jit_getter_undo(j, d, o);
    t = jit_need(j, o);
    if (t < 0)
        return J_LATER;
    if (t == T_STR && atom == JS_ATOM_length) {
        g = jit_g(j, o);
        r = (JV){ .type = T_INT, .kind = K_REG, .reg = jit_galloc(j) };
        e_load(j, 0, r.reg, g, 0);
        e_alui(j, 0, X_AND, r.reg, 0x7fffffff);
        jit_loaded(j, d, o, r, NULL);
        return end;
    }
    h = jhint(j, o);
    if (t == T_OBJ && !h)
        return J_LATER;
    WHY("depth");
    if (t == T_UNK || j->depth >= jit_guesses(j))
        goto slow;
    if (t == T_OBJ) {
        p = JS_VALUE_GET_OBJ(*h);
        if (jit_shape_now(j, o, p) != p->shape)
            return J_LATER;
        WHY("no shape id");
        if (!p->shape->is_hashed && (p->is_exotic || j->f->objects >= JIT_OBJECTS || p->shape->jit_written == ~0ull))
            goto slow;
        if (key < 0 && (g = jit_c_getter(j, end, d, o, atom, temp, p)) != J_NOT)
            return g;
    } else {
        if (!h)
            h = &undef;
        p = goasm_field_proto(j->ctx, t == T_STR ? JS_MKVAL(JS_TAG_STRING, 0) :
                              t == T_INT || t == T_F64 ? JS_NewInt32(j->ctx, 0) : undef, atom);
        if (!p)
            goto slow;
        jit_rely(p); /* a new property of it changes the epoch */
    }
 find:
    for (q = p; q; q = jit_up(q->shape)) {
        prs = find_own_property(&pr, q, atom);
        if (prs) {
            if (jit_error_stack(atom, prs))
                goto slow;
            WHY("accessor");
            if ((prs->flags & JS_PROP_TMASK) == JS_PROP_GETSET && t == T_OBJ && !by && p->shape->is_hashed &&
                (by = jit_accessor_key(j, pr->u.getset.getter, FALSE, &name)) != JS_ATOM_NULL) {
                /* a private field is never one of a prototype */
                if (!JS_IsUndefined(name) && !find_own_property(&pr1, p, by))
                    goto slow;
                jit_accessor(j, o, p, q, pr, offsetof(JSProperty, u.getset.getter), pr->u.getset.getter, name);
                atom = by;
                goto find;
            }
            if ((prs->flags & JS_PROP_TMASK) == JS_PROP_GETSET && t == T_OBJ && !by && p->shape->is_hashed &&
                key < 0 && IS_TEMP(d) && d + 1 < j->total && d + 1 != o && (d == o) == temp && !j->f->rf->hosted &&
                j->depth < 2 && pr->u.getset.getter &&
                pr->u.getset.getter->class_id == JS_CLASS_BYTECODE_FUNCTION && jit_rf(j, pr->u.getset.getter)) {
                JSValue f = JS_MKPTR(JS_TAG_OBJECT, pr->u.getset.getter);
                jit_accessor(j, o, p, q, pr, offsetof(JSProperty, u.getset.getter), JS_VALUE_GET_OBJ(f), JS_NULL);
                if (d != o)
                    jit_copy(j, end, d, o);
                jit_set_fun(j, d + 1, (JV){ .type = T_OBJ, .flags = JF_FUN | JF_OWED | JF_DIRTY,
                                            .x = jit_low(JS_VALUE_GET_OBJ(f)) }, &f);
                return jit_call(j, end, d + 1 - j->base, 0, 1, 0, FALSE);
            }
            if (prs->flags & JS_PROP_TMASK)
                goto slow;
            break;
        }
        WHY("exotic");
        if (q->is_exotic && !goasm_field_goes_on(q, atom))
            goto slow;
        if (q == p && t == T_OBJ && q->is_exotic && q->class_id != JS_CLASS_ARRAY)
            goto slow;
    }
    if (t == T_OBJ) {
        g = jit_g(j, o);
        if (!p->shape->is_hashed) {
            /* a shape of its own, which can change: this very object, and the epoch */
            jit_rely(p);
            jit_known(j, p);
            e_cmp_id(j, g, jit_low(p));
            jit_jcc(j, CC_NE, jit_fail(j));
            goto known;
        }
        jit_shape(j, o, g, p->shape);
        if (q == p && key < 0 && jit_has_facts(j, p)) {
            jit_read_known(j, d, o, temp, g, -1, 0, jit_number(j, o), pr - p->prop, &pr->u.value);
            return end;
        }
        if (q == p) {
            e_load(j, 1, JR_X, g, offsetof(JSObject, prop));
            jit_read(j, d, temp ? o : -1, key, JR_X, -1, (pr - p->prop) * 16, &pr->u.value);
            return end;
        }
        jit_plain_object(j, o, g, p);
    }
 known:
    return jit_getf_from(j, end, d, temp ? o : -1, key, atom, q, pr);
 slow:
    return J_NOT;
}
static JSObject *jit_mega_for(Jit *j, int o);
static void jit_leaf(Jit *j, const void *fn, int a, int b, uint64_t k, int res);
/* the function of the script that is the getter atom of p, else NULL */
static JSObject *jl_getter(JSObject *p, uint64_t atom, JSContext *ctx)
{
    JSProperty *pr;
    JSShapeProperty *prs;
    for (; p && !p->is_exotic; p = p->shape->proto) {
        prs = find_own_property(&pr, p, atom);
        if (prs) {
            p = (prs->flags & JS_PROP_TMASK) == JS_PROP_GETSET ? pr->u.getset.getter : NULL;
            return p && p->class_id == JS_CLASS_BYTECODE_FUNCTION ? p : NULL;
        }
    }
    return NULL;
}
/* jit_getter_undo says where the two temps are. For objects of any shape: FALSE when it is not for this. */
static int jit_mega_getter(Jit *j, uint32_t end, int d, int o, JSAtom atom, int temp)
{
    JSObject *p = jit_mega_for(j, o), *f;
    JSValue hv;
    int r;
    if (!p || !IS_TEMP(d) || d + 1 >= j->total || d + 1 == o || (d == o) != temp || j->f->rf->hosted ||
        !(f = jl_getter(p, atom, j->ctx)) || !jit_rf(j, f))
        return FALSE;
    r = jit_galloc(j);
    jit_leaf(j, jl_getter, jit_g(j, o), -1, atom, r);
    e_alu(j, 1, X_TEST, r, r);
    jit_jcc(j, CC_E, jit_fail(j));
    if (d != o)
        jit_copy(j, end, d, o);
    hv = JS_MKPTR(JS_TAG_OBJECT, f);
    /* the object has the getter, and is in d */
    jit_assign(j, d + 1, (JV){ .type = T_OBJ, .kind = K_REG, .reg = r, .flags = JF_OWED }, &hv);
    return TRUE;
}

#ifdef JIT_FACT_CHECK
/* code that stops the program when the value at pv is no longer the one that it has now */
static void jit_check_const(Jit *j, const JSValue *pv)
{
    int32_t disp;
    int b = e_at(j, pv, &disp);
    uint8_t *at;
    e_alumi(j, 0, X_CMP, b, -1, disp, (int32_t)pv->u.uint64);
    at = e_jcc8(j, CC_E);
    e_trap(j);
    e_here8(j, at);
}
#endif
#define JIT_VAR_ENDS 64 /* so many constants written later, and there are no new ones */
static void jit_write(Jit *j, JOp *v, int base, int index, int32_t disp, const JSValue *old);
#include "regvm-jit-consts.h"

static int jit_getf(Jit *j, uint32_t end, const uint8_t *ip, int temp)
{
    int d = (int8_t)ip[0] + j->base, o = (int8_t)ip[1] + j->base;
    JSAtom atom = get_u32(ip + 2);
    int r = jit_const_field(j, end, d, o, atom, temp);
    if (r != J_NOT)
        return r;
    r = jit_get_atom(j, end, d, o, atom, temp, -1);
    if (r != J_NOT)
        return r;
    if (j->v[jroot(j, o)].type == T_OBJ) {
        if (jit_mega_getf(j, d, o, atom, temp))
            return end;
        if (jit_mega_getter(j, end, d, o, atom, temp))
            return jit_call(j, end, d + 1 - j->base, 0, 1, 0, FALSE);
    }
    jit_help(j, end, jh_getf, (uintptr_t)j->f->rf->code + j->pc + 1, temp, jit_low(j->f->rf->k));
    if (temp)
        jit_gone(j, o);
    jit_drop(j, d);
    return end;
}

/* a value on its way into the heap, with a reference */
typedef struct JTaken { int t, r, tag; int32_t imm; } JTaken;

static JTaken jit_take(Jit *j, JOp *o)
{
    JTaken k = { .t = o->t, .r = -1, .tag = -1 };
    BOOL own = !o->k && !o->keep && jit_owns(j, o->i);
    int i;
    if (o->t == T_UNK) {
        if (o->k) {
            k.r = jit_galloc(j);
            k.tag = jit_galloc(j);
            e_movi(j, k.r, o->k->u.uint64);
            e_movi(j, k.tag, o->k->tag);
            if (JS_VALUE_HAS_REF_COUNT(*o->k))
                jit_incref(j, k.r);
            return k;
        }
        i = jroot(j, o->i);
        if (!own) {
            jit_load2(j, JR_F, -1, HOME(i), &k.r, &k.tag);
            return k;
        }
        k.r = jit_galloc(j);
        k.tag = jit_galloc(j);
        e_load(j, 1, k.r, JR_F, HOME(i));
        e_load(j, 1, k.tag, JR_F, HOME(i) + 8);
        return k;
    }
    if (o->t == T_NULL || o->t == T_UNDEF)
        return k;
    if (o->t == T_F64) {
        k.r = jop_x(j, o);
        return k;
    }
    if (o->t < T_NULL && jop_imm(j, o, &k.imm))
        return k;
    k.r = jop_g(j, o);
    if (o->t >= T_OBJ && !own)
        jit_incref(j, k.r);
    return k;
}
/* had: the type of what is there now, when that is sure, or T_UNK */
static void jit_put1(Jit *j, const JTaken *k, int base, int index, int32_t disp, int had)
{
    if (k->t == T_UNK) {
        e_storex(j, 1, k->r, base, index, disp);
        e_storex(j, 1, k->tag, base, index, disp + 8);
        return;
    }
    if (k->r < 0)
        e_stim(j, 1, base, index, disp, k->imm);
    else if (k->t == T_F64)
        e_movsd_store(j, k->r, base, index, disp);
    else
        e_storex(j, 1, k->r, base, index, disp);
    if (k->t != had)
        e_stim(j, 1, base, index, disp + 8, jt_tag[k->t]);
}
static void jit_put(Jit *j, const JTaken *k, int base, int index, int32_t disp)
{
    jit_put1(j, k, base, index, disp, T_UNK);
}
/* A store of v over the value at base + index + disp. base is not JR_X. was: what a fact says of that value, or
   NULL. */
static JTaken jit_write1(Jit *j, JOp *v, int base, int index, int32_t disp, const JSValue *old, const JV *was)
{
    JTaken k;
    uint8_t *at;
    int g, gt;
    if (was && was->type != T_UNK) {
        if (was->type < T_OBJ) {
            k = jit_take(j, v);
            jit_put1(j, &k, base, index, disp, was->type);
            if (v->i >= 0 && !v->keep)
                jit_gone(j, v->i);
            return k;
        }
        g = jit_galloc(j);
        e_loadx(j, 1, g, base, index, disp);
        k = jit_take(j, v);
        jit_put1(j, &k, base, index, disp, was->type);
        if (v->i >= 0 && !v->keep)
            jit_gone(j, v->i);
        jit_settle_but(j, -1);
        jit_decref(j, g, jt_tag[was->type], -1);
        return k;
    }
    if (!JS_VALUE_HAS_REF_COUNT(*old) && j->depth < 2) {
        e_alumi(j, 0, X_CMP, base, index, disp + 8, 0);
        jit_jcc(j, CC_L, jit_fail(j));
        k = jit_take(j, v);
        jit_put(j, &k, base, index, disp);
        if (v->i >= 0 && !v->keep)
            jit_gone(j, v->i);
        return k;
    }
    g = jit_galloc(j);
    gt = jit_galloc(j);
    e_loadx(j, 1, g, base, index, disp);
    e_loadx(j, 1, gt, base, index, disp + 8);
    k = jit_take(j, v);
    jit_put(j, &k, base, index, disp);
    if (v->i >= 0 && !v->keep)
        jit_gone(j, v->i);
    jit_settle_but(j, -1);
    e_alu(j, 0, X_TEST, gt, gt);
    at = e_jcc8(j, CC_NS);
    jit_decref(j, g, 0, gt);
    e_here8(j, at);
    return k;
}
static void jit_write(Jit *j, JOp *v, int base, int index, int32_t disp, const JSValue *old)
{
    jit_write1(j, v, base, index, disp, old, NULL);
}

/* what is known of the operand v that a store takes, for jit_learn_taken. Its value has a number then. */
static JV jit_operand(Jit *j, const JOp *v)
{
    JV r = { .type = v->t };
    if (v->k || v->t == T_UNK)
        return r;
    if (v->t >= T_OBJ)
        r.n = jit_number(j, v->i);
    r.x = jit_x_of(&j->v[jroot(j, v->i)]);
    r.flags = j->v[jroot(j, v->i)].flags & JF_ARR;
    return r;
}
/* the field at of c has the value that was taken from v now, and h is the one it has here */
static void jit_learn_taken(Jit *j, uint32_t c, uint32_t at, JV v, const JTaken *k, const JSValue *h)
{
    if (v.type == T_UNK) {
        jit_learn(j, c, at, v, NULL);
        return;
    }
    if (v.type >= T_OBJ && !v.n)
        v.n = jit_next_number(j);
    v.kind = k->r >= 0 ? K_REG : K_IMM;
    if (k->r >= 0)
        v.reg = k->r;
    else
        v.x = v.type == T_NULL || v.type == T_UNDEF ? 0 : (uint32_t)k->imm;
    jit_learn(j, c, at, v, h);
}

/* a call fn(a, b), fn(a, k) when b is negative, or fn(k) when a is too, of a function that runs no JavaScript and frees
   nothing: only JR_X and JR_Y change. The result is in res when that is not negative, else in JR_X.
   The context is the third argument of fn, and arg3 the fourth when it is not negative. */
/* the registers that the call changes are of no fact after it: it is not worth it to keep them */
static void jit_leaf_facts(Jit *j)
{
    int r;
    jit_set_epoch(j, FALSE);
    for (r = 0; r < 16; r++) {
        if (!(JR_SAVED >> r & 1))
            jit_reg_taken(j, 0, r);
        jit_reg_taken(j, 1, r);
    }
}
static uint32_t jit_live_g(Jit *j) { return (jit_live(j->gmap) | j->pin | j->hold) & JR_GPRS & ~JR_SAVED; }
static uint32_t jit_live_x(Jit *j) { return jit_live(j->xmap) | j->xpin; }
/* g and x: the registers that it keeps. arg3 can also be a register, or k3 when that does not fit. */
#define JIT_ARG3 (1 << 29)
#define JIT_ARG3K (JIT_ARG3 + 32)
static void jit_leaf_keep(Jit *j, const void *fn, int a, int b, uint64_t k, int res, int arg3, uint32_t g, uint32_t x,
                          uint64_t k3)
{
    int r, n, at = 0;
    if (res >= 0)
        g &= ~(1u << res);
    n = (__builtin_popcount(g) + __builtin_popcount(x) + 1) & ~1;
    if (n)
        e_alui(j, 1, X_SUB, JR_SP, n * 8);
    for (r = 0; r < 16; r++) {
        if (g >> r & 1)
            e_store(j, 1, r, JR_SP, 8 * at++);
        if (x >> r & 1)
            e_movsd_store(j, r, JR_SP, -1, 8 * at++);
    }
    if (arg3 >= JIT_ARG3 && arg3 < JIT_ARG3K)
        e_mov(j, 1, JR_A3, arg3 - JIT_ARG3);
    if (a >= 0) {
        e_mov(j, 1, JR_X, a);
        if (b >= 0)
            e_mov(j, 1, JR_A1, b);
        else
            e_movi(j, JR_A1, k);
        e_mov(j, 1, JR_A0, JR_X);
    } else {
        e_movi(j, JR_A0, k);
    }
    e_movp(j, JR_A2, j->ctx);
    if (arg3 == JIT_ARG3K)
        e_movi(j, JR_A3, k3);
    else if (arg3 >= 0 && arg3 < JIT_ARG3)
        e_movi(j, JR_A3, (uint32_t)arg3);
    e_call(j, fn);
    if (res >= 0)
        e_mov(j, 1, res, JR_X);
    for (r = at = 0; r < 16; r++) {
        if (g >> r & 1)
            e_load(j, 1, r, JR_SP, 8 * at++);
        if (x >> r & 1)
            e_movsd_load(j, r, JR_SP, -1, 8 * at++);
    }
    if (n)
        e_lea(j, 1, JR_SP, JR_SP, n * 8);
}

static void jit_leaf4(Jit *j, const void *fn, int a, int b, uint64_t k, int res, int arg3)
{
    jit_leaf_facts(j);
    jit_leaf_keep(j, fn, a, b, k, res, arg3, jit_live_g(j), jit_live_x(j), 0);
}

/* The same out of the way, for jumps to it with jit_jcc. It comes back to the place that JCold.back is set to. */
static int jit_cold_leaf(Jit *j, const void *fn, int a, int b, uint64_t k, int res, int arg3)
{
    int c;
    jit_leaf_facts(j);
    c = jit_cold(j, C_LEAF);
    j->cold[c].fn = fn;
    j->cold[c].reg = a;
    j->cold[c].tagreg = b;
    j->cold[c].k = k;
    j->cold[c].d = res;
    j->cold[c].argc = arg3;
    j->cold[c].live_g = jit_live_g(j);
    j->cold[c].live_x = jit_live_x(j);
    return c;
}

static void jit_leaf(Jit *j, const void *fn, int a, int b, uint64_t k, int res)
{
    jit_leaf4(j, fn, a, b, k, res, -1);
}

/* after a call that gives NULL when there is no memory: the loop runs the instruction then, and
   throws the exception if there still is none. Nothing was changed yet. */
static void jit_no_memory(Jit *j, int res)
{
    int c = jit_cold(j, C_EXIT);
    e_alu(j, 1, X_TEST, res, res);
    jit_jcc(j, CC_E, c);
}

/* the properties of p with room for those of the shape sh1, or NULL */
static JSProperty *jl_grow(JSObject *p, uint32_t sh1, JSContext *ctx)
{
    JSShape *to = (JSShape *)((uintptr_t)p >> 32 << 32 | sh1);
    JSProperty *q;
    BOOL old = ctx->rt->in_out_of_memory;
    if (js_props_fit(ctx, p, to->prop_size))
        return p->prop;
    if (jit_fault())
        return NULL;
    /* no exception here */
    ctx->rt->in_out_of_memory = TRUE;
    if (js_props_inline(p))
        p->shape->inline_grew = TRUE;
    q = js_resize_prop(ctx, p, p->shape->prop_count, to->prop_size);
    ctx->rt->in_out_of_memory = old;
    if (q)
        p->prop = q;
    return q;
}

/* a store to p adds the key atom: no prototype has a setter or a read-only key for it */
static BOOL jit_plain_chain(JSObject *p, JSAtom atom)
{
    JSProperty *pr;
    JSShapeProperty *prs;
    while ((p = jit_up(p->shape))) {
        if (p->is_exotic && !goasm_field_goes_on(p, atom))
            return FALSE;
        prs = find_own_property(&pr, p, atom);
        if (prs)
            return (prs->flags & (JS_PROP_TMASK | JS_PROP_WRITABLE)) == JS_PROP_WRITABLE;
    }
    return TRUE;
}

/* the shape sh has after the key atom is added, as add_property makes it */
static JSShape *jit_shape_add(Jit *j, JSShape *sh, JSAtom atom)
{
    JSRuntime *rt = j->rt;
    JSShape *sh1 = find_hashed_shape_prop(rt, sh, atom, JS_PROP_C_W_E);
    /* one with less room would make the block of the properties smaller: a new one instead */
    if (sh1 && sh1->prop_size >= sh->prop_size) {
        jit_shape_id(j, sh1);
        return sh1;
    }
    sh1 = js_clone_shape(j->ctx, sh);
    if (!sh1) {
        jit_give_up(j);
        return sh;
    }
    if (2 * (rt->shape_hash_count + 1) > rt->shape_hash_size)
        resize_shape_hash(rt, rt->shape_hash_bits + 1);
    sh1->is_hashed = TRUE;
    js_shape_hash_link(rt, sh1);
    if (add_shape_property(j->ctx, &sh1, NULL, atom, JS_PROP_C_W_E)) {
        js_free_shape(rt, sh1);
        jit_give_up(j);
        return sh;
    }
    jit_shape_id(j, sh1);
    js_free_shape(rt, sh1);
    return sh1;
}

/* whether p, whose shape is sh by now, can get a new key in the way of jit_add_key */
static BOOL jit_can_add(JSObject *p, JSShape *sh)
{
    return sh->is_hashed && p->extensible && !p->is_exotic && !p->is_proto &&
        p->class_id != JS_CLASS_GLOBAL_OBJECT;
}
/* The object in slot o, p now, whose shape is sh by now, gets the new key atom with the value v. chain: the
   key is not in its prototypes, which the epoch tells. o and v are not given back. */
static void jit_to_shape(Jit *j, int o, int g, JSShape *sh, JSShape *sh1);
static void jit_add_key(Jit *j, int o, JSObject *p, JSShape *sh, JSAtom atom, JOp *v, BOOL chain)
{
    JSShape *sh1 = jit_shape_add(j, sh, atom);
    JTaken k;
    JV w = jit_operand(j, v);
    JSValue hv = JS_UNDEFINED;
    const JSValue *h = jop_hint(j, v);
    int g = jit_g(j, o), b = -1;
    if (h)
        hv = *h;
    jit_shape(j, o, g, sh);
    e_load(j, 0, JR_X, g, jit_layout.at);
    e_alui(j, 0, X_AND, JR_X, jit_layout.exotic | jit_layout.extensible | jit_layout.proto);
    e_alui(j, 0, X_CMP, JR_X, jit_layout.extensible);
    jit_jcc(j, CC_NE, jit_fail(j));
    if (chain)
        jit_epoch(j);
    if (sh1->prop_size != sh->prop_size) {
        b = jit_galloc(j);
        jit_leaf(j, jl_grow, g, -1, jit_low(sh1), b);
        jit_no_memory(j, b);
    }
    k = jit_take(j, v);
    if (b < 0) {
        if (js_props_inline(p))
            sh->inline_grew = TRUE;
        b = jit_galloc(j);
        e_load(j, 1, b, g, offsetof(JSObject, prop));
    }
    jit_put(j, &k, b, -1, sh->prop_count * 16);
    jit_to_shape(j, o, g, sh, sh1);
    /* the value can be the object itself */
    if (w.type == T_OBJ && w.x == jit_low(sh))
        w.x = 0;
    jit_learn_taken(j, jit_number(j, o), sh->prop_count, w, &k, h ? &hv : NULL);
}

/* the object in slot o and in g goes from the shape sh to sh1 */
static void jit_to_shape(Jit *j, int o, int g, JSShape *sh, JSShape *sh1)
{
    int b;
    e_movp(j, JR_X, sh);
    e_decm(j, JR_X, -4);
    e_movp(j, JR_X, sh1);
    e_incm(j, JR_X, -4);
    e_store(j, 1, JR_X, g, offsetof(JSObject, shape));
    /* another slot can have the same object */
    for (b = 0; jit_each(j, &b); b++) {
        if (j->v[b].type == T_OBJ && j->v[b].kind < K_ALIAS && jit_x_of(&j->v[b]) == jit_low(sh))
            j->v[b].x = 0;
    }
    jit_facts_shape(j, o, jit_low(sh), jit_low(sh1));
    if (!(j->v[jroot(j, o)].flags & JF_FUN))
        j->v[jroot(j, o)].x = jit_low(sh1);
    j->change++;
}

#include "regvm-jit-mega.h"

static int jit_window_op(Jit *j, uint32_t end, const uint8_t *ip, int op, int lo, int d);
static BOOL jit_deff_again(Jit *j, int o, JSObject *p, JSShape *sh, JSAtom atom, JOp *v);
/* DEFF and DEFFK: a new key of the object in slot ip[0], as a field of a class */
static int jit_deff(Jit *j, uint32_t end, const uint8_t *ip, BOOL k)
{
    int o = (int8_t)ip[0] + j->base, t;
    JOp v = k ? jopk(j, ip[1]) : jop(j, (int8_t)ip[1]);
    JSAtom atom = get_u32(ip + 2);
    const JSValue *h;
    JSObject *p;
    JSShape *sh;
    t = jit_need(j, o);
    if (t < 0 || !jop_need(j, &v))
        return J_LATER;
    if (t == T_OBJ && j->depth < jit_guesses(j)) {
        h = jhint(j, o);
        if (!h)
            return J_LATER;
        p = JS_VALUE_GET_OBJ(*h);
        sh = jit_shape_now(j, o, p);
        if (sh != p->shape && jit_has(sh, atom))
            return J_LATER;
        if (jit_can_add(p, sh) && !jit_has(sh, atom) && !__JS_AtomIsTaggedInt(atom)) {
            jit_add_key(j, o, p, sh, atom, &v, FALSE);
            if (v.i >= 0)
                jit_gone(j, v.i);
            return end;
        }
        /* a key that a spread gave */
        if (sh == p->shape && sh->is_hashed && p->class_id == JS_CLASS_OBJECT && !__JS_AtomIsTaggedInt(atom) &&
            jit_deff_again(j, o, p, sh, atom, &v))
            return end;
    }
    jit_window_op(j, end, ip, k ? RV_DEFFK : RV_DEFF, j->total, -1);
    if (!k)
        jit_gone(j, (int8_t)ip[1] + j->base);
    return end;
}

/* OLD for the private field whose name, a symbol, is in slot n: get (obj name -> value), put (obj value name ->)
   and define (obj name value -> obj). FALSE when the helper must do it, J_LATER or end. */
static int jit_private(Jit *j, uint32_t end, const uint8_t *ip)
{
    int w = (int8_t)ip[1] + j->base, op = ip[2], g, b, t;
    int o = op == OP_get_private_field ? w - 2 : w - 3, n = op == OP_define_private_field ? w - 2 : w - 1;
    const JSValue *h, *hn;
    JSObject *p;
    JSShape *sh;
    JSProperty *pr;
    JSAtom atom;
    JOp v;
    t = jit_need(j, o);
    if (t < 0 || jit_need(j, n) < 0)
        return J_LATER;
    if (op != OP_get_private_field) {
        v = jop(j, (op == OP_put_private_field ? w - 2 : w - 1) - j->base);
        if (!jop_need(j, &v))
            return J_LATER;
    }
    if (t != T_OBJ || j->depth >= jit_guesses(j) || j->v[jroot(j, n)].type != T_UNK || j->f->objects >= JIT_OBJECTS)
        return 0;
    h = jhint(j, o);
    hn = jhint(j, n);
    if (!h || !hn)
        return J_LATER;
    if (JS_VALUE_GET_TAG(*hn) != JS_TAG_SYMBOL)
        return 0;
    p = JS_VALUE_GET_OBJ(*h);
    sh = jit_shape_now(j, o, p);
    atom = js_symbol_to_atom(j->ctx, *hn);
    if (op == OP_define_private_field ? !jit_can_add(p, sh) || jit_has(sh, atom) : !sh->is_hashed)
        return 0;
    if (op != OP_define_private_field) {
        if (sh != p->shape)
            return J_LATER;
        if (!find_own_property(&pr, p, atom))
            return 0;
    }

    /* the name */
    j->f->objects++;
    jit_pin(j, JS_DupValue(j->ctx, *hn));
    g = HOME(jroot(j, n));
    e_alumi(j, 0, X_CMP, JR_F, -1, g + 8, JS_TAG_SYMBOL);
    jit_jcc(j, CC_NE, jit_fail(j));
    e_movp(j, JR_X, JS_VALUE_GET_PTR(*hn));
    e_cmpm(j, 1, JR_X, JR_F, g);
    jit_jcc(j, CC_NE, jit_fail(j));
    if (op == OP_define_private_field) {
        jit_add_key(j, o, p, sh, atom, &v, FALSE);
        jit_gone(j, v.i);
        jit_consume(j, n);
        return end;
    }
    g = jit_g(j, o);
    jit_shape(j, o, g, sh);
    if (op == OP_get_private_field) {
        e_load(j, 1, JR_X, g, offsetof(JSObject, prop));
        jit_read(j, o, o, -1, JR_X, -1, (pr - p->prop) * 16, &pr->u.value);
        jit_consume(j, n);
        return end;
    }
    b = jit_galloc(j);
    e_load(j, 1, b, g, offsetof(JSObject, prop));
    jit_write(j, &v, b, -1, (pr - p->prop) * 16, &pr->u.value);
    jit_consume(j, n);
    jit_consume(j, o);
    return end;
}

static int jit_putf(Jit *j, uint32_t end, const uint8_t *ip)
{
    int o = (int8_t)ip[0] + j->base, flags = ip[2], t, g, b;
    JOp v = flags & RV_PUT_VAL_K ? jopk(j, ip[1]) : jop(j, (int8_t)ip[1]);
    const JSValue *h;
    JSAtom atom = get_u32(ip + 3);

    t = jit_need(j, o);
    if (t < 0 || !jop_need(j, &v))
        return J_LATER;
    if (t == T_OBJ && jit_const_putf(j, o, atom, &v))
        return end;
    if (t == T_OBJ && j->depth < jit_guesses(j)) {
        JSObject *p;
        JSProperty *pr;
        JSShapeProperty *prs;
        JSShape *sh;
        h = jhint(j, o);
        if (!h)
            return J_LATER;
        p = JS_VALUE_GET_OBJ(*h);
        sh = jit_shape_now(j, o, p);
        WHY(sh->is_hashed ? "new key" : "no shape id");
        if (sh != p->shape && jit_has(sh, atom))
            return J_LATER;
        prs = sh->is_hashed ? find_own_property(&pr, p, atom) : NULL;
        if (sh->is_hashed && sh == p->shape) {
            JSObject *q = p;
            while (!prs && !q->is_exotic && (q = jit_up(q->shape)) != NULL)
                prs = find_own_property(&pr, q, atom);
            if (prs && (prs->flags & JS_PROP_TMASK) == JS_PROP_GETSET) {
                JSValue name;
                JSProperty *pr1;
                JSAtom by = jit_accessor_key(j, pr->u.getset.setter, TRUE, &name);
                if (by != JS_ATOM_NULL && (JS_IsUndefined(name) || find_own_property(&pr1, p, by))) {
                    jit_accessor(j, o, p, q, pr, offsetof(JSProperty, u.getset.setter), pr->u.getset.setter, name);
                    atom = by;
                }
            }
            prs = find_own_property(&pr, p, atom);
        }
        if (prs && (prs->flags & (JS_PROP_TMASK | JS_PROP_WRITABLE | JS_PROP_LENGTH)) ==
            JS_PROP_WRITABLE) {
            uint32_t c, at = pr - p->prop, id = jit_low(p->shape);
            JV was = { 0 }, w = jit_operand(j, &v);
            JSValue hv = JS_UNDEFINED;
            JTaken k;
            int n;
            h = jop_hint(j, &v);
            if (h)
                hv = *h;
            g = jit_g(j, o);
            jit_shape(j, o, g, p->shape);
            c = jit_number(j, o);
            n = jit_fact(j, c, at);
            if (n >= 0)
                was = j->v[FACT_VAL(n)];
            if (!jit_has_facts(j, p))
                jit_no_facts(j);
            jit_facts_written(j, c, at, id);
            if (jit_has_facts(j, p)) {
                b = jit_props(j, c, g);
            } else {
                b = jit_galloc(j);
                e_load(j, 1, b, g, offsetof(JSObject, prop));
            }
            k = jit_write1(j, &v, b, -1, at * 16, &pr->u.value, &was);
            if (jit_has_facts(j, p))
                jit_learn_taken(j, c, at, w, &k, h ? &hv : NULL);
            jit_consume(j, o);
            return end;
        }
        if (!prs && jit_can_add(p, sh) && !__JS_AtomIsTaggedInt(atom) && jit_plain_chain(p, atom)) {
            jit_add_key(j, o, p, sh, atom, &v, TRUE);
            if (v.i >= 0)
                jit_gone(j, v.i);
            jit_consume(j, o);
            return end;
        }
    }
    if (t == T_OBJ && jit_mega_putf(j, o, atom, &v))
        return end;
    jit_help(j, end, jh_putf, (uintptr_t)j->f->rf->code + j->pc + 1, 0, jit_low(j->f->rf->k));
    jit_gone(j, o);
    if (v.i >= 0)
        jit_gone(j, v.i);
    return end;
}

/* the element key of o, both checked: its address is base + JR_Y */
static int jit_elem(Jit *j, int o, JOp *key, JSObject *p, int *index, int32_t *disp)
{
    int g = jit_g(j, o), k = -1, b;
    int32_t n;
    BOOL imm = jop_imm(j, key, &n) && n >= 0 && n < (1 << 26);
    if (!imm)
        k = jop_g(j, key);
    if (p->class_id == JS_CLASS_ARRAY) {
        jit_array(j, o, g);
    } else {
        e_cmp16(j, g, offsetof(JSObject, class_id), p->class_id);
        jit_jcc(j, CC_NE, jit_fail(j));
    }
    if (imm)
        e_alumi(j, 0, X_CMP, g, -1, offsetof(JSObject, u.array.count), n);
    else
        e_cmpm(j, 0, k, g, offsetof(JSObject, u.array.count));
    jit_jcc(j, imm ? CC_BE : CC_AE, jit_fail(j));
    b = jit_galloc(j);
    e_load(j, 1, b, g, offsetof(JSObject, u.array.u.values));
    *index = -1;
    *disp = 0;
    if (imm) {
        *disp = n * 16;
    } else {
        e_index(j, JR_Y, k, 4);
        *index = JR_Y;
    }
    return b;
}

/* the typed arrays of numbers */
typedef struct JTyped { uint8_t c, shift, x, kind; } JTyped;
static const JTyped jit_typed_tab[] = {
    { JS_CLASS_UINT8C_ARRAY, 0, 0, E_U8 }, { JS_CLASS_UINT8_ARRAY, 0, 0, E_U8 },
    { JS_CLASS_INT8_ARRAY, 0, 0, E_S8 }, { JS_CLASS_INT16_ARRAY, 1, 0, E_S16 },
    { JS_CLASS_UINT16_ARRAY, 1, 0, E_U16 }, { JS_CLASS_INT32_ARRAY, 2, 0, E_S32 },
    { JS_CLASS_UINT32_ARRAY, 2, 0, E_S32 },
    { JS_CLASS_FLOAT64_ARRAY, 3, 1, E_F64 }, { JS_CLASS_FLOAT32_ARRAY, 2, 1, E_F32 },
};
static const JTyped *jit_typed_of(JSObject *p)
{
    int i;
    for (i = 0; i < (int)countof(jit_typed_tab); i++) {
        if (jit_typed_tab[i].c == p->class_id)
            return &jit_typed_tab[i];
    }
    return NULL;
}
/* the element key of o, which is as p: its address is JR_X + JR_Y */
static void jit_typed_at(Jit *j, int o, JOp *key, JSObject *p, const JTyped *t)
{
    int g = jit_g(j, o), k = jop_g(j, key);
    e_cmp16(j, g, offsetof(JSObject, class_id), p->class_id);
    jit_jcc(j, CC_NE, jit_fail(j));
    e_cmpm(j, 0, k, g, offsetof(JSObject, u.array.count));
    jit_jcc(j, CC_AE, jit_fail(j));
    e_load(j, 1, JR_X, g, offsetof(JSObject, u.array.u.ptr));
    e_index(j, JR_Y, k, t->shift);
}
static BOOL jit_typed(Jit *j, int o, JOp *key, JSObject *p, double k, JV *r)
{
    const JTyped *t = jit_typed_of(p);
    int x;
    if (!t)
        return FALSE;
    *r = (JV){ .type = t->x ? T_F64 : T_INT, .kind = K_REG };
    r->reg = t->x ? jit_xalloc(j) : jit_galloc(j);
    jit_typed_at(j, o, key, p, t);
    e_load_num(j, t->kind, r->reg, JR_X, JR_Y);
    if (t->c == JS_CLASS_UINT32_ARRAY) {
        if (j->depth < 2 && p->u.array.u.uint32_ptr[(uint32_t)k] <= INT32_MAX) {
            e_alu(j, 0, X_TEST, r->reg, r->reg);
            jit_jcc(j, CC_S, jit_fail(j));
        } else {
            x = jit_xalloc(j);
            e_cvt_i2d(j, 1, x, r->reg);
            *r = (JV){ .type = T_F64, .kind = K_REG, .reg = x };
        }
    }
    return TRUE;
}
static int jit_int32(Jit *j, JOp *o);
static BOOL jit_typed_put(Jit *j, int o, JOp *key, JSObject *p, JOp *v)
{
    const JTyped *t = jit_typed_of(p);
    int r;
    if (!t || !T_IS_NUM(v->t) || (t->c == JS_CLASS_UINT8C_ARRAY && v->t != T_INT))
        return FALSE;
    if (t->x) {
        r = jop_x(j, v);
    } else if (t->c == JS_CLASS_UINT8C_ARRAY) {
        r = jit_int32(j, v);
        e_mov32(j, JR_X, 0);
        e_alu(j, 0, X_TEST, r, r);
        e_cmov(j, CC_S, r, JR_X);
        e_mov32(j, JR_X, 255);
        e_alu(j, 0, X_CMP, r, JR_X);
        e_cmov(j, CC_G, r, JR_X);
    } else {
        r = v->t == T_INT ? jop_g(j, v) : jit_int32(j, v);
    }
    jit_typed_at(j, o, key, p, t);
    e_store_num(j, t->kind, r, JR_X, JR_Y);
    return TRUE;
}

/* ---- strings ---- */

/* the word of a string with its length and, as the highest bit, whether its units have 16 bits */
#define JSTR_WIDE 0x80000000u

/* whether the runtime has all its strings of one character. A value that is one of them has JF_ARR. */
static BOOL jit_chars(Jit *j)
{
    BOOL old = j->rt->in_out_of_memory;
    int i;
    if (j->chars)
        return TRUE;
    /* no exception here */
    j->rt->in_out_of_memory = TRUE;
    for (i = 0; i < 256 && js_char_string(j->ctx, i); i++)
        ;
    j->rt->in_out_of_memory = old;
    return j->chars = i == 256;
}

/* the call in C that jit_call makes else */
typedef struct JCallOut { uint32_t end; int w, argc, this; BOOL drop; } JCallOut;
static void jit_or_call(Jit *j, int cc, const JCallOut *o);

/* a jump for a key that is not inside: to the call o, or a check that fails when that is NULL */
static void jit_not_inside(Jit *j, int cc, const JCallOut *o)
{
    if (o)
        jit_or_call(j, cc, o);
    else
        jit_jcc(j, cc, jit_fail(j));
}

/* The unit at key of the string in slot o, which is as p, goes to r. */
static void jit_unit(Jit *j, int o, JOp *key, const JSString *p, int r, const JCallOut *out)
{
    int g = jit_g(j, o), k = -1;
    int32_t n;
    if (!jop_imm(j, key, &n) || n < 0)
        k = jop_g(j, key);
    e_load(j, 0, JR_X, g, 0);
    e_alu(j, 0, X_TEST, JR_X, JR_X);
    jit_jcc(j, p->is_wide_char ? CC_NS : CC_S, jit_fail(j));
    if (p->is_wide_char)
        e_alui(j, 0, X_AND, JR_X, INT32_MAX);
    if (k < 0)
        e_alui(j, 0, X_CMP, JR_X, n);
    else
        e_alu(j, 0, X_CMP, JR_X, k);
    jit_not_inside(j, CC_BE, out);
    e_lea(j, 1, JR_X, g, offsetof(JSString, u));
    if (k < 0)
        e_mov32(j, JR_Y, n << p->is_wide_char);
    else
        e_index(j, JR_Y, k, p->is_wide_char);
    e_load_num(j, p->is_wide_char ? E_U16 : E_U8, r, JR_X, JR_Y);
}
/* r, a unit below 256, becomes its string */
static JV jit_char(Jit *j, int r)
{
    e_lea(j, 1, JR_X, JR_RT, offsetof(JSRuntime, chars));
    e_index(j, JR_Y, r, 3);
    e_loadx(j, 1, r, JR_X, JR_Y, 0);
    return (JV){ .type = T_STR, .kind = K_REG, .reg = r, .flags = JF_OWED | JF_ARR };
}

/* the string of the unit of p at i, or NULL when i is not inside or there is no memory */
static JSString *jl_char_string(JSString *p, uint32_t i, JSContext *ctx)
{
    BOOL old = ctx->rt->in_out_of_memory;
    JSValue v;
    if (i >= p->len || jit_fault())
        return NULL;
    ctx->rt->in_out_of_memory = TRUE;
    v = js_new_string_char(ctx, string_get(p, i));
    ctx->rt->in_out_of_memory = old;
    return JS_IsException(v) ? NULL : JS_VALUE_GET_STRING(v);
}

/* the string at key of the string in slot o, which is as p, where the unit c is. h is for the value. */
static JV jit_char_at(Jit *j, int o, JOp *key, JSString *p, int c, const JCallOut *out, JSValue *h)
{
    int r = jit_galloc(j), g, k;
    if (c < 256 && j->depth < 2 && jit_chars(j)) {
        *h = JS_MKPTR(JS_TAG_STRING, j->rt->chars[c]);
        jit_unit(j, o, key, p, r, out);
        if (p->is_wide_char) {
            e_alui(j, 0, X_CMP, r, 255);
            jit_jcc(j, CC_A, jit_fail(j));
        }
        return jit_char(j, r);
    }
    *h = JS_MKPTR(JS_TAG_STRING, p);
    g = jit_g(j, o);
    k = jop_g(j, key);
    jit_leaf(j, jl_char_string, g, k, 0, r);
    e_alu(j, 1, X_TEST, r, r);
    jit_not_inside(j, CC_E, out);
    return (JV){ .type = T_STR, .kind = K_REG, .reg = r };
}

/* the unit at i of a rope whose units are in one block, or -1 */
static int jl_rope_unit(JSStringRope *r, uint32_t i, JSContext *ctx)
{
    JSValueConst v = JS_MKPTR(JS_TAG_STRING_ROPE, r);
    uint32_t from, to;
    JSString *p = js_string_part(v, &from, &to);
    if (!p || i >= to - from)
        return -1;
    js_part_read_of(v);
    return string_get(p, from + i);
}

/* the string of that unit, or NULL */
static JSString *jl_rope_char(JSStringRope *r, uint32_t i, JSContext *ctx)
{
    JSValueConst v = JS_MKPTR(JS_TAG_STRING_ROPE, r);
    uint32_t from, to;
    JSString *p = js_string_part(v, &from, &to);
    if (!p || i >= to - from)
        return NULL;
    js_part_read_of(v);
    return jl_char_string(p, from + i, ctx);
}

/* The rope in slot i, when the last value there was a rope with its units in one block and nothing is
   known of the value yet, in a register; else -1. Another value goes to the next way. */
static BOOL jit_is_rope(Jit *j, int i)
{
    const JSValue *h = jhint(j, i);
    uint32_t from, to;
    return h && JS_VALUE_GET_TAG(*h) == JS_TAG_STRING_ROPE && j->depth < jit_guesses(j) &&
        j->v[jroot(j, i)].type == T_UNK && js_string_part(*h, &from, &to);
}
static int jit_rope(Jit *j, int i)
{
    int r;
    i = jroot(j, i);
    e_alumi(j, 0, X_CMP, JR_F, -1, HOME(i) + 8, JS_TAG_STRING_ROPE);
    jit_jcc(j, CC_NE, jit_fail(j));
    r = jit_galloc(j);
    e_load(j, 1, r, JR_F, HOME(i));
    return r;
}

/* jumps to the returned place, for e_patch, when the units of the string g are not those of p, which
   is as long and has 8 bits. n of them. */
#define JSTR_INLINE 12 /* the longest p */
static int jit_units_ne(Jit *j, int g, const JSString *p, uint32_t *ne)
{
    int n = 0, i, len = p->len, at = offsetof(JSString, u);
    for (i = 0; len - i >= 4; i += 4) {
        e_alumi(j, 0, X_CMP, g, -1, at + i, get_u32(p->u.str8 + i));
        ne[n++] = e_jcc(j, CC_NE);
    }
    if (i == len)
        return n;
    if (len > 4) {
        e_alumi(j, 0, X_CMP, g, -1, at + len - 4, get_u32(p->u.str8 + len - 4));
    } else if (len == 2) {
        e_cmp16(j, g, at, get_u16(p->u.str8));
    } else {
        /* the block of a string has room for four units */
        uint32_t m = (1u << 8 * len) - 1;
        e_load(j, 0, JR_X, g, at);
        e_alui(j, 0, X_AND, JR_X, m);
        e_alui(j, 0, X_CMP, JR_X, p->u.str8[0] | (len > 1 ? p->u.str8[1] << 8 | p->u.str8[2] << 16 : 0));
    }
    ne[n++] = e_jcc(j, CC_NE);
    return n;
}

static int jl_streq(JSString *a, JSString *b)
{
    /* a wide one can have narrow characters only */
    return a->len == b->len && (a->is_wide_char == b->is_wide_char ?
        !memcmp(a->u.str8, b->u.str8, (size_t)a->len << a->is_wide_char) :
        !js_string_memcmp(a, 0, b, 0, a->len));
}

static BOOL jit_is_char(Jit *j, const JOp *o) { return !o->k && (j->v[jroot(j, o->i)].flags & JF_ARR) != 0; }

/* Compares the strings a and b: CC_E is for equal ones then. FALSE when they never are: no code is
   made then. a has the value ha now, when that is not NULL. */
static BOOL jit_str_eq(Jit *j, JOp *a, JOp *b, const JSValue *ha)
{
    const JSString *p = b->k ? JS_VALUE_GET_STRING(*b->k) : NULL;
    uint32_t ne[4], end[2];
    int x, y, n;
    if (jit_is_char(j, a) && p) {
        if (p->len != 1 || string_get(p, 0) > 255)
            return FALSE;
        x = jop_g(j, a);
        e_cmp_id(j, x, jit_low(j->rt->chars[string_get(p, 0)]));
        return TRUE;
    }
    x = jop_g(j, a);
    if (jit_is_char(j, a) && jit_is_char(j, b)) {
        y = jop_g(j, b);
        e_alu(j, 1, X_CMP, x, y);
        return TRUE;
    }
    if (p && !p->is_wide_char && p->len <= JSTR_INLINE && j->depth < jit_guesses(j) &&
        !(ha && JS_VALUE_GET_STRING(*ha)->is_wide_char)) {
        e_cmp_id(j, x, jit_low(p));
        end[0] = e_jcc(j, CC_E);
        e_load(j, 0, JR_X, x, 0);
        e_alu(j, 0, X_TEST, JR_X, JR_X);
        jit_jcc(j, CC_S, jit_fail(j));
        e_alui(j, 0, X_CMP, JR_X, p->len);
        if (p->len) {
            end[1] = e_jcc(j, CC_NE);
            n = jit_units_ne(j, x, p, ne);
            while (n-- > 0)
                e_patch(j, ne[n], j->p - j->buf);
            e_patch(j, end[1], j->p - j->buf);
        }
        e_patch(j, end[0], j->p - j->buf);
        return TRUE;
    }
    y = jop_g(j, b);
    e_alu(j, 1, X_CMP, x, y);
    end[0] = e_jcc(j, CC_E);
    e_load(j, 0, JR_X, x, 0);
    e_load(j, 0, JR_Y, y, 0);
    e_alu(j, 0, X_XOR, JR_X, JR_Y);
    e_alui(j, 0, X_AND, JR_X, INT32_MAX);
    end[1] = e_jcc(j, CC_NE);
    jit_leaf(j, jl_streq, x, y, 0, -1);
    e_alui(j, 0, X_CMP, JR_X, 1);
    e_patch(j, end[0], j->p - j->buf);
    e_patch(j, end[1], j->p - j->buf);
    return TRUE;
}

/* mode as in jh_getel */
/* k is the index that is known for an access to n elements. It can be an old value, as the one after the
   end of a loop: the first try is for an element that is there. */
static double jit_index_hint(Jit *j, double k, uint32_t n)
{
    return j->depth == 0 && n && !(k >= 0 && k < n) ? n - 1 : k;
}

/* whether what is known can change before the code of this instruction runs, as an array that the code
   before it fills: worth another look then */
static int jit_super_method(Jit *j, uint32_t end, int d, int o, const JSValue *key, BOOL temp);
static BOOL jit_too_early(Jit *j) { return !j->now && j->depth == 0; }

/* js_proto_no_elements(proto) still holds */
static void jit_no_elements(Jit *j, JSObject *proto)
{
    e_ptr(j, JR_Y, proto);
    e_testm(j, JR_Y, jit_layout.at, jit_layout.std_proto);
    jit_jcc(j, CC_E, jit_fail(j));
    e_alumi(j, 0, X_CMP, JR_Y, -1, offsetof(JSObject, u.array.count), 0);
    jit_jcc(j, CC_NE, jit_fail(j));
}

/* Checks that the element key of o, now p, is after the end, where the value is undefined: p has no keys, and
   its prototypes have no elements. FALSE when it can be another: nothing is done then. */
static BOOL jit_past_end(Jit *j, int o, JOp *key, JSObject *p)
{
    JSObject *proto = p->shape->proto;
    int g, k;
    if (p->class_id == JS_CLASS_ARRAY ? p->shape != j->ctx->array_shape || !js_proto_no_elements(proto) :
        !jit_typed_of(p))
        return FALSE;
    g = jit_g(j, o);
    k = jop_g(j, key);
    if (p->class_id == JS_CLASS_ARRAY) {
        jit_array(j, o, g);
        jit_shape(j, o, g, p->shape);
        jit_no_elements(j, proto);
    } else {
        e_cmp16(j, g, offsetof(JSObject, class_id), p->class_id);
        jit_jcc(j, CC_NE, jit_fail(j));
    }
    /* a negative key is less too */
    e_cmpm(j, 0, k, g, offsetof(JSObject, u.array.count));
    jit_jcc(j, CC_L, jit_fail(j));
    return TRUE;
}

static int jit_getel(Jit *j, uint32_t end, const uint8_t *ip, int mode)
{
    int d = (int8_t)ip[0] + j->base, o = (int8_t)ip[1] + j->base, t, b, index;
    JOp key = mode & 1 ? jopk(j, ip[2]) : jop(j, (int8_t)ip[2]);
    const JSValue *h;
    int32_t disp;
    JV r;
    t = jit_need(j, o);
    if (t < 0 || !jop_need(j, &key))
        return J_LATER;
    WHY(t != T_OBJ ? "not an object" : key.t != T_INT ? "not an int" : j->depth >= jit_guesses(j) ?
        "depth" : "kind");
    if (t == T_OBJ && key.t == T_STR && key.k && (b = jit_super_method(j, end, d, o, key.k, mode & 2)) != J_NOT)
        return b;
    if (t == T_OBJ && key.t == T_UNK && !key.k && j->depth < jit_guesses(j)) {
        /* a symbol that every program has, as Symbol.iterator */
        h = jop_hint(j, &key);
        if (h && JS_VALUE_GET_TAG(*h) == JS_TAG_SYMBOL) {
            JSAtom atom = js_get_atom_index(j->rt, JS_VALUE_GET_PTR(*h));
            if (atom < JS_ATOM_END) {
                index = HOME(jroot(j, key.i));
                e_alumi(j, 0, X_CMP, JR_F, -1, index + 8, JS_TAG_SYMBOL);
                jit_jcc(j, CC_NE, jit_fail(j));
                e_alumi(j, 0, X_CMP, JR_F, -1, index, jit_low(JS_VALUE_GET_PTR(*h)));
                jit_jcc(j, CC_NE, jit_fail(j));
                b = jit_get_atom(j, end, d, o, atom, mode & 2, mode & 4 ? -1 : key.i);
                if (b != J_NOT)
                    return b;
            }
        }
    }
    if (t == T_OBJ && key.t == T_INT && j->depth < jit_guesses(j)) {
        JSObject *p;
        double k;
        h = jhint(j, o);
        if (!h || !jnum(jop_hint(j, &key), &k))
            return J_LATER;
        p = JS_VALUE_GET_OBJ(*h);
        if (p->class_id == JS_CLASS_ARRAY || p->class_id == JS_CLASS_ARGUMENTS || jit_typed_of(p))
            k = jit_index_hint(j, k, p->u.array.count);
        if ((p->class_id == JS_CLASS_ARRAY || p->class_id == JS_CLASS_ARGUMENTS) &&
            k >= 0 && k < p->u.array.count) {
            JSValue *q = &p->u.array.u.values[(uint32_t)k];
            b = jit_elem(j, o, &key, p, &index, &disp);
            jit_read(j, d, mode & 2 ? o : -1, mode & 4 ? -1 : key.i, b, index, disp, q);
            return end;
        }
        if (k >= 0 && k < p->u.array.count && jit_typed(j, o, &key, p, k, &r)) {
            if (!(mode & 4) && !key.k)
                jit_gone(j, key.i);
            jit_loaded(j, d, mode & 2 ? o : -1, r, NULL);
            return end;
        }
        if (k >= p->u.array.count && jit_past_end(j, o, &key, p)) {
            if (!(mode & 4) && !key.k)
                jit_gone(j, key.i);
            if (mode & 2)
                jit_consume(j, o);
            jit_assign(j, d, (JV){ .type = T_UNDEF, .kind = K_IMM }, NULL);
            return end;
        }
    }
    if (t == T_STR && key.t == T_INT && j->depth < jit_guesses(j)) {
        JSString *p;
        JSValue hr;
        double k;
        h = jhint(j, o);
        if (!h || !jnum(jop_hint(j, &key), &k))
            return J_LATER;
        p = JS_VALUE_GET_STRING(*h);
        k = jit_index_hint(j, k, p->len);
        if (k >= 0 && k < p->len) {
            r = jit_char_at(j, o, &key, p, string_get(p, (uint32_t)k), NULL, &hr);
            if (!(mode & 4) && !key.k)
                jit_gone(j, key.i);
            if (mode & 2)
                jit_consume(j, o);
            jit_assign(j, d, r, &hr);
            return end;
        }
    }
    if (key.t == T_INT && jit_is_rope(j, o)) {
        uint32_t from, to;
        JSValue hr = JS_MKPTR(JS_TAG_STRING, js_string_part(*jhint(j, o), &from, &to));
        r = (JV){ .type = T_STR, .kind = K_REG };
        b = jit_rope(j, o);
        index = jop_g(j, &key);
        r.reg = jit_galloc(j);
        jit_leaf(j, jl_rope_char, b, index, 0, r.reg);
        e_alu(j, 1, X_TEST, r.reg, r.reg);
        jit_jcc(j, CC_E, jit_fail(j));
        if (!(mode & 4) && !key.k)
            jit_gone(j, key.i);
        if (mode & 2)
            jit_consume(j, o);
        jit_assign(j, d, r, &hr);
        return end;
    }
    if (jit_too_early(j))
        return J_LATER;
    if (t == T_OBJ && key.t == T_STR && !(mode & 4) && jit_mega_getel(j, d, o, &key, mode & 2, key.i))
        return end;
    jit_help(j, end, jh_getel, (uintptr_t)j->f->rf->code + j->pc + 1, mode, jit_low(j->f->rf->k));
    if (!(mode & 4)) {
        if (mode & 2)
            jit_gone(j, o);
        if (!key.k)
            jit_gone(j, key.i);
    } else {
        jit_drop(j, key.i);
    }
    jit_drop(j, d);
    return end;
}

static BOOL jit_append(Jit *j, int o, JOp *key, JOp *v, JSObject *p, double k);
static int jit_putel(Jit *j, uint32_t end, const uint8_t *ip)
{
    int o = (int8_t)ip[0] + j->base, t, b, index;
    JOp key = jop(j, (int8_t)ip[1]), v = jop(j, (int8_t)ip[2]);
    int32_t disp;
    t = jit_need(j, o);
    if (t < 0 || !jop_need(j, &key) || !jop_need(j, &v))
        return J_LATER;
    WHY(t != T_OBJ ? "not an object" : key.t != T_INT ? "not an int" : j->depth >= jit_guesses(j) ?
        "depth" : "kind");
    if (t == T_OBJ && key.t == T_INT && j->depth < jit_guesses(j)) {
        const JSValue *h = jhint(j, o);
        JSObject *p;
        double k;
        if (!h || !jnum(jop_hint(j, &key), &k))
            return J_LATER;
        p = JS_VALUE_GET_OBJ(*h);
        if (jit_typed_of(p) || (p->class_id == JS_CLASS_ARRAY && k != p->u.array.count))
            k = jit_index_hint(j, k, p->u.array.count);
        if (p->class_id == JS_CLASS_ARRAY && k >= 0 && k < p->u.array.count) {
            b = jit_elem(j, o, &key, p, &index, &disp);
            jit_write(j, &v, b, index, disp, &p->u.array.u.values[(uint32_t)k]);
            jit_gone(j, key.i);
            jit_consume(j, o);
            return end;
        }
        if (p->class_id == JS_CLASS_ARRAY ? jit_append(j, o, &key, &v, p, k) :
            k >= 0 && k < p->u.array.count && jit_typed_put(j, o, &key, p, &v)) {
            jit_gone(j, v.i);
            jit_gone(j, key.i);
            jit_consume(j, o);
            return end;
        }
    }
    if (jit_too_early(j))
        return J_LATER;
    if (t == T_OBJ && key.t == T_STR && jit_mega_putel(j, o, &key, &v))
        return end;
    jit_help(j, end, jh_putel, (uintptr_t)j->f->rf->code + j->pc + 1, 0, 0);
    jit_gone(j, o);
    jit_gone(j, key.i);
    jit_gone(j, v.i);
    return end;
}

/* whether the code knows which object the function of the frame is */
static BOOL jit_fun(Jit *j)
{
    JV *v = &j->v[j->lo];
    if (v->flags & JF_FUN)
        return TRUE;
    if (!j->func || j->depth >= 2 || j->f->objects >= JIT_OBJECTS)
        return FALSE;
    jit_known(j, j->func);
    if (v->kind == K_ALIAS)
        jit_lend(j, j->lo);
    jit_store(j, j->lo);
    e_alumi(j, 0, X_CMP, JR_F, -1, HOME(j->lo), jit_low(j->func));
    jit_jcc(j, CC_NE, jit_fail(j));
    v->type = T_OBJ;
    v->flags |= JF_FUN;
    v->x = jit_low(j->func);
    j->change++;
    return TRUE;
}

/* where the closure variable idx is: an address that stays when it has left its frame and the
   function is known. In JR_X otherwise. */
static int jit_var(Jit *j, int idx, int32_t *disp)
{
    JSVarRef *vr = jit_vr(j, idx);
    JSValue *pv = vr->pvalue;
    JSFunctionBytecode *b;
    int i, k, fn = JR_X;
    if ((pv == &vr->value || (uint8_t *)&vr->pvalue - (uint8_t *)pv == offsetof(JSValueCell, ref_pvalue))
        && (!j->func || jit_fun(j)))
        return e_at(j, pv, disp);
    if (!j->func) {
        /* of a function that is not made */
        e_ptr(j, JR_X, vr);
        e_load(j, 1, JR_X, JR_X, offsetof(JSVarRef, pvalue));
        *disp = 0;
        return JR_X;
    }
    if (j->v[j->lo].type == T_OBJ && j->v[j->lo].kind == K_REG) {
        fn = j->v[j->lo].reg;
    } else {
        if (j->v[j->lo].kind == K_ALIAS)
            jit_lend(j, j->lo);
        jit_store(j, j->lo);
        e_load(j, 1, JR_X, JR_F, HOME(j->lo));
    }
    e_load(j, 1, JR_X, fn, offsetof(JSObject, u.func.var_refs));
#ifndef RV_CBV_CHECK
    b = j->f->rf->b;
    if (b->closure_var[idx].by_value) {
        /* a cell in the block of the function */
        for (i = k = 0; i < idx; i++)
            k += b->closure_var[i].by_value;
        *disp = b->closure_var_count * sizeof(JSVarRef *) + k * sizeof(JSValueCell) + offsetof(JSValueCell, value);
        return JR_X;
    }
#endif
    e_load(j, 1, JR_X, JR_X, idx * 8);
    e_load(j, 1, JR_X, JR_X, offsetof(JSVarRef, pvalue));
    *disp = 0;
    return JR_X;
}

/* machine code that writes to the global variable vr comes next */
static void jit_var_written(Jit *j, JSVarRef *vr)
{
    if (vr->jit_state == JS_VAR_JIT_CONST) {
        js_var_written(j->rt, vr);
        jit_set_epoch(j, FALSE);
    }
    vr->jit_state = JS_VAR_WRITTEN;
}

/* A read of the global variable vr that holds a function or an object: that one as a constant, which the epoch tells.
   Returns FALSE when it can not be one. */
static BOOL jit_const_var(Jit *j, int d, JSVarRef *vr)
{
    JSValue v = *vr->pvalue;
    JSObject *p;
    if (vr->jit_state == JS_VAR_WRITTEN || vr->pvalue != &vr->value || JS_VALUE_GET_TAG(v) != JS_TAG_OBJECT ||
        !IS_TEMP(d) || j->f->objects >= JIT_OBJECTS || j->rt->jit_var_ends >= JIT_VAR_ENDS)
        return FALSE;
    p = JS_VALUE_GET_OBJ(v);
    if ((p->class_id != JS_CLASS_BYTECODE_FUNCTION && p->class_id != JS_CLASS_C_FUNCTION &&
         p->class_id != JS_CLASS_OBJECT) || (j->func && !jit_fun(j)))
        return FALSE;
    jit_epoch(j);
    vr->jit_state = JS_VAR_JIT_CONST;
#ifdef JIT_FACT_CHECK
    jit_check_const(j, vr->pvalue);
#endif
    jit_known(j, p);
    jit_set_fun(j, d, (JV){ .type = T_OBJ, .flags = JF_FUN | JF_OWED | JF_DIRTY, .x = jit_low(p) }, &v);
    return TRUE;
}

/* a read of a closure variable. kind: 0 GETVR, 1 GETVAR, 2 GETVARU, 3 GETVRC */
static int jit_getvr(Jit *j, uint32_t end, const uint8_t *ip, int kind)
{
    int d = (int8_t)ip[0] + j->base, idx = get_u16(ip + 1), b;
    JSValue *pv = jit_vr(j, idx)->pvalue;
    int32_t disp;
    if (kind && ((jt_of(*pv) == T_UNK && JS_VALUE_GET_TAG(*pv) != JS_TAG_SYMBOL) || j->depth >= jit_guesses(j))) {
        if (kind == 3)
            jit_help(j, end, jh_window, (uintptr_t)j->f->ops + j->pc + 1, RV_GETVRC, 0);
        else
            jit_help(j, end, jh_getvar, (uintptr_t)j->f->rf->code + j->pc + 1, kind == 1, 0);
        jit_drop(j, d);
        return end;
    }
    if ((kind == 1 || kind == 2) && jit_const_var(j, d, jit_vr(j, idx)))
        return end;
    b = jit_var(j, idx, &disp);
    if (kind && JS_VALUE_GET_TAG(*pv) == JS_TAG_SYMBOL) {
        /* the name of a private field: any value, but one */
        e_alumi(j, 0, X_CMP, b, -1, disp + 8, JS_TAG_UNINITIALIZED);
        jit_jcc(j, CC_E, jit_fail(j));
    }
    if (b != JR_X && j->facts)
        jit_read_known(j, d, -1, FALSE, -1, b, disp, FACT_VAR, jit_low(pv), pv);
    else
        jit_read(j, d, -1, -1, b, -1, disp, pv);
    return end;
}

/* a write: PUTVR, SETVR, SETVRK, PUTVAR, PUTVARI and PUTVRC */
static int jit_putvr(Jit *j, uint32_t end, const uint8_t *ip, int op)
{
    int idx = get_u16(ip + 1), b;
    JSVarRef *vr = jit_vr(j, idx);
    BOOL global = op == RV_PUTVAR || op == RV_PUTVARI || op == RV_PUTVRC;
    JOp v = op == RV_SETVRK ? jopk(j, ip[0]) : jop(j, (int8_t)ip[0]);
    int32_t disp;
    if (!jop_need(j, &v))
        return J_LATER;
    v.keep = op == RV_SETVR;
    if (j->depth >= jit_guesses(j) ||
        (global && (JS_IsUninitialized(*vr->pvalue) || (vr->is_const && op != RV_PUTVRC)))) {
        if (op == RV_PUTVRC)
            jit_help(j, end, jh_window, (uintptr_t)j->f->ops + j->pc + 1, op, 0);
        else if (global)
            jit_help(j, end, jh_putvar, (uintptr_t)j->f->rf->code + j->pc + 1, op == RV_PUTVARI, 0);
        else
            jit_help(j, end, jh_putvr, (uintptr_t)j->f->rf->code + j->pc + 1, op, 0);
        if (v.i >= 0 && op != RV_SETVR)
            jit_gone(j, v.i);
        return end;
    }
    /* a property of the global object that gets read-only changes the epoch */
    if (global && op != RV_PUTVRC)
        jit_epoch(j);
    b = jit_var(j, idx, &disp);
    /* PUTVR too: the start of a script sets the functions that it declares with it, several of one name */
    jit_var_written(j, vr);
    /* one in a place that is not known can be any */
    jit_facts_written(j, FACT_VAR, b == JR_X ? 0 : jit_low(vr->pvalue), 0);
    if (b == JR_X) {
        b = jit_galloc(j);
        e_mov(j, 1, b, JR_X);
    }
    if (global) {
        e_alumi(j, 0, X_CMP, b, -1, disp + 8, JS_TAG_UNINITIALIZED);
        jit_jcc(j, CC_E, jit_fail(j));
    }
    jit_write(j, &v, b, -1, disp, vr->pvalue);
    /* it can be a local of a caller */
    jit_forget_captured(j, j->lo);
    return end;
}

/* The prototype of what the function f makes, and a check that it is still that one. f is known. */
static JSObject *jit_ctor_proto(Jit *j, JSObject *f)
{
    JSProperty *pr;
    JSShapeProperty *prs = find_own_property(&pr, f, JS_ATOM_prototype);
    int b;
    int32_t disp;
    if (!prs || (prs->flags & JS_PROP_TMASK) || JS_VALUE_GET_TAG(pr->u.value) != JS_TAG_OBJECT)
        return NULL;
    jit_rely(f); /* its properties stay where they are while the epoch does */
    jit_epoch(j);
    b = e_at(j, &pr->u.value, &disp);
    e_alumi(j, 0, X_CMP, b, -1, disp, jit_low(JS_VALUE_GET_OBJ(pr->u.value)));
    jit_jcc(j, CC_NE, jit_fail(j));
    e_alumi(j, 0, X_CMP, b, -1, disp + 8, JS_TAG_OBJECT);
    jit_jcc(j, CC_NE, jit_fail(j));
    return JS_VALUE_GET_OBJ(pr->u.value);
}
/* the object in slot i is p */
static void jit_same(Jit *j, int i, JSObject *p)
{
    const JV *v = &j->v[jroot(j, i)];
    int g;
    if ((v->flags & JF_FUN) && v->x == jit_low(p))
        return;
    g = jit_g(j, i);
    jit_known(j, p);
    e_cmp_id(j, g, jit_low(p));
    jit_jcc(j, CC_NE, jit_fail(j));
}

/* ---- numbers ---- */

static JV jit_reg(int t, int r) { return (JV){ .type = t, .kind = K_REG, .reg = r }; }

static void jit_result(Jit *j, int d, JOp *a, JOp *b, JV r, const JSValue *h)
{
    if (a->i >= 0)
        jit_consume(j, a->i);
    if (b && b->i >= 0)
        jit_consume(j, b->i);
    jit_assign(j, d, r, h);
}

#include "regvm-jit-str.h"

/* + - and * */
/* the length of an instruction that Jit.low outlives, or 0 */
static int jit_low_len(int op)
{
    switch (op) {
    case RV_MOV: case RV_MOVL: case RV_SETL: case RV_MOVT: case RV_LOADK: case RV_LOADKL:
    case RV_LOADKR: case RV_LOADKRL: case RV_CALLM:
        return 3;
    case RV_ADD ... RV_SUBKL: case RV_KADD: case RV_KSUB: case RV_GETVR: case RV_GETVRL:
    case RV_GETVRC: case RV_GETEL: case RV_GETELT: case RV_GETELK: case RV_GETELKT: case RV_GETEL3:
    case RV_MUL: case RV_MULK:
        return 4;
    case RV_GETF: case RV_GETFT:
        return 15;
    default:
        return op >= RV_MUL && op <= RV_SHRK && rv_bin_ops[(op - RV_MUL) >> 1] != OP_mod &&
            rv_bin_ops[(op - RV_MUL) >> 1] != OP_pow ? 4 : 0;
    }
}

/* whether only sums are made of the value of slot d - base from pc on, and then an int32 */
static BOOL jit_low_used(Jit *j, uint32_t pc, int d)
{
    const uint8_t *ip = j->f->ops + pc;
    int n, len;
    for (n = 0; n < 10 && (len = jit_low_len(*ip)) != 0; n++, ip += len) {
        BOOL a = (int8_t)ip[2] == d, b = len == 4 && (int8_t)ip[3] == d;
        if (*ip == RV_ADD || *ip == RV_SUB || *ip == RV_ADDL || *ip == RV_SUBL || *ip == RV_ADDK ||
            *ip == RV_ADDKL || *ip == RV_SUBK || *ip == RV_SUBKL) {
            if (a || (b && (*ip == RV_ADD || *ip == RV_SUB || *ip == RV_ADDL || *ip == RV_SUBL)))
                d = (int8_t)ip[1];
        } else if (*ip >= RV_MUL && *ip <= RV_SHRK && *ip != RV_MUL && *ip != RV_MULK && (a || b)) {
            return TRUE;
        }
    }
    return FALSE;
}

/* The low 32 bits of a op b, whose result as a double goes to slot d, in a register that is held from
   now on, or -1. ToInt32 of a whole number gives these bits, and a sum of ints needs no double for
   them. a and b are ints or the value of Jit.low. The result must be exact: *max. */
static int jit_low_bits(Jit *j, uint32_t end, int op, int d, JOp *a, JOp *b, double *max)
{
    JOp *o[2] = { a, b };
    double m[2];
    int32_t imm[2];
    BOOL is[2], low = FALSE;
    int i, r, x[2];
    for (i = 0; i < 2; i++) {
        BOOL l = j->low && o[i]->i >= 0 && jroot(j, o[i]->i) == j->low - 1;
        is[i] = FALSE;
        if (!l && o[i]->t != T_INT)
            return -1;
        m[i] = l ? j->low_max : 0x1p31;
        if (!l && (is[i] = jop_imm(j, o[i], &imm[i])))
            m[i] = fabs((double)imm[i]);
        low |= l;
    }
    if (op == OP_mul && !is[0] && !is[1])
        return -1;
    *max = op == OP_mul ? m[0] * m[1] : m[0] + m[1];
    if (*max > 0x1p52 || (!low && !jit_low_used(j, end, d - j->base)))
        return -1;
    for (i = 0; i < 2; i++)
        x[i] = o[i]->t != T_INT ? j->low_r : is[i] ? -1 : jop_g(j, o[i]);
    /* e_mod has JR_TAG */
    j->pin |= 1u << JR_TAG;
    r = jit_galloc(j);
    i = x[0] < 0 ? 1 : 0;
    if (op == OP_mul) {
        if (x[i] < 0)
            return -1;
        e_muli(j, r, x[i], imm[!i]);
    } else if (op == OP_sub || x[1] >= 0) {
        if (x[0] < 0)
            e_movi(j, r, (uint32_t)imm[0]);
        else
            e_mov(j, 0, r, x[0]);
        if (x[1] < 0)
            e_alui(j, 0, op == OP_sub ? X_SUB : X_ADD, r, imm[1]);
        else
            e_alu(j, 0, op == OP_sub ? X_SUB : X_ADD, r, x[1]);
    } else {
        if (x[0] < 0)
            return -1;
        e_mov(j, 0, r, x[0]);
        e_alui(j, 0, X_ADD, r, imm[1]);
    }
    return r;
}

static int jit_arith(Jit *j, uint32_t end, const uint8_t *ip, int op, int k)
{
    int d = (int8_t)ip[0] + j->base, r, x, y;
    JOp a = k & 2 ? jopk(j, ip[1]) : jop(j, (int8_t)ip[1]);
    JOp b = k & 1 ? jopk(j, ip[2]) : jop(j, (int8_t)ip[2]);
    double da, db, dr = 0;
    BOOL known;
    JSValue h;
    int32_t imm;
    if (!jop_need(j, &a) || !jop_need(j, &b))
        return J_LATER;
    if (!T_IS_NUM(a.t) || !T_IS_NUM(b.t)) {
        if (op == OP_add && jit_add_str(j, end, d, &a, &b))
            return end;
        if (op == OP_mul)
            jit_help(j, end, jh_bin, (uintptr_t)j->f->rf->code + j->pc + 1, op, k);
        else
            jit_help(j, end, jh_binop, (uintptr_t)j->f->rf->code + j->pc + 1, op, k);
        if (a.i >= 0)
            jit_gone(j, a.i);
        if (b.i >= 0)
            jit_gone(j, b.i);
        jit_drop(j, d);
        return end;
    }
    known = jnum(jop_hint(j, &a), &da) && jnum(jop_hint(j, &b), &db);
    if (known)
        dr = op == OP_add ? da + db : op == OP_sub ? da - db : da * db;
    if (a.t == T_INT && b.t == T_INT && j->depth < 2 &&
        (!known || (dr >= INT32_MIN && dr <= INT32_MAX && (dr != 0 || !signbit(dr))))) {
        r = jit_galloc(j);
        if (op == OP_add && jop_imm(j, &a, &imm)) {
            e_mov(j, 0, r, jop_g(j, &b));
            e_alui(j, 0, X_ADD, r, imm);
        } else {
            x = jop_g(j, &a);
            if (jop_imm(j, &b, &imm)) {
                if (op == OP_mul) {
                    e_muli(j, r, x, imm);
                } else {
                    e_mov(j, 0, r, x);
                    e_alui(j, 0, op == OP_add ? X_ADD : X_SUB, r, imm);
                }
            } else {
                y = jop_g(j, &b);
                e_mov(j, 0, r, x);
                if (op == OP_mul)
                    e_mul(j, r, y);
                else
                    e_alu(j, 0, op == OP_add ? X_ADD : X_SUB, r, y);
            }
        }
        jit_jcc(j, op == OP_mul ? CC_MUL_O : CC_O, jit_fail(j));
        if (op == OP_mul) {
            /* 0 can be -0 */
            uint8_t *at;
            x = jop_g(j, &a);
            y = jop_g(j, &b);
            e_alu(j, 0, X_TEST, r, r);
            at = e_jcc8(j, CC_NE);
            e_mov(j, 0, JR_X, x);
            e_or_test(j, JR_X, y);
            jit_jcc(j, CC_S, jit_fail(j));
            e_here8(j, at);
        }
        if (known)
            h = JS_NewInt32(j->ctx, (int32_t)dr);
        jit_result(j, d, &a, &b, jit_reg(T_INT, r), known ? &h : NULL);
        return end;
    }
    x = jop_x(j, &a);
    y = jop_x(j, &b);
    r = jit_xalloc(j);
    e_movaps(j, r, x);
    e_sd(j, op == OP_add ? XS_ADD : op == OP_sub ? XS_SUB : XS_MUL, r, y);
    h = __JS_NewFloat64(j->ctx, dr);
    x = jit_low_bits(j, end, op, d, &a, &b, &dr);
    jit_result(j, d, &a, &b, jit_reg(T_F64, r), known ? &h : NULL);
    if (x >= 0) {
        jit_low_end(j);
        j->low = d + 1;
        j->low_r = x;
        j->low_max = dr;
        j->hold |= 1u << x;
    }
    return end;
}

/* A value as an int32 in a register that can be written. Its type is one of T_IS_BITS. */
#define T_IS_BITS(t) (T_IS_NUM(t) || (t) == T_BOOL || (t) == T_NULL || (t) == T_UNDEF)
/* v, whose type is one of them, as an int32 */
static int32_t jit_bits_of(JSValue v)
{
    int32_t r = 0;
    if (JS_VALUE_GET_TAG(v) == JS_TAG_BOOL)
        return JS_VALUE_GET_BOOL(v);
    if (JS_IsNumber(v))
        goasm_number_to_int32(v, &r);
    return r;
}
static int jit_int32(Jit *j, JOp *o)
{
    int r = jit_galloc(j), x;
    int32_t imm;
    if (o->t == T_BOOL) {
        e_mov(j, 0, r, jop_g(j, o));
        return r;
    }
    if (o->t == T_NULL || o->t == T_UNDEF) {
        e_movi(j, r, 0);
        return r;
    }
    if (o->t == T_INT) {
        if (jop_imm(j, o, &imm))
            e_movi(j, r, (uint32_t)imm);
        else
            e_mov(j, 0, r, jop_g(j, o));
        return r;
    }
    if (j->low && o->i >= 0 && jroot(j, o->i) == j->low - 1) {
        e_mov(j, 0, r, j->low_r);
        return r;
    }
    x = jop_x(j, o);
    e_cvt_d2i64(j, r, x);
    jit_jcc(j, CC_O, jit_fail(j));
    e_mov(j, 0, r, r);
    return r;
}

/* functions of doubles, which are in general registers as bits */
#define JL_BITS(name, expr) \
    static uint64_t name(uint64_t x, uint64_t y, JSContext *ctx) \
    { \
        double a, b, r; \
        memcpy(&a, &x, 8); \
        memcpy(&b, &y, 8); \
        r = expr; \
        memcpy(&x, &r, 8); \
        return x; \
    }
static double js_pow(double a, double b);
static double js_fmin(double a, double b);
static double js_fmax(double a, double b);
JL_BITS(jl_mod, fmod(a, b))
JL_BITS(jl_pow, js_pow(a, b))
JL_BITS(jl_atan2, atan2(a, b))
JL_BITS(jl_min, isnan(a) ? a : isnan(b) ? b : js_fmin(a, b))
JL_BITS(jl_max, isnan(a) ? a : isnan(b) ? b : js_fmax(a, b))
static uint64_t jl_math1(uint64_t x, double (*f)(double), JSContext *ctx)
{
    double a;
    memcpy(&a, &x, 8);
    a = f(a);
    memcpy(&x, &a, 8);
    return x;
}

/* A double register with fn(x, y, ctx). y is -1 for fn(x, k, ctx). */
static int jit_math(Jit *j, const void *fn, int x, int y, uint64_t k)
{
    int a = jit_galloc(j), b = -1, r;
    e_movq_rx(j, a, x);
    if (y >= 0) {
        b = jit_galloc(j);
        e_movq_rx(j, b, y);
    }
    jit_leaf(j, fn, a, b, k, a);
    r = jit_xalloc(j);
    e_movq_xr(j, r, a);
    return r;
}

/* the ops of rv_bin_ops, from RV_MUL on. n: the op of the loop less RV_MUL */
static int jit_bin(Jit *j, uint32_t end, const uint8_t *ip, int n, int k)
{
    int d = (int8_t)ip[0] + j->base, r, x, y, op = rv_bin_ops[n >> 1];
    JOp a = k & 2 ? jopk(j, ip[1]) : jop(j, (int8_t)ip[1]);
    JOp b = k & 1 ? jopk(j, ip[2]) : jop(j, (int8_t)ip[2]);
    double da, db;
    BOOL known;
    int32_t imm, ia = 0, ib = 0;
    JSValue h;
    if (!jop_need(j, &a) || !jop_need(j, &b))
        return J_LATER;
    known = jnum(jop_hint(j, &a), &da) && jnum(jop_hint(j, &b), &db);
    if (!(T_IS_NUM(a.t) && T_IS_NUM(b.t)) &&
        !(T_IS_BITS(a.t) && T_IS_BITS(b.t) && (op == OP_and || op == OP_or || op == OP_xor || op == OP_shl ||
                                               op == OP_sar || op == OP_shr)))
        goto slow;
    if (j->depth >= jit_guesses(j))
        goto slow;
    if (jop_hint(j, &a) && jop_hint(j, &b) && T_IS_BITS(jt_of(*jop_hint(j, &a))) &&
        T_IS_BITS(jt_of(*jop_hint(j, &b)))) {
        ia = jit_bits_of(*jop_hint(j, &a));
        ib = jit_bits_of(*jop_hint(j, &b));
        known |= !(T_IS_NUM(a.t) && T_IS_NUM(b.t));
    }
    switch (op) {
    case OP_and: case OP_or: case OP_xor:
        if (!b.k) {
            y = b.t == T_INT ? jop_g(j, &b) : jit_int32(j, &b);
            r = jit_int32(j, &a);
            e_alu(j, 0, op == OP_and ? X_AND : op == OP_or ? X_OR : X_XOR, r, y);
        } else {
            ib = jit_bits_of(*b.k);
            r = jit_int32(j, &a);
            if (op != OP_and || ib != -1)
                e_alui(j, 0, op == OP_and ? X_AND : op == OP_or ? X_OR : X_XOR, r, ib);
        }
        ia = op == OP_and ? ia & ib : op == OP_or ? ia | ib : ia ^ ib;
        break;
    case OP_shl: case OP_sar: case OP_shr: {
        int num = op == OP_shl ? X_SHL : op == OP_sar ? X_SAR : X_SHR;
        if (b.t == T_INT && jop_imm(j, &b, &imm)) {
            r = jit_int32(j, &a);
            if (imm & 31)
                e_shift(j, num, r, imm & 31);
        } else {
            y = b.t == T_INT ? jop_g(j, &b) : jit_int32(j, &b);
            r = jit_int32(j, &a);
            e_mov(j, 0, JR_Y, y);
            e_shiftcl(j, num, r);
        }
        ia = op == OP_shl ? (int32_t)((uint32_t)ia << (ib & 31)) : op == OP_sar ? ia >> (ib & 31) :
            (int32_t)((uint32_t)ia >> (ib & 31));
        if (op == OP_shr) {
            if ((known && ia < 0) || j->depth >= 2) {
                x = jit_xalloc(j);
                e_cvt_i2d(j, 1, x, r);
                h = __JS_NewFloat64(j->ctx, (uint32_t)ia);
                jit_result(j, d, &a, &b, jit_reg(T_F64, x), known ? &h : NULL);
                return end;
            }
            e_alu(j, 0, X_TEST, r, r);
            jit_jcc(j, CC_S, jit_fail(j));
        }
        break;
    }
    case OP_pow:
        x = jop_x(j, &a);
        y = jop_x(j, &b);
        r = jit_math(j, jl_pow, x, y, 0);
        h = __JS_NewFloat64(j->ctx, known ? js_pow(da, db) : 0);
        jit_result(j, d, &a, &b, jit_reg(T_F64, r), known ? &h : NULL);
        return end;
    case OP_mod:
        if (a.t != T_INT || b.t != T_INT || j->depth >= 2 || (known && (da < 0 || db <= 0))) {
            x = jop_x(j, &a);
            y = jop_x(j, &b);
            r = jit_math(j, jl_mod, x, y, 0);
            h = __JS_NewFloat64(j->ctx, known ? fmod(da, db) : 0);
            jit_result(j, d, &a, &b, jit_reg(T_F64, r), known ? &h : NULL);
            return end;
        }
        /* the result of e_mod is in JR_TAG */
        if (j->gmap[JR_TAG]) {
            int i = j->gmap[JR_TAG] - 1;
            jit_store(j, i);
            jit_unreg(j, i);
        }
        jit_reg_taken(j, 0, JR_TAG);
        j->pin |= 1u << JR_TAG;
        x = jop_g(j, &a);
        y = jop_g(j, &b);
        e_alu(j, 0, X_TEST, x, x);
        jit_jcc(j, CC_S, jit_fail(j));
        e_alu(j, 0, X_TEST, y, y);
        jit_jcc(j, CC_LE, jit_fail(j));
        e_mod(j, x, y);
        r = JR_TAG;
        ia = ib > 0 ? ia % ib : 0;
        break;
    case OP_div: {
        double q = known ? da / db : 0;
        x = jop_x(j, &a);
        y = jop_x(j, &b);
        r = jit_xalloc(j);
        e_movaps(j, r, x);
        e_sd(j, XS_DIV, r, y);
        if (known && q == (int32_t)q && (q != 0 || !signbit(q)) && j->depth < 2) {
            /* an int again, as the loop has it */
            int g = jit_galloc(j);
            e_cvt_d2i(j, g, r);
            e_cvt_i2d(j, 0, 0, g);
            e_ucomi(j, 0, r);
            jit_jcc(j, CC_NE, jit_fail(j));
            jit_jcc(j, CC_P, jit_fail(j));
            e_alu(j, 0, X_TEST, g, g);
            jit_jcc(j, CC_E, jit_fail(j));
            h = JS_NewInt32(j->ctx, (int32_t)q);
            jit_result(j, d, &a, &b, jit_reg(T_INT, g), &h);
            return end;
        }
        h = __JS_NewFloat64(j->ctx, q);
        jit_result(j, d, &a, &b, jit_reg(T_F64, r), known ? &h : NULL);
        return end;
    }
    default:
        goto slow;
    }
    h = JS_NewInt32(j->ctx, ia);
    jit_result(j, d, &a, &b, jit_reg(T_INT, r), known ? &h : NULL);
    return end;
 slow:
    jit_help(j, end, jh_bin, (uintptr_t)j->f->rf->code + j->pc + 1, op, k);
    if (a.i >= 0)
        jit_gone(j, a.i);
    if (b.i >= 0)
        jit_gone(j, b.i);
    jit_drop(j, d);
    return end;
}

static int jit_un(Jit *j, uint32_t end, const uint8_t *ip, int op)
{
    int d = (int8_t)ip[0] + j->base, r, x, delta = op == RV_INC || op == RV_POSTINC ? 1 : -1;
    BOOL post = op == RV_POSTINC || op == RV_POSTDEC, known;
    JOp a = jop(j, (int8_t)ip[1]);
    double da;
    JSValue h;
    JV v;
    if (!jop_need(j, &a))
        return J_LATER;
    known = jnum(jop_hint(j, &a), &da);
    if (!T_IS_NUM(a.t) || j->depth >= jit_guesses(j))
        goto slow;
    switch (op) {
    case RV_NOT:
        r = jit_int32(j, &a);
        e_not(j, r);
        jit_result(j, d, &a, NULL, jit_reg(T_INT, r), NULL);
        return end;
    case RV_NEG:
        if (a.t == T_INT && j->depth < 2 && (!known || (da != 0 && da != INT32_MIN))) {
            r = jit_int32(j, &a);
            e_alu(j, 0, X_TEST, r, r);
            jit_jcc(j, CC_E, jit_fail(j));
            e_neg(j, r);
            jit_jcc(j, CC_O, jit_fail(j));
            h = JS_NewInt32(j->ctx, known ? -(int32_t)da : 0);
            jit_result(j, d, &a, NULL, jit_reg(T_INT, r), known ? &h : NULL);
            return end;
        }
        x = jop_x(j, &a);
        r = jit_xalloc(j);
        e_fneg(j, r, x);
        h = __JS_NewFloat64(j->ctx, -da);
        jit_result(j, d, &a, NULL, jit_reg(T_F64, r), known ? &h : NULL);
        return end;
    case RV_PLUS:
        if (a.t == T_INT) {
            r = jit_int32(j, &a);
        } else {
            r = jit_xalloc(j);
            e_movaps(j, r, jop_x(j, &a));
        }
        if (known)
            h = *jop_hint(j, &a);
        jit_result(j, d, &a, NULL, jit_reg(a.t, r), known ? &h : NULL);
        return end;
    }
    if (a.t == T_INT && j->depth < 2 &&
        (!known || (da + delta <= INT32_MAX && da + delta >= INT32_MIN))) {
        x = jop_g(j, &a);
        r = jit_galloc(j);
        e_mov(j, 0, r, x);
        e_alui(j, 0, X_ADD, r, delta);
        jit_jcc(j, CC_O, jit_fail(j));
        h = JS_NewInt32(j->ctx, known ? (int32_t)da + delta : 0);
        v = jit_reg(T_INT, r);
    } else {
        x = jop_x(j, &a);
        r = jit_xalloc(j);
        e_movi(j, JR_X, float64_as_uint64(delta));
        e_movq_xr(j, r, JR_X);
        e_sd(j, XS_ADD, r, x);
        h = __JS_NewFloat64(j->ctx, da + delta);
        v = jit_reg(T_F64, r);
        if (post && a.t == T_INT) {
            /* the old value as a double too */
            JV w = jit_reg(T_F64, x);
            jit_result(j, d, &a, NULL, w, NULL);
            jit_assign(j, d + 1, v, known ? &h : NULL);
            return end;
        }
    }
    if (!post) {
        jit_result(j, d, &a, NULL, v, known ? &h : NULL);
        return end;
    }
    if (!IS_TEMP(a.i)) {
        jit_drop(j, d);
        j->v[d].kind = K_ALIAS;
        j->v[d].x = jroot(j, a.i);
        j->change++;
    } else if (a.i != d) {
        goto slow;
    }
    jit_assign(j, d + 1, v, known ? &h : NULL);
    return end;
 slow:
    jit_help(j, end, jh_un, (uintptr_t)j->f->rf->code + j->pc + 1, rv_un_ops[op - RV_NOT], 0);
    jit_gone(j, a.i);
    jit_drop(j, d);
    if (post)
        jit_drop(j, d + 1);
    return end;
}

/* ---- compares and jumps ---- */

/* the result of a test: a constant, or the flags */
enum { JC_LATER, JC_CONST, JC_FLAGS, JC_FEQ };
typedef struct JCond { int kind, val, cc, guess; } JCond;
enum { REL_LT, REL_LTE, REL_GT, REL_GTE, REL_EQ, REL_SEQ };

static int jl_strcmp(JSString *a, JSString *b)
{
    int r = js_string_memcmp(a, 0, b, 0, min_int(a->len, b->len));
    return r ? r : a->len < b->len ? -1 : a->len > b->len;
}

/* compares the order of two strings. Returns the code of the flags for rel. */
static int jit_str_order(Jit *j, JOp *a, JOp *b, int rel)
{
    /* of a one-character string the unit */
    static const uint8_t cu[] = { CC_B, CC_BE, CC_A, CC_AE }, swapped[] = { CC_A, CC_AE, CC_B, CC_BE };
    static const uint8_t cs[] = { CC_L, CC_LE, CC_G, CC_GE };
    const JSString *p = a->k ? JS_VALUE_GET_STRING(*a->k) : b->k ? JS_VALUE_GET_STRING(*b->k) : NULL;
    JOp *o = a->k ? b : a;
    int x, y;
    if (jit_is_char(j, o) && p && p->len == 1) {
        e_load(j, 0, JR_X, jop_g(j, o), offsetof(JSString, u));
        e_alui(j, 0, X_AND, JR_X, 0xff);
        e_alui(j, 0, X_CMP, JR_X, string_get(p, 0));
        return a->k ? swapped[rel] : cu[rel];
    }
    x = jop_g(j, a);
    y = jop_g(j, b);
    if (jit_is_char(j, a) && jit_is_char(j, b)) {
        e_load(j, 0, JR_X, x, offsetof(JSString, u));
        e_load(j, 0, JR_Y, y, offsetof(JSString, u));
        e_alui(j, 0, X_AND, JR_X, 0xff);
        e_alui(j, 0, X_AND, JR_Y, 0xff);
        e_alu(j, 0, X_CMP, JR_X, JR_Y);
        return cu[rel];
    }
    jit_leaf(j, jl_strcmp, x, y, 0, -1);
    e_alui(j, 0, X_CMP, JR_X, 0);
    return cs[rel];
}

static int jrel(int rel, double a, double b)
{
    switch (rel) {
    case REL_LT: return a < b;
    case REL_LTE: return a <= b;
    case REL_GT: return a > b;
    case REL_GTE: return a >= b;
    default: return a == b;
    }
}

/* compares the operands at ip and gives them back. k: b is a constant */
static JCond jit_compare(Jit *j, uint32_t end, const uint8_t *ip, int rel, int k, int neq)
{
    JOp a = jop(j, (int8_t)ip[0]), b = k ? jopk(j, ip[1]) : jop(j, (int8_t)ip[1]);
    const JSValue *ha, *hb;
    double da, db;
    int32_t imm;
    int x, y, r;
    JCond c = { JC_FLAGS, 0, CC_NE, -1 };
    static const uint8_t cci[] = { CC_L, CC_LE, CC_G, CC_GE, CC_E, CC_E };
    static const uint8_t opc[] = { OP_lt, OP_lte, OP_gt, OP_gte, OP_eq, OP_strict_eq };

    if (!jop_need(j, &a) || !jop_need(j, &b)) {
        c.kind = JC_LATER;
        return c;
    }
    ha = jop_hint(j, &a);
    hb = jop_hint(j, &b);
    if (jnum(ha, &da) && jnum(hb, &db))
        c.guess = jrel(rel, da, db);
    if (a.t == T_INT && b.t == T_INT) {
        x = jop_g(j, &a);
        if (jop_imm(j, &b, &imm)) {
            e_alui(j, 0, X_CMP, x, imm);
        } else {
            y = jop_g(j, &b);
            e_alu(j, 0, X_CMP, x, y);
        }
        c.cc = cci[rel];
        goto done;
    }
    if (T_IS_NUM(a.t) && T_IS_NUM(b.t)) {
        x = jop_x(j, &a);
        y = jop_x(j, &b);
        if (rel == REL_LT || rel == REL_LTE)
            e_ucomi(j, y, x);
        else
            e_ucomi(j, x, y);
        c.cc = rel == REL_LT || rel == REL_GT ? CC_FGT : CC_FGE;
        if (rel >= REL_EQ)
            c.kind = JC_FEQ;
        goto done;
    }
    if (rel < REL_EQ && a.t == T_STR && b.t == T_STR) {
        if (ha && hb)
            c.guess = jrel(rel, jl_strcmp(JS_VALUE_GET_STRING(*ha), JS_VALUE_GET_STRING(*hb)), 0);
        r = (a.i >= 0 && jit_owns(j, a.i)) || (b.i >= 0 && jit_owns(j, b.i)) ? jit_galloc(j) : -1;
        c.cc = jit_str_order(j, &a, &b, rel);
        if (r >= 0) {
            /* what is given back changes the flags */
            e_set(j, c.cc);
            e_set_to(j, r);
            jit_consume(j, a.i);
            jit_consume(j, b.i);
            e_alu(j, 0, X_TEST, r, r);
            c.cc = CC_NE;
        }
        goto done;
    }
    if (rel >= REL_EQ && a.t != T_UNK && b.t != T_UNK) {
        BOOL na = a.t == T_NULL || a.t == T_UNDEF, nb = b.t == T_NULL || b.t == T_UNDEF;
        c.kind = JC_CONST;
        if (a.t == b.t && (na || a.t == T_BOOL || a.t == T_OBJ || a.t == T_STR)) {
            if (na) {
                c.val = 1;
                goto done;
            }
            c.kind = JC_FLAGS;
            c.cc = CC_E;
            if (a.t != T_STR) {
                if (ha && hb)
                    c.guess = ha->u.uint64 == hb->u.uint64;
                x = jop_g(j, &a);
                y = jop_g(j, &b);
                if (a.t == T_OBJ && (jit_owns(j, a.i) || jit_owns(j, b.i))) {
                    jit_consume(j, a.i);
                    jit_consume(j, b.i);
                }
                e_alu(j, a.t == T_OBJ, X_CMP, x, y);
                goto done;
            }
            if (ha && hb)
                c.guess = jl_streq(JS_VALUE_GET_STRING(*ha), JS_VALUE_GET_STRING(*hb));
            r = jit_owns(j, a.i) || (b.i >= 0 && jit_owns(j, b.i)) ? jit_galloc(j) : -1;
            if (!jit_str_eq(j, &a, &b, ha)) {
                c.kind = JC_CONST;
            } else if (r >= 0) {
                /* what is given back changes the flags */
                e_set(j, CC_E);
                e_set_to(j, r);
                jit_consume(j, a.i);
                if (b.i >= 0)
                    jit_consume(j, b.i);
                e_alu(j, 0, X_TEST, r, r);
                c.cc = CC_NE;
            }
            goto done;
        }
        if (rel == REL_EQ && na && nb) {
            c.val = 1;
            goto done;
        }
        if (rel == REL_SEQ || (rel == REL_EQ && (na || nb)))
            goto done;
    }
    /* ip is at the operands in the code of the function */
    jit_help(j, end, jh_cmp, (uintptr_t)j->f->rf->code + (ip - j->f->ops), opc[rel], k);
    e_alu(j, 0, X_TEST, JR_X, JR_X);
    c.kind = JC_FLAGS;
    c.cc = CC_NE;
    c.guess = -1;
 done:
    if (c.kind == JC_CONST) {
        jit_consume(j, a.i);
        if (b.i >= 0)
            jit_consume(j, b.i);
        return c;
    }
    jit_gone(j, a.i);
    if (b.i >= 0)
        jit_gone(j, b.i);
    return c;
}

/* goes on at taken when the test is jt, else at end. Returns the way this compilation goes. */
static int jit_branch(Jit *j, JCond c, int jt, uint32_t taken, uint32_t end)
{
    int guess = c.guess, other;
    if (c.kind == JC_CONST)
        return c.val == jt ? taken : end;
    if (guess < 0)
        guess = taken < end ? jt : !jt;
    other = jit_later(j, guess == jt ? end : taken);
    if (c.kind == JC_FLAGS) {
        jit_jcc(j, guess ? c.cc ^ 1 : c.cc, other);
    } else if (guess) {
        jit_jcc(j, CC_NE, other);
        jit_jcc(j, CC_P, other);
    } else {
        uint8_t *at = e_jcc8(j, CC_P);
        jit_jcc(j, CC_E, other);
        e_here8(j, at);
    }
    return guess == jt ? taken : end;
}

static void jit_setbool(Jit *j, int d, JCond c, int neg)
{
    JV r = { .type = T_BOOL, .kind = K_IMM };
    if (c.kind == JC_CONST) {
        r.x = c.val ^ neg;
    } else {
        /* no instruction before setcc changes the flags */
        if (c.kind == JC_FLAGS) {
            e_set(j, c.cc ^ neg);
        } else {
            e_set_feq(j, neg);
        }
        r.kind = K_REG;
        r.reg = jit_galloc(j);
        e_set_to(j, r.reg);
    }
    jit_assign(j, d, r, NULL);
}

/* the truth of slot i. It is not given back. */
static JCond jit_truth(Jit *j, int i);
/* whether proto is a prototype of the object in g, for objects of any shape */
static JV jit_has_proto(Jit *j, int g, JSObject *proto)
{
    int r = jit_galloc(j);
    uint32_t loop, end, done;
    e_mov(j, 1, JR_Y, g);
    loop = j->p - j->buf;
    e_load(j, 1, JR_X, JR_Y, offsetof(JSObject, shape));
    e_load(j, 1, JR_X, JR_X, offsetof(JSShape, proto));
    e_alu(j, 1, X_TEST, JR_X, JR_X);
    end = e_jcc(j, CC_E);
    e_mov(j, 1, JR_Y, JR_X);
    e_alui(j, 0, X_CMP, JR_X, jit_low(proto));
    e_patch(j, e_jcc(j, CC_NE), loop);
    e_movi(j, r, 1);
    done = e_jmp(j);
    e_patch(j, end, j->p - j->buf);
    /* a proxy has a prototype that its shape does not tell */
    e_testm(j, JR_Y, jit_layout.at, jit_layout.exotic);
    jit_jcc(j, CC_NE, jit_fail(j));
    e_movi(j, r, 0);
    e_patch(j, done, j->p - j->buf);
    return (JV){ .type = T_BOOL, .kind = K_REG, .reg = r };
}

/* whether f instanceof asks for its prototype, and nothing else */
static BOOL jit_plain_has_instance(Jit *j, JSObject *f)
{
    JSObject *p;
    JSProperty *pr;
    JSShapeProperty *prs;
    for (p = f; p != JS_VALUE_GET_OBJ(j->ctx->function_proto); ) {
        if (p->is_exotic || find_own_property(&pr, p, JS_ATOM_Symbol_hasInstance) || !(p = jit_up(p->shape)))
            return FALSE;
    }
    prs = find_own_property(&pr, p, JS_ATOM_Symbol_hasInstance);
    return prs && !(prs->flags & JS_PROP_TMASK);
}

/* value instanceof a function with the prototype proto, for slot i with a value of any type */
static JV jit_any_has_proto(Jit *j, int i, JSObject *proto)
{
    int root = jroot(j, i), g = jit_galloc(j);
    uint32_t no, done;
    JV r;
    e_load(j, 1, g, JR_F, HOME(root));
    e_alumi(j, 0, X_CMP, JR_F, -1, HOME(root) + 8, JS_TAG_OBJECT);
    no = e_jcc(j, CC_NE);
    r = jit_has_proto(j, g, proto);
    done = e_jmp(j);
    e_patch(j, no, j->p - j->buf);
    e_movi(j, r.reg, 0);
    e_patch(j, done, j->p - j->buf);
    return r;
}

static JSValue js_function_hasInstance(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
/* *v instanceof f when that runs no code, else 2 */
static int jl_instof(const JSValue *v, JSObject *f, JSContext *ctx)
{
    const JSValue *m;
    JSObject *p, *proto;
    if (f->class_id != JS_CLASS_BYTECODE_FUNCTION || !(m = jl_find(f, JS_ATOM_Symbol_hasInstance, ctx)) ||
        JS_VALUE_GET_TAG(*m) != JS_TAG_OBJECT)
        return 2;
    p = JS_VALUE_GET_OBJ(*m);
    if (p->class_id != JS_CLASS_C_FUNCTION || p->u.cfunc.c_function.generic != js_function_hasInstance)
        return 2;
    if (JS_VALUE_GET_TAG(*v) != JS_TAG_OBJECT)
        return FALSE;
    m = jl_find(f, JS_ATOM_prototype, ctx);
    if (!m || JS_VALUE_GET_TAG(*m) != JS_TAG_OBJECT)
        return 2;
    proto = JS_VALUE_GET_OBJ(*m);
    for (p = JS_VALUE_GET_OBJ(*v); !(p->is_exotic && !p->fast_array); ) {
        p = p->shape->proto;
        if (!p)
            return FALSE;
        if (p == proto)
            return TRUE;
    }
    return 2;
}

/* a instanceof b: known when it is compiled, after checks, for the first shape of a */
static int jit_instof(Jit *j, uint32_t end, const uint8_t *ip)
{
    int a = (int8_t)ip[1] + j->base, b = (int8_t)ip[2] + j->base, ta, tb;
    const JSValue *ha, *hb;
    JSObject *f, *p, *q, *proto;
    JSProperty *pr;
    JSShapeProperty *prs;
    JCond c = { JC_CONST, 0, 0, -1 };
    BOOL any;
    ta = jit_need(j, a);
    tb = jit_need(j, b);
    if (ta < 0 || tb < 0)
        return J_LATER;
    WHY(ta != T_OBJ ? "no object" : tb != T_OBJ ? "no function" : j->depth >= JIT_DEPTH ? "depth" : "objects");
    /* not jit_guesses: the second version is for objects of any shape, the last one for any value */
    if (tb != T_OBJ || j->depth > JIT_DEPTH || j->f->objects >= JIT_OBJECTS)
        goto slow;
    any = ta == T_UNK || (ta == T_OBJ && j->depth && !jit_x_of(&j->v[jroot(j, a)]));
    ha = jhint(j, a);
    hb = jhint(j, b);
    if (!hb || (ta == T_OBJ && !any && !ha))
        return J_LATER;
    f = JS_VALUE_GET_OBJ(*hb);
    WHY("kind of function");
    if (f->class_id != JS_CLASS_BYTECODE_FUNCTION || !jit_plain_has_instance(j, f))
        goto slow;
    if (ta == T_OBJ && !any) {
        p = JS_VALUE_GET_OBJ(*ha);
        if (jit_shape_now(j, a, p) != p->shape)
            return J_LATER;
        WHY("no shape id");
        if (!p->shape->is_hashed || !p->shape->proto)
            goto slow;
        WHY("exotic");
        for (q = jit_up(p->shape); q; q = jit_up(q->shape)) {
            if (q->is_exotic && !q->fast_array)
                goto slow;
        }
    }
    prs = find_own_property(&pr, f, JS_ATOM_prototype);
    if (!prs || (prs->flags & JS_PROP_TMASK) || JS_VALUE_GET_TAG(pr->u.value) != JS_TAG_OBJECT)
        goto slow;
    jit_same(j, b, f);
    proto = jit_ctor_proto(j, f);
    if (any) {
        JV v = ta == T_OBJ ? jit_has_proto(j, jit_g(j, a), proto) : jit_any_has_proto(j, a, proto);
        jit_consume(j, a);
        jit_consume(j, b);
        jit_assign(j, (int8_t)ip[0] + j->base, v, NULL);
        return end;
    }
    if (ta == T_OBJ) {
        jit_shape(j, a, jit_g(j, a), p->shape);
        for (q = jit_up(p->shape); q; q = jit_up(q->shape))
            c.val |= q == proto;
    }
    jit_consume(j, a);
    jit_consume(j, b);
    jit_setbool(j, (int8_t)ip[0] + j->base, c, 0);
    return end;
 slow:
    /* any function: one that searches a list for a class, as find_parent of a tree */
    ha = jhint(j, a);
    hb = jhint(j, b);
    if (tb == T_OBJ && (ta == T_OBJ || ta == T_UNK) && ha && hb && j->depth < JIT_DEPTH + 4 &&
        jl_instof(ha, JS_VALUE_GET_OBJ(*hb), j->ctx) != 2) {
        int i = jroot(j, a), g, r;
        jit_store(j, i);
        g = jit_g(j, b);
        r = jit_galloc(j);
        e_lea(j, 1, r, JR_F, HOME(i));
        jit_leaf(j, jl_instof, r, g, 0, r);
        e_alui(j, 0, X_CMP, r, 2);
        jit_jcc(j, CC_E, jit_fail(j));
        jit_consume(j, a);
        jit_consume(j, b);
        jit_assign(j, (int8_t)ip[0] + j->base, (JV){ .type = T_BOOL, .kind = K_REG, .reg = r }, NULL);
        return end;
    }
    jit_help(j, end, jh_instof, (uintptr_t)j->f->rf->code + j->pc + 1, 0, 0);
    jit_gone(j, a);
    jit_gone(j, b);
    jit_drop(j, (int8_t)ip[0] + j->base);
    j->v[(int8_t)ip[0] + j->base].type = T_BOOL;
    return end;
}

/* typeof a slot is the atom */
static JCond jit_typeis(Jit *j, int slot, JSAtom atom)
{
    int i = slot + j->base, t = jit_need(j, i), is = JS_ATOM_undefined, g;
    const JSValue *h = jhint(j, i);
    JCond c = { JC_CONST, 0, CC_NE, -1 };
    if (t < 0 || (t == T_OBJ && !h)) {
        c.kind = JC_LATER;
        return c;
    }
    if (t == T_OBJ && j->depth < jit_guesses(j)) {
        JSObject *p = JS_VALUE_GET_OBJ(*h);
        if (p->class_id == JS_CLASS_BYTECODE_FUNCTION || p->class_id == JS_CLASS_C_FUNCTION)
            is = JS_ATOM_function;
        else if (p->class_id == JS_CLASS_ARRAY || p->class_id == JS_CLASS_OBJECT)
            is = JS_ATOM_object;
        else
            goto slow;
        if (p->is_HTMLDDA)
            goto slow;
        g = jit_g(j, i);
        if (p->class_id == JS_CLASS_ARRAY) {
            jit_array(j, i, g);
        } else {
            e_cmp16(j, g, offsetof(JSObject, class_id), p->class_id);
            jit_jcc(j, CC_NE, jit_fail(j));
        }
    } else if (t == T_INT || t == T_F64) {
        is = JS_ATOM_number;
    } else if (t == T_STR) {
        is = JS_ATOM_string;
    } else if (t == T_BOOL) {
        is = JS_ATOM_boolean;
    } else if (t == T_NULL) {
        is = JS_ATOM_object;
    } else if (t != T_UNDEF) {
        goto slow;
    }
    c.val = is == atom;
    jit_consume(j, i);
    return c;
 slow:
    return c.kind = JC_FLAGS, c;
}

static JCond jit_truth(Jit *j, int i)
{
    JCond c = { JC_FLAGS, 0, CC_NE, -1 };
    int t = jit_need(j, i), r;
    const JSValue *h = jhint(j, i);
    double d;
    if (t < 0) {
        c.kind = JC_LATER;
        return c;
    }
    if (jnum(h, &d))
        c.guess = d != 0 && d == d;
    switch (t) {
    case T_INT: case T_BOOL:
        if (j->v[jroot(j, i)].kind == K_IMM) {
            c.kind = JC_CONST;
            c.val = j->v[jroot(j, i)].x != 0;
            break;
        }
        if (h)
            c.guess = JS_VALUE_GET_INT(*h) != 0;
        r = jit_g(j, i);
        e_alu(j, 0, X_TEST, r, r);
        break;
    case T_F64:
        r = jit_x(j, i);
        c.cc = e_ftruth(j, r);
        break;
    case T_STR:
        if (h)
            c.guess = JS_VALUE_GET_STRING(*h)->len != 0;
        r = jit_g(j, i);
        e_load(j, 0, JR_X, r, 0);
        e_alui(j, 0, X_AND, JR_X, 0x7fffffff);
        break;
    case T_NULL: case T_UNDEF:
        c.kind = JC_CONST;
        break;
    case T_OBJ:
        c.kind = JC_CONST;
        c.val = 1;
        break;
    default:
        c.val = -1;
    }
    return c;
}

/* JR_X gets whether the value of an unknown type in the slot is true, with the flags of a test of it. keep: it
   stays when it is a temp. */
static void jit_help_truth(Jit *j, int slot, int keep)
{
    uint32_t other, over;
    /* as jit_quick_help */
    jit_no_copies(j, j->total, j->lo);
    jit_flush1(j);
    jit_noregs(j);
    e_alumi(j, 0, X_CMP, JR_F, -1, slot * 16 + 8, JS_TAG_UNDEFINED);
    other = e_jcc(j, CC_A);
    e_load(j, 0, JR_X, JR_F, slot * 16);
    over = e_jmp(j);
    e_patch(j, other, j->p - j->buf);
    jit_quick_help(j, jh_tobool, (uint32_t)slot, keep);
    e_patch(j, over, j->p - j->buf);
}

/* the jump on c to taken, where the temp i stays. It is given back on the way to end. */
static int jit_keep_or_free(Jit *j, JCond c, int jt, int i, uint32_t taken, uint32_t end)
{
    int other = jit_later(j, taken);
    jit_jcc(j, jt ? c.cc : c.cc ^ 1, other);
    jit_consume(j, i);
    return end;
}

/* keep: 0 the temp is given back, 1 it stays, 2 it stays when the jump is taken */
static int jit_jbool(Jit *j, uint32_t end, const uint8_t *ip, int jt, int keep)
{
    int i = (int8_t)ip[0] + j->base, guess, other, c0;
    uint32_t taken = end + (int16_t)get_u16(ip + 1);
    JCond c = jit_truth(j, i);
    if (c.kind == JC_LATER)
        return J_LATER;
    if (c.val < 0) {
        jit_help_truth(j, (int8_t)ip[0], keep != 0);
        /* jh_tobool(ctx, F, slot, keep) */
        e_alu(j, 0, X_TEST, JR_X, JR_X);
        c.val = 0;
        if (keep == 2)
            return jit_keep_or_free(j, c, jt, i, taken, end);
        if (!keep)
            jit_gone(j, i);
        return jit_branch(j, c, jt, taken, end);
    }
    if (c.kind == JC_CONST) {
        if (keep == 0 || (keep == 2 && c.val != jt))
            jit_consume(j, i);
        return c.val == jt ? taken : end;
    }
    if (T_IS_REF(j->v[i].type) && jit_owns(j, i) && keep != 1) {
        /* a string that a temp has */
        if (keep == 2)
            return jit_keep_or_free(j, c, jt, i, taken, end);
        c0 = jit_galloc(j);
        e_mov(j, 0, c0, JR_X);
        jit_consume(j, i);
        e_alu(j, 0, X_TEST, c0, c0);
        return jit_branch(j, c, jt, taken, end);
    }
    if (keep == 0)
        jit_gone(j, i);
    if (keep != 2)
        return jit_branch(j, c, jt, taken, end);
    guess = c.guess < 0 ? !jt : c.guess;
    if (guess == jt) {
        JV v = j->v[i];
        /* the other way does not have the temp */
        if (v.kind == K_REG)
            (v.type == T_F64 ? j->xmap : j->gmap)[v.reg] = 0;
        memset(&j->v[i], 0, sizeof(JV));
        j->change++;
        other = jit_later(j, end);
        j->v[i] = v;
        if (v.kind == K_REG)
            (v.type == T_F64 ? j->xmap : j->gmap)[v.reg] = i + 1;
        j->change++;
    } else {
        other = jit_later(j, taken);
        jit_gone(j, i);
    }
    jit_jcc(j, guess ? c.cc ^ 1 : c.cc, other);
    return guess == jt ? taken : end;
}

/* ---- moves, calls and returns ---- */

static BOOL jit_copy_const(Jit *j, int d, int s);
/* the temp or local d gets the value of the slot s, which keeps it */
static int jit_copy(Jit *j, uint32_t end, int d, int s)
{
    JV r;
    int g, gt, t;
    const JSValue *h;
    JSValue hv;
    s = jroot(j, s);
    if (s == d || jit_copy_const(j, d, s))
        return end;
    if (IS_TEMP(d)) {
        jit_unalias(j, d);
        jit_drop(j, d);
        j->v[d].kind = K_ALIAS;
        j->v[d].x = s;
        return end;
    }
    t = jit_need(j, s);
    if (t < 0)
        return J_LATER;
    h = jhint(j, s);
    if (h)
        hv = *h;
    if (t == T_UNK) {
        jit_load2(j, JR_F, -1, HOME(s), &g, &gt);
        jit_assign2(j, d, g, gt, h ? &hv : NULL);
        return end;
    }
    r = j->v[s];
    if (r.flags & JF_FUN)
        r.x = 0;
    if (r.kind != K_IMM && r.kind != K_VIRT) {
        g = t == T_F64 ? jit_x(j, s) : jit_g(j, s);
        r.kind = K_REG;
        r.reg = t == T_F64 ? jit_xalloc(j) : jit_galloc(j);
        if (t == T_F64)
            e_movaps(j, r.reg, g);
        else
            e_mov(j, 1, r.reg, g);
        if (t >= T_OBJ)
            jit_incref(j, r.reg);
        r.flags &= JF_ARR;
    }
    jit_assign(j, d, r, h ? &hv : NULL);
    return end;
}

/* the slot d gets the value of the temp s, which is gone then */
static int jit_move(Jit *j, uint32_t end, int d, int s)
{
    JV r;
    int t, g, gt, fun;
    const JSValue *h;
    JSValue hv;
    if (j->v[s].kind == K_ALIAS) {
        int r = jit_copy(j, end, d, s);
        if (r >= 0)
            jit_drop(j, s);
        return r;
    }
    jit_unalias(j, s);
    t = jit_need(j, s);
    if (t < 0)
        return J_LATER;
    h = jhint(j, s);
    if (h)
        hv = *h;
    if (t == T_UNK) {
        g = jit_galloc(j);
        gt = jit_galloc(j);
        e_load(j, 1, g, JR_F, HOME(s));
        e_load(j, 1, gt, JR_F, HOME(s) + 8);
        jit_drop(j, s);
        jit_assign2(j, d, g, gt, h ? &hv : NULL);
        return end;
    }
    if (t == T_OBJ && (j->v[s].flags & JF_FUN) && j->v[s].kind == K_MEM && IS_TEMP(d)) {
        r = j->v[s];
        r.flags = (r.flags & ~JF_TAG) | JF_DIRTY;
        jit_drop(j, s);
        jit_set_fun(j, d, r, h ? &hv : NULL);
        return end;
    }
    if (j->v[s].kind != K_IMM && j->v[s].kind != K_VIRT && t != T_NULL && t != T_UNDEF)
        (void)(t == T_F64 ? jit_x(j, s) : jit_g(j, s));
    r = j->v[s];
    if (t == T_NULL || t == T_UNDEF)
        r = (JV){ .type = t, .kind = K_IMM };
    fun = r.flags & JF_FUN;
    if (fun && !IS_TEMP(d))
        r.x = fun = 0;
    jit_drop(j, s);
    jit_assign(j, d, r, h ? &hv : NULL);
    j->v[d].flags |= fun;
    return end;
}

static int jit_const(Jit *j, uint32_t end, int d, int k)
{
    const JSValue *c = &j->f->rf->k[k];
    int t = jt_of(*c), g, gt;
    JV r = { .type = t, .kind = K_IMM };
    if (t == T_UNK) {
        g = jit_galloc(j);
        gt = jit_galloc(j);
        e_movi(j, g, c->u.uint64);
        e_movi(j, gt, c->tag);
        if (JS_VALUE_HAS_REF_COUNT(*c))
            jit_incref(j, g);
        jit_assign2(j, d, g, gt, c);
        return end;
    }
    if (t == T_F64) {
        r.x = jit_dbl(j, c->u.uint64);
    } else if (t < T_OBJ) {
        r.x = t == T_INT || t == T_BOOL ? (uint32_t)c->u.uint64 : 0;
    } else {
        r.kind = K_REG;
        r.reg = jit_galloc(j);
        r.flags = JF_OWED;
        e_movi(j, r.reg, c->u.uint64);
        if (t == T_STR)
            j->kstr[r.reg] = JS_VALUE_GET_STRING(*c);
    }
    jit_assign(j, d, r, c);
    return end;
}

/* the state of the caller when a call is done: the window from slot lo on is gone. Everything is
   in the frame. */
static int jit_return_point(Jit *j, uint32_t pc, int lo, int d, BOOL drop)
{
    JV v[countof(j->v)];
    uint8_t hinted[countof(j->hinted)];
    int i, c;
    memcpy(v, j->v, sizeof(v));
    memcpy(hinted, j->hinted, sizeof(hinted));
    for (i = 0; i < j->total; i++) {
        JV *w = &j->v[i];
        if (w->kind == K_ALIAS && IS_TEMP(i))
            *w = (JV){ .type = j->v[w->x].type, .kind = K_MEM,
                       .flags = j->v[w->x].flags & JF_ARR };
        if (w->kind == K_REG || (w->kind == K_IMM && w->type < T_NULL)) {
            w->kind = K_MEM;
            w->reg = 0;
            w->flags &= JF_ARR | JF_FUN | JF_LENT;
            if (!(w->flags & JF_FUN))
                w->x = 0;
        }
        /* every value got its reference before the call */
        w->flags &= ~JF_OWED;
        if (i >= lo)
            memset(w, 0, sizeof(*w));
    }
    jit_forget(j);
    c = jit_cold(j, drop ? S_RET_DROP : S_RET);
    j->cold[c].pc = pc;
    j->cold[c].d = d;
    memcpy(j->v, v, sizeof(v));
    memcpy(j->hinted, hinted, sizeof(hinted));
    jit_mark(j->f, pc);
    return c;
}

/* fn(ctx, F, end, what) as jh_call. Everything is in the frame. parked: a slot with an object to
   free when the callee is done, or -1. */
static void jit_callout(Jit *j, const void *fn, uint32_t end, int what, int ret, int parked)
{
    uint8_t *at;
    int c, b;
    int32_t disp;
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
    at = e_jcc8(j, CC_E);
    jit_virt(j, TRUE, TRUE);
    jit_site_slots(j, &s, j->f, j->total);
    e_site(j, jit_site_new(j, s) + JSITE_DONE);
    e_mov(j, 1, JR_Y, JR_X);
    b = e_at(j, &j->F, &disp);
    e_load(j, 1, JR_F, b, disp);
    e_call_y(j);
    e_site_gone(j);
    jit_virt_gone(j);
    e_load(j, 1, JR_F, JR_F, offsetof(RVHeader, caller));
    if (parked >= 0) {
        e_load(j, 1, JR_Y, JR_F, HOME(parked));
        e_decm(j, JR_Y, -4);
        c = jit_cold(j, C_FREE);
        j->cold[c].reg = JR_Y;
        j->cold[c].tag = JS_TAG_OBJECT;
        j->cold[c].tagreg = -1;
        j->cold[c].live_g = 1u << JR_X | 1u << JR_TAG;
        j->cold[c].live_x = 0;
        jit_jcc(j, CC_LE, c);
        j->cold[c].back = j->p - j->buf;
    }
    jit_jmp(j, ret);
    e_here8(j, at);
}

static void jit_window_gone(Jit *j, int lo)
{
    int i;
    for (i = lo; i < j->total; i++)
        jit_drop(j, i);
    jit_forget(j);
}

/* a frame that is made: its place from F in slots, what is known of its slots, and the flags of dst */
typedef struct {
    int w, argc, dst;
    JSObject *parked; /* under the window until the return, see rv_callma */
    JV v[countof(((Jit *)0)->v)];
    JSValue hint[countof(((Jit *)0)->v)];
    uint8_t hinted[countof(((Jit *)0)->v)];
} JFrame;

static void jit_moveups(Jit *j, int from, int to)
{
    e_copy16(j, from * 16, to * 16);
}

/* The header of the frame, the call, and the code of the function goes on here. func is the object
   when it is known, or it is in the register g. */
static void jit_enter(Jit *j, uint32_t end, RVFunc *rf, JSObject *func, BOOL known, JFrame *f, int ret)
{
    JFunc *f2 = jit_func_of(j, rf);
    int n = rf->fofs + rf->fsize, hb = (f->w + rf->fofs) * 16, i;
    uint32_t at;
    JSite s = { .rf = rf, .hb = hb, .argc = -1 };
    if (!f2) {
        jit_give_up(j);
        return;
    }

    f->v[0].type = T_OBJ;
    if (known) {
        f->v[0].flags |= JF_FUN;
        f->v[0].x = jit_low(func);
    }
    if (j->parked)
        f->dst |= RV_DST_APPLY;
    if (rf->args) {
        /* it reads these itself */
        e_ptr(j, JR_X, rf);
        e_store(j, 1, JR_X, JR_F, hb + offsetof(RVHeader, rf));
        e_stim(j, 0, JR_F, -1, hb + offsetof(RVHeader, dst), f->dst);
        e_stim(j, 0, JR_F, -1, hb + offsetof(RVHeader, argc), f->argc);
        f->v[rf->fofs] = (JV){ .flags = JF_FUN, .x = f->argc };
    }
#ifdef JIT_STATS
    jit_count(j, j->called_by);
#endif
    if (j->parked) {
        /* f.apply(t, arguments): apply is under the window for the traces of the stack. A pin keeps it. */
        e_ptr(j, JR_X, j->parked);
        e_store(j, 1, JR_X, JR_F, HOME(j->parked_at));
        e_stim(j, 1, JR_F, -1, HOME(j->parked_at) + 8, JS_TAG_OBJECT);
        j->v[j->parked_at] = (JV){ .type = T_OBJ, .flags = JF_LENT };
        j->parked = NULL;
    }
    jit_virt(j, TRUE, FALSE);
    jit_site_slots(j, &s, j->f, j->total);
    s.retpc = j->f->rf->code + end;
    s.dst = f->dst;
    e_site(j, jit_site_new(j, s));
    e_alui(j, 1, X_ADD, JR_F, hb);
    at = e_call_over(j);
    e_site_gone(j);
    jit_virt_gone(j);
    e_alui(j, 1, X_SUB, JR_F, hb);
    if (f->parked) {
        e_movp(j, JR_Y, (uint8_t *)f->parked - 4);
        e_decm(j, JR_Y, 0);
    }
    jit_jmp(j, ret);
    e_called(j, at);
    j->call = at;
    j->called = j->p - j->buf;

    jit_func(j, f2);
    j->func = j->funcs_of[0] = func;
    j->frame = NULL;
    memset(j->v + JIT_SLOTS, 0, sizeof(JV) * JIT_VSLOTS);
    j->nv = 0;
    memcpy(j->v, f->v, sizeof(JV) * n);
    memset(j->hinted, 0, sizeof(j->hinted));
    memcpy(j->hinted, f->hinted, rf->fofs);
    memcpy(j->hint, f->hint, rf->fofs * sizeof(JSValue));
    memset(j->gmap, 0, sizeof(j->gmap));
    memset(j->xmap, 0, sizeof(j->xmap));
    jit_no_facts(j);
    jit_set_epoch(j, FALSE);
    for (i = 0; i < n; i++) {
        j->v[i].n = 0;
        if (j->v[i].kind == K_REG)
            (j->v[i].type == T_F64 ? j->xmap : j->gmap)[j->v[i].reg] = i + 1;
    }
    j->pin = j->xpin = 0;
    j->change++;
}

static void jit_frame_init(JFrame *f, RVFunc *rf, int argc, int dst)
{
    int i;
    memset(f, 0, sizeof(*f));
    f->argc = argc;
    f->dst = (uint16_t)dst;
    for (i = 1; i < rf->fofs; i++) {
        f->v[i].type = T_UNDEF;
        f->v[i].kind = K_IMM;
        f->v[i].flags = JF_DIRTY;
    }
}

/* how far the frame of a function that reads its arguments moves up when there are more than it
   has parameters (rv_enter_args) */
static int jit_shift(RVFunc *rf, int argc) { return rf->args && argc > rf->arg_count ? argc + 1 : 0; }

/* everything below slot lo into the frame, where it is when the callee returns. The window of the
   call from lo on stays as it is. Of the slots from a to b, the function, the value is known. */
static void jit_flush_below(Jit *j, int lo, int a, int b)
{
    int i;
    jit_vall(j);
    for (i = lo; i < j->total; i++) {
        if (j->v[i].kind == K_ALIAS && (int)j->v[i].x >= lo && (i < a || i > b))
            jit_own_copy(j, i, FALSE);
    }
    j->pin = j->xpin = 0;
    jit_no_copies(j, lo, j->base);
    for (i = 0; i < lo; i++)
        jit_store(j, i);
    for (i = 0; i < j->total; i++) {
        if (i < a || i > b)
            jit_settle1(j, i);
    }
}

/* the function p, which is pinned, is in slot i and not needed there */
static void jit_unneeded(Jit *j, int i, JSObject *p)
{
    if (jit_owns(j, i)) {
        int32_t disp;
        int b = e_at(j, (uint8_t *)p - 4, &disp);
        e_decm(j, b, disp);
    }
    jit_drop(j, i);
}

/* whether the callee can have values without a reference: LEND_ARGS also from a frame that reads its
   arguments, when there is no object of them */
enum { LEND_NO, LEND_YES, LEND_ARGS };

/* whether the local root of this function or of a caller keeps its value while the callee runs */
static BOOL jit_lends(Jit *j, int root, int lend)
{
    JFunc *f = jit_owner(j, root);
    if (!lend || IS_TEMP(root))
        return lend != LEND_NO;
    return !f->rf->var_ref_count &&
        (!f->rf->args || (lend == LEND_ARGS && f == j->f) || root == f->lo + 1 + f->rf->arg_count);
}

/* The value of slot i of a window for the callee, in a register if its type is known. A copy of a
   local of the caller: the register of the local is taken, and with lend its reference is lent.
   With to >= 0 a value of an unknown type is copied to that slot. */
static JV jit_pass(Jit *j, int i, int lend, int to)
{
    JV *v = &j->v[i], r;
    int root = i, lent = 0;
    if (v->kind == K_ALIAS) {
        root = v->x;
        v = &j->v[root];
        if (v->type == T_UNK || v->type >= T_OBJ)
            lent = jit_lends(j, root, lend) ? JF_LENT : 0;
        if (!lent && (v->type == T_UNK || v->type >= T_OBJ || v->kind == K_IMM)) {
            jit_own_copy(j, i, FALSE);
            root = i;
            v = &j->v[i];
        }
    }
    if (v->type == T_UNK) {
        if (root != to) {
            jit_moveups(j, SLOT(root), SLOT(to));
            if (root == i)
                jit_drop(j, i);
        }
        return (JV){ .flags = lent };
    }
    if (v->type == T_NULL || v->type == T_UNDEF)
        return (JV){ .type = v->type, .kind = K_IMM, .flags = JF_DIRTY };
    if (v->kind == K_IMM && v->type != T_F64) {
        r = *v;
        r.flags = JF_DIRTY;
        return r;
    }
    if (v->type == T_F64)
        jit_x(j, root);
    else
        jit_g(j, root);
    r = *v;
    if (i != to)
        r.flags &= JF_ARR;
    else if (root != i)
        r.flags = (r.flags & JF_ARR) | lent;
    if (root != to)
        r.flags |= JF_DIRTY | lent;
    r.flags &= JF_ARR | JF_DIRTY | JF_TAG | JF_LENT;
    if (r.type == T_OBJ)
        r.x = jit_x_of(v);
    return r;
}

/* v goes to the callee, into the slot that is slot to here. Its register, if it has one, is not free
   until the callee has it: keep and xkeep have those. */
static JV jit_passed(Jit *j, JV v, int to, uint32_t *keep, uint32_t *xkeep)
{
    uint16_t *map = v.type == T_F64 ? j->xmap : j->gmap;
    if (v.kind != K_REG)
        return v;
    if (map == j->xmap ? __builtin_popcount(*xkeep) >= 10 : __builtin_popcount(*keep) >= 7) {
        /* too many for the registers */
        jit_put(j, &(JTaken){ .t = v.type, .r = v.reg }, JR_F, -1, HOME(to));
        v.kind = K_MEM;
        v.flags &= ~JF_DIRTY;
        v.reg = 0;
        return v;
    }
    if (map[v.reg])
        jit_unreg(j, map[v.reg] - 1);
    *(v.type == T_F64 ? xkeep : keep) |= 1u << v.reg;
    return v;
}

/* whether rf can have values that only its caller holds: JF_LENT */
static BOOL jit_borrows(RVFunc *rf) { return !rf->var_ref_count && !rf->args && !rf->arg_put && rf->arg_count < 62; }

/* new.target of a construct: an object that is a constant, or what the register r has */
typedef struct JTarget { JSObject *q; int r; BOOL owned; } JTarget;
static JV jit_give_target(Jit *j, RVFunc *rf, const JTarget *t, int to, uint32_t *keep, uint32_t *xkeep);

/* The frame of a call with its window at slot fi, which is in the frame of the caller. func is known
   to be the function there, or its bytecode is. this: a slot or -1 for undefined, or the register
   obj with an object of the shape objx that the caller keeps. nt: NULL for a call. */
static void jit_callee1(Jit *j, uint32_t end, int fi, int argc, RVFunc *rf, JSObject *func,
                        BOOL known, int this, int obj, uint32_t objx, int dst, int ret, const JTarget *nt)
{
    JFrame f;
    int w = SLOT(fi), ti = 1 + rf->arg_count, i, up = jit_shift(rf, argc);
    BOOL lend = jit_borrows(rf);
    uint32_t keep = obj >= 0 ? 1u << obj : 0, xkeep = 0;
    if (nt && !nt->q)
        keep |= 1u << nt->r;

    jit_frame_init(&f, rf, argc, dst);
    if (!up) {
        /* the registers of the values passed stay theirs: each leaves the map of the caller */
        f.w = w;
        if (known)
            f.v[0] = (JV){ .type = T_OBJ, .flags = JF_FUN | JF_LENT | JF_DIRTY };
        for (i = known ? 1 : 0; i <= argc + (this >= 0); i++) {
            int s = i <= argc ? fi + i : this, to = i <= argc ? i : ti;
            JV v;
            if (i > argc || i <= rf->arg_count) {
                f.hinted[to] = jhint(j, s) != NULL;
                if (f.hinted[to])
                    f.hint[to] = *jhint(j, s);
            }
            j->pin = keep;
            j->xpin = xkeep;
            v = jit_pass(j, s, lend, fi + to);
            f.v[to] = jit_passed(j, v, fi + to, &keep, &xkeep);
        }
        if (obj >= 0)
            f.v[ti] = (JV){ .type = T_OBJ, .kind = K_REG, .reg = obj, .x = objx,
                            .flags = JF_DIRTY | (lend ? JF_LENT : 0) };
        if (obj >= 0 && !lend)
            jit_incref(j, obj);
        if (nt && rf->nt)
            f.v[rf->fofs - rf->var_count] = jit_give_target(j, rf, nt, fi + rf->fofs - rf->var_count, &keep, &xkeep);
        jit_enter(j, end, rf, func, known, &f, ret);
        return;
    }
    f.w = w + up;
    for (i = 0; i < argc && i < rf->arg_count; i++) {
        f.v[1 + i] = j->v[fi + 1 + i];
        f.hinted[1 + i] = j->hinted[fi + 1 + i];
        f.hint[1 + i] = j->hint[fi + 1 + i];
        if (up)
            jit_moveups(j, w + 1 + i, w + up + 1 + i);
    }
    if (up) {
        uint32_t x = 0;
        for (i = rf->arg_count; i < argc && i < rf->arg_count + 8; i++)
            x |= (uint32_t)j->v[fi + 1 + i].type << (i - rf->arg_count) * 4;
        if (x)
            f.v[rf->fofs + 1] = (JV){ .flags = JF_FUN, .x = x };
        f.dst |= RV_DST_EXTRA;
        jit_moveups(j, w, w + up);
        jit_moveups(j, w, w + rf->arg_count);
        e_load(j, 1, JR_X, JR_F, w * 16);
        e_incm(j, JR_X, -4);
    }
    if (this >= 0) {
        /* it is in the frame of the caller: a copy for the callee */
        JV *v = &j->v[this];
        f.v[ti] = *v;
        if (v->kind == K_REG && v->type != T_F64) {
            e_store(j, 1, v->reg, JR_F, (f.w + ti) * 16);
            e_stim(j, 1, JR_F, -1, (f.w + ti) * 16 + 8, jt_tag[v->type]);
        } else {
            jit_moveups(j, SLOT(this), f.w + ti);
        }
        f.hint[ti] = j->hint[this];
        f.hinted[ti] = j->hinted[this];
    } else if (obj >= 0) {
        jit_incref(j, obj);
        f.v[ti] = (JV){ .type = T_OBJ, .kind = K_REG, .reg = obj, .flags = JF_TAG, .x = objx };
        e_store(j, 1, obj, JR_F, (f.w + ti) * 16);
        e_stim(j, 1, JR_F, -1, (f.w + ti) * 16 + 8, JS_TAG_OBJECT);
    }
    if (nt && rf->nt)
        f.v[rf->fofs - rf->var_count] =
            jit_give_target(j, rf, nt, fi + up + rf->fofs - rf->var_count, &keep, &xkeep);
    jit_enter(j, end, rf, func, known, &f, ret);
}

static void jit_callee(Jit *j, uint32_t end, int fi, int argc, RVFunc *rf, JSObject *func, BOOL known,
                       int this, int obj, uint32_t objx, int dst, int ret)
{
    jit_callee1(j, end, fi, argc, rf, func, known, this, obj, objx, dst, ret, NULL);
}

/* the checks of a call of rf with its window at slot fi. The other way is the cold part c. */
static void jit_room(Jit *j, int fi, int up, RVFunc *rf, int c)
{
    e_cmpm(j, 1, JR_SP, JR_RT, offsetof(JSRuntime, jit_sp));
    jit_jcc(j, CC_LE, c);
    e_lea(j, 1, JR_Y, JR_F, HOME(fi) + up * 16 + rf->room_b);
    e_cmpm(j, 1, JR_Y, JR_RT, offsetof(JSRuntime, rv_end));
    jit_jcc(j, CC_A, c);
}

static RVFunc *jit_rf(Jit *j, JSObject *p)
{
    JSFunctionBytecode *b = p->u.func.function_bytecode;
    RVFunc *rf = b->rv;
    if (rf == RV_UNCONVERTED)
        rf = rv_convert(j->ctx, b);
    return rf->arg_count < 0 || rf->realm != j->ctx || jit_big(rf) ? NULL : rf;
}

/* ---- built-in functions ---- */

static JSValue js_array_pop(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv,
                            int shift);
static JSValue js_array_constructor(JSContext *ctx, JSValueConst new_target, int argc,
                                    JSValueConst *argv);
static JSValue js_math_min_max(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv,
                               int magic);


static __exception int js_array_push_grow(JSContext *ctx, JSObject *p, uint32_t new_len);
/* room for one more element in the array p. FALSE when there is no memory: the call fails then. */
static BOOL jl_push_grow(JSObject *p, uint64_t unused, JSContext *ctx)
{
    BOOL old = ctx->rt->in_out_of_memory;
    int r;
    if (jit_fault() || p->u.array.count >= INT32_MAX)
        return FALSE;
    ctx->rt->in_out_of_memory = TRUE;
    r = js_array_push_grow(ctx, p, p->u.array.count + 1);
    ctx->rt->in_out_of_memory = old;
    return !r;
}

/* the array in slot o, now p, has no keys and can get more elements. Returns its register. Its
   properties are at *b, and its length is an int. */
static int jit_open_array(Jit *j, int o, JSObject *p, int *b)
{
    int g = jit_g(j, o);
    uint32_t m = jit_layout.extensible | jit_layout.fast_array;
    jit_array(j, o, g);
    jit_shape(j, o, g, p->shape);
    e_load(j, 0, JR_X, g, jit_layout.at);
    e_alui(j, 0, X_AND, JR_X, m);
    e_alui(j, 0, X_CMP, JR_X, m);
    jit_jcc(j, CC_NE, jit_fail(j));
    *b = jit_galloc(j);
    e_load(j, 1, *b, g, offsetof(JSObject, prop));
    e_alumi(j, 0, X_CMP, *b, -1, 8, JS_TAG_INT);
    jit_jcc(j, CC_NE, jit_fail(j));
    return g;
}
/* the same, and its length is the number of its elements */
static int jit_plain_array(Jit *j, int o, JSObject *p, int *b)
{
    int g = jit_open_array(j, o, p, b);
    e_load(j, 0, JR_X, g, offsetof(JSObject, u.array.count));
    e_cmpm(j, 0, JR_X, *b, 0);
    jit_jcc(j, CC_NE, jit_fail(j));
    return g;
}

/* no prototype of the array in the register g, now p, has a setter or a read-only element, and there is
   room for one more element */
static void jit_room_for_one(Jit *j, int g, JSObject *p)
{
    uint32_t skip;
    e_ptr(j, JR_Y, p->shape->proto);
    e_testm(j, JR_Y, jit_layout.at, jit_layout.std_proto);
    jit_jcc(j, CC_E, jit_fail(j));
    e_load(j, 0, JR_X, g, offsetof(JSObject, u.array.count));
    e_cmpm(j, 0, JR_X, g, offsetof(JSObject, u.array.u1.size));
    skip = e_jcc(j, CC_B);
    jit_leaf(j, jl_push_grow, g, -1, 0, -1);
    e_alu(j, 0, X_TEST, JR_X, JR_X);
    jit_jcc(j, CC_E, jit_fail(j));
    e_patch(j, skip, j->p - j->buf);
}

/* o[key] = v, where o is the array p and key the number of its elements. FALSE when it is not that:
   nothing is done then. */
static BOOL jit_append(Jit *j, int o, JOp *key, JOp *v, JSObject *p, double k)
{
    JSObject *proto = p->shape->proto;
    JTaken taken;
    uint32_t skip;
    int g, b, n;
    if (k != p->u.array.count || !p->fast_array || !p->extensible || p->shape != j->ctx->array_shape ||
        !(get_shape_prop(p->shape)->flags & JS_PROP_WRITABLE) || !proto || !proto->is_std_array_prototype ||
        JS_VALUE_GET_TAG(p->prop[0].u.value) != JS_TAG_INT || j->depth >= 2)
        return FALSE;
    g = jit_open_array(j, o, p, &b);
    n = jop_g(j, key);
    e_cmpm(j, 0, n, g, offsetof(JSObject, u.array.count));
    jit_jcc(j, CC_NE, jit_fail(j));
    jit_room_for_one(j, g, p);
    taken = jit_take(j, v);
    e_cmpm(j, 0, n, b, 0);
    skip = e_jcc(j, CC_B);
    e_incm(j, b, 0);
    e_patch(j, skip, j->p - j->buf);
    e_load(j, 1, JR_Y, g, offsetof(JSObject, u.array.u.values));
    e_incm(j, g, offsetof(JSObject, u.array.count));
    e_index(j, JR_X, n, 4);
    jit_put(j, &taken, JR_Y, JR_X, 0);
    return TRUE;
}

/* the jump to the call in C that jit_call makes else */
static void jit_or_call(Jit *j, int cc, const JCallOut *o)
{
    int c = jit_cold(j, C_CALL);
    j->cold[c].end = o->end;
    j->cold[c].w = (o->w & 0xff) | o->argc << 8 | (o->this != 0) << 16 | o->drop << 17;
    j->cold[c].d = o->w + j->base - (o->this != 0);
    j->cold[c].argc = -1;
    jit_jcc(j, cc, c);
}
static JSValue js_string_charAt(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv,
                                int is_at);
static JSValue js_string_codePointAt(JSContext *ctx, JSValueConst this_val, int argc,
                                     JSValueConst *argv);

#include "regvm-jit-regexp.h"

/* A call of the C function p, which is in slot w + j->base, in machine code. FALSE when there is none
   for it: nothing is done then. */
static BOOL jit_builtin(Jit *j, uint32_t end, int w, int argc, int this, BOOL drop, JSObject *p)
{
    int fi = w + j->base, a0 = fi + 1, magic = p->u.cfunc.magic, b, g, r, i, t0 = -1;
    void *fn = (void *)p->u.cfunc.c_function.generic;
    const JSValue *hs, *h0 = argc > 0 ? jhint(j, a0) : NULL;
    JSObject *q = NULL;
    JSValue h;
    JV v;
    enum { PUSH, POP, CHAR, CHAR_AT, ROPE, REGEXP, SQRT, ROUND, ABS, MINMAX, MATH1, MATH2 } k;
    const void *leaf = NULL;
    const JCallOut out = { end, w, argc, this, drop };

    WHY("built-in");
    if (!this || p->u.cfunc.realm != j->ctx || j->depth >= 2 || j->f->objects >= JIT_OBJECTS)
        return FALSE;
    hs = jhint(j, fi - 1);
    if (!hs || (argc > 0 && !h0))
        return FALSE;
    if (JS_VALUE_GET_TAG(*hs) == JS_TAG_OBJECT)
        q = JS_VALUE_GET_OBJ(*hs);
    if ((fn == js_array_push || fn == js_array_pop) && magic == 0) {
        JSObject *proto;
        k = fn == js_array_push ? PUSH : POP;
        WHY("array");
        if (argc != (k == PUSH) || !q || q->class_id != JS_CLASS_ARRAY || !q->fast_array ||
            !q->extensible || q->shape != j->ctx->array_shape ||
            !(get_shape_prop(q->shape)->flags & JS_PROP_WRITABLE) ||
            JS_VALUE_GET_TAG(q->prop[0].u.value) != JS_TAG_INT ||
            JS_VALUE_GET_INT(q->prop[0].u.value) != q->u.array.count ||
            (k == POP && !q->u.array.count))
            return FALSE;
        proto = q->shape->proto;
        if (!proto || (k == PUSH && !proto->is_std_array_prototype))
            return FALSE;
    } else if ((fn == js_string_charCodeAt || fn == js_string_codePointAt) && argc == 1 && jit_is_rope(j, fi - 1)) {
        k = ROPE;
        if (jt_of(*h0) != T_INT)
            return FALSE;
    } else if (fn == js_string_charCodeAt || fn == js_string_codePointAt || fn == js_string_charAt) {
        k = fn == js_string_charAt ? CHAR_AT : CHAR;
        if (argc != 1 || JS_VALUE_GET_TAG(*hs) != JS_TAG_STRING || jt_of(*h0) != T_INT ||
            (uint32_t)JS_VALUE_GET_INT(*h0) >= JS_VALUE_GET_STRING(*hs)->len ||
            (fn == js_string_codePointAt &&
             is_surrogate(string_get(JS_VALUE_GET_STRING(*hs), JS_VALUE_GET_INT(*h0)))))
            return FALSE;
    } else if (fn == js_regexp_test || (fn == js_regexp_exec && drop)) {
        k = REGEXP;
        leaf = fn == js_regexp_test ? (const void *)jl_regexp_test : (const void *)jl_regexp_exec;
        if (argc != 1 || JS_VALUE_GET_TAG(*h0) != JS_TAG_STRING || !q ||
            q->class_id != JS_CLASS_REGEXP || q->shape != j->ctx->regexp_shape)
            return FALSE;
    } else if (fn == sqrt || fn == floor || fn == ceil || fn == fabs) {
        k = fn == sqrt ? SQRT : fn == fabs ? ABS : ROUND;
        if (argc != 1 || !T_IS_NUM(jt_of(*h0)))
            return FALSE;
    } else if (fn == js_math_min_max) {
        k = MINMAX;
        if (argc != 2 || !jhint(j, a0 + 1))
            return FALSE;
        if (jt_of(*h0) != T_INT || jt_of(*jhint(j, a0 + 1)) != T_INT) {
            k = MATH2;
            leaf = magic ? jl_max : jl_min;
        }
    } else if (p->u.cfunc.cproto == JS_CFUNC_f_f) {
        k = MATH1;
        if (argc != 1)
            return FALSE;
    } else if (fn == js_pow || fn == atan2) {
        k = MATH2;
        leaf = fn == atan2 ? jl_atan2 : jl_pow;
        if (argc != 2)
            return FALSE;
    } else {
        return FALSE;
    }

    for (i = 0; i < argc; i++) {
        int t = jit_need(j, a0 + i);
        if (i == 0)
            t0 = t;
        if ((k == MINMAX && t != T_INT) || (k >= MATH1 && !T_IS_NUM(t)))
            return FALSE;
    }
    if (((k == CHAR || k == CHAR_AT || k == ROPE || k == ABS) && t0 != T_INT && !(k == ABS && t0 == T_F64)) ||
        ((k == SQRT || k == ROUND) && !T_IS_NUM(t0)) ||
        (k == REGEXP && t0 != T_STR) ||
        ((k == PUSH || k == POP || k == REGEXP) && jit_need(j, fi - 1) != T_OBJ) ||
        ((k == CHAR || k == CHAR_AT) && jit_need(j, fi - 1) != T_STR))
        return FALSE;
    jit_same(j, fi, p);
    j->pin = j->xpin = 0;
    v = (JV){ .type = T_INT, .kind = K_REG };
    h = JS_NewInt32(j->ctx, 0);
    switch (k) {
    case PUSH: {
        JOp o = { .i = a0, .t = t0 };
        JTaken taken;
        g = jit_plain_array(j, fi - 1, q, &b);
        jit_room_for_one(j, g, q);
        taken = jit_take(j, &o);
        e_load(j, 0, JR_X, g, offsetof(JSObject, u.array.count));
        e_load(j, 1, JR_Y, g, offsetof(JSObject, u.array.u.values));
        e_incm(j, g, offsetof(JSObject, u.array.count));
        e_incm(j, b, 0);
        e_shl4(j, JR_X);
        jit_put(j, &taken, JR_Y, JR_X, 0);
        jit_gone(j, a0);
        if (!drop)
            e_load(j, 0, b, g, offsetof(JSObject, u.array.count));
        v.reg = b;
        h = JS_NewInt32(j->ctx, q->u.array.count + 1);
        break;
    }
    case POP: {
        int vals, gt = -1;
        g = jit_plain_array(j, fi - 1, q, &b);
        e_alu(j, 0, X_TEST, JR_X, JR_X);
        jit_or_call(j, CC_E, &out);
        vals = jit_galloc(j);
        e_shl4(j, JR_X);
        e_load(j, 1, vals, g, offsetof(JSObject, u.array.u.values));
        e_alu(j, 1, X_ADD, vals, JR_X);
        h = q->u.array.u.values[q->u.array.count - 1];
        if (!jit_load(j, vals, -1, -16, &h, &v)) {
            v.reg = jit_galloc(j);
            gt = jit_galloc(j);
            e_load(j, 1, v.reg, vals, -16);
            e_load(j, 1, gt, vals, -8);
        }
        /* the reference of the array */
        v.flags = 0;
        e_decm(j, g, offsetof(JSObject, u.array.count));
        e_decm(j, b, 0);
        if (gt >= 0) {
            jit_unneeded(j, fi, p);
            jit_consume(j, fi - 1);
            if (drop) {
                uint8_t *at;
                jit_settle(j);
                e_alu(j, 0, X_TEST, gt, gt);
                at = e_jcc8(j, CC_NS);
                jit_decref(j, v.reg, 0, gt);
                e_here8(j, at);
            } else {
                jit_assign2(j, fi - 1, v.reg, gt, &h);
            }
            return TRUE;
        }
        break;
    }
    case CHAR: case CHAR_AT: {
        JSString *s = JS_VALUE_GET_STRING(*hs);
        JOp key = { .i = a0, .t = T_INT };
        r = string_get(s, JS_VALUE_GET_INT(*h0));
        if (k == CHAR_AT) {
            v = jit_char_at(j, fi - 1, &key, s, r, &out, &h);
            break;
        }
        h = JS_NewInt32(j->ctx, r);
        v.reg = jit_galloc(j);
        jit_unit(j, fi - 1, &key, s, v.reg, &out);
        if (fn == js_string_codePointAt && s->is_wide_char) {
            e_lea(j, 0, JR_X, v.reg, -0xd800);
            e_alui(j, 0, X_CMP, JR_X, 0x800);
            jit_or_call(j, CC_B, &out);
        }
        break;
    }
    case ROPE:
        g = jit_rope(j, fi - 1);
        b = jit_g(j, a0);
        v.reg = jit_galloc(j);
        jit_leaf(j, jl_rope_unit, g, b, 0, v.reg);
        e_alu(j, 0, X_TEST, v.reg, v.reg);
        jit_or_call(j, CC_S, &out);
        if (fn == js_string_codePointAt) {
            e_lea(j, 0, JR_X, v.reg, -0xd800);
            e_alui(j, 0, X_CMP, JR_X, 0x800);
            jit_or_call(j, CC_B, &out);
        }
        break;
    case REGEXP:
        g = jit_g(j, fi - 1);
        jit_shape(j, fi - 1, g, q->shape);
        b = jit_g(j, a0);
        v.type = T_BOOL;
        v.reg = jit_galloc(j);
        h = JS_FALSE;
        jit_leaf(j, leaf, g, b, 0, v.reg);
        e_alui(j, 0, X_CMP, v.reg, 2);
        jit_or_call(j, CC_E, &out);
        break;
    case SQRT:
        b = jit_x(j, a0);
        v.type = T_F64;
        v.reg = jit_xalloc(j);
        e_sd(j, XS_SQRT, v.reg, b);
        h = JS_MKVAL(JS_TAG_FLOAT64, 0);
        break;
    case ROUND:
        if (t0 == T_INT) {
            b = jit_g(j, a0);
            v.reg = jit_galloc(j);
            e_mov(j, 0, v.reg, b);
            break;
        }
        b = jit_x(j, a0);
        r = jit_xalloc(j);
        e_round(j, r, b, fn == ceil);
        if (j->depth) {
            v.type = T_F64;
            v.reg = r;
            h = JS_MKVAL(JS_TAG_FLOAT64, 0);
            break;
        }
        /* an int but for -0 and numbers that are too large */
        v.reg = jit_galloc(j);
        e_cvt_d2i(j, v.reg, r);
        e_cvt_i2d(j, 0, 0, v.reg);
        e_ucomi(j, 0, r);
        jit_jcc(j, CC_NE, jit_fail(j));
        jit_jcc(j, CC_P, jit_fail(j));
        e_test_neg0(j, r, v.reg);
        jit_jcc(j, CC_E, jit_fail(j));
        break;
    case ABS:
        if (t0 == T_F64) {
            b = jit_x(j, a0);
            v.type = T_F64;
            v.reg = jit_xalloc(j);
            e_fabs(j, v.reg, b);
            h = JS_MKVAL(JS_TAG_FLOAT64, 0);
            break;
        }
        b = jit_g(j, a0);
        v.reg = jit_galloc(j);
        e_mov(j, 0, v.reg, b);
        e_neg(j, v.reg);
        jit_jcc(j, CC_O, jit_fail(j));
        e_cmov(j, CC_S, v.reg, b);
        break;
    case MATH1: case MATH2:
        r = jit_x(j, a0);
        b = k == MATH2 ? jit_x(j, a0 + 1) : -1;
        v.type = T_F64;
        v.reg = jit_math(j, k == MATH2 ? leaf : (const void *)jl_math1, r, b, (uintptr_t)fn);
        h = JS_MKVAL(JS_TAG_FLOAT64, 0);
        break;
    case MINMAX:
        g = jit_g(j, a0);
        b = jit_g(j, a0 + 1);
        v.reg = jit_galloc(j);
        e_mov(j, 0, v.reg, g);
        e_alu(j, 0, X_CMP, v.reg, b);
        e_cmov(j, magic ? CC_L : CC_G, v.reg, b);
        break;
    }
    jit_unneeded(j, fi, p);
    /* the array has the reference of what is pushed */
    for (i = k == PUSH; i < argc; i++)
        jit_consume(j, a0 + i);
    jit_consume(j, fi - 1);
    if (!drop)
        jit_assign(j, fi - 1, v, &h);
    else if (v.type >= T_OBJ && !(v.flags & JF_OWED)) {
        jit_settle(j);
        jit_decref(j, v.reg, jt_tag[v.type], -1);
    }
    return TRUE;
}

#include "regvm-jit-inline.h"

/* f.call(t, ...), call is in slot fi: a call of f with its window one slot higher. FALSE when it is
   not such a call of a function that can be called from here: nothing is done then. */
static BOOL jit_call_call(Jit *j, uint32_t end, int w, int argc, BOOL drop, JSObject *p)
{
    int fi = w + j->base, c, n = argc - 1, ret;
    const JSValue *h = jhint(j, fi - 1);
    JSObject *q;
    RVFunc *rf;
    JFunc *f;

    if (p->rv_fast != RV_FAST_CALL || argc < 1 || !h || JS_VALUE_GET_TAG(*h) != JS_TAG_OBJECT ||
        j->depth >= 2 || j->f->objects >= JIT_OBJECTS)
        return FALSE;
    q = JS_VALUE_GET_OBJ(*h);
    if (q->class_id != JS_CLASS_BYTECODE_FUNCTION || !(rf = jit_rf(j, q)) || jit_shift(rf, n) ||
        jit_need(j, fi - 1) != T_OBJ)
        return FALSE;
    jit_same(j, fi, p);
    jit_same(j, fi - 1, q);
    for (; n > rf->arg_count; n--)
        jit_consume(j, fi + 1 + n);
    f = jit_inlined(j, end, fi + 1, rf, drop ? -1 : fi - 1, n, FALSE);
    if (f) {
        if (jit_inline_room(j, f)) {
            c = jit_cold(j, C_CALL);
            j->cold[c].end = end;
            j->cold[c].w = (w & 0xff) | (n + 1) << 8 | 1 << 16 | drop << 17;
            j->cold[c].d = fi - 1;
            j->cold[c].argc = -1;
            jit_inline_check(j, fi + 1, c);
        }
        jit_unneeded(j, fi, p);
        jit_unneeded(j, fi - 1, q);
        jit_push(j, f, n, q, TRUE, fi + 1, FALSE);
        return TRUE;
    }
    jit_flush_below(j, fi - 1, fi - 1, fi);
    c = jit_cold(j, C_CALL);
    j->cold[c].end = end;
    j->cold[c].w = (w & 0xff) | (n + 1) << 8 | 1 << 16 | drop << 17;
    j->cold[c].d = fi - 1;
    jit_room(j, fi + 1, 0, rf, c);
    ret = jit_return_point(j, end, fi - 1, fi - 1, drop);
    j->cold[c].argc = ret;
    jit_unneeded(j, fi, p);
    jit_unneeded(j, fi - 1, q);
    jit_callee(j, end, fi + 1, n, rf, q, TRUE, fi + 1, -1, 0, drop ? RV_DST_DROP : w - 1, ret);
    return TRUE;
}

#include "regvm-jit-hosted.h"

/* whether there is a value to go by for each argument of a call and for its object */
static BOOL jit_args_known(Jit *j, int fi, int argc, int this)
{
    int i;
    for (i = this ? -1 : 1; i <= argc; i++) {
        if (i && !jhint(j, fi + i))
            return FALSE;
    }
    return TRUE;
}
#include "regvm-jit-mapcall.h"
#include "regvm-jit-strcall.h"
#include "regvm-jit-numcall.h"
#include "regvm-jit-objcall.h"

/* The next n times this code goes on as it is. Then the instruction is compiled again: as another way
   of it, or as if for the first time. */
static void jit_times(Jit *j, int n, BOOL fail)
{
    int32_t *left = jit_alloc(j, sizeof(*left)), disp;
    int c;
    *left = n;
    c = e_at(j, left, &disp);
    e_decm(j, c, disp);
    c = fail ? jit_fail(j) : jit_later(j, j->pc);
    /* not to a version for pc, which can be this one */
    j->cold[c].mode = !fail;
    jit_jcc(j, CC_S, c);
}
/* how often the loop does the call of rf at this instruction before it is compiled */
static int jit_cool_here(Jit *j, RVFunc *rf)
{
    return j->depth || j->f->made[j->pc] >= JIT_COPIES ? 0 : jit_cool(rf);
}

#include "regvm-jit-anycall.h"
#include "regvm-jit-ccall.h"

/* this: 0 undefined, 1 the temp under the window, 2 the local t */
static int jit_call(Jit *j, uint32_t end, int w, int argc, int this, int t, BOOL drop)
{
    int fi = w + j->base, lo = fi - (this != 0), d = lo, ty, g = -1, c, ret;
    const JSValue *h;
    JSObject *p = NULL;
    RVFunc *rf = NULL;
    JSObject *via = NULL;
    JFunc *f;
    BOOL known;

    if (this == 2) {
        jit_copy(j, end, fi - 1, t + j->base);
        j->change++;
    }
    if (jit_vfunc(j, fi) >= 0)
        return jit_vcall(j, end, w, argc, this, drop);
    ty = jit_need(j, fi);
    h = jhint(j, fi);
    if (ty < 0 || !h)
        return J_LATER;
    if (ty == T_OBJ && j->depth < 3) {
        p = JS_VALUE_GET_OBJ(*h);
        if (this && p->class_id == JS_CLASS_C_FUNCTION && jit_hosted_kind(p, argc) >= 0 && jit_vwindow(j, w, argc)) {
            /* jit_vprep left this to here */
            jit_no_facts(j);
            jit_low_end(j);
            c = jit_vfunc(j, fi + 1) >= 0 ? jit_hosted(j, end, w, argc, this, drop, p) : FALSE;
            if (c)
                return c < 0 ? c : c - 1;
            for (c = -1; c <= argc; c++)
                jit_vreal(j, fi + c);
            return J_LATER;
        }
        if (p->class_id == JS_CLASS_BYTECODE_FUNCTION)
            rf = jit_rf(j, p);
        else if (p->class_id == JS_CLASS_C_FUNCTION && !jit_args_known(j, fi, argc, this))
            return J_LATER;
        else
            jit_no_facts(j);
        if (rf)
            ;
        else if (p->class_id == JS_CLASS_C_FUNCTION && jit_builtin(j, end, w, argc, this, drop, p))
            return end;
        else if (this && jit_call_call(j, end, w, argc, drop, p))
            return 0;
    }
    jit_low_end(j);
    if (!rf)
        jit_no_facts(j);
    if (p && !rf) {
        c = jit_obj_call(j, end, w, argc, this, drop, p);
        if (c)
            return c;
    }
    if (p && p->class_id == JS_CLASS_C_FUNCTION) {
        c = jit_map_call(j, end, w, argc, this, drop, p);
        if (!c)
            c = jit_str_call(j, end, w, argc, this, drop, p);
        if (!c)
            c = jit_num_call(j, end, w, argc, this, drop, p);
        if (c)
            return c;
        c = jit_hosted(j, end, w, argc, this, drop, p);
        if (c)
            return c < 0 ? c : c - 1;
        if (jit_c_call(j, end, w, argc, this != 0, drop, p))
            return end;
    }
    if (p && p->class_id == JS_CLASS_BOUND_FUNCTION && ty == T_OBJ && jit_c_call(j, end, w, argc, this != 0, drop, p))
        return end;
    if (rf && jit_cool_here(j, rf)) {
        jit_times(j, jit_cool_here(j, rf), FALSE);
        j->f->made[end] = JIT_COPIES;
        rf = NULL;
    }
    if (!rf) {
        if (!p || p->class_id == JS_CLASS_BYTECODE_FUNCTION)
            WHY("call");
        if (p && p->rv_fast == RV_FAST_CALL && this && argc && j->depth < 2 && j->f->objects < JIT_OBJECTS &&
            !j->f->rf->hosted) {
            h = jhint(j, fi - 1);
            if (h && JS_VALUE_GET_TAG(*h) == JS_TAG_OBJECT &&
                JS_VALUE_GET_OBJ(*h)->class_id == JS_CLASS_BYTECODE_FUNCTION) {
                jit_same(j, fi, p);
                via = p;
            }
        }
        jit_flush(j);
        jit_noregs(j);
        ret = jit_return_point(j, end, lo, d, drop);
        if ((ty == T_OBJ || ty == T_UNK) && !j->f->rf->hosted && (!p || p->class_id == JS_CLASS_BYTECODE_FUNCTION))
            jit_any_call(j, end, fi, argc, this != 0, drop ? RV_DST_DROP : SLOT(d), ret, NULL);
        else if (via)
            jit_any_call(j, end, fi, argc, TRUE, drop ? RV_DST_DROP : SLOT(d), ret, via);
        jit_callout(j, jh_call, end, (w & 0xff) | argc << 8 | (this != 0) << 16 | drop << 17, ret,
                    -1);
        jit_window_gone(j, lo);
        return end;
    }
    /* a callback is often a new closure each time */
    known = j->depth < 2 && j->f->objects < JIT_OBJECTS && !j->f->rf->hosted;
    if (known) {
        jit_same(j, fi, p);
    } else {
        g = jit_g(j, fi);
        /* A function of regvm-jit-hosted.h calls nothing but its callback, which was checked before it.
           In an inlined callback j->f is the callback, whose own calls are checked. */
        if (!j->f->rf->hosted) {
            e_ptr(j, JR_X, rf->b);
            e_cmpm(j, 1, JR_X, g, offsetof(JSObject, u.func.function_bytecode));
            jit_jcc(j, CC_NE, jit_fail(j));
        }
    }
    for (; argc > rf->arg_count && !rf->args; argc--)
        jit_consume(j, fi + argc);
    f = jit_inlined(j, end, fi, rf, drop ? -1 : d, argc, FALSE);
    if (f) {
        if (jit_inline_room(j, f)) {
            c = jit_cold(j, C_CALL);
            j->cold[c].end = end;
            j->cold[c].w = (w & 0xff) | argc << 8 | (this != 0) << 16 | drop << 17;
            j->cold[c].d = lo;
            j->cold[c].argc = -1;
            jit_inline_check(j, fi, c);
        }
        jit_push(j, f, argc, p, known, this ? fi - 1 : -1, FALSE);
        return 0;
    }
    jit_no_facts(j);
    if (jit_shift(rf, argc))
        jit_flush(j);
    else
        jit_flush_below(j, lo, known ? fi : 0, known ? fi : -1);
    c = jit_cold(j, C_CALL);
    j->cold[c].end = end;
    j->cold[c].w = (w & 0xff) | argc << 8 | (this != 0) << 16 | drop << 17;
    j->cold[c].d = lo;
    j->cold[c].mode = 0;
    jit_room(j, fi, jit_shift(rf, argc), rf, c);
    ret = jit_return_point(j, end, lo, d, drop);
    j->cold[c].argc = ret;
    if (known && !jit_shift(rf, argc))
        jit_unneeded(j, fi, p);
    jit_callee(j, end, fi, argc, rf, p, known, this ? fi - 1 : -1, -1, 0,
               drop ? RV_DST_DROP : SLOT(d), ret);
    return 0;
}

/* a new array without elements, or NULL */
static JSObject *jl_array(uint64_t unused, uint64_t unused2, JSContext *ctx)
{
    return jit_fault() ? NULL : js_array_with_room(ctx, 0, 0);
}
/* one with room for as many as a has, for map */
static JSObject *jl_array_like(const JSObject *a, uint64_t unused, JSContext *ctx)
{
    return jit_fault() ? NULL : js_array_with_room(ctx, 0, min_uint32(a->u.array.count, 1024));
}

/* a new array with n elements, 1 to 32, whose values are not there yet, or NULL */
static JSObject *jl_array_of(int64_t n, uint64_t unused, JSContext *ctx)
{
    return jit_fault() ? NULL : js_small_array(ctx, n);
}

/* a new object of the shape sh with room for size properties, or NULL */
static JSObject *jl_new(JSShape *sh, uint64_t unused, JSContext *ctx, uint32_t size)
{
    JSValue v;
    BOOL old = ctx->rt->in_out_of_memory;
    if (jit_fault())
        return NULL;
    js_dup_shape(sh);
    /* no exception here */
    ctx->rt->in_out_of_memory = TRUE;
    if (offsetof(JSObject, u) + sizeof(JSProperty) * (size_t)size <= JS_OBJ_INLINE_MAX_SIZE)
        v = js_new_object_room(ctx, sh, size);
    else
        v = JS_NewObjectFromShape(ctx, sh, JS_CLASS_OBJECT, NULL);
    ctx->rt->in_out_of_memory = old;
    if (JS_IsException(v))
        return NULL;
    return JS_VALUE_GET_OBJ(v);
}

/* a closure that the machine code makes */
typedef struct JClosure {
    RVFunc *rf;
    JSValue f;
    JSShape *sh;  /* the one with length and name, or NULL: js_closure makes it */
    size_t size;
    JSValue name;
    JSObject o;   /* how it starts */
    uint32_t used, made; /* how often code is for it when it is not made, and makes it after all */
} JClosure;
#define JIT_CLOSURE_VARS 16

#include "regvm-jit-alloc.h"

/* the shape without keys for the objects with the prototype proto, with room for the keys that
   the ones so far have */
static JSShape *jit_root_shape(Jit *j, JSObject *proto)
{
    JSRuntime *rt = j->rt;
    JSShape *sh, *root = find_hashed_shape_proto(rt, proto);
    int i, n = 2, bits = 2;
    for (i = 0; i < rt->shape_hash_size; i++) {
        for (sh = rt->shape_hash[i]; sh; sh = sh->shape_hash_next) {
            if (sh->proto == proto && sh->prop_count > n && sh->prop_count <= 24)
                n = sh->prop_count;
        }
    }
    if (!root || root->prop_size < n) {
        while ((1 << bits) < n)
            bits++;
        root = js_new_shape2(j->ctx, proto, 1 << bits, n);
        if (!root) {
            jit_give_up(j);
            return proto->shape;
        }
        jit_shape_id(j, root);
        js_free_shape(rt, root);
    }
    jit_shape_id(j, root);
    return root;
}

static const JSValue *jit_proto_value(JSObject *p)
{
    JSProperty *pr;
    return find_own_property(&pr, p, JS_ATOM_prototype) ? &pr->u.value : NULL;
}

/* whether an object with the prototype proto has got a key */
static BOOL jit_proto_used(JSRuntime *rt, JSObject *proto)
{
    JSShape *sh;
    int i;
    for (i = 0; i < rt->shape_hash_size; i++) {
        for (sh = rt->shape_hash[i]; sh; sh = sh->shape_hash_next) {
            if (sh->proto == proto && sh->prop_count > 0)
                return TRUE;
        }
    }
    return FALSE;
}

#include "regvm-jit-class.h"
#include "regvm-jit-virtual.h"
#include "regvm-jit-vfunc.h"

static int jit_new(Jit *j, uint32_t end, int w, int argc)
{
    int fi = w + j->base, ret, c, t, obj = -1;
    const JSValue *h, *h1;
    JSObject *p, *proto;
    JSShape *sh;
    RVFunc *rf;
    JFunc *f;

    t = jit_need(j, fi);
    c = jit_need(j, fi + 1);
    h = jhint(j, fi);
    h1 = jhint(j, fi + 1);
    if (t < 0 || c < 0 || !h || !h1)
        return J_LATER;
    if (t != T_OBJ || c != T_OBJ || JS_VALUE_GET_OBJ(*h) != JS_VALUE_GET_OBJ(*h1) ||
        JS_VALUE_GET_OBJ(*h)->class_id != JS_CLASS_BYTECODE_FUNCTION ||
        JS_VALUE_GET_OBJ(*h)->u.func.function_bytecode->is_derived_class_constructor)
        jit_no_facts(j);
    if (t == T_OBJ && c == T_OBJ && (ret = jit_new_class(j, end, w, argc, -1, NULL)) != J_NOT)
        return ret;
    if (t != T_OBJ || c != T_OBJ || j->depth >= 2 || j->f->objects >= JIT_OBJECTS)
        goto slow;
    p = JS_VALUE_GET_OBJ(*h);
    if (p == JS_VALUE_GET_OBJ(*h1) && p->class_id == JS_CLASS_C_FUNCTION && !argc &&
        p->u.cfunc.c_function.generic == js_array_constructor && p->u.cfunc.realm == j->ctx) {
        jit_same(j, fi, p);
        if (jroot(j, fi) != jroot(j, fi + 1))
            jit_same(j, fi + 1, p);
        j->pin = j->xpin = 0;
        /* it can start a collection, which frees */
        jit_settle(j);
        obj = jit_galloc(j);
        jit_new_array(j, 0, obj, NULL);
        jit_no_memory(j, obj);
        jit_unneeded(j, fi + 1, p);
        jit_unneeded(j, fi, p);
        jit_assign(j, fi, (JV){ .type = T_OBJ, .kind = K_REG, .reg = obj, .flags = JF_ARR,
                                .x = jit_shape_id(j, j->ctx->array_shape) }, NULL);
        return end + 2;
    }
    if (p != JS_VALUE_GET_OBJ(*h1) || p->class_id != JS_CLASS_BYTECODE_FUNCTION ||
        !p->is_constructor || p->u.func.function_bytecode->is_derived_class_constructor)
        goto slow;
    rf = jit_rf(j, p);
    /* the cold way reads the count of the arguments in the instruction: no extra ones */
    if (!rf || (rf->nt && jit_shift(rf, argc)) || (argc > rf->arg_count && !rf->args))
        goto slow;
    {
        JSProperty *pr;
        JSShapeProperty *prs = find_own_property(&pr, p, JS_ATOM_prototype);
        if (!prs || (prs->flags & JS_PROP_TMASK) || JS_VALUE_GET_TAG(pr->u.value) != JS_TAG_OBJECT)
            goto slow;
    }
    if (jit_cool_here(j, rf)) {
        jit_times(j, jit_cool_here(j, rf), FALSE);
        goto slow;
    }
    /* how many keys its objects get is not known yet: the first two are made in the slow way */
    if (!j->depth && !jit_proto_used(j->rt, JS_VALUE_GET_OBJ(*jit_proto_value(p)))) {
        jit_times(j, 2, TRUE);
        goto slow;
    }
    jit_same(j, fi, p);
    if (jroot(j, fi) != jroot(j, fi + 1))
        jit_same(j, fi + 1, p);
    proto = jit_ctor_proto(j, p);
    sh = jit_root_shape(j, proto);
    f = jit_inlined(j, end, fi + 1, rf, fi + 1, argc, FALSE);
    if (f) {
        if (jit_inline_room(j, f)) {
            c = jit_cold(j, C_CALL);
            j->cold[c].end = end;
            j->cold[c].w = w;
            j->cold[c].d = fi;
            j->cold[c].mode = 1;
            j->cold[c].argc = -1;
            jit_inline_check(j, fi + 1, c);
        }
        j->pin = j->xpin = 0;
        c = jit_vnew_plain(j, sh, sh);
        if (c < 0) {
            /* a new object can start a collection, which frees */
            jit_settle(j);
            obj = jit_galloc(j);
            jit_object(j, sh, sh->prop_size, obj, NULL);
        }
        jit_unneeded(j, fi, p);
        jit_ctor_this(j, fi, obj, sh, c);
        jit_push(j, f, argc, p, TRUE, -1, rf->nt);
        /* the slot fi keeps the object as long as the function runs */
        t = f->lo + 1 + rf->arg_count;
        j->v[t] = (JV){ .kind = K_ALIAS, .x = fi };
        return 0;
    }
    jit_no_facts(j);
    if (jit_shift(rf, argc))
        jit_flush(j);
    else
        jit_flush_below(j, fi, fi, fi + 1);
    c = jit_cold(j, C_CALL);
    j->cold[c].end = end;
    j->cold[c].w = w;
    j->cold[c].d = fi;
    j->cold[c].mode = 1;
    jit_room(j, fi + 1, jit_shift(rf, argc), rf, c);
    j->pin = j->xpin = 0;
    obj = jit_galloc(j);
    jit_object(j, sh, sh->prop_size, obj, NULL);
    e_store(j, 1, obj, JR_F, HOME(fi));
    e_stim(j, 1, JR_F, -1, HOME(fi) + 8, JS_TAG_OBJECT);
    jit_unneeded(j, fi, p);
    if (!jit_shift(rf, argc))
        jit_unneeded(j, fi + 1, p);
    j->v[fi].type = T_OBJ;
    ret = jit_return_point(j, end, fi + 1, fi + 1, FALSE);
    j->cold[c].argc = ret;
    jit_callee1(j, end, fi + 1, argc, rf, p, TRUE, -1, obj, jit_low(sh), SLOT(fi + 1), ret,
                &(JTarget){ .q = p });
    return 0;
 slow:
    jit_flush(j);
    jit_noregs(j);
    jit_drop(j, fi); /* an object, or undefined for a constructor of a derived class */
    ret = jit_return_point(j, end, fi + 1, fi + 1, FALSE);
    jit_callout(j, jh_new, end, 0, ret, -1);
    jit_window_gone(j, fi);
    return end + 2;
}

/* the number of arguments of the frame, checked once. -1: not known. */
static int jit_argc(Jit *j)
{
    JV *v = &j->v[j->base];
    /* an inlined function has no header, and the call says it */
    if (j->f->up)
        return j->f->argc;
    if (!(v->flags & JF_FUN)) {
        if (!j->frame || j->depth >= 2)
            return -1;
        v->x = ((RVHeader *)j->frame)->argc;
        v->flags = JF_FUN;
        e_alumi(j, 0, X_CMP, JR_F, -1, offsetof(RVHeader, argc), v->x);
        /* the version that fails does not know it */
        v->flags = 0;
        jit_jcc(j, CC_NE, jit_fail(j));
        v->flags = JF_FUN;
        j->change++;
    }
    return v->x;
}

/* the length of the arguments object, or of the rest array, that is made when a read needs it */
static int jit_lazy_len(Jit *j)
{
    int n = jit_argc(j);
    return n < 0 ? n : max_int(n - j->f->rf->lazy_first, 0);
}
/* the slot of argument k of this frame, which has argc of them. It is below 0 when the argument is only in the
   frame, at SLOT() of that. */
static int jit_arg_at(Jit *j, int k, int argc) { return k < j->f->rf->arg_count ? j->lo + 1 + k : j->lo - argc + k; }
static int jit_arg_type(Jit *j, int k, int argc)
{
    int at = jit_arg_at(j, k, argc);
    return at < 0 ? jit_extra_type(j, k - j->f->rf->arg_count) : j->v[jroot(j, at)].type;
}
static BOOL jit_restget(Jit *j, int d, int ki, JOp *key, int k, int n, BOOL *later);

/* arguments[key] of a function whose arguments object is not made: the parameters are locals, and the
   arguments after them are in front of the frame. FALSE: nothing is done. *later as J_LATER. */
static BOOL jit_argget(Jit *j, int d, int a, int ki, BOOL *later)
{
    RVFunc *rf = j->f->rf;
    JOp key = jop(j, ki - j->base);
    const JSValue *h;
    JSValue v;
    int i, n, first, g, t = jit_need(j, a);
    int32_t at;
    double k;
    *later = t < 0 || !jop_need(j, &key);
    if (*later || t != T_UNDEF || key.t != T_INT)
        return FALSE;
    *later = !jnum(jop_hint(j, &key), &k);
    if (*later || (n = jit_argc(j)) < 0 || k < 0 || n > 64)
        return FALSE;
    if (rf->lazy_rest)
        return jit_restget(j, d, ki, &key, (int)k, n, later);
    if (k >= n)
        return FALSE;
    /* where it is in Jit.v, when it is there */
    i = jit_arg_at(j, (int)k, n);
    if (i >= 0 && jop_imm(j, &key, &at)) {
        *later = jit_copy(j, 0, d, i) < 0;
        if (!*later && ki != d)
            jit_gone(j, ki);
        return !*later;
    }
    if (i >= 0) {
        /* not from the frame: what is there can be an old value */
        if (!(h = jhint(j, i))) {
            *later = TRUE;
            return FALSE;
        }
        v = *h;
    } else {
        if (!j->frame) {
            *later = TRUE;
            return FALSE;
        }
        v = rv_arg_at(j->frame, rf, ((RVHeader *)j->frame)->argc, (int)k);
    }
    g = -1;
    if (!jop_imm(j, &key, &at)) {
        g = jop_g(j, &key);
        at = -1;
    }
    if (k < rf->arg_count) {
        n = min_int(n, rf->arg_count);
        for (i = 0; i < n; i++) {
            if (at < 0 || at == i) {
                jit_lend(j, j->lo + 1 + i);
                jit_store(j, j->lo + 1 + i);
            }
        }
        first = HOME(j->lo + 1);
    } else {
        for (i = max_int(0, j->lo - n + rf->arg_count); i < j->lo; i++) {
            jit_own_copy(j, i, TRUE);
            jit_store(j, i);
        }
        first = HOME(j->lo) - n * 16;
        if (at < 0 && rf->arg_count) {
            e_alui(j, 0, X_CMP, g, rf->arg_count);
            jit_jcc(j, CC_B, jit_fail(j));
        }
    }
    if (at < 0) {
        e_alui(j, 0, X_CMP, g, n);
        jit_jcc(j, CC_AE, jit_fail(j));
        e_index(j, JR_Y, g, 4);
    }
    jit_read(j, d, -1, ki, JR_F, at < 0 ? JR_Y : -1, first + (at < 0 ? 0 : at * 16),
             &v);
    return TRUE;
}

/* f.apply(t, arguments) where the callee gets the arguments in registers */
static void jit_apply(Jit *j, uint32_t end, int w, int a, BOOL drop, RVFunc *rf, JSObject *p,
                      JSObject *q, int n)
{
    RVFunc *me = j->f->rf;
    int fi = w + j->base, ti = 1 + rf->arg_count, i, c, ret, lend = jit_borrows(rf) ? LEND_ARGS : 0;
    uint32_t keep = 0, xkeep = 0, types = 0;
    JFrame f;
    JV v;

    j->pin = j->xpin = 0;
    jit_flush_below(j, fi - 1, fi - 1, fi);
    c = jit_cold(j, C_CALL);
    j->cold[c].end = end;
    j->cold[c].d = fi;
    j->cold[c].w = a;
    j->cold[c].mode = 2;
    jit_room(j, fi, 0, rf, c);
    ret = jit_return_point(j, end + 3, fi - 1, fi - 1, drop);
    j->cold[c].argc = ret;
    jit_unneeded(j, fi, p);
    jit_unneeded(j, fi - 1, q);

    jit_frame_init(&f, rf, n, drop ? RV_DST_DROP : w - 1);
    f.w = w;
    f.dst |= RV_DST_APPLY;
    f.v[0] = (JV){ .type = T_OBJ, .flags = JF_FUN | JF_LENT | JF_DIRTY };
    /* this first: its slot is the one of the first argument */
    f.hinted[ti] = jhint(j, fi + 1) != NULL;
    if (f.hinted[ti])
        f.hint[ti] = *jhint(j, fi + 1);
    j->pin = j->xpin = 0;
    v = jit_pass(j, fi + 1, lend, fi + ti);
    f.v[ti] = jit_passed(j, v, fi + ti, &keep, &xkeep);
    jit_drop(j, fi + 1);
    if (j->v[me->fofs + 1].flags & JF_FUN)
        types = j->v[me->fofs + 1].x;
    /* the last first: slot fi + 1 is free until the first one is there */
    for (i = (n < rf->arg_count ? n : rf->arg_count) - 1; i >= 0; i--) {
        int to = fi + 1 + i, m = me->lazy_first + i, k = m - me->arg_count, t, from;
        j->pin = keep;
        j->xpin = xkeep;
        if (k < 0) {
            f.hinted[1 + i] = jhint(j, 1 + m) != NULL;
            if (f.hinted[1 + i])
                f.hint[1 + i] = *jhint(j, 1 + m);
            j->v[fi + 1] = (JV){ .kind = K_ALIAS, .x = 1 + m };
            v = jit_pass(j, fi + 1, lend, to);
            f.v[1 + i] = jit_passed(j, v, to, &keep, &xkeep);
            jit_drop(j, fi + 1);
            continue;
        }
        /* below the frame, where nothing can change it while there is no object */
        from = -me->fofs - (me->lazy_first + n - me->arg_count) + k;
        t = k < 8 ? types >> k * 4 & 15 : T_UNK;
        v = (JV){ .type = t, .flags = T_IS_REF(t) && lend ? JF_LENT : 0 };
        if (t == T_UNK) {
            jit_moveups(j, from, SLOT(to));
            if (!lend) {
                uint8_t *at;
                e_alumi(j, 0, X_CMP, JR_F, -1, from * 16 + 8, 0);
                at = e_jcc8(j, CC_GE);
                e_load(j, 1, JR_X, JR_F, from * 16);
                jit_incref(j, JR_X);
                e_here8(j, at);
            }
        } else if (t == T_NULL || t == T_UNDEF) {
            v.kind = K_IMM;
            v.flags = JF_DIRTY;
        } else {
            v.kind = K_REG;
            v.flags |= JF_DIRTY;
            if (t == T_F64) {
                v.reg = jit_xalloc(j);
                e_movsd_load(j, v.reg, JR_F, -1, from * 16);
            } else {
                v.reg = jit_galloc(j);
                e_load(j, t >= T_OBJ, v.reg, JR_F, from * 16);
                if (t >= T_OBJ && !lend)
                    jit_incref(j, v.reg);
            }
        }
        f.v[1 + i] = jit_passed(j, v, to, &keep, &xkeep);
    }
    /* apply is under the window for the traces of the stack. A pin keeps it. */
    e_ptr(j, JR_X, p);
    e_store(j, 1, JR_X, JR_F, HOME(fi - 1));
    e_stim(j, 1, JR_F, -1, HOME(fi - 1) + 8, JS_TAG_OBJECT);
    j->v[fi - 1] = (JV){ .type = T_OBJ, .flags = JF_LENT };
    jit_enter(j, end + 3, rf, q, TRUE, &f, ret);
}

/* f.apply(t, arguments) in an inlined function, whose arguments are all in Jit.v: as a method call with
   copies of them. Both functions are checked. */
static int jit_callma_in(Jit *j, uint32_t end, int w, int a, BOOL drop, RVFunc *rf, JSObject *p, JSObject *q,
                         int n)
{
    int fi = w + j->base, i, c, ret, first = j->f->rf->lazy_first, argc = jit_argc(j);
    JFunc *f;
    if (!rf->args)
        n = min_int(n, rf->arg_count);
    if (fi + 2 + n >= JIT_SLOTS) {
        jit_give_up(j);
        return J_END;
    }
    f = jit_inlined(j, end + 3, fi, rf, drop ? -1 : fi - 1, n, TRUE);
    if (!f)
        jit_flush_below(j, fi - 1, fi - 1, fi);
    c = jit_cold(j, C_CALL);
    j->cold[c].end = end;
    j->cold[c].d = fi;
    j->cold[c].w = a;
    j->cold[c].mode = 2;
    if (f && jit_inline_room(j, f))
        jit_inline_check(j, fi, c);
    if (!f)
        jit_room(j, fi, jit_shift(rf, n), rf, c);
    ret = jit_return_point(j, end + 3, fi - 1, fi - 1, drop);
    j->cold[c].argc = ret;

    jit_unneeded(j, fi - 1, q);
    jit_unneeded(j, fi, p);
    for (i = fi + 2; i < j->total; i++)
        jit_drop(j, i);
    jit_shift_slot(j, fi - 1, fi + 1);
    /* what is above the slots of the function can be from another compilation */
    while (j->total < fi + 1 + n)
        j->v[j->total++] = (JV){ 0 };
    j->v[fi] = (JV){ .type = T_OBJ, .flags = JF_FUN | JF_DIRTY | JF_OWED, .x = jit_low(q) };
    for (i = 0; i < n; i++) {
        int s = jroot(j, jit_arg_at(j, first + i, argc));
        j->v[fi + 1 + i] = (JV){ .kind = K_ALIAS, .x = s };
        j->hinted[fi + 1 + i] = 0;
    }
    j->change++;
    if (f) {
        jit_push(j, f, n, q, TRUE, fi - 1, FALSE);
        j->v[fi - 1] = (JV){ .type = T_OBJ, .flags = JF_FUN | JF_LENT | JF_DIRTY, .x = jit_low(p) };
        return 0;
    }
    if (jit_shift(rf, n))
        jit_flush(j);
    j->parked = p;
    j->parked_at = fi - 1;
    jit_callee(j, end + 3, fi, n, rf, q, TRUE, fi - 1, -1, 0, drop ? RV_DST_DROP : w - 1, ret);
    return 0;
}

/* f.apply(t, arguments), and the CALLM after it: w and a of the instruction */
static int jit_callma(Jit *j, uint32_t end, int w, int a, BOOL drop)
{
    int fi = w + j->base, ret, n, i, c, up, ti, pi = a + j->base;
    const JSValue *ha, *hf;
    JSObject *p, *q;
    RVFunc *rf, *me = j->f->rf;
    JFrame f;

    /* apply, the function, this, and the arguments of this frame that no object holds yet */
    i = jit_need(j, fi);
    n = jit_need(j, fi - 1);
    c = jit_need(j, pi);
    if (i < 0 || n < 0 || c < 0)
        return J_LATER;
    ha = jhint(j, fi);
    hf = jhint(j, fi - 1);
    if (i != T_OBJ || n != T_OBJ || c != T_UNDEF || j->depth >= 2 || j->f->objects >= JIT_OBJECTS)
        goto slow;
    if (!ha || !hf)
        return J_LATER;
    p = JS_VALUE_GET_OBJ(*ha);
    q = JS_VALUE_GET_OBJ(*hf);
    if (p->class_id != JS_CLASS_C_FUNCTION || p->u.cfunc.cproto != JS_CFUNC_generic_magic ||
        p->u.cfunc.c_function.generic_magic != js_function_apply || p->u.cfunc.magic != 0 ||
        p->u.cfunc.realm != j->ctx || q->class_id != JS_CLASS_BYTECODE_FUNCTION ||
        !(rf = jit_rf(j, q)) || (n = jit_lazy_len(j)) < 0 || n > 16)
        goto slow;
    jit_same(j, fi, p);
    jit_same(j, fi - 1, q);
    if (j->f->up)
        return jit_callma_in(j, end, w, a, drop, rf, p, q, n);
    up = jit_shift(rf, n);
    if (!up && fi <= 64) {
        jit_apply(j, end, w, a, drop, rf, p, q, n);
        return 0;
    }
    jit_flush(j);
    ti = 1 + rf->arg_count;
    c = jit_cold(j, C_CALL);
    j->cold[c].end = end;
    j->cold[c].d = fi;
    j->cold[c].w = a;
    j->cold[c].mode = 2;
    jit_room(j, fi, up, rf, c);
    ret = jit_return_point(j, end + 3, fi - 1, fi - 1, drop);
    j->cold[c].argc = ret;

    jit_frame_init(&f, rf, n, drop ? RV_DST_DROP : w - 1);
    f.w = w + up;
    f.dst |= RV_DST_APPLY | (up ? RV_DST_EXTRA : 0);
    f.parked = p;
    f.v[ti] = j->v[fi + 1];
    f.hint[ti] = j->hint[fi + 1];
    f.hinted[ti] = j->hinted[fi + 1];
    jit_moveups(j, w + 1, f.w + ti);
    /* the function goes into the window, apply under it */
    jit_moveups(j, w, w - 1);
    for (i = 0; i <= (up != 0); i++) {
        int to = (i ? w + rf->arg_count : f.w) * 16;
        e_ptr(j, JR_X, q);
        e_store(j, 1, JR_X, JR_F, to);
        e_stim(j, 1, JR_F, -1, to + 8, JS_TAG_OBJECT);
        if (i)
            e_incm(j, JR_X, -4);
    }
    for (i = 0; i < n; i++) {
        int m = me->lazy_first + i;
        BOOL in = i < rf->arg_count, mine = m < me->arg_count;
        int from = mine ? 1 + m : -1, to = in ? f.w + 1 + i : w + 1 + i, t = T_UNK;
        if (!in && !up)
            break;
        if (mine) {
            t = j->v[from].type;
            jit_moveups(j, SLOT(from), to);
        } else {
            jit_moveups(j, -me->fofs - (me->lazy_first + n - me->arg_count) + (m - me->arg_count), to);
        }
        if (t == T_UNK || T_IS_REF(t)) {
            uint8_t *at = NULL;
            if (t == T_UNK) {
                e_alumi(j, 0, X_CMP, JR_F, -1, to * 16 + 8, 0);
                at = e_jcc8(j, CC_GE);
            }
            e_load(j, 1, JR_X, JR_F, to * 16);
            e_incm(j, JR_X, -4);
            if (at)
                e_here8(j, at);
        }
        if (in) {
            f.v[1 + i] = (JV){ .type = t };
            if (mine) {
                f.v[1 + i].flags = j->v[from].flags & JF_ARR;
                f.hint[1 + i] = j->hint[from];
                f.hinted[1 + i] = j->hinted[from];
            }
        }
    }
    jit_enter(j, end + 3, rf, q, TRUE, &f, ret);
    return 0;
 slow:
    jit_flush(j);
    jit_noregs(j);
    ret = jit_return_point(j, end + 3, fi - 1, fi - 1, drop);
    jit_callout(j, jh_callma, end + 3, 0, ret, fi - 1);
    jit_drop(j, fi + 2);
    jit_drop(j, a + j->base);
    jit_forget(j);
    return end;
}

/* the extra arguments below the frame of a function that reads its arguments */
static void jl_extra(JSValue *F, uint64_t unused, JSContext *ctx)
{
    RVHeader *h = (RVHeader *)F;
    if (h->dst & RV_DST_EXTRA) {
        /* the loop must not do it again when the frame returns to it */
        h->dst &= ~RV_DST_EXTRA;
        rv_free_extra(ctx, F);
    }
}

#include "regvm-jit-args.h"

/* ---- captured locals ---- */

/* These take the frame, whose header is not written. Its slot 0 and its locals are. */
static void jl_clinit(JSValue *F, uint64_t rf, JSContext *ctx)
{
    ((RVHeader *)F)->rf = (RVFunc *)(uintptr_t)rf;
    rv_clinit(F);
}
/* -ret: the slot whose value the function returns, 0 when it is none */
static void jl_close(JSValue *F, uint64_t rf, JSContext *ctx, int ret)
{
    close_frame_var_refs(ctx->rt, ((RVFunc *)(uintptr_t)rf)->b, RV_SF(F), ret ? F - ret : NULL);
}
static int jit_window_op(Jit *j, uint32_t end, const uint8_t *ip, int op, int lo, int d);
/* the closure state of the frame of f, which is j->f or has it in its code */
static void jit_frame_real(Jit *j, JFunc *f)
{
    uint32_t pin = j->pin, xpin = j->xpin;
    int i, base = f->lo + f->rf->fofs, r = JR_F;
    BOOL made = jit_vof(j, f->lo) < 0;
    if (!jit_lazy(j, f))
        return;
    j->v[jit_lazy_slot(f)] = (JV){ 0 };
    j->change++;
    if (made) {
        if (j->v[f->lo].kind == K_ALIAS)
            jit_lend(j, f->lo);
        jit_store(j, f->lo);
    }
    if (f != j->f) {
        r = jit_galloc(j);
        e_lea(j, 1, r, JR_F, (base - j->base) * 16);
    }
    jit_leaf(j, jl_clinit, r, -1, (uintptr_t)f->rf, -1);
    j->pin = pin;
    j->xpin = xpin;
    jit_vusers_real(j, f);
    if (!made) {
        /* the function of the frame can have something with a closure of this frame in it, so it is made only now */
        jit_vreal(j, f->lo);
        if (j->v[f->lo].kind == K_ALIAS)
            jit_lend(j, f->lo);
        jit_store(j, f->lo);
        i = (base - j->base + RV_HDR) * 16 + (int)offsetof(JSStackFrame, cur_func);
        e_load(j, 1, JR_X, JR_F, HOME(f->lo));
        e_store(j, 1, JR_X, JR_F, i);
        e_stim(j, 1, JR_F, -1, i + 8, JS_TAG_OBJECT);
    }
    /* what a closure can have has a reference of its own */
    for (i = f->lo + 1; i < base; i++) {
        if (j->v[i].kind == K_ALIAS)
            jit_own_copy(j, i, FALSE);
        jit_store(j, i);
        jit_unlend1(j, i);
        jit_settle1(j, i);
        j->pin = pin;
        j->xpin = xpin;
    }
    /* a closure can write to the locals from now on, also while a function that f has called runs */
    for (i = base; i < j->total && f != j->f; i++) {
        if (j->v[i].kind == K_ALIAS && (int)j->v[i].x >= f->lo && (int)j->v[i].x < base) {
            jit_own_copy(j, i, FALSE);
            j->pin = pin;
            j->xpin = xpin;
        }
    }
}
static void jit_frames_real(Jit *j)
{
    JFunc *f;
    for (f = j->f; f; f = f->up)
        jit_frame_real(j, f);
}

/* the captured variables of the new closure p of b. FALSE when there is no memory: p is free then. */
static force_inline BOOL jl_closure_refs(JSContext *ctx, JSObject *p, JSFunctionBytecode *b, JSVarRef **cur,
                                         JSStackFrame *sf)
{
#ifdef RV_CBV_CHECK
    return !JS_IsException(js_closure2(ctx, JS_MKPTR(JS_TAG_OBJECT, p), b, cur, sf, FALSE, NULL));
#else
    JSVarRef **refs = p->u.func.var_refs, *vr;
    JSValueCell *cell = js_value_cells(b, refs);
    int i;
    /* js_closure2 without the kinds of variables that jit_fclos does not take */
    for (i = 0; i < b->closure_var_count; i++) {
        const JSClosureVar *cv = &b->closure_var[i];
        int t = cv->closure_type;
        if (cv->by_value) {
            cell->value = JS_DupValue(ctx, t == JS_CLOSURE_LOCAL ? sf->var_buf[cv->var_idx] :
                                      t == JS_CLOSURE_ARG ? sf->arg_buf[cv->var_idx] :
                                      *cur[cv->var_idx]->pvalue);
            cell->ref_pvalue = &cell->value;
            vr = js_value_cell_ref(cell++);
        } else if (t == JS_CLOSURE_LOCAL || t == JS_CLOSURE_ARG) {
            vr = get_var_ref(ctx, sf, cv->var_idx, t == JS_CLOSURE_ARG);
            if (!vr)
                break;
        } else {
            vr = cur[cv->var_idx];
            js_rc(vr)->ref_count++;
        }
        refs[i] = vr;
    }
    if (i == b->closure_var_count)
        return TRUE;
    for (; i < b->closure_var_count; i++)
        refs[i] = NULL;
    for (; cell < js_value_cells(b, refs) + b->by_value_count; cell++)
        cell->value = JS_UNDEFINED;
    JS_FreeValue(ctx, JS_MKPTR(JS_TAG_OBJECT, p));
    return FALSE;
#endif
}
/* what js_closure makes, in a block of the front cache: NULL when there is none. A collection starts only
   in js_closure, as the heap does not grow here. */
static force_inline JSObject *jl_closure_near(const JClosure *q, JSContext *ctx, JSVarRef **cur, JSStackFrame *sf)
{
    JSRuntime *rt = ctx->rt;
    JSFunctionBytecode *b = JS_VALUE_GET_PTR(q->f);
    JSObject *p = q->sh ? js_front_take(&rt->malloc_ctx, q->size) : NULL;
    if (!p)
        return NULL;
    memcpy(p, &q->o, sizeof(*p));
    p->prop = JS_FUNC_INLINE_PROPS(p);
    p->prop[0].u.value = JS_NewInt32(ctx, b->defined_arg_count);
    p->prop[1].u.value = JS_DupValue(ctx, q->name);
    if (b->has_prototype) {
        p->prop[2].u.init.realm_and_id = (uintptr_t)JS_DupContext(ctx) | JS_AUTOINIT_ID_PROTOTYPE;
        p->prop[2].u.init.opaque = NULL;
    }
    js_func_rv(p) = b->rv;
    js_dup_shape(q->sh);
    js_rc(b)->ref_count++;
    js_rc(p)->ref_count = 1;
    add_gc_object(rt, &p->header, JS_GC_OBJ_TYPE_JS_OBJECT);
    if (b->closure_var_count) {
        p->u.func.var_refs = (JSVarRef **)(p->prop + q->sh->prop_size);
        if (!jl_closure_refs(ctx, p, b, cur, sf))
            return NULL;
    }
    return p;
}
static JSObject *jl_closure(JSValue *F, uint64_t c, JSContext *ctx)
{
    const JClosure *q = (const JClosure *)(uintptr_t)c;
    JSVarRef **cur = JS_VALUE_GET_OBJ(F[-q->rf->fofs])->u.func.var_refs;
    JSStackFrame *sf = q->rf->var_ref_count ? RV_SF(F) : NULL;
    JSObject *p;
    JSValue v;
    BOOL old = ctx->rt->in_out_of_memory;
    if (jit_fault())
        return NULL;
    /* no exception here */
    ctx->rt->in_out_of_memory = TRUE;
    p = jl_closure_near(q, ctx, cur, sf);
    if (!p) {
        v = js_closure(ctx, JS_DupValue(ctx, q->f), cur, sf, FALSE);
        p = JS_IsException(v) ? NULL : JS_VALUE_GET_OBJ(v);
    }
    ctx->rt->in_out_of_memory = old;
    return p;
}

/* the shape and the start of the closures of b */
static void jit_closure_shape(Jit *j, JClosure *q, JSFunctionBytecode *b)
{
    JSContext *ctx = j->ctx;
    JSShape *sh = ctx->func_shapes[0][1];
    JSAtom name = b->func_name == JS_ATOM_NULL ? JS_ATOM_empty_string : b->func_name;
    q->sh = NULL;
    if (b->func_kind != JS_FUNC_NORMAL || !sh || !sh->is_hashed || sh->prop_count != 2 ||
        sh->proto != JS_VALUE_GET_OBJ(ctx->class_proto[JS_CLASS_BYTECODE_FUNCTION]) ||
        __JS_AtomIsTaggedInt(name))
        return;
    if (b->has_prototype)
        sh = find_hashed_shape_prop(ctx->rt, sh, JS_ATOM_prototype, JS_PROP_WRITABLE | JS_PROP_AUTOINIT);
    if (!sh)
        return;
    jit_shape_id(j, sh);
    q->sh = sh;
    /* the string of the atom, which b has */
    q->name = JS_AtomToString(ctx, name);
    JS_FreeValue(ctx, q->name);
    q->size = sizeof(JSFuncObject) + sizeof(JSProperty) * (size_t)sh->prop_size +
        sizeof(JSVarRef *) * (size_t)b->closure_var_count + sizeof(JSValueCell) * (size_t)b->by_value_count;
    memset(&q->o, 0, sizeof(q->o));
    q->o.extensible = TRUE;
    q->o.is_constructor = b->has_prototype;
    q->o.class_id = JS_CLASS_BYTECODE_FUNCTION;
    q->o.shape = sh;
    q->o.u.func.function_bytecode = b;
}

static void jit_store_locals(Jit *j)
{
    int i;
    for (i = 0; i < j->base; i++) {
        if (i >= j->lo && j->v[i].kind == K_ALIAS)
            jit_lend(j, i);
        jit_store(j, i);
    }
}

static void jl_close_loc(JSValue *F, uint64_t k, JSContext *ctx)
{
    JSStackFrame *sf = RV_SF(F);
    close_var_ref(ctx->rt, sf, sf->var_refs[k]);
    sf->var_refs[k] = NULL;
}
/* CLOSE: the closures keep the value that the local has now, when one has it */
static int jit_close(Jit *j, uint32_t end, const uint8_t *ip)
{
    JSFunctionBytecode *b = j->f->rf->b;
    int k = b->vardefs[b->arg_count + get_u16(ip)].var_ref_idx, i;
    uint32_t skip;
    if (j->f->rf->vr_heap || b->func_kind != JS_FUNC_NORMAL || k >= j->f->rf->var_ref_count)
        return jit_rare(j, end, ip, RV_CLOSE, -1);
    if (jit_lazy(j, j->f)) {
        i = j->base + j->f->rf->xvars - j->f->rf->var_count + get_u16(ip);
        if (jit_vuser_below(j, j->total, -1, i, i + 1) < 0)
            return end;
        jit_frame_real(j, j->f);
    }
    jit_store_locals(j);
    e_alumi(j, 1, X_CMP, JR_F, -1, RV_HDR * 16 + sizeof(JSStackFrame) + k * sizeof(JSVarRef *), 0);
    skip = e_jcc(j, CC_E);
    jit_leaf(j, jl_close_loc, JR_F, -1, k, -1);
    e_patch(j, skip, j->p - j->buf);
    return end;
}

static uint32_t jit_fclos(Jit *j, uint32_t end, const uint8_t *ip)
{
    JSValue f = j->f->rf->cpool[get_u16(ip + 1)];
    JSFunctionBytecode *b = JS_VALUE_GET_PTR(f);
    JClosure *c;
    uint32_t slow[JIT_CLOSURE_VARS + 1], done = 0;
    int i, n = 0, obj, cur, d = (int8_t)ip[0] + j->base;
    BOOL near;
    for (i = 0; i < b->closure_var_count; i++) {
        int t = b->closure_var[i].closure_type;
        if (t != JS_CLOSURE_LOCAL && t != JS_CLOSURE_ARG && t != JS_CLOSURE_REF && t != JS_CLOSURE_GLOBAL_REF)
            return jit_window_op(j, end, ip, RV_FCLOS, j->total, d);
    }
    c = jit_closure_of(j, j->f->rf, f);
    i = jit_vfclos(j, end, c, d);
    if (i != J_NOT)
        return i;
    jit_frame_real(j, j->f);
    jit_store_locals(j);
    /* it can start a collection, which frees */
    jit_settle(j);
    obj = jit_galloc(j);
    cur = jit_galloc(j);
    near = jit_new_closure(j, c, obj, cur, slow, &n);
    if (near) {
        done = e_jmp(j);
        for (i = 0; i < n; i++)
            e_patch(j, slow[i], j->p - j->buf);
    }
    jit_leaf(j, jl_closure, JR_F, -1, (uintptr_t)c, obj);
    jit_no_memory(j, obj);
    if (near)
        e_patch(j, done, j->p - j->buf);
    jit_assign(j, d, (JV){ .type = T_OBJ, .kind = K_REG, .reg = obj }, NULL);
    return end;
}

/* kind: 0 a slot, 1 a slot that is not read again, 2 a constant, 3 undefined */
static int jit_ret(Jit *j, const uint8_t *ip, int kind, BOOL closes)
{
    JOp o = { .i = -1, .t = T_UNDEF };
    JTaken k;
    RVFunc *rf = j->f->rf;
    int i, moved = -1;
    jit_vescape(j, kind < 2 && (!j->f->up || j->f->res >= 0) ? (int8_t)ip[0] + j->base : -1);
    closes = closes && !jit_lazy(j, j->f);
    if (j->f->up)
        return jit_inline_ret(j, ip, kind, closes);
    if (kind < 2)
        o = jop(j, (int8_t)ip[0]);
    else if (kind == 2)
        o = jopk(j, ip[0]);
    if (kind < 3) {
        if (o.k)
            o.t = jt_of(*o.k);
        else if (!jop_need(j, &o))
            o.t = T_UNK;
    }
    if (j->nv > 1) {
        /* the value is made, and the other objects are gone */
        if (!o.k && o.i >= 0) {
            jit_vreal(j, o.i);
            if (j->v[o.i].kind == K_ALIAS && j->v[o.i].x >= JIT_SLOTS)
                jit_own_copy(j, o.i, FALSE);
        }
        for (i = 0; i < j->total; i++) {
            if (j->v[i].kind == K_VIRT || (j->v[i].kind == K_ALIAS && j->v[i].x >= JIT_SLOTS)) {
                jit_drop(j, i);
                j->v[i] = (JV){ .type = T_UNDEF, .kind = K_IMM };
            }
        }
        jit_vsweep(j);
    }
    if (closes) {
        /* it looks at the counts */
        jit_settle(j);
        jit_store_locals(j);
        i = !o.k && o.i >= 0 ? jroot(j, o.i) : 0;
        jit_leaf4(j, jl_close, JR_F, -1, (uintptr_t)rf, -1, IS_TEMP(i) ? 0 : -SLOT(i));
    }
    if (!o.k && o.i >= 0) {
        /* a local is gone after this: its reference goes to the caller */
        i = jroot(j, o.i);
        if (!IS_TEMP(i) && i >= j->lo && i != 0 && T_IS_REF(j->v[i].type) && !(j->v[i].flags & JF_HELD)) {
            moved = i;
            if (o.t == T_UNK) {
                k = (JTaken){ .t = T_UNK, .r = jit_galloc(j), .tag = jit_galloc(j) };
                e_load(j, 1, k.r, JR_F, HOME(i));
                e_load(j, 1, k.tag, JR_F, HOME(i) + 8);
            } else {
                k = (JTaken){ .t = o.t, .r = jit_g(j, i), .tag = -1 };
            }
        }
    }
    if (moved < 0)
        k = jit_take(j, &o);
    for (i = j->base + RV_HDR; i < j->total; i++)
        jit_drop(j, i);
    for (i = rf->fofs - 1; i > 0; i--) {
        if (i != moved)
            jit_release(j, i);
    }
    if (rf->args) {
        /* the extra arguments, and the function under them */
        JV *c = &j->v[rf->fofs], *t = c + 1;
        int x = c->flags & JF_FUN ? (int)c->x - rf->arg_count : -1;
        uint32_t at;
        BOOL known = x > 0 && x <= 8 && (t->flags & JF_FUN) && (j->v[0].flags & JF_FUN);
        for (i = 0; known && i < x; i++)
            known = (t->x >> i * 4 & 15) != T_UNK;
        e_testm(j, JR_F, offsetof(RVHeader, dst), RV_DST_EXTRA);
        at = e_jcc(j, CC_E);
        if (known) {
            int32_t disp;
            int b;
            e_load(j, 0, JR_X, JR_F, offsetof(RVHeader, dst));
            e_alui(j, 0, X_AND, JR_X, ~RV_DST_EXTRA);
            e_store(j, 0, JR_X, JR_F, offsetof(RVHeader, dst));
            for (i = 0; i < x; i++) {
                int type = t->x >> i * 4 & 15;
                if (type < T_OBJ)
                    continue;
                e_load(j, 1, JR_X, JR_F, (i - rf->fofs - x) * 16);
                jit_decref(j, JR_X, jt_tag[type], -1);
            }
            b = e_at(j, (uint8_t *)j->func - 4, &disp);
            e_decm(j, b, disp);
        } else {
            jit_leaf(j, jl_extra, JR_F, -1, 0, -1);
        }
        e_patch(j, at, j->p - j->buf);
    }
    if (j->v[0].flags & JF_HELD) {
        /* nothing to give back */
    } else if (j->v[0].flags & JF_FUN) {
        /* not the last reference */
        int32_t disp;
        int b = e_at(j, (uint8_t *)j->func - 4, &disp);
        e_decm(j, b, disp);
    } else {
        j->v[0].type = T_OBJ;
        jit_release(j, 0);
    }
    /* JR_X the value, JR_TAG its tag */
    if (k.t == T_UNK) {
        e_mov(j, 1, JR_X, k.r);
        if (k.tag != JR_TAG)
            e_mov(j, 1, JR_TAG, k.tag);
    } else {
        if (k.r < 0)
            e_movi(j, JR_X, (uint32_t)k.imm);
        else if (k.t == T_F64)
            e_movq_rx(j, JR_X, k.r);
        else
            e_mov(j, 1, JR_X, k.r);
        e_movi(j, JR_TAG, (int64_t)jt_tag[k.t]);
    }
    e_ret(j);
    return J_END;
}

/* after a return: the value is in JR_X and JR_TAG */
static void jit_returned(Jit *j, int d, int kind, uint32_t pc)
{
    JSValue h;
    int t;
    JV r;
    h.u.uint64 = j->save[JR_X];
    h.tag = (int64_t)j->save[JR_TAG];
    t = jt_of(h);
    if (kind == S_RET_DROP) {
        uint8_t *at;
        e_alu(j, 0, X_TEST, JR_TAG, JR_TAG);
        at = e_jcc8(j, CC_NS);
        jit_decref(j, JR_X, 0, JR_TAG);
        e_here8(j, at);
        return;
    }
    if (t == T_UNK || j->depth >= jit_guesses(j)) {
        e_store(j, 1, JR_X, JR_F, HOME(d));
        e_store(j, 1, JR_TAG, JR_F, HOME(d) + 8);
        jit_drop(j, d);
        j->hint[d] = h;
        j->hinted[d] = 1;
        return;
    }
    e_alui(j, 0, X_CMP, JR_TAG, jt_tag[t]);
    {
        int c = jit_cold(j, S_RET);
        j->cold[c].pc = pc;
        j->cold[c].d = d;
        j->cold[c].depth = j->depth + 1;
        jit_jcc(j, CC_NE, c);
    }
    r = (JV){ .type = t, .kind = K_REG };
    if (t == T_NULL || t == T_UNDEF) {
        r.kind = K_IMM;
    } else if (t == T_F64) {
        r.reg = jit_xalloc(j);
        e_movq_xr(j, r.reg, JR_X);
    } else {
        r.reg = jit_galloc(j);
        e_mov(j, 1, r.reg, JR_X);
    }
    jit_assign(j, d, r, &h);
}

/* ---- one instruction ---- */

static BOOL jit_can(int op)
{
    switch (op) {
    case RV_MOV: case RV_MOVL: case RV_SETL: case RV_LOADK: case RV_LOADKL: case RV_LOADKR:
    case RV_LOADKRL: case RV_ADD ... RV_SUBKL: case RV_KADD: case RV_KSUB: case RV_JF: case RV_JT:
    case RV_GOTO: case RV_GETF: case RV_GETFT: case RV_GETFL: case RV_PUTF: case RV_GETVR:
    case RV_GETVRL: case RV_CALL: case RV_CALLM: case RV_CALLML: case RV_CALLD: case RV_CALLMD:
    case RV_CALLMLD: case RV_CALLS: case RV_CALLSD: case RV_FREE: case RV_POLL: case RV_MOVT:
    case RV_LT ... RV_SNEK: case RV_JLTF ... RV_JSEQKT: case RV_ISX: case RV_JISF: case RV_JIST:
    case RV_TYPEIS: case RV_JTYPEF: case RV_JTYPET: case RV_LNOT: case RV_JFN: case RV_JTN:
    case RV_JFND: case RV_JTND: case RV_GETEL: case RV_GETELT: case RV_GETELK: case RV_GETELKT:
    case RV_GETEL3: case RV_PUTEL: case RV_OBJ: case RV_DEFF: case RV_DEFFK: case RV_GETVAR:
    case RV_GETVARU: case RV_PUTVAR: case RV_PUTVARI: case RV_INSTOF:
    case RV_MUL ... RV_SHRK: case RV_KSHL: case RV_NOT: case RV_NEG: case RV_PLUS: case RV_INC:
    case RV_DEC: case RV_POSTINC: case RV_POSTDEC: case RV_TYPEOF: case RV_ADDLOC:
    case RV_ADDLOCK: case RV_CLINIT: case RV_FCLOS: case RV_PUTVR: case RV_SETVR: case RV_SETVRK:
    case RV_W_OBJECT_LIT: case RV_W_ARRAY_FROM: case RV_W_SET_NAME: case RV_NEW: case RV_CRES: case RV_THISC:
    case RV_JMPW: case RV_SETUNI: case RV_CALLMA: case RV_ARGS: case RV_ARGLEN: case RV_ARGGET:
    case RV_ARGMAT: case RV_CALLR: case RV_CALLV:
    case RV_GETVRC: case RV_PUTVRC: case RV_ADDVR: case RV_ADDVRC: case RV_GETLC: case RV_GETLCT:
    case RV_PUTLC: case RV_PUTLCI: case RV_CLOSE: case RV_SWAP: case RV_CHKCTOR: case RV_INITCTOR:
    case RV_CHKRET: case RV_THROW: case RV_THROWE: case RV_CATCH: case RV_TMOV: case RV_GOSUB:
    case RV_GORET: case RV_COPYR: case RV_COPYS: case RV_DSTART: case RV_DNEXT: case RV_W_GEN:
    case RV_DEFEL: case RV_DEFM: case RV_REGEXP: case RV_IN: case RV_INK: case RV_TOPK: case RV_OLD:
    case RV_W_APPLY: case RV_W_FOR_IN_START: case RV_W_FOR_IN_NEXT: case RV_W_FOR_OF_START:
    case RV_W_FOR_OF_NEXT: case RV_W_ITERATOR_CLOSE: case RV_W_TO_OBJECT: case RV_W_DELETE:
    case RV_W_APPEND: case RV_W_COPY_DATA_PROPERTIES: case RV_FINEXT: case RV_CASES:
    case RV_GETELE: case RV_GETELET: case RV_POW: case RV_POWK: case RV_SUSP:
    case RV_MOVW: case RV_SETLW: case RV_LOADKW: case RV_CHKLW:
        return TRUE;
    }
    return FALSE;
}

static int jit_window_op(Jit *j, uint32_t end, const uint8_t *ip, int op, int lo, int d)
{
    int i;
    jit_help(j, end, jh_window, (uintptr_t)j->f->ops + j->pc + 1, op, 0);
    for (i = lo; i < j->total; i++)
        jit_drop(j, i);
    if (d >= 0) {
        jit_drop(j, d);
        j->v[d].type = T_OBJ;
    }
    return end;
}

/* the count values from the temp lo on go to base + disp, and the temp lo gets the object obj */
static void jit_fill(Jit *j, int lo, int count, int obj, int base, int32_t disp, JV v)
{
    int i;
    for (i = 0; i < count; i++) {
        JOp o = jop(j, lo + i - j->base);
        JTaken k;
        o.t = j->v[jroot(j, lo + i)].type;
        j->pin = 1u << obj | 1u << base;
        j->xpin = 0;
        k = jit_take(j, &o);
        jit_put(j, &k, base, -1, disp + i * 16);
        jit_gone(j, lo + i);
    }
    v.type = T_OBJ;
    v.kind = K_REG;
    v.reg = obj;
    jit_assign(j, lo, v, NULL);
}

#include "regvm-jit-spread.h"

/* { a: x, ... } and [x, ...] */
static uint32_t jit_literal(Jit *j, uint32_t end, const uint8_t *ip, int op)
{
    int n = get_u16(ip + 1), lo = (int8_t)ip[0] + j->base - n, obj, b, h;
    if (op == RV_W_ARRAY_FROM) {
        BOOL map;
        /* the array that map calls the function for is in the slot of this */
        b = j->lo + 1 + j->f->rf->arg_count;
        map = j->f->rf->hosted && jit_hosted_kind(j->f->rf->hosted, 1) == H_MAP &&
            j->v[b].type == T_OBJ && (j->v[b].flags & JF_ARR);
        h = map ? -1 : jit_vnew_array(j, n);
        if (h >= 0) {
            for (b = 0; b < n; b++)
                jit_vput(j, h + 1 + b, lo + b);
            jit_vset(j, lo, h);
            return end;
        }
        for (h = 0; h < n; h++)
            jit_vreal(j, lo + h);
        if (n > 32)
            return jit_window_op(j, end, ip, op, lo, lo);
        jit_settle(j);
        obj = jit_galloc(j);
        if (map)
            jit_leaf(j, jl_array_like, jit_g(j, b), -1, 0, obj);
        else
            jit_new_array(j, n, obj, NULL);
        jit_no_memory(j, obj);
        b = obj;
        if (n) {
            b = jit_galloc(j);
            e_load(j, 1, b, obj, offsetof(JSObject, u.array.u.values));
        }
        jit_fill(j, lo, n, obj, b, 0, (JV){ .flags = JF_ARR, .x = jit_shape_id(j, j->ctx->array_shape) });
    } else {
        JSFunctionBytecode *bc = j->f->rf->b;
        JSObjectLit *lit = &j->f->rf->lits[get_u16(ip + 3)];
        JSShape *sh = lit->shape, *last;
        if (!sh)
            sh = js_object_lit_shape(j->ctx, lit, js_object_lit_atoms(bc, lit));
        last = sh ? jit_last_shape(j, end, sh) : NULL;
        if (!sh || (last == sh && sh->inline_grew) ||
            offsetof(JSObject, u) + sizeof(JSProperty) * (size_t)last->prop_size > JS_OBJ_INLINE_MAX_SIZE)
            return jit_window_op(j, end, ip, op, lo, lo);
        b = jit_vnew_plain(j, sh, last);
        if (b >= 0) {
            for (obj = 0; obj < n; obj++)
                jit_vput(j, b + 1 + obj, lo + obj);
            jit_vset(j, lo, b);
            return end;
        }
        for (b = 0; b < n; b++)
            jit_vreal(j, lo + b);
        jit_settle(j);
        obj = jit_galloc(j);
        jit_object(j, sh, last->prop_size, obj, NULL);
        jit_fill(j, lo, lit->count, obj, obj, offsetof(JSObject, u), (JV){ .x = jit_shape_id(j, sh) });
    }
    return end;
}

/* an instruction that only the helper does. Nothing is known of the temps after it, and of the slot d
   when it is not negative. */
static uint32_t jit_rare(Jit *j, uint32_t end, const uint8_t *ip, int op, int d)
{
    jit_window_op(j, end, ip, op, j->base + RV_HDR, -1);
    if (d >= 0)
        jit_drop(j, d);
    return end;
}

/* ---- for...of and destructuring of arrays ---- */

static JSValue js_string_iterator_next(JSContext *ctx, JSValueConst this_val, int argc,
                                       JSValueConst *argv, BOOL *pdone, int magic);
/* whether the built-in next of array iterators, or of those of strings, is f */
static BOOL jit_is_next(const JSObject *f, BOOL str)
{
    return f->class_id == JS_CLASS_C_FUNCTION && f->u.cfunc.cproto == JS_CFUNC_iterator_next &&
        f->u.cfunc.c_function.iterator_next ==
        (str ? js_string_iterator_next : js_array_iterator_next);
}

/* jumps to a check that fails when the object at pv, a property of a prototype, is not p. The epoch
   is checked. */
static void jit_still(Jit *j, const JSValue *pv, const JSObject *p)
{
    e_movp(j, JR_X, pv);
    e_ptr(j, JR_Y, p);
    e_cmpm(j, 1, JR_Y, JR_X, 0);
    jit_jcc(j, CC_NE, jit_fail(j));
}

#include "regvm-jit-gen.h"
#include "regvm-jit-forin.h"
#include "regvm-jit-map.h"

/* the end of an Array Iterator: it forgets its array */
static int jl_array_done(JSArrayIteratorData *it, uint64_t unused, JSContext *ctx)
{
    JSValue v = it->obj;
    it->obj = JS_UNDEFINED;
    JS_FreeValueRT(ctx->rt, v);
    return 0;
}

/* whether p, which is the Array in the register a, ends after its elements: one with holes is longer */
static BOOL jit_at_end(Jit *j, JSObject *p, int a)
{
    if (JS_VALUE_GET_TAG(p->prop[0].u.value) != JS_TAG_INT ||
        JS_VALUE_GET_INT(p->prop[0].u.value) != (int64_t)p->u.array.count)
        return FALSE;
    e_load(j, 1, JR_X, a, offsetof(JSObject, prop));
    e_load(j, 0, JR_Y, a, offsetof(JSObject, u.array.count));
    e_alumi(j, 0, X_CMP, JR_X, -1, 8, JS_TAG_INT);
    jit_jcc(j, CC_NE, jit_fail(j));
    e_cmpm(j, 0, JR_Y, JR_X, 0);
    jit_jcc(j, CC_NE, jit_fail(j));
    return TRUE;
}

/* W_FOR_OF_NEXT and DNEXT: the record is the iterator, its next and a catch offset, below the value.
   W_FOR_OF_NEXT has the done flag above the value. */
static int jit_next(Jit *j, uint32_t end, const uint8_t *ip, int op)
{
    int d = (int8_t)ip[0] + j->base, i = d - 3 - ip[1], t = jit_need(j, i), g, a, k;
    const JSValue *h = jhint(j, i), *hn;
    const JSValue undef = JS_UNDEFINED, no = JS_FALSE, yes = JS_TRUE;
    JSArrayIteratorData *it;
    JSObject *p;
    uint32_t n, len;
    BOOL str;
    JV v;
    JSValue hv;
    int b;

    jit_rec_out(j, i + 2);
    if (t < 0)
        return J_LATER;
    if (t == T_UNDEF)
        goto none;
    if (t != T_OBJ || j->depth >= jit_guesses(j))
        goto slow;
    if (!h)
        return J_LATER;
    p = JS_VALUE_GET_OBJ(*h);
    if (p->class_id == JS_CLASS_ARRAY) {
        /* a record of DSTART. Any other has the catch offset 0, whose index is never inside. */
        hn = jhint(j, i + 2);
        if (!hn)
            return J_LATER;
        if (!js_dst_is_rec(*hn))
            goto slow;
        n = js_dst_index(*hn);
        g = jit_g(j, i);
        jit_array(j, i, g);
        k = jit_galloc(j);
        e_load(j, 0, k, JR_F, HOME(i + 2));
        e_alui(j, 0, X_XOR, k, -1);
        e_cmpm(j, 0, k, g, offsetof(JSObject, u.array.count));
        if (n >= p->u.array.count) {
            /* the end: this is not the place for an element */
            jit_jcc(j, CC_B, jit_fail(j));
            /* any other record */
            e_alu(j, 0, X_TEST, k, k);
            jit_jcc(j, CC_S, jit_fail(j));
            if (!jit_at_end(j, p, g))
                goto slow;
            goto over;
        }
        jit_jcc(j, CC_AE, jit_fail(j));
        a = jit_galloc(j);
        e_load(j, 1, a, g, offsetof(JSObject, u.array.u.values));
        e_index(j, JR_Y, k, 4);
        jit_read(j, d, -1, -1, a, JR_Y, 0, &p->u.array.u.values[n]);
        e_alumi(j, 0, X_SUB, JR_F, -1, HOME(i + 2), 1);
        j->hint[i + 2] = JS_DST_REC(n + 1);
        j->hinted[i + 2] = 1;
    } else if (p->class_id == JS_CLASS_ARRAY_ITERATOR || p->class_id == JS_CLASS_STRING_ITERATOR) {
        hn = jhint(j, i + 1);
        if (!hn)
            return J_LATER;
        it = p->u.array_iterator_data;
        str = p->class_id == JS_CLASS_STRING_ITERATOR;
        if (JS_VALUE_GET_TAG(*hn) != JS_TAG_OBJECT || !jit_is_next(JS_VALUE_GET_OBJ(*hn), str) ||
            !it || JS_VALUE_GET_TAG(it->obj) != (str ? JS_TAG_STRING : JS_TAG_OBJECT))
            goto slow;
        p = JS_VALUE_GET_PTR(it->obj);
        if ((!str && p->class_id != JS_CLASS_ARRAY) || jit_need(j, i + 1) != T_OBJ)
            goto slow;
        n = it->idx;
        len = str ? ((JSString *)p)->len : p->u.array.count;
        if (str && n < len && ((JSString *)p)->is_wide_char &&
            (is_surrogate(string_get((JSString *)p, n)) || string_get((JSString *)p, n) > 255 ||
             !jit_chars(j)))
            goto slow;
        g = jit_g(j, i);
        e_cmp16(j, g, offsetof(JSObject, class_id), str ? JS_CLASS_STRING_ITERATOR :
                JS_CLASS_ARRAY_ITERATOR);
        jit_jcc(j, CC_NE, jit_fail(j));
        jit_is_builtin(j, i + 1, str ? js_string_iterator_next : js_array_iterator_next, -1);
        g = jit_galloc(j);
        e_load(j, 1, g, j->v[jroot(j, i)].reg, offsetof(JSObject, u.array_iterator_data));
        if (str) {
            BOOL wide = ((JSString *)p)->is_wide_char;
            if (n < len && !jit_chars(j))
                goto slow;
            e_alumi(j, 0, X_CMP, g, -1, offsetof(JSArrayIteratorData, obj) + 8, JS_TAG_STRING);
            jit_jcc(j, CC_NE, jit_fail(j));
            a = jit_galloc(j);
            k = jit_galloc(j);
            e_load(j, 1, a, g, offsetof(JSArrayIteratorData, obj));
            e_load(j, 0, k, g, offsetof(JSArrayIteratorData, idx));
            e_load(j, 0, JR_X, a, 0);
            if (n >= len) {
                e_alui(j, 0, X_AND, JR_X, INT32_MAX);
                e_alu(j, 0, X_CMP, JR_X, k);
                jit_jcc(j, CC_A, jit_fail(j));
                goto slow;
            }
            e_alu(j, 0, X_TEST, JR_X, JR_X);
            jit_jcc(j, wide ? CC_NS : CC_S, jit_fail(j));
            if (wide)
                e_alui(j, 0, X_AND, JR_X, INT32_MAX);
            e_alu(j, 0, X_CMP, JR_X, k);
            jit_jcc(j, CC_BE, jit_fail(j));
            e_lea(j, 1, JR_X, a, offsetof(JSString, u));
            e_index(j, JR_Y, k, wide);
            e_load_num(j, wide ? E_U16 : E_U8, k, JR_X, JR_Y);
            if (wide) {
                e_alui(j, 0, X_CMP, k, 255);
                jit_jcc(j, CC_A, jit_fail(j));
            }
            hv = JS_MKPTR(JS_TAG_STRING, j->rt->chars[string_get((JSString *)p, n)]);
            e_alumi(j, 1, X_ADD, g, -1, offsetof(JSArrayIteratorData, idx), 1);
            v = jit_char(j, k);
            jit_assign(j, d, v, &hv);
            goto done;
        }
        e_alumi(j, 0, X_CMP, g, -1, offsetof(JSArrayIteratorData, kind), it->kind);
        jit_jcc(j, CC_NE, jit_fail(j));
        e_alumi(j, 0, X_CMP, g, -1, offsetof(JSArrayIteratorData, obj) + 8, JS_TAG_OBJECT);
        jit_jcc(j, CC_NE, jit_fail(j));
        a = jit_galloc(j);
        e_load(j, 1, a, g, offsetof(JSArrayIteratorData, obj));
        e_cmp16(j, a, offsetof(JSObject, class_id), JS_CLASS_ARRAY);
        jit_jcc(j, CC_NE, jit_fail(j));
        /* the index of an Array has 32 bits */
        k = jit_galloc(j);
        e_load(j, 0, k, g, offsetof(JSArrayIteratorData, idx));
        e_cmpm(j, 0, k, a, offsetof(JSObject, u.array.count));
        if (n >= p->u.array.count) {
            jit_jcc(j, CC_B, jit_fail(j));
            if (!jit_at_end(j, p, a))
                goto slow;
            jit_leaf(j, jl_array_done, g, -1, 0, jit_galloc(j));
            goto over;
        }
        jit_jcc(j, CC_AE, jit_fail(j));
        if (it->kind == JS_ITERATOR_KIND_KEY_AND_VALUE) {
            hv = JS_NewInt32(j->ctx, n);
            b = jit_vnew_array(j, 2);
            if (b >= 0) {
                int e = jit_galloc(j);
                e_load(j, 1, e, a, offsetof(JSObject, u.array.u.values));
                e_index(j, JR_Y, k, 4);
                jit_read(j, b + 2, -1, -1, e, JR_Y, 0, &p->u.array.u.values[n]);
                e_load(j, 0, a, g, offsetof(JSArrayIteratorData, idx));
                jit_assign(j, b + 1, (JV){ .type = T_INT, .kind = K_REG, .reg = a }, &hv);
                jit_vset(j, d, b);
            } else {
                jit_pair(j, d, jl_array_entry, a, k, 0);
            }
        } else if (it->kind == JS_ITERATOR_KIND_KEY) {
            hv = JS_NewInt32(j->ctx, n);
            jit_assign(j, d, (JV){ .type = T_INT, .kind = K_REG, .reg = k }, &hv);
        } else {
            e_load(j, 1, a, a, offsetof(JSObject, u.array.u.values));
            e_index(j, JR_Y, k, 4);
            jit_read(j, d, -1, -1, a, JR_Y, 0, &p->u.array.u.values[n]);
        }
        e_alumi(j, 1, X_ADD, g, -1, offsetof(JSArrayIteratorData, idx), 1);
    } else if (p->class_id == JS_CLASS_MAP_ITERATOR || p->class_id == JS_CLASS_SET_ITERATOR) {
        hn = jhint(j, i + 1);
        if (!hn)
            return J_LATER;
        if (jit_need(j, i + 1) != T_OBJ || !jit_map_next(j, d, i, p, JS_VALUE_GET_OBJ(*hn)))
            goto slow;
    } else if (p->class_id == JS_CLASS_GENERATOR && op == RV_W_FOR_OF_NEXT) {
        hn = jhint(j, i + 1);
        if (!hn)
            return J_LATER;
        if (!jit_is_gen_next(*hn) || jit_need(j, i + 1) != T_OBJ)
            goto slow;
        jit_gen_is_next(j, i + 1);
        return jit_gen_step(j, end, d, i, p);
    } else {
        goto slow;
    }
 done:
    if (op == RV_W_FOR_OF_NEXT)
        jit_assign(j, d + 1, (JV){ .type = T_BOOL, .kind = K_IMM }, &no);
    return end;
 over:
    /* the record loses what it goes over */
    jit_consume(j, i);
    jit_assign(j, i, (JV){ .type = T_UNDEF, .kind = K_IMM }, &undef);
 none:
    jit_assign(j, d, (JV){ .type = T_UNDEF, .kind = K_IMM }, &undef);
    if (op == RV_W_FOR_OF_NEXT)
        jit_assign(j, d + 1, (JV){ .type = T_BOOL, .kind = K_IMM, .x = 1 }, &yes);
    return end;
 slow:
    return jit_rare(j, end, ip, op, -1);
}

/* DSTART: js_dst_ok */
static int jit_dstart(Jit *j, uint32_t end, const uint8_t *ip)
{
    int i = (int8_t)ip[0] + j->base - 1, t = jit_need(j, i), ok;
    const JSValue *h = jhint(j, i);
    JSObject *proto, *iter;
    JSProperty *pv, *pn;
    JSValue next;

    if (t < 0)
        return J_LATER;
    if (t != T_OBJ || j->depth >= jit_guesses(j))
        goto slow;
    if (!h)
        return J_LATER;
    ok = js_dst_ok(j->ctx, *h, &next);
    if (ok < 0)
        JS_FreeValue(j->ctx, JS_GetException(j->ctx));
    if (ok <= 0)
        goto slow;
    jit_pin(j, next);
    proto = j->ctx->array_shape->proto;
    iter = JS_VALUE_GET_OBJ(j->ctx->class_proto[JS_CLASS_ARRAY_ITERATOR]);
    jit_rely(proto); /* their properties stay where they are */
    jit_rely(iter);
    find_own_property(&pv, proto, JS_ATOM_Symbol_iterator);
    find_own_property(&pn, iter, JS_ATOM_next);
    t = jit_g(j, i);
    jit_shape(j, i, t, j->ctx->array_shape);
    jit_array(j, i, t);
    jit_epoch(j);
    jit_still(j, &pv->u.value, JS_VALUE_GET_OBJ(j->ctx->array_proto_values));
    jit_still(j, &pn->u.value, JS_VALUE_GET_OBJ(next));
    jit_own_copy(j, i, FALSE);
    jit_drop(j, i + 1);
    jit_drop(j, i + 2);
    e_ptr(j, JR_X, JS_VALUE_GET_OBJ(next));
    jit_incref(j, JR_X);
    e_store(j, 1, JR_X, JR_F, HOME(i + 1));
    e_stim(j, 1, JR_F, -1, HOME(i + 1) + 8, JS_TAG_OBJECT);
    j->v[i + 1].type = T_OBJ;
    j->hint[i + 1] = next;
    j->hint[i + 2] = JS_DST_REC(0);
    j->hinted[i + 1] = j->hinted[i + 2] = 1;
    e_stim(j, 1, JR_F, -1, HOME(i + 2), JS_VALUE_GET_INT(JS_DST_REC(0)));
    e_stim(j, 1, JR_F, -1, HOME(i + 2) + 8, JS_TAG_CATCH_OFFSET);
    return end;
 slow:
    return jit_rare(j, end, ip, RV_DSTART, -1);
}

static int jit_iterator_close(Jit *j, uint32_t end, const uint8_t *ip)
{
    int i = (int8_t)ip[0] + j->base - 3, t = jit_need(j, i);
    const JSValue *h;
    JSObject *p;

    jit_rec_out(j, i + 2);
    if (t < 0)
        return J_LATER;
    if (t == T_UNDEF) {
        /* it is done */
        if (jit_need(j, i + 1) < 0)
            return J_LATER;
        goto free;
    }
    if (t != T_OBJ || j->depth >= jit_guesses(j))
        goto slow;
    h = jhint(j, i + 2);
    if (!h)
        return J_LATER;
    if (!js_dst_is_rec(*h) || js_dst_has_return(j->ctx))
        goto slow;
    if (jit_need(j, i + 1) < 0)
        return J_LATER;
    e_alumi(j, 0, X_CMP, JR_F, -1, HOME(i + 2), 0);
    jit_jcc(j, CC_GE, jit_fail(j));
    for (p = JS_VALUE_GET_OBJ(j->ctx->class_proto[JS_CLASS_ARRAY_ITERATOR]); p; p = p->shape->proto)
        jit_rely(p);
    jit_epoch(j);
 free:
    jit_consume(j, i + 1);
    jit_consume(j, i);
    jit_drop(j, i + 2);
    return end;
 slow:
    return jit_rare(j, end, ip, RV_W_ITERATOR_CLOSE, -1);
}

/* after a helper whose result is not zero when the loop must run this instruction */
static void jit_or_loop(Jit *j, int cc)
{
    jit_jcc(j, cc, jit_cold(j, C_EXIT));
}

/* d = key in o. k: the key is a constant. */
static int jit_in(Jit *j, uint32_t end, const uint8_t *ip, BOOL k)
{
    int d = (int8_t)ip[0] + j->base, o = (int8_t)ip[2] + j->base, t, g, r;
    JOp key = k ? jopk(j, ip[1]) : jop(j, (int8_t)ip[1]);
    const JSValue *h;
    JSObject *p;
    double n;
    t = jit_need(j, o);
    if (t < 0 || !jop_need(j, &key))
        return J_LATER;
    if (t == T_OBJ && key.t == T_INT && j->depth < 2) {
        h = jhint(j, o);
        if (!h || !jnum(jop_hint(j, &key), &n))
            return J_LATER;
        p = JS_VALUE_GET_OBJ(*h);
        if (p->class_id == JS_CLASS_ARRAY && n >= 0 && n < p->u.array.count) {
            g = jit_g(j, o);
            r = jop_g(j, &key);
            jit_array(j, o, g);
            e_cmpm(j, 0, r, g, offsetof(JSObject, u.array.count));
            jit_jcc(j, CC_AE, jit_fail(j));
            if (!key.k)
                jit_gone(j, key.i);
            jit_consume(j, o);
            jit_setbool(j, d, (JCond){ .kind = JC_CONST, .val = 1 }, 0);
            return end;
        }
    }
    jit_help(j, end, jh_in, (uintptr_t)j->f->rf->code + j->pc + 1, k ? RV_INK : RV_IN, jit_low(j->f->rf->k));
    if (!key.k)
        jit_gone(j, key.i);
    jit_gone(j, o);
    jit_drop(j, d);
    j->v[d].type = T_BOOL;
    return end;
}

/* the element ip[1] of the array ip[0] gets the value ip[2]: the next one of an array that is as new */
static int jit_defel(Jit *j, uint32_t end, const uint8_t *ip)
{
    int o = (int8_t)ip[0] + j->base, t, g, b, k;
    JOp key = jop(j, (int8_t)ip[1]), v = jop(j, (int8_t)ip[2]);
    const JSValue *h;
    JSObject *p;
    JTaken taken;
    uint32_t skip;
    double n;
    t = jit_need(j, o);
    if (t < 0 || !jop_need(j, &key) || !jop_need(j, &v))
        return J_LATER;
    if (t == T_OBJ && key.t == T_INT && j->depth < 2) {
        h = jhint(j, o);
        if (!h || !jnum(jop_hint(j, &key), &n))
            return J_LATER;
        p = JS_VALUE_GET_OBJ(*h);
        /* the key may have been a smaller one when the code before this was compiled */
        if (p->class_id == JS_CLASS_ARRAY && p->fast_array && p->extensible &&
            (n == p->u.array.count || !j->depth) &&
            p->shape == j->ctx->array_shape && (get_shape_prop(p->shape)->flags & JS_PROP_WRITABLE) &&
            JS_VALUE_GET_TAG(p->prop[0].u.value) == JS_TAG_INT &&
            JS_VALUE_GET_INT(p->prop[0].u.value) == p->u.array.count) {
            k = jop_g(j, &key);
            g = jit_plain_array(j, o, p, &b);
            e_alu(j, 0, X_CMP, JR_X, k);
            jit_jcc(j, CC_NE, jit_fail(j));
            e_cmpm(j, 0, JR_X, g, offsetof(JSObject, u.array.u1.size));
            skip = e_jcc(j, CC_B);
            jit_leaf(j, jl_push_grow, g, -1, 0, -1);
            e_alu(j, 0, X_TEST, JR_X, JR_X);
            jit_or_loop(j, CC_E);
            e_patch(j, skip, j->p - j->buf);
            taken = jit_take(j, &v);
            e_load(j, 0, JR_X, g, offsetof(JSObject, u.array.count));
            e_load(j, 1, JR_Y, g, offsetof(JSObject, u.array.u.values));
            e_incm(j, g, offsetof(JSObject, u.array.count));
            e_incm(j, b, 0);
            e_shl4(j, JR_X);
            jit_put(j, &taken, JR_Y, JR_X, 0);
            jit_gone(j, v.i);
            return end;
        }
    }
    return jit_rare(j, end, ip, RV_DEFEL, -1);
}

/* an add into a closure variable */
static int jit_addvr(Jit *j, uint32_t end, const uint8_t *ip, int op)
{
    JOp a = jop(j, (int8_t)ip[0]), b = jop(j, (int8_t)ip[1]);
    int idx = get_u16(ip + 2), t, d, r;
    int32_t disp;
    uint8_t ip3[3] = { 0, ip[0], ip[1] };
    if (!jop_need(j, &a) || !jop_need(j, &b))
        return J_LATER;
    t = jt_of(*jit_vr(j, idx)->pvalue);
    d = IS_TEMP(a.i) ? a.i : b.i;
    if (!T_IS_NUM(a.t) || !T_IS_NUM(b.t) || !T_IS_NUM(t) || !IS_TEMP(d) || j->depth >= 2) {
        jit_rare(j, end, ip, op, -1);
        e_alu(j, 0, X_TEST, JR_X, JR_X);
        jit_or_loop(j, CC_NE);
        return end;
    }
    /* a number now: it is initialized, and nothing has to be freed */
    r = jit_var(j, idx, &disp);
    e_alumi(j, 0, X_CMP, r, -1, disp + 8, jt_tag[t]);
    jit_jcc(j, CC_NE, jit_fail(j));
    if (r == JR_X) {
        /* it stays there: an add of numbers runs nothing */
        r = jit_galloc(j);
        e_mov(j, 1, r, JR_X);
    }
    ip3[0] = SLOT(d);
    jit_arith(j, end, ip3, OP_add, 0);
    {
        JOp o = jop(j, SLOT(d));
        JTaken k;
        jop_need(j, &o);
        k = jit_take(j, &o);
        jit_put1(j, &k, r, -1, disp, t);
        jit_gone(j, d);
        jit_forget_captured(j, j->lo);
    }
    return end;
}

/* a throw to a catch of the same function is a jump to it. There is one catch offset for each place in
   the code (rv_depths). */
static int jit_throw(Jit *j, uint32_t end, const uint8_t *ip)
{
    const RVFunc *rf = j->f->rf;
    uint32_t to;
    int s = (int8_t)ip[0] + j->base, top = j->base + rf->temp0, i, c, t, g;
    const RVPcMask *m = rv_pc_find(rf, end);
    const JSValue *h;
    JSObject *p;
    RVMask mask, left;
    if (!m || j->depth >= jit_guesses(j))
        goto rare;
    rv_pc_mask(rf, m, &mask);
    left = mask;
    while ((c = rv_mask_top(&left)) >= 0) {
        rv_mask_clear(&left, c);
        h = jhint(j, top + c);
        if (!h)
            return J_LATER;
        if (JS_VALUE_GET_TAG(*h) == JS_TAG_CATCH_OFFSET)
            break;
    }
    if (c < 0 || JS_VALUE_GET_INT(*h) <= 0)
        goto rare; /* none here, or the iterator of a loop, which is closed */
    to = rv_catch_target(rf->code + JS_VALUE_GET_INT(*h)) - rf->code;
    if (to < end)
        goto rare;
    for (i = rv_mask_top(&mask), left = mask; i > c; i = rv_mask_top(&left)) {
        rv_mask_clear(&left, i);
        t = jit_need(j, top + i);
        if (t < 0)
            return J_LATER;
        if (t == T_UNK)
            goto rare;
    }
    t = jit_need(j, s);
    h = jhint(j, s);
    if (t < 0 || !h)
        return J_LATER;
    if (t == T_UNK)
        goto rare;
    if (t == T_OBJ) {
        /* an error with no stack gets one (is_backtrace_needed) */
        p = JS_VALUE_GET_OBJ(*h);
        if (p->class_id != JS_CLASS_ERROR) {
            g = jit_g(j, s);
            e_cmp16(j, g, offsetof(JSObject, class_id), p->class_id);
            jit_jcc(j, CC_NE, jit_fail(j));
        } else {
            if (jit_shape_now(j, s, p) != p->shape || !jit_has(p->shape, JS_ATOM_stack))
                goto rare;
            g = jit_g(j, s);
            jit_shape(j, s, g, p->shape);
        }
    }
    jit_drop(j, top + c);
    t = IS_TEMP(s) ? jit_move(j, end, top + c, s) : jit_copy(j, end, top + c, s);
    if (t < 0)
        return t;
    for (i = rv_mask_top(&mask); i > c; i = rv_mask_top(&mask)) {
        rv_mask_clear(&mask, i);
        jit_consume(j, top + i);
    }
    return to;
 rare:
    jit_rare(j, end, ip, RV_THROW, -1);
    return J_END;
}

/* the return of a gosub: to where it did the last time */
static int jit_goret(Jit *j, const uint8_t *ip)
{
    int i = (int8_t)ip[0] + j->base, t = jit_need(j, i), g;
    const JSValue *h = jhint(j, i);
    JSValue fake[RV_HDR + 1], pos;
    uint8_t ip2[9];
    const uint8_t *to;
    if (t < 0 || !h)
        return J_LATER;
    if (t != T_INT || j->depth >= jit_guesses(j))
        return jit_leave(j, 0);
    pos = *h;
    memcpy(ip2, ip, sizeof(ip2));
    ip2[0] = RV_HDR;
    memset(fake, 0, sizeof(fake));
    ((RVHeader *)fake)->rf = j->f->rf;
    fake[RV_HDR] = pos;
    to = rv_ret_target(j->ctx, fake, ip2);
    if (!to) {
        JS_FreeValue(j->ctx, JS_GetException(j->ctx));
        return jit_leave(j, 0);
    }
    if (j->v[jroot(j, i)].kind != K_IMM) {
        g = jit_g(j, i);
        e_alui(j, 0, X_CMP, g, JS_VALUE_GET_INT(pos));
        jit_jcc(j, CC_NE, jit_fail(j));
    }
    jit_consume(j, i);
    return to - j->f->rf->code;
}

/* the number of the case that the string p goes to, or n. A case is for the strings that are equal to
   its own, or with the flag 0 for all others. */
static int jl_case(JSString *p, const uint8_t *ip, JSContext *ctx)
{
    const uint8_t *c = ip + 2;
    int n = ip[1] & 0x7f, i;
    if (ip[1] & 0x80) {
        i = goasm_case_table(JS_MKPTR(JS_TAG_STRING, p), c);
        c += 2 + (int)((sizeof(JSString *) + 1) << (c[0] & 15));
        if (i >= 0)
            return i;
    }
    for (i = 0; i < n; i++, c += 7) {
        if (jl_streq(p, ctx->rt->atom_array[get_u32(c)]) == c[4])
            break;
    }
    return i;
}

/* A switch of a flat string where each case is a string. The cases are at c. Returns where this goes
   on, or -1 when it is not such a one. */
/* The code of a case, which is a label. Only this switch jumps to most of them: a version of its own
   keeps what is known here, such as a string that needs no reference yet. Not when it goes back,
   because a loop needs the versions. */
static int jit_case(Jit *j, uint32_t pc)
{
    int c = jit_later(j, pc);
    j->cold[c].mode = !jit_bit(j->f->rf->back, pc);
    return c;
}
static int jit_other_case(Jit *j, uint32_t pc)
{
    j->inside = !jit_bit(j->f->rf->back, pc);
    return pc;
}

static int jit_str_cases(Jit *j, const uint8_t *ip, const uint8_t *c, int n)
{
    int o = (int8_t)ip[0] + j->base, i, k, g, r, t, ni, nl, other = c + 7 * n - j->f->ops;
    const JSValue *h;
    BOOL same = TRUE;
    uint32_t ne[4], next, eq;
#define TO(c) ((c) + 7 + (int16_t)get_u16((c) + 5) - j->f->ops)
    for (i = 0; i < n; i++) {
        JSAtom atom = get_u32(c + 7 * i);
        const JSString *p = __JS_AtomIsTaggedInt(atom) ? NULL : j->rt->atom_array[atom];
        if (!p || p->atom_type != JS_ATOM_TYPE_STRING)
            return -1;
        same &= !p->is_wide_char && p->len <= JSTR_INLINE;
    }
    other += 2 + (int16_t)get_u16(c + 7 * n);
    t = j->v[jroot(j, o)].type;
    if (t != T_UNK && t != T_STR) {
        for (i = 0; i < n; i++, c += 7) {
            if (!c[4])
                return TO(c);
        }
        return other;
    }
    h = jhint(j, o);
    if (t != T_STR || !h)
        return -1;
    g = jit_g(j, o);
    if (j->v[jroot(j, o)].flags & JF_ARR) {
        for (i = 0; i < n; i++, c += 7) {
            const JSString *p = j->rt->atom_array[get_u32(c)];
            if (p->len != 1 || string_get(p, 0) > 255) {
                if (!c[4])
                    return TO(c);
                continue;
            }
            k = jit_case(j, TO(c));
            e_cmp_id(j, g, jit_low(j->rt->chars[string_get(p, 0)]));
            jit_jcc(j, c[4] ? CC_E : CC_NE, k);
        }
        return jit_other_case(j, other);
    }
    r = jit_galloc(j);
    if (same && n <= 10 && !JS_VALUE_GET_STRING(*h)->is_wide_char && j->depth < jit_guesses(j)) {
        e_load(j, 0, r, g, 0);
        e_alu(j, 0, X_TEST, r, r);
        jit_jcc(j, CC_S, jit_fail(j));
        for (i = 0; i < n; i++, c += 7) {
            const JSString *p = j->rt->atom_array[get_u32(c)];
            k = jit_case(j, TO(c));
            e_alui(j, 0, X_CMP, r, p->len);
            next = e_jcc(j, CC_NE);
            nl = p->len ? jit_units_ne(j, g, p, ne) : 0;
            eq = 0;
            if (c[4])
                jit_jmp(j, k);
            else
                eq = e_jmp(j);
            for (ni = 0; ni < nl; ni++)
                e_patch(j, ne[ni], j->p - j->buf);
            e_patch(j, next, j->p - j->buf);
            if (!c[4]) {
                jit_jmp(j, k);
                e_patch(j, eq, j->p - j->buf);
            }
        }
        return jit_other_case(j, other);
    }
    jit_leaf(j, jl_case, g, -1, (uintptr_t)ip, r);
    for (i = 0; i < n; i++, c += 7) {
        k = jit_case(j, TO(c));
        e_alui(j, 0, X_CMP, r, i);
        jit_jcc(j, CC_E, k);
    }
    return jit_other_case(j, other);
#undef TO
}

static int jit_cases(Jit *j, uint32_t pc, const uint8_t *ip)
{
    const uint8_t *c = ip + 2;
    int n = ip[1] & 0x7f, i, k;
    if (ip[1] & 0x80)
        c += 2 + (int)((sizeof(JSString *) + 1) << (c[0] & 15));
    if (n > 40)
        return jit_leave(j, 0);
    if (jit_need(j, (int8_t)ip[0] + j->base) < 0)
        return J_LATER;
    i = jit_str_cases(j, ip, c, n);
    if (i >= 0)
        return i;
    jit_help(j, pc + 1, jh_cases, (uintptr_t)j->f->ops + pc + 1, 0, 0);
    e_alui(j, 0, X_CMP, JR_X, n + 1);
    jit_or_loop(j, CC_E);
    for (i = 0; i < n; i++, c += 7) {
        k = jit_cold(j, S_NEXT);
        j->cold[k].pc = c + 7 + (int16_t)get_u16(c + 5) - j->f->ops;
        e_alui(j, 0, X_CMP, JR_X, i);
        jit_jcc(j, CC_E, k);
    }
    return c + 2 + (int16_t)get_u16(c) - j->f->ops;
}

/* compiles the instruction at pc. Returns where this goes on, or J_END or J_LATER. */
static int jit_op(Jit *j, uint32_t pc)
{
    const uint8_t *ip = j->f->ops + pc + 1;
    int op = ip[-1], n, neg, d, i, r;
    JCond c;
    JV v;
#define A(n) ((int8_t)ip[n])
#define S(n) (A(n) + j->base)
#define SW(n) ((int16_t)get_u16(ip + (n)) + j->base)
#define LEN(n) (pc + 1 + (n))
    if (j->low && !jit_low_len(op))
        jit_low_end(j);
    switch (op) {
    case RV_MOV: case RV_MOVL:
        n = jit_copy(j, LEN(2), S(0), S(1));
        if (!pc && n >= 0 && j->f->rf->hosted && j->v[S(1)].kind == K_REG) {
            /* the local for this is the one that is read from now on */
            jit_store(j, S(1));
            jit_unreg(j, S(1));
        }
        return n;
    case RV_SETL: case RV_MOVT:
        return jit_move(j, LEN(2), S(0), S(1));
    case RV_LOADK: case RV_LOADKL: case RV_LOADKR: case RV_LOADKRL:
        return jit_const(j, LEN(2), S(0), ip[1]);
    /* the same with slots of 16 bits, in a function with more than 128 locals */
    case RV_MOVW: return jit_copy(j, LEN(4), SW(0), SW(2));
    case RV_SETLW: return jit_move(j, LEN(4), SW(0), SW(2));
    case RV_LOADKW: return jit_const(j, LEN(6), SW(0), get_u32(ip + 2));
    case RV_CHKLW:
        d = jit_need(j, SW(0));
        if (d < 0)
            return J_LATER;
        return ip[2] || d == T_UNK ? jit_leave(j, LEN(3)) : LEN(3);
    case RV_SETUNI:
        r = jit_galloc(j);
        n = jit_galloc(j);
        e_movi(j, r, 0);
        e_movi(j, n, JS_TAG_UNINITIALIZED);
        jit_assign2(j, S(0), r, n, NULL);
        return LEN(1);
    case RV_ADD: case RV_ADDL: return jit_arith(j, LEN(3), ip, OP_add, 0);
    case RV_ADDK: case RV_ADDKL: return jit_arith(j, LEN(3), ip, OP_add, 1);
    case RV_SUB: case RV_SUBL: return jit_arith(j, LEN(3), ip, OP_sub, 0);
    case RV_SUBK: case RV_SUBKL: return jit_arith(j, LEN(3), ip, OP_sub, 1);
    case RV_KADD: return jit_arith(j, LEN(3), ip, OP_add, 2);
    case RV_KSUB: return jit_arith(j, LEN(3), ip, OP_sub, 2);
    case RV_MUL: case RV_MULK: return jit_arith(j, LEN(3), ip, OP_mul, op - RV_MUL);
    case RV_DIV ... RV_SHRK: case RV_POW: case RV_POWK:
        n = op - RV_MUL;
        return jit_bin(j, LEN(3), ip, n, n & 1);
    case RV_KSHL: return jit_bin(j, LEN(3), ip, RV_SHL - RV_MUL, 2);
    case RV_NOT ... RV_POSTDEC: return jit_un(j, LEN(2), ip, op);
    case RV_ADDLOC: case RV_ADDLOCK: {
        /* as an add into the local */
        JOp a = jop(j, A(0)), b = op == RV_ADDLOCK ? jopk(j, ip[1]) : jop(j, A(1));
        uint8_t ip3[3] = { ip[0], ip[0], ip[1] };
        if (!jop_need(j, &a) || !jop_need(j, &b))
            return J_LATER;
        if (T_IS_NUM(a.t) && T_IS_NUM(b.t))
            return jit_arith(j, LEN(2), ip3, OP_add, op == RV_ADDLOCK);
        if (jit_add_str(j, LEN(2), a.i, &a, &b))
            return LEN(2);
        jit_help(j, LEN(2), jh_addloc, (uintptr_t)j->f->rf->code + pc + 1, op == RV_ADDLOCK, 0);
        if (b.i >= 0)
            jit_gone(j, b.i);
        jit_drop(j, a.i);
        return LEN(2);
    }
    case RV_TYPEOF:
        jit_quick_help(j, jh_typeof, (uintptr_t)j->f->rf->code + pc + 1, 0);
        jit_gone(j, S(1));
        jit_drop(j, S(0));
        return LEN(2);

    case RV_GETF: case RV_GETFL: return jit_getf(j, LEN(14), ip, FALSE);
    case RV_GETFT: return jit_getf(j, LEN(14), ip, TRUE);
    case RV_PUTF: return jit_putf(j, LEN(31), ip);
    case RV_GETVR: case RV_GETVRL: return jit_getvr(j, LEN(3), ip, 0);
    case RV_GETVAR: return jit_getvr(j, LEN(3), ip, 1);
    case RV_GETVARU: return jit_getvr(j, LEN(3), ip, 2);
    case RV_GETVRC: return jit_getvr(j, LEN(3), ip, 3);
    case RV_PUTVAR: case RV_PUTVARI: case RV_PUTVR: case RV_SETVR: case RV_SETVRK: case RV_PUTVRC:
        return jit_putvr(j, LEN(3), ip, op);
    case RV_GETEL: return jit_getel(j, LEN(3), ip, 0);
    case RV_GETELT: return jit_getel(j, LEN(3), ip, 2);
    case RV_GETELK: return jit_getel(j, LEN(3), ip, 1);
    case RV_GETELKT: return jit_getel(j, LEN(3), ip, 3);
    case RV_GETEL3: return jit_getel(j, LEN(3), ip, 4);
    case RV_PUTEL: return jit_putel(j, LEN(3), ip);

    case RV_JF: return jit_jbool(j, LEN(3), ip, 0, 0);
    case RV_JT: return jit_jbool(j, LEN(3), ip, 1, 0);
    case RV_JFN: return jit_jbool(j, LEN(3), ip, 0, 1);
    case RV_JTN: return jit_jbool(j, LEN(3), ip, 1, 1);
    case RV_JFND: return jit_jbool(j, LEN(3), ip, 0, 2);
    case RV_JTND: return jit_jbool(j, LEN(3), ip, 1, 2);
    case RV_LNOT:
        c = jit_truth(j, S(1));
        if (c.kind == JC_LATER)
            return J_LATER;
        if (c.val < 0 || (jit_owns(j, S(1)) && c.kind != JC_CONST)) {
            jit_help_truth(j, A(1), 0);
            e_alu(j, 0, X_TEST, JR_X, JR_X);
            c = (JCond){ JC_FLAGS, 0, CC_NE, -1 };
            jit_gone(j, S(1));
        } else {
            jit_consume(j, S(1));
        }
        jit_setbool(j, S(0), c, 1);
        return LEN(2);
    case RV_GOTO: return LEN(2) + (int16_t)get_u16(ip);
    case RV_JMPW: return LEN(4) + (int32_t)get_u32(ip);
    case RV_POLL: return LEN(0);
    case RV_LT ... RV_SNEK:
        n = op - RV_LT;
        neg = n >= 10 && ((n >> 1) & 1);
        c = jit_compare(j, LEN(3), ip + 1, n < 8 ? n >> 1 : n < 12 ? REL_EQ : REL_SEQ, n & 1, neg);
        if (c.kind == JC_LATER)
            return J_LATER;
        jit_setbool(j, S(0), c, neg);
        return LEN(3);
    case RV_JLTF ... RV_JSEQKT:
        n = op - RV_JLTF;
        c = jit_compare(j, LEN(4), ip, n >> 2, n >> 1 & 1, 0);
        if (c.kind == JC_LATER)
            return J_LATER;
        return jit_branch(j, c, n & 1, LEN(4) + (int16_t)get_u16(ip + 2), LEN(4));
    case RV_JISF: case RV_JIST: case RV_ISX:
        i = op == RV_ISX ? S(1) : S(0);
        n = op == RV_ISX ? ip[2] : ip[1];
        d = jit_need(j, i);
        if (d < 0)
            return J_LATER;
        if (d == T_UNK)
            return jit_leave(j, op == RV_ISX ? LEN(3) : LEN(4));
        c = (JCond){ JC_CONST, (d == T_NULL && n != 1) || (d == T_UNDEF && n != 0), 0, -1 };
        jit_consume(j, i);
        if (op == RV_ISX) {
            jit_setbool(j, S(0), c, 0);
            return LEN(3);
        }
        return jit_branch(j, c, op == RV_JIST, LEN(4) + (int16_t)get_u16(ip + 2), LEN(4));
    case RV_JTYPEF: case RV_JTYPET: case RV_TYPEIS:
        i = op == RV_TYPEIS ? 1 : 0;
        n = op == RV_TYPEIS ? LEN(6) : LEN(7);
        c = jit_typeis(j, A(i), get_u32(ip + i + 1));
        if (c.kind == JC_LATER)
            return J_LATER;
        if (c.kind == JC_FLAGS) {
            jit_quick_help(j, jh_typeis, (uint32_t)A(i), get_u32(ip + i + 1));
            jit_gone(j, S(i));
            e_alu(j, 0, X_TEST, JR_X, JR_X);
        }
        if (op == RV_TYPEIS) {
            jit_setbool(j, S(0), c, 0);
            return n;
        }
        return jit_branch(j, c, op == RV_JTYPET, n + (int16_t)get_u16(ip + 5), n);

    case RV_CALL: return jit_call(j, LEN(2), A(0), ip[1], 0, 0, FALSE);
    case RV_CALLM: return jit_call(j, LEN(2), A(0), ip[1], 1, 0, FALSE);
    case RV_CALLML: return jit_call(j, LEN(3), A(1), ip[2], 2, A(0), FALSE);
    case RV_CALLD: return jit_call(j, LEN(2), A(0), ip[1], 0, 0, TRUE);
    case RV_CALLMD: return jit_call(j, LEN(2), A(0), ip[1], 1, 0, TRUE);
    case RV_CALLMLD: return jit_call(j, LEN(3), A(1), ip[2], 2, A(0), TRUE);
    case RV_CALLS: case RV_CALLSD:
        for (i = 0; i < ip[2]; i++)
            jit_copy(j, 0, S(0) + ip[1] - i, S(3 + i));
        return jit_call(j, LEN(3 + ip[2]), A(0), ip[1], 0, 0, op == RV_CALLSD);
    case RV_NEW: return jit_new(j, LEN(2), A(0), ip[1]);
    case RV_CRES:
        d = jit_need(j, S(0) + 1);
        if (d < 0)
            return J_LATER;
        if (d == T_UNK)
            return jit_leave(j, LEN(1));
        if (d == T_OBJ) {
            if (jit_need(j, S(0)) < 0)
                return J_LATER;
            jit_consume(j, S(0));
            return jit_move(j, LEN(1), S(0), S(0) + 1);
        }
        jit_consume(j, S(0) + 1);
        return LEN(1);
    case RV_FREE:
        if (!jit_forin_end(j, S(0)))
            jit_consume(j, S(0));
        return LEN(1);
    case RV_THISC:
        i = j->base - j->f->rf->var_count - 1;
        d = jit_need(j, i);
        if (d < 0)
            return J_LATER;
        if (d == T_OBJ) {
            /* nothing writes the slot of this, and this is the only place that writes the local */
            d = S(0);
            if (!IS_TEMP(d) && d - j->lo < 64 && !j->f->rf->var_ref_count && !j->f->rf->vr_heap &&
                j->f->rf->b->func_kind == JS_FUNC_NORMAL && j->v[d].kind != K_REG && !T_IS_REF(j->v[d].type)) {
                jit_drop(j, d);
                j->v[d] = (JV){ .kind = K_ALIAS, .x = jroot(j, i) };
                j->change++;
                return LEN(1);
            }
            return jit_copy(j, LEN(1), S(0), i);
        }
        jit_help(j, LEN(1), jh_thisc, (uintptr_t)j->f->rf->code + pc + 1, 0, 0);
        jit_drop(j, S(0));
        return LEN(1);
    case RV_INSTOF: return jit_instof(j, LEN(3), ip);
    case RV_GETLC: case RV_GETLCT:
        d = jit_need(j, S(1));
        if (d < 0)
            return J_LATER;
        if (d != T_UNK)
            return jit_copy(j, LEN(2), S(0), S(1));
        return jit_rare(j, LEN(2), ip, op, S(0));
    case RV_PUTLC:
        d = jit_need(j, S(0));
        if (d < 0)
            return J_LATER;
        if (d != T_UNK)
            return IS_TEMP(S(1)) ? jit_move(j, LEN(2), S(0), S(1)) : jit_copy(j, LEN(2), S(0), S(1));
        return jit_rare(j, LEN(2), ip, op, S(0));
    case RV_TOPK:
        d = jit_need(j, S(1));
        if (d < 0)
            return J_LATER;
        if (d != T_INT && d != T_STR)
            return jit_rare(j, LEN(2), ip, op, S(0));
        if (S(0) == S(1))
            return LEN(2);
        return IS_TEMP(S(1)) ? jit_move(j, LEN(2), S(0), S(1)) : jit_copy(j, LEN(2), S(0), S(1));
    case RV_PUTLCI:
        n = jit_put_this(j, LEN(2), S(0), S(1));
        return n != J_NOT ? n : jit_rare(j, LEN(2), ip, op, S(0));
    case RV_COPYR: case RV_CHKRET:
        return jit_rare(j, op == RV_COPYR ? LEN(6) : LEN(2), ip, op, S(0));
    case RV_CHKCTOR:
        d = jit_need(j, S(0));
        if (d < 0)
            return J_LATER;
        return d == T_UNK || d == T_UNDEF ? jit_rare(j, LEN(1), ip, op, -1) : LEN(1);
    case RV_THROW: return jit_throw(j, LEN(1), ip);
    case RV_THROWE: jit_rare(j, LEN(5), ip, op, -1); return J_END;
    case RV_CATCH:
        r = jit_galloc(j);
        n = jit_galloc(j);
        e_movi(j, r, LEN(3));
        e_movi(j, n, JS_TAG_CATCH_OFFSET);
        jit_assign2(j, S(0), r, n, NULL);
        return LEN(3);
    case RV_TMOV: return jit_move(j, LEN(2), S(0), S(1));
    case RV_GOSUB: {
        JSValue h = JS_NewInt32(j->ctx, get_u32(ip + 3));
        jit_assign(j, S(0), (JV){ .type = T_INT, .kind = K_IMM, .x = get_u32(ip + 3) }, &h);
        return LEN(3) + (int16_t)get_u16(ip + 1);
    }
    case RV_GORET: return jit_goret(j, ip);
    case RV_CASES: return jit_cases(j, pc, ip);
    case RV_FINEXT: return jit_finext(j, LEN(3), LEN(3) + (int16_t)get_u16(ip + 1), ip, S(0));
    case RV_ADDVR: case RV_ADDVRC: return jit_addvr(j, LEN(4), ip, op);
    case RV_GETELE: case RV_GETELET: return jit_getele(j, LEN(4), ip, op);
    case RV_OLD:
        if (ip[2] == OP_get_private_field || ip[2] == OP_put_private_field || ip[2] == OP_define_private_field) {
            n = jit_private(j, LEN(ip[0]), ip);
            if (n)
                return n;
        }
        if (ip[2] == OP_special_object && ip[3] == OP_SPECIAL_OBJECT_HOME_OBJECT && (j->v[j->lo].flags & JF_FUN) &&
            j->v[j->lo].x == jit_low(j->func) && j->func->u.func.home_object && j->depth < 2) {
            JSValue home = JS_MKPTR(JS_TAG_OBJECT, j->func->u.func.home_object);
            n = jit_galloc(j);
            jit_pin(j, JS_DupValue(j->ctx, home));
            e_ptr(j, n, JS_VALUE_GET_OBJ(home));
            jit_assign(j, S(1), (JV){ .type = T_OBJ, .kind = K_REG, .reg = n, .flags = JF_OWED }, &home);
            return LEN(ip[0]);
        }
        n = jit_class_op(j, LEN(ip[0]), ip);
        return n != J_NOT ? n : jit_rare(j, LEN(ip[0]), ip, op, -1);
    case RV_DEFM: return jit_rare(j, LEN(7), ip, op, -1);
    case RV_IN: case RV_INK: return jit_in(j, LEN(3), ip, op == RV_INK);
    case RV_DEFEL: return jit_defel(j, LEN(3), ip);
    case RV_REGEXP: return jit_regexp(j, LEN(3), ip);
    case RV_COPYS: return jit_copys(j, LEN(3), ip);
    case RV_W_APPLY: return jit_rare(j, LEN(3), ip, op, -1);
    case RV_DNEXT: case RV_W_FOR_OF_NEXT: return jit_next(j, LEN(2), ip, op);
    case RV_SUSP: return jit_susp(j, LEN(2), ip);
    case RV_W_GEN: return jit_w_gen(j, LEN(3), ip);
    case RV_DSTART: return jit_dstart(j, LEN(1), ip);
    case RV_W_ITERATOR_CLOSE: return jit_iterator_close(j, LEN(1), ip);
    case RV_W_TO_OBJECT:
        d = jit_need(j, S(0) - 1);
        if (d < 0)
            return J_LATER;
        return d == T_OBJ ? LEN(1) : jit_rare(j, LEN(1), ip, op, -1);
    case RV_SWAP: return jit_swap(j, LEN(2), S(0), S(1));
    case RV_INITCTOR: return jit_init_ctor(j, LEN(2), ip);
    case RV_CLOSE: return jit_close(j, LEN(2), ip);
    case RV_W_COPY_DATA_PROPERTIES: return jit_rare(j, LEN(2), ip, op, -1);
    case RV_W_FOR_IN_START: return jit_forin_start(j, LEN(1), ip, S(0) - 1);
    case RV_W_FOR_IN_NEXT: case RV_W_FOR_OF_START: case RV_W_DELETE:
        return jit_rare(j, LEN(1), ip, op, -1);
    case RV_W_APPEND: return jit_spread_append(j, LEN(1), ip);
    case RV_OBJ: return jit_empty(j, LEN(1), ip, S(0));
    case RV_W_OBJECT_LIT: case RV_W_ARRAY_FROM:
        return jit_literal(j, op == RV_W_OBJECT_LIT ? LEN(5) : LEN(3), ip, op);
    case RV_DEFF: case RV_DEFFK: return jit_deff(j, LEN(6), ip, op == RV_DEFFK);
    case RV_W_SET_NAME: return jit_window_op(j, LEN(5), ip, op, j->total, -1);
    case RV_CLINIT:
        j->v[jit_lazy_slot(j->f)] = JIT_LAZY;
        j->change++;
        return LEN(0);
    case RV_FCLOS: return jit_fclos(j, LEN(3), ip);

    case RV_RET: return jit_ret(j, ip, 0, FALSE);
    case RV_RETL: return jit_ret(j, ip, 1, FALSE);
    case RV_RETK: return jit_ret(j, ip, 2, FALSE);
    case RV_RETU: return jit_ret(j, ip, 3, FALSE);
    case RV_RETCT ... RV_RETCU: return jit_ret(j, ip, op - RV_RETCT, TRUE);
    case RV_RETN ... RV_OP_COUNT - 1:
        return jit_ret(j, ip, (op - RV_RETN) / (RV_RETN_MAX + 1), FALSE);

    case RV_CALLMA: return jit_callma(j, LEN(3), A(0), A(1), ip[2]);
    case RV_CALLR: return jit_callr(j, LEN(3), A(0), ip[1], ip[2]);
    case RV_CALLV: return jit_callv(j, LEN(3), ip, A(0), ip[1], ip[2]);
    case RV_ARGS: case RV_ARGLEN: case RV_ARGGET: case RV_ARGMAT:
        if (op == RV_ARGLEN) {
            n = jit_need(j, S(1));
            if (n < 0)
                return J_LATER;
            if (n == T_OBJ && (n = jit_lazy_length(j, LEN(2), S(0), S(1))) != J_NOT)
                return n;
            if (n == T_UNDEF && (n = jit_lazy_len(j)) >= 0) {
                jit_assign(j, S(0), (JV){ .type = T_INT, .kind = K_IMM, .x = n }, NULL);
                return LEN(2);
            }
        }
        if (op == RV_ARGS && ip[1] == RV_ARGS_REST && jit_rest(j, S(0), get_u16(ip + 2)))
            return LEN(4);
        if (op == RV_ARGMAT) {
            /* as MOV when it is made */
            n = jit_need(j, S(1));
            if (n < 0)
                return J_LATER;
            if (n == T_OBJ)
                return jit_copy(j, LEN(2), S(0), S(1));
        }
        if (op == RV_ARGGET) {
            BOOL later;
            n = jit_need(j, S(1));
            if (n < 0)
                return J_LATER;
            if (n == T_OBJ) /* it has the operands of GETEL */
                return jit_getel(j, LEN(3), ip, 0);
            if (jit_argget(j, S(0), S(1), S(2), &later))
                return LEN(3);
            if (later)
                return J_LATER;
        }
        n = op == RV_ARGS ? LEN(4) : op == RV_ARGGET ? LEN(3) : LEN(2);
        jit_help(j, n, jh_args, (uintptr_t)j->f->rf->code + pc + 1, op, 0);
        if (op == RV_ARGGET)
            jit_gone(j, S(2));
        if (op != RV_ARGS)
            jit_drop(j, S(1));
        jit_drop(j, S(0));
        return n;
    default:
        (void)v;
        return jit_leave(j, 0);
    }
#undef A
#undef S
#undef SW
#undef LEN
}

#ifdef JIT_OPT
#include "regvm-opt.h"
#endif

/* ---- the compiler ---- */

static void jit_out_of_the_way(Jit *j)
{
    int n, i, k;
    j->kept = j->kept_full = NULL;
    for (n = 0; n < j->ncold; n++) {
        JCold *c = &j->cold[n];
        uint32_t here = j->p - j->buf;
        if (j->end - j->p < JIT_ROOM_OP)
            jit_give_up(j);
        if (j->failed)
            return;
        if (!c->nsite)
            continue;
        for (i = 0; i < c->nsite; i++)
            e_patch(j, c->site[i], here);
        jit_func(j, c->f);
        j->pc = c->pc;
        k = 0;
        if (c->kind == C_EXIT || c->kind == C_POLL || c->kind == C_EXC)
            k = jit_vsnap(c->s) ? 1 + (c->kind == C_POLL ? JIT_POLL : c->kind == C_EXC ? JIT_EXC : JIT_NEXT) : 0;
        switch (k ? S_NEXT : c->kind) {
        case S_NEXT: case S_RET: case S_RET_DROP: {
            JStub *s;
            s = &j->stubs[j->nstub]; /* jit_ready has made sure that there is room */
            memset(s, 0, sizeof(*s));
            s->f = c->f;
            s->s = jit_keep(j, c->s);
            s->pc = c->kind == C_EXC ? c->end : c->pc;
            s->at = here;
            s->d = c->d;
            s->kind = k ? S_NEXT : c->kind;
            s->leave = k;
            s->depth = c->depth;
            s->inside = c->mode == 1;
            s->count = c->mode == 2;
            s->nsite = c->nsite;
            s->site = jit_alloc(j, c->nsite * sizeof(s->site[0]));
            memcpy(s->site, c->site, c->nsite * sizeof(s->site[0]));
            e_mov32(j, JR_Y, j->nstub++);
            e_jmp_to(j, j->t_stub);
            break;
        }
        case C_EXIT:
        case C_POLL:
            jit_state(j, c->s);
            jit_flush(j);
            jit_unlend(j);
            jit_exit(j, c->pc, c->kind == C_POLL ? JIT_POLL : JIT_NEXT);
            break;
        case C_EXC:
            jit_state(j, c->s);
            jit_flush(j);
            jit_unlend(j);
            jit_exit(j, c->end, JIT_EXC);
            break;
        case C_CALL: {
            jit_state(j, c->s);
            jit_flush(j);
            jit_noregs(j);
            if (c->mode == 2) {
                jit_callout(j, jh_callma, c->end + 3, 0, c->argc, c->d - 1);
                jit_drop(j, c->d + 2);
                jit_drop(j, c->w + j->base);
                jit_forget(j);
            } else {
                if (c->argc < 0 && c->mode == 1) {
                    /* the slot of the function gets the new object */
                    JV v = j->v[c->d];
                    j->v[c->d] = (JV){ .type = T_OBJ };
                    c->argc = jit_return_point(j, c->end, c->d + 1, c->d + 1, FALSE);
                    j->v[c->d] = v;
                } else if (c->argc < 0) {
                    c->argc = jit_return_point(j, c->end, c->d, c->d, c->w >> 17 & 1);
                }
                jit_callout(j, c->mode ? jh_new : jh_call, c->end, c->w, c->argc, -1);
                jit_window_gone(j, c->d);
            }
            k = jit_cold(j, S_NEXT);
            j->cold[k].pc = c->mode == 1 ? c->end + 2 : c->end;
            jit_jmp(j, k);
            break;
        }
        case C_LEAF:
            jit_leaf_keep(j, c->fn, c->reg, c->tagreg, c->k, c->d, c->argc, c->live_g, c->live_x, 0);
            e_jmp_to(j, c->back);
            break;
        case C_FREE: {
            uint32_t g = c->live_g, x = c->live_x;
            int r, at = 0, k = (__builtin_popcount(g) + __builtin_popcount(x) + 1) & ~1;
            if (!(g >> JR_X & 1)) {
                if (c->tagreg >= 0 && c->reg == JR_Y)
                    JIT_BUG(j);
                if (c->tagreg >= 0)
                    e_mov(j, 1, JR_Y, c->tagreg);
                e_mov(j, 1, JR_X, c->reg);
                if (c->tagreg < 0)
                    e_movi(j, JR_Y, (int64_t)c->tag);
                e_sub(j, j->t_free);
                e_jmp_to(j, c->back);
                break;
            }
            if (k)
                e_alui(j, 1, X_SUB, JR_SP, k * 8);
            for (r = 0; r < 16; r++) {
                if (g >> r & 1)
                    e_store(j, 1, r, JR_SP, 8 * at++);
                if (x >> r & 1)
                    e_movsd_store(j, r, JR_SP, -1, 8 * at++);
            }
            if (c->tagreg >= 0 && c->tagreg != JR_Y)
                e_mov(j, 1, JR_Y, c->tagreg);
            if (c->reg != JR_A1)
                e_mov(j, 1, JR_A1, c->reg);
            if (c->tagreg >= 0)
                e_mov(j, 1, JR_A2, JR_Y);
            else
                e_movi(j, JR_A2, (int64_t)c->tag);
            e_mov(j, 1, JR_A0, JR_RT);
            e_call(j, __JS_FreeValueRT);
            for (r = at = 0; r < 16; r++) {
                if (g >> r & 1)
                    e_load(j, 1, r, JR_SP, 8 * at++);
                if (x >> r & 1)
                    e_movsd_load(j, r, JR_SP, -1, 8 * at++);
            }
            if (k)
                e_alui(j, 1, X_ADD, JR_SP, k * 8);
            e_jmp_to(j, c->back);
            break;
        }
        }
    }
}

/* Whether the code at pc is for all that come there with such a state. start: a stub or a return goes on here. */
static BOOL jit_label(Jit *j, uint32_t pc, BOOL start)
{
    /* An inlined function is small: each way has its own code, but not too many. Then the ways come together where
       they start and where the function has a label: a label takes the facts and the values without a reference, so
       that one at each instruction makes slow code. */
    if (j->f->up)
        return jit_bit(j->f->rf->back, pc) || j->f->made[pc] >= JIT_COPIES ||
            (j->f->made[pc] >= JIT_COPIES / 2 && (start || !pc || jit_bit(j->f->rf->labels, pc)));
    return pc == 0 || jit_bit(j->f->rf->labels, pc) || j->f->made[pc] >= (j->f->hot ? JIT_COPIES : JIT_COPIES_COOL);
}

#ifdef JIT_STATS
/* whether the slots and the maps of the registers say the same */
static void jit_verify(Jit *j, int pc)
{
    int i, bad = -1;
    for (i = 0; jit_each(j, &i); i++) {
        const JV *v = &j->v[i];
        if (v->kind == K_REG && (v->type == T_F64 ? j->xmap : j->gmap)[v->reg] != i + 1)
            bad = i;
        if (v->kind == K_ALIAS && (((int)v->x >= i && v->x <= JIT_SLOTS) || j->v[v->x].kind == K_ALIAS))
            bad = i;
        if (v->kind == K_VIRT && ((int)v->x <= JIT_SLOTS || (int)v->x >= JIT_SLOTS + j->nv || v->type != T_OBJ ||
                                  j->v[v->x].kind != K_HEAD))
            bad = i;
    }
    for (i = 0; i < 16; i++) {
        if ((j->gmap[i] && (j->v[j->gmap[i] - 1].kind != K_REG || j->v[j->gmap[i] - 1].reg != i)) ||
            (j->xmap[i] && (j->v[j->xmap[i] - 1].kind != K_REG || j->v[j->xmap[i] - 1].reg != i)))
            bad = 1000 + i;
    }
    if (bad >= 0) {
        char b[120];
        real_puts(b, snprintf(b, sizeof(b), "BAD STATE #%d %d:%d %s slot %d lo %d base %d level %d kind %d\n",
                              jit_nop, j->f->no, pc, JS_RegvmOpName(j->f->ops[pc]), bad, j->lo, j->base,
                              j->f->level, bad < 1000 ? j->v[bad].kind : 0));
        abort();
    }
}
#endif

/* compiles from pc on in the state that is set. Returns the address, or 0 when there is no memory. */
static uint32_t jit_compile(Jit *j, uint32_t pc, int depth, int kind, int d, BOOL label)
{
    uint32_t start, nstub = j->nstub;
    int n = 0, next, npin = j->npin, nsite = j->nsite;
    uint8_t *p, *hot, *hot_end, *cold, *cold_end, *cold_p;
    BOOL old = j->rt->in_out_of_memory;
    JFunc *f = j->f, *top;
#ifdef JIT_STATS
    int nop0 = jit_nop;
#endif
    j->nvkind0 = j->nvkind;

    j->call = 0;
    for (top = f; top->up; top = top->up)
        ;
    jit_side(j, top->hot);
    if (!jit_ready(j))
        return 0;
    /* no exception here */
    j->rt->in_out_of_memory = TRUE;
    p = j->p;
    cold_p = j->cold_p;
    start = p - j->buf;
    j->ncold = 0;
    j->nscratch = 0;
    j->low = 0;
    j->hold = 0;
    j->inside = j->merge = FALSE;
    j->pc = pc;
    j->depth = depth;
    if (kind != S_NEXT) {
        jit_returned(j, d, kind, pc);
        j->depth = 0;
        label = jit_label(j, pc, TRUE);
    }
    j->vmade = FALSE; /* jit_version can make objects too */
    for (;;) {
        if (n++ > 150 || j->ncold > JIT_COLD / 2 || j->nscratch > JIT_SCRATCH / 2) {
            j->depth = 0;
            jit_jmp(j, jit_later(j, pc));
            break;
        }
        if (j->inside)
            label = j->inside = FALSE;
        /* who jumps to a label does not have Jit.low */
        if (label)
            jit_low_end(j);
        /* A temp that has no reference yet does not get one for a FREE. */
        while (label && j->f->ops[pc] == RV_FREE && !jit_bit(j->f->rf->back, pc)) {
            int i = (int8_t)j->f->ops[pc + 1] + j->base;
            if (jit_owns(j, i))
                break;
            j->pc = pc;
            j->pin = j->xpin = 0;
            jit_consume(j, i);
            pc += 2;
        }
        if (j->nv > 1)
            jit_vsweep(j);
        j->now = n == 1 && kind == S_NEXT;
        if (label && jit_version(j, pc))
            break;
        if (j->end - j->p < JIT_ROOM_OP)
            jit_give_up(j);
        if (j->failed)
            break;
        if (j->f->made[pc] < JIT_COPIES)
            j->f->made[pc]++;
        j->pc = pc;
        j->pin = j->xpin = 0;
#ifdef JIT_STATS
        if (jit_say > 1) {
            char b[100];
            real_puts(b, snprintf(b, sizeof(b), "#%d %d:%d %s d%d @%x\n", jit_nop, j->f->no, (int)pc,
                                  JS_RegvmOpName(j->f->ops[pc]), j->depth, (int)(j->p - j->buf)));
        }
#endif
        if (j->facts)
            jit_old_facts(j);
#ifdef JIT_FACT_CHECK
        /* the first GETF can change the shape of an object now (jit_own_shape), after these checks of the old one */
        if (!j->now || (j->f->ops[pc] != RV_GETF && j->f->ops[pc] != RV_GETFL && j->f->ops[pc] != RV_GETFT))
            jit_check_facts(j);
#endif
        j->now = n == 1 && kind == S_NEXT;
        next = J_NOT;
#ifdef JIT_STATS
        if (j->f->off || jit_nop++ >= jit_maxop)
            next = jit_leave(j, 0);
#endif
        /* what this does writes to nothing in the heap */
        if (next == J_NOT && j->nv > 1)
            next = jit_vop(j, pc);
        if (next == J_NOT && !j->func)
            next = jit_vvar(j, pc);
        if (next == J_NOT) {
            if (!jit_keeps_facts(j->f->ops[pc]))
                jit_no_facts(j);
            if (j->nv > 1)
                jit_vprep(j, pc);
            /* that can have made the function of the frame too */
            if (!j->func)
                next = jit_vvar(j, pc);
            if (next == J_NOT)
                next = jit_op(j, pc);
        }
        if (next == J_LATER) {
            int c;
            if (n == 1 && kind == S_NEXT && !jit_vlater(j)) {
                JIT_BUG(j);
                break;
            }
            /* not to a version for pc: it can be the one that this is the start of */
            c = jit_later(j, pc);
            j->cold[c].mode = 1;
            jit_jmp(j, c);
            break;
        }
        if (next == J_END)
            break;
#ifdef JIT_STATS
        jit_verify(j, pc);
#endif
        pc = next;
        j->depth = 0;
        label = jit_label(j, pc, FALSE) || j->merge;
        j->merge = FALSE;
        j->vmade = FALSE;
    }
    jit_low_end(j);
    hot = j->p;
    hot_end = j->end;
    cold = j->p = j->cold_p;
    j->end = j->cold_end;
    jit_out_of_the_way(j);
    cold_end = j->p;
    j->p = hot;
    j->end = hot_end;
    jit_func(j, f);
    j->rt->in_out_of_memory = old;
    if (j->failed) {
        jit_undo(j, p, nstub, nsite, npin);
        j->cold_p = cold_p;
        return 0;
    }
    j->cold_p = cold_end;
    e_flush(j, start, j->p - p);
    e_flush(j, cold - j->buf, cold_end - cold);
#ifdef JIT_STATS
    if (j->p - p > j->largest)
        j->largest = j->p - p;
    if (jit_say > 1) {
        int jd = jit_num(real_env("JD"), -1);
        if (jd == 999999999 || (jd >= nop0 && jd < jit_nop)) {
            char b[100];
            uint32_t i;
            real_puts(b, snprintf(b, sizeof(b), "HEX %x ", start));
            for (i = start; i < j->p - j->buf; i++)
                real_puts(b, snprintf(b, sizeof(b), "%02x", j->buf[i]));
            real_puts("\n", 1);
        }
    }
#endif
    return start;
}

static void jit_hints(Jit *j, JSValue *F)
{
    int i;
    JFunc *f;
    for (f = j->f; f; f = f->up)
        j->funcs_of[f->level] = jit_vof(j, f->lo) >= 0 ? NULL : JS_VALUE_GET_OBJ(jit_actual(j, F, f->lo));
    j->func = j->funcs_of[j->f->level];
    j->frame = F;
    for (i = 0; jit_each(j, &i); i++) {
        j->hint[i] = jit_actual(j, F, i);
        j->hinted[i] = !(i >= j->base && i < j->base + j->f->rf->temp0) && j->v[jroot(j, i)].kind < K_VIRT;
    }
    for (i = 0; i < JFACTS; i++) {
        j->fhinted[i] = j->v[FACT_VAL(i)].kind != K_MEM;
        if (j->fhinted[i])
            j->fhint[i] = jit_actual(j, F, FACT_VAL(i));
    }
    /* The code that is made now may look at a local as a closure does, in the frame. What is there is
       an old value, which can be gone. */
    for (i = 0; i < j->base; i++) {
        if ((j->v[i].flags & JF_DIRTY) && jit_captured(j, i))
            F[SLOT(i)] = j->hint[i];
    }
}

/* machine code for pc of the frame F, with everything in the frame. 0 when there is no memory. */
static uint32_t jit_entry(Jit *j, JSValue *F, uint32_t pc)
{
    JFunc *f = jit_func_of(j, ((RVHeader *)F)->rf);
    uint32_t at;
    if (!f)
        return 0;
    if (f->gen[pc])
        return f->gen[pc];
    jit_func(j, f);
    jit_state(j, NULL);
    jit_hints(j, F);
    jit_unlock();
    at = jit_compile(j, pc, 0, S_NEXT, 0, TRUE);
    jit_lock();
    return at;
}

/* There is no memory for the code at the stub s: the loop goes on there. This stores the registers
   as jit_flush does, and gives references as jit_unlend does. */
static uint64_t jit_to_loop(Jit *j, const JStub *s, JSValue *F, uint64_t *save)
{
    JSValue r;
    JFunc *f;
    int i;
    r.u.uint64 = save[JR_X];
    r.tag = (int64_t)save[JR_TAG];
    jit_func(j, s->f);
    jit_state(j, s->s);
    if (s->kind == S_NEXT && s->leave <= 1 + JIT_NEXT) {
        /* The loop does the whole instruction. What these copy to the window of their call before the
           first check is copied again then. */
        const uint8_t *ip = s->f->ops + s->pc + 1;
        int op = ip[-1];
        if (op == RV_CALLML || op == RV_CALLMLD)
            jit_drop(j, (int8_t)ip[1] + j->base - 1);
        if (op == RV_GETF || op == RV_GETFT || op == RV_GETFL)
            jit_getter_undo(j, (int8_t)ip[0] + j->base, (int8_t)ip[1] + j->base);
        for (i = 0; (op == RV_CALLS || op == RV_CALLSD) && i < ip[2]; i++)
            jit_drop(j, (int8_t)ip[0] + j->base + ip[1] - i);
    }
    j->nvleft = 0;
    jit_vleave(j, F);
    for (i = 0; i < j->total; i++) {
        if (j->v[i].kind == K_ALIAS)
            F[SLOT(i)] = JS_DupValueRT(j->rt, jit_actual(j, F, i));
    }
    for (i = 0; i < j->total; i++) {
        if (j->v[i].flags & JF_DIRTY)
            F[SLOT(i)] = jit_actual(j, F, i);
        if (j->v[i].flags & JF_OWED)
            JS_DupValueRT(j->rt, F[SLOT(i)]);
        if (j->v[i].flags & JF_LENT)
            JS_DupValueRT(j->rt, F[SLOT(i)]);
    }
    if (s->kind == S_RET)
        F[SLOT(s->d)] = r;
    else if (s->kind == S_RET_DROP)
        JS_FreeValueRT(j->rt, r);
    save[JR_X] = (uintptr_t)s->f->rf->code + s->pc;
    for (f = s->f, j->virt = f->level; f->up; f = f->up) {
        JFunc *up = f->up;
        RVHeader *h = (RVHeader *)F;
        h->caller = F - (f->lo + f->rf->fofs - up->lo - up->rf->fofs);
        h->retpc = up->rf->code + f->end;
        h->rf = f->rf;
        h->k = f->rf->k;
        h->dst = f->dst;
        h->argc = f->argc;
        h->var_refs = JS_VALUE_GET_OBJ(F[-f->rf->fofs])->u.func.var_refs;
        F = h->caller;
    }
    while (j->nvleft > 0)
        JS_FreeValueRT(j->rt, j->vleft[--j->nvleft]);
    return (uintptr_t)JIT_AT(j, j->t_exit[s->leave ? s->leave - 1 : JIT_NEXT]);
}

#ifdef JIT_OPT
static void opt_failed(Jit *j, const struct OExit *x);
#endif
/* machine code reached the stub id. Returns where it goes on. */
static uint64_t jit_stub(Jit *j, uint32_t id, JSValue *F, uint64_t *save)
{
    JStub s = j->stubs[id];
    uint32_t addr;
    uint8_t *p;
    int i;
    jit_check(j->rt, "stub");
    if (!s.addr) {
        jit_func(j, s.f);
        j->save = save;
        if (s.tries == JIT_TRIES || s.leave)
            return jit_to_loop(j, &s, F, save);
        if (s.count && !s.f->hot)
            jit_hot(s.f);
#ifdef JIT_OPT
        if (s.opt)
            opt_failed(j, s.opt);
#endif
        if (s.depth >= JIT_DEPTH && s.kind == S_NEXT) {
            uint32_t bit, *many = jit_many(j, s.f->rf, s.pc, &bit);
            *many |= bit;
        }
        jit_state(j, s.s);
        jit_hints(j, F);
#ifdef JIT_STATS
        j->stubbed[s.f->ops[s.pc]]++;
#endif
        jit_unlock();
        addr = jit_compile(j, s.pc, s.depth, s.kind, s.d,
                           s.depth == 0 && s.kind == S_NEXT && !s.inside && jit_label(j, s.pc, TRUE));
        if (!addr) {
            jit_lock();
            j->stubs[id].tries++;
            return jit_to_loop(j, &s, F, save);
        }
        s.addr = j->stubs[id].addr = addr;
        for (i = 0; i < s.nsite; i++) {
            e_patch(j, s.site[i], addr);
            e_flush(j, s.site[i], 4);
        }
        jit_check(j->rt, "compile");
        p = j->p;
        j->p = JIT_AT(j, s.at);
        e_jmp_to(j, addr);
        e_flush(j, s.at, 4);
        jit_lock();
        j->p = p;
    }
#ifdef JIT_SHADOW
    jit_shadow_check(j);
#endif
    return (uintptr_t)JIT_AT(j, s.addr);
}

static Jit *jit_make(JSContext *ctx)
{
    JSRuntime *rt = ctx->rt;
    Jit *j;
    JSObject o;
    const uint8_t *q = (const uint8_t *)&o;
    uint8_t *buf = (uint8_t *)(uintptr_t)host(HOST_CODE_MEMORY, JIT_BLOCK, 0, 0, 0);
    if (!buf)
        return NULL;
    j = __builtin_malloc(sizeof(*j));
    if (!j)
        return NULL;
    memset(j, 0, offsetof(Jit, cold));
    j->rt = rt;
    j->ctx = ctx;
    j->buf = j->p = j->block[0] = buf;
    j->numbers = FACT_VAR; /* that one is taken */
    j->nblock = 1;
    jit_use_block(j, 0, 0);
    j->nuse = 1;
    j->other.in = -1;
    memset(&o, 0, sizeof(o));
    o.extensible = 1;
    while (!*q)
        q++;
    jit_layout.at = q - (const uint8_t *)&o;
    jit_layout.extensible = get_u32(q);
    o.extensible = 0;
    o.is_exotic = 1;
    jit_layout.exotic = get_u32(q);
    o.is_exotic = 0;
    o.is_proto = 1;
    jit_layout.proto = get_u32(q);
    o.is_proto = 0;
    o.fast_array = 1;
    jit_layout.fast_array = get_u32(q);
    o.fast_array = 0;
    o.is_std_array_prototype = 1;
    jit_layout.std_proto = get_u32(q);
    jit_system();
    jit_unlock();
    jit_thunks(j);
    jit_free_thunk(j);
    j->used = j->p - j->buf;
    e_flush(j, 0, j->used);
    jit_lock();
#ifdef JIT_STATS
    if (jit_num(real_env("JSAY"), 0) > 1) {
        char b[60];
        real_puts(b, snprintf(b, sizeof(b), "BASE %lx\n", (long)j->buf));
    }
#endif
    return j;
}

/* ---- what the loop calls ---- */

#ifndef JIT_ROW
#define JIT_ROW 8
#endif
#define JIT_PASS 1000
/* the loop is at pc of F for the n-th time: machine code from here on */
static no_inline void rv_jit_hot(JSContext *ctx, JSValue *F, const uint8_t *pc)
{
    JSRuntime *rt = ctx->rt;
    RVFunc *rf = ((RVHeader *)F)->rf;
    JFunc *f;
    rt->jit_ticks = JIT_TICKS;
    if (!rt->jit && !(rt->jit = jit_make(ctx))) {
        /* as good as never again */
        rt->jit_ticks = INT32_MAX;
        return;
    }
    if (rt->jit->full && !rt->jit->running)
        jit_reset(rt->jit);
    else if (!rt->jit->running && (rt->jit->grown || jit_weak_now()))
        jit_collect(rt->jit);
    if (JIT_TICKS && *pc == RV_JIT) {
        /* It has machine code. A small function that C calls many times can get nearly all the ticks, and the
           code around it none: after some in a row the next place that has none is the one to take. */
        if (rt->jit->passed++ >= JIT_ROW)
            rt->jit_ticks = 0;
        if (rt->jit->passed >= JIT_ROW + JIT_PASS)
            rt->jit->passed = 0;
        return;
    }
    rt->jit->passed = 0;
    if (!jit_big(rf) && (f = jit_func_of(rt->jit, rf)))
        jit_mark(f, pc - rf->code);
}

/* The built-in in C that runs goes on in its function of regvm-jit-hosted.h, when there is one for the
   call. It is for a long array, where the call may come from code that runs once. */
static no_inline BOOL js_hosted_call(JSContext *ctx, JSValueConst this_val, int argc,
                                     JSValueConst *argv, JSValue *ret)
{
    JSRuntime *rt = ctx->rt;
    JSObject *p = JS_VALUE_GET_OBJ(rt->current_stack_frame->cur_func), *func;
    JSObject *a = JS_VALUE_GET_OBJ(this_val);
    Jit *j = rt->jit;
    int kind;
    if (rt->jit_ticks > JIT_FIRST || p->class_id != JS_CLASS_C_FUNCTION || p->u.cfunc.realm != ctx ||
        (kind = jit_hosted_kind(p, argc)) < 0 || JS_VALUE_GET_TAG(argv[0]) != JS_TAG_OBJECT ||
        JS_VALUE_GET_OBJ(argv[0])->class_id != JS_CLASS_BYTECODE_FUNCTION || !jl_hosted_ok(a, kind, ctx))
        return FALSE;
    if (!j && !(j = rt->jit = jit_make(ctx))) {
        rt->jit_ticks = INT32_MAX;
        return FALSE;
    }
    if (j->full)
        return FALSE;
    j->ctx = ctx;
    func = jit_hosted_func(j, kind, p, JS_VALUE_GET_OBJ(argv[0])->u.func.function_bytecode);
    if (!func)
        return FALSE;
    /* its loop gets machine code at once */
    rt->jit_ticks = 0;
    *ret = js_call(ctx, JS_MKPTR(JS_TAG_OBJECT, func), this_val, argc, argv);
    return TRUE;
}

/* runs machine code from pc of F on. F is in Jit.F then, and why it ended in Jit.why. */
/* Machine code ended for why at pc, and the loop goes on there: TRUE when it can enter machine code
   again at once. */
static BOOL jit_loop_at(JSRuntime *rt, JSValue *F, const uint8_t *pc, int why)
{
    RVFunc *rf;
    JSHeap *heap = &rt->malloc_ctx.heap;
    if (why == JIT_POLL && !qjs_poll(&rt->interrupt_flag)) {
        if (heap->count <= heap->limit)
            return TRUE;
        /* more memory than there may be (jl_vnew): the loop makes the next object, or fails */
        rt->jit_ticks = max_int(rt->jit_ticks, 10000);
    }
    rf = ((RVHeader *)F)->rf;
    if (*pc == RV_JIT)
        *(uint8_t *)pc = rf->jit->ops[pc - rf->code];
    return FALSE;
}

/* runs the machine code at the place at, and returns the pc where it ended. j->why tells how. */
static inline const uint8_t *jit_run(JSRuntime *rt, JSStackFrame *sf, JSValue *F, uint32_t at)
{
    Jit *j = rt->jit;
    uint64_t rsp = j->rsp, top = j->top;
    int64_t sp = rt->jit_sp;
    const uint8_t *pc;
#ifdef JIT_STATS
    j->entered++;
#endif
#ifdef JIT_SHADOW
    jit_shadow_check(j);
#endif
    jit_late(rt);
    j->running++;
    pc = j->enter(rt, sf, F, JIT_AT(j, at));
    j->running--;
    j->rsp = rsp;
    j->top = top;
    rt->jit_sp = sp;
    return pc;
}

/* the entry frame F on top, as JS_RegvmRun makes it */
static inline void jit_frame_on(JSRuntime *rt, JSFunctionBytecode *b, JSValue *F, RVRun *r,
                                JSValueConst func_obj, const uint8_t *pc)
{
    RVFunc *rf = b->rv;
    JSStackFrame *sf = &r->sf;
    rt->rv_stat[2]++;
    rt->rv_top = F + rf->fsize;
    sf->js_mode = b->js_mode | JS_MODE_REGVM;
    sf->cur_func = (JSValue)func_obj;
    sf->arg_buf = F - rf->fofs + 1;
    sf->arg_count = rf->arg_count;
    sf->var_buf = F - rf->var_count;
    sf->var_refs = NULL;
    sf->cur_pc = pc;
    sf->cur_sp = F;
    sf->prev_frame = rt->current_stack_frame;
    rt->current_stack_frame = sf;
}

static inline void jit_frame_off(JSRuntime *rt, RVRun *r, int depth)
{
    JSValue *base = r->sf.arg_buf - 1;
    rt->call_depth = depth;
    rt->current_stack_frame = r->sf.prev_frame;
    rt->rv_top = base;
    if (unlikely(rt->rv_hw) && base == rt->rv_base)
        rv_settle(rt);
}

/* JS_RegvmRun for the resume of a generator or an async function, without the loop when there is
   machine code up to the next suspension or the end */
static JSValue jit_resume(JSContext *ctx, JSAsyncFunctionState *s, JSFunctionBytecode *b)
{
    JSRuntime *rt = ctx->rt;
    JSValueConst func_obj = s->frame.cur_func;
    RVFunc *rf = b->rv;
    JFunc *f = rf->jit;
    JSValue *F = rt->rv_top + rf->fofs;
    const uint8_t *pc = s->frame.cur_pc == b->byte_code_buf ? rf->code : s->frame.cur_pc;
    int depth = rt->call_depth, kind;
    uint32_t at = f ? f->gen[pc - rf->code] : 0;
    RVRun r;

    if (!f || rt->jit->full || s->throw_flag || rv_gen_nextra(s, b, rf))
        return JS_RegvmRun(ctx, func_obj, s->this_val, JS_UNDEFINED, RV_ARGC_RESUME, (JSValueConst *)s);
    if (js_call_checks(ctx))
        return JS_EXCEPTION;
    pc = rv_gen_enter(ctx, s, F, 0);
    if (unlikely(!pc)) {
        js_call_leave(rt);
        return JS_EXCEPTION;
    }
    r.gs = s;
    jit_frame_on(rt, b, F, &r, func_obj, pc);
    if (!at && !(at = jit_entry(rt->jit, F, pc - rf->code))) {
        rt->jit->F = F;
        rt->jit->why = JIT_FRAME;
        r.sf.cur_pc = pc;
        return JS_RegvmRun(ctx, func_obj, s->this_val, JS_UNDEFINED, RV_ARGC_FRAME, (JSValueConst *)&r);
    }
    pc = jit_run(rt, &r.sf, F, at);
    if (rt->jit->why == JIT_RETURN) {
        jit_frame_off(rt, &r, depth);
        return rt->jit->ret;
    }
    /* another generator above this frame can have stopped at its SUSP: that one is for the loop */
    if (rt->jit->why == JIT_NEXT && *pc == RV_SUSP && rt->jit->F == F) {
        kind = pc[1];
        rv_gen_suspend(ctx, s, F, pc[2], pc + 3);
        jit_frame_off(rt, &r, depth);
        return JS_NewInt32(ctx, kind);
    }
    r.sf.cur_pc = pc;
    return JS_RegvmRun(ctx, func_obj, s->this_val, JS_UNDEFINED, RV_ARGC_FRAME, (JSValueConst *)&r);
}

/* JS_RegvmRun for a call from C, without the loop when the function has machine code that returns. */
static no_inline JSValue JS_RegvmCall(JSContext *ctx, JSValueConst func_obj, JSValueConst this_obj,
                                      int argc, JSValueConst *argv)
{
    JSRuntime *rt = ctx->rt;
    Jit *j = rt->jit;
    JSObject *p = JS_VALUE_GET_OBJ(func_obj);
    JSFunctionBytecode *b = p->u.func.function_bytecode;
    RVFunc *rf = b->rv;
    JFunc *f = rf->jit;
    JSValue *W = rt->rv_top, *F;
    RVHeader *h;
    RVRun r;
    int i, depth = rt->call_depth;
    const uint8_t *pc;

    if (!f || !f->gen[0] || j->full || argc > rf->argmax ||
        (uint8_t *)W + rf->room_b > (uint8_t *)rt->rv_end)
        return JS_RegvmRun(ctx, func_obj, this_obj, JS_UNDEFINED, argc, argv);
    if (js_call_checks(ctx))
        return JS_EXCEPTION;

    /* as in JS_RegvmRun */
    W[0] = JS_DupValue(ctx, func_obj);
    for (i = 0; i < argc; i++)
        W[1 + i] = JS_DupValue(ctx, argv[i]);
    for (; i < rf->arg_count; i++)
        W[1 + i] = JS_UNDEFINED;
    W[1 + rf->arg_count] = JS_DupValue(ctx, this_obj);
    F = W + rf->fofs;
    rv_undefined(F - rf->var_count, rf->var_count);
    h = (RVHeader *)F;
    h->caller = NULL;
    h->caller_ctx = ctx;
    h->rf = rf;
    h->k = rf->k;
    h->dst = RV_DST_ENTRY;
    RV_COUNT_RUN(rf);
    RV_PEAK(rt, F + rf->fsize);
    h->argc = argc;
    h->var_refs = p->u.func.var_refs;
    r.gs = NULL;
    jit_frame_on(rt, b, F, &r, func_obj, rf->code);
    pc = jit_run(rt, &r.sf, F, f->gen[0]);
    if (j->why != JIT_RETURN) {
        r.sf.cur_pc = pc;
        return JS_RegvmRun(ctx, func_obj, this_obj, JS_UNDEFINED, RV_ARGC_FRAME, (JSValueConst *)&r);
    }
    jit_frame_off(rt, &r, depth);
    return j->ret;
}

static no_inline const uint8_t *rv_jit_run(JSRuntime *rt, JSStackFrame *sf, JSValue *F,
                                           const uint8_t *pc)
{
    Jit *j = rt->jit;
    for (;;) {
        int depth = rt->call_depth;
        RVFunc *rf = ((RVHeader *)F)->rf;
        uint32_t at;
        j->F = F;
        j->why = JIT_NEXT;
        if (j->full && !j->running) {
            jit_reset(j);
            return pc;
        }
        if (j->grown && !j->running)
            jit_collect(j);
        /* an interrupt is for the loop, which would not see it if it came back here at once */
        at = rt->interrupt_flag ? 0 : jit_entry(j, F, pc - rf->code);
        if (at) {
            pc = jit_run(rt, sf, F, at);
            F = j->F;
            if (j->why == JIT_RETURN)
                rt->call_depth = depth - 1;
            if (j->why >= JIT_EXC)
                return pc;
            if (jit_loop_at(rt, F, pc, j->why))
                continue;
            return pc;
        }
        jit_loop_at(rt, F, pc, JIT_NEXT);
        return pc;
    }
}

#ifdef JIT_STATS
void jit_report(JSContext *ctx)
{
    Jit *j = ctx->rt->jit;
    uint32_t *t[] = { j ? j->helped : NULL, j ? j->left : NULL, j ? j->stubbed : NULL, j ? j->frees : NULL,
                      j ? j->called_by : NULL, jit_vcount[0], jit_vcount[1] };
    static const char *const name[] = { "helpers", "left", "stubs", "other", "calls", "not made", "made" };
    char b[400];
    int i, k, n, m;
    if (j && real_env("JDUMP")) {
        /* the machine code, for a disassembler */
        for (i = 0; i < j->nuse; i++)
            real_puts((char *)j->block[i], JIT_BLOCK);
        return;
    }
    if (!j || !real_env("JSTAT"))
        return;
    real_puts(b, snprintf(b, sizeof(b), "%d blocks, data %d KB, %d stubs, %d runs of machine code, largest piece %d, %d given up, %d resets, %d for the heap, %d inlined, KB of states %d, versions %d, functions %d, cap of stubs %d, sites %d\n",
                          j->nblock, (int)(j->data >> 10), (int)j->nstub, (int)j->entered, (int)j->largest, (int)j->gave_up, (int)j->resets, (int)j->used_by[3], (int)j->inlined, (int)(j->used_by[0] >> 10), (int)(j->used_by[1] >> 10), (int)(j->used_by[2] >> 10), (int)(j->cstub * sizeof(JStub) >> 10), (int)(j->csite * sizeof(JSite) >> 10)));
    for (i = 0; i < 7; i++) {
        real_puts(b, snprintf(b, sizeof(b), "%s:", name[i]));
        for (k = 0; k < 14; k++) {
            for (n = m = 0; n < 256; n++)
                m = t[i][n] > t[i][m] ? n : m;
            if (!t[i][m])
                break;
            real_puts(b, snprintf(b, sizeof(b), " %s %d", JS_RegvmOpName(m), (int)t[i][m]));
            t[i][m] = 0;
        }
        real_puts("\n", 1);
    }
    real_puts("builtins:", 9);
    for (k = 0; k < 26; k++) {
        for (n = m = 0; n < 512; n++)
            m = jit_builtins[n].n > jit_builtins[m].n ? n : m;
        if (!jit_builtins[m].n)
            break;
        real_puts(b, snprintf(b, sizeof(b), " %s/%d %d", jit_builtins[m].name, jit_builtins[m].magic, (int)jit_builtins[m].n));
        jit_builtins[m].n = 0;
    }
    real_puts("\n", 1);
    for (k = jit_num(real_env("JSITES"), 16); k > 0; k--) {
        JFunc *f;
        for (n = m = 0; n < jit_nsite; n++)
            m = jit_site_n[n].n > jit_site_n[m].n ? n : m;
        if (jit_site_n[m].n < 1000)
            break;
        for (f = j->funcs; f && f->no != jit_site_n[m].f; f = f->next)
            ;
        if (!f) { /* gone with jit_reset */
            jit_site_n[m].n = 0;
            k++;
            continue;
        }
        real_puts(b, snprintf(b, sizeof(b), "  %d %s %s:%d depth %d %s\n", (int)jit_site_n[m].n,
            JS_RegvmOpName(f->ops[jit_site_n[m].pc]), JS_AtomToCString(ctx, f->rf->b->func_name),
            jit_site_n[m].pc, jit_site_n[m].depth, jit_site_n[m].why));
        jit_site_n[m].n = 0;
    }
}
#endif
