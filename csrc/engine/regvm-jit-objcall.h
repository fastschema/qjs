/* Built-in functions that ask something of an object, called from machine code. Included by regvm-jit-ops.h.

   As regvm-jit-strcall.h: a C function gets the values and gives the result in a register. It runs no JavaScript,
   throws nothing and frees nothing. What it can not do is left to the call of the real one. Programs often have
   these in variables and use them with call, as hasOwnProperty.call(o, k): that is the same here. */

static JSValue js_object_toString(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_object_propertyIsEnumerable(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_object_constructor(JSContext *ctx, JSValueConst new_target, int argc, JSValueConst *argv);

enum { JL_FALSE, JL_TRUE, JL_ASK }; /* JL_ASK: the call must be made */

/* the property flags of the key at k of p, 0 when p has none, or -1 for the call */
static force_inline int jl_own_flags(const JSValue *k, JSObject *p, JSContext *ctx)
{
    JSAtom atom;
    JSProperty *pr;
    JSShapeProperty *prs;
    if (p->is_exotic && !(p->class_id == JS_CLASS_ARRAY && p->fast_array))
        return -1;
    atom = js_key_atom_quiet(ctx->rt, *k);
    if (atom == JS_ATOM_NULL)
        return -1;
    if (p->is_exotic && __JS_AtomIsTaggedInt(atom))
        return __JS_AtomToUInt32(atom) < p->u.array.count ? JS_PROP_C_W_E | 1 << 30 : 0;
    prs = find_own_property(&pr, p, atom);
    if (!prs)
        return 0;
    return (prs->flags & JS_PROP_TMASK) == JS_PROP_VARREF ? -1 : prs->flags | 1 << 30;
}
static uint64_t jl_has_own(const JSValue *k, JSObject *p, JSContext *ctx)
{
    int f = jl_own_flags(k, p, ctx);
    return f < 0 ? JL_ASK : f != 0;
}
static uint64_t jl_own_enumerable(const JSValue *k, JSObject *p, JSContext *ctx)
{
    int f = jl_own_flags(k, p, ctx);
    return f < 0 ? JL_ASK : (f & JS_PROP_ENUMERABLE) != 0;
}
static uint64_t jl_is_array(const JSValue *v, uint64_t unused, JSContext *ctx)
{
    int c;
    if (JS_VALUE_GET_TAG(*v) != JS_TAG_OBJECT)
        return JL_FALSE;
    c = JS_VALUE_GET_OBJ(*v)->class_id;
    return c == JS_CLASS_PROXY ? JL_ASK : c == JS_CLASS_ARRAY;
}

/* what Object.prototype.toString gives for a value without a Symbol.toStringTag. The strings are atoms that the JIT
   has, so a comparison with a constant is one of pointers. */
static const char *const jit_tag_names[JIT_TAGS] = {
    "[object Object]", "[object Array]", "[object Function]", "[object Null]", "[object Undefined]", "[object String]",
    "[object Number]", "[object Boolean]", "[object Arguments]", "[object Error]", "[object Date]", "[object RegExp]"
};
static JSString *jl_to_tag(const JSValue *v, uint64_t unused, JSContext *ctx)
{
    JSRuntime *rt = ctx->rt;
    JSObject *p = NULL;
    const JSValue *tag;
    JSString *s;
    int k;
    switch (JS_VALUE_GET_NORM_TAG(*v)) {
    case JS_TAG_NULL: k = 3; break;
    case JS_TAG_UNDEFINED: k = 4; break;
    case JS_TAG_STRING: k = 5; p = JS_VALUE_GET_OBJ(ctx->class_proto[JS_CLASS_STRING]); break;
    case JS_TAG_INT: case JS_TAG_FLOAT64: k = 6; p = JS_VALUE_GET_OBJ(ctx->class_proto[JS_CLASS_NUMBER]); break;
    case JS_TAG_BOOL: k = 7; p = JS_VALUE_GET_OBJ(ctx->class_proto[JS_CLASS_BOOLEAN]); break;
    case JS_TAG_OBJECT:
        p = JS_VALUE_GET_OBJ(*v);
        switch (p->class_id) {
        case JS_CLASS_PROXY: return NULL;
        case JS_CLASS_ARRAY: k = 1; break;
        case JS_CLASS_STRING: k = 5; break;
        case JS_CLASS_NUMBER: k = 6; break;
        case JS_CLASS_BOOLEAN: k = 7; break;
        case JS_CLASS_ARGUMENTS: case JS_CLASS_MAPPED_ARGUMENTS: k = 8; break;
        case JS_CLASS_ERROR: k = 9; break;
        case JS_CLASS_DATE: k = 10; break;
        case JS_CLASS_REGEXP: k = 11; break;
        default: k = JS_IsFunction(ctx, *v) ? 2 : 0; break;
        }
        break;
    default: return NULL;
    }
    if (p) {
        tag = jl_find(p, JS_ATOM_Symbol_toStringTag, ctx);
        if (!tag)
            return NULL;
        if (JS_VALUE_GET_TAG(*tag) == JS_TAG_STRING)
            return jl_made(ctx, JL_QUIET(ctx, js_object_toString(ctx, *v, 0, NULL)));
    }
    if (rt->jit->tags[k] == JS_ATOM_NULL) {
        BOOL old = rt->in_out_of_memory;
        if (jit_fault())
            return NULL;
        rt->in_out_of_memory = TRUE;
        rt->jit->tags[k] = JS_NewAtom(ctx, jit_tag_names[k]);
        rt->in_out_of_memory = old;
        if (rt->jit->tags[k] == JS_ATOM_NULL)
            return NULL;
    }
    s = rt->atom_array[rt->jit->tags[k]];
    js_rc(s)->ref_count++;
    return s;
}

/* the iterator of an array whose next the bound function b calls, as compilers make it of for (const x of a), or NULL */
static JSArrayIteratorData *jit_bound_next(JSObject *b, JSContext *ctx)
{
    JSBoundFunction *bf;
    JSObject *f, *i;
    JSArrayIteratorData *it;
    if (b->class_id != JS_CLASS_BOUND_FUNCTION)
        return NULL;
    bf = b->u.bound_function;
    if (bf->argc || JS_VALUE_GET_TAG(bf->func_obj) != JS_TAG_OBJECT || JS_VALUE_GET_TAG(bf->this_val) != JS_TAG_OBJECT)
        return NULL;
    f = JS_VALUE_GET_OBJ(bf->func_obj);
    i = JS_VALUE_GET_OBJ(bf->this_val);
    if (f->class_id != JS_CLASS_C_FUNCTION || f->u.cfunc.cproto != JS_CFUNC_iterator_next || f->u.cfunc.realm != ctx ||
        f->u.cfunc.c_function.iterator_next != js_array_iterator_next || i->class_id != JS_CLASS_ARRAY_ITERATOR)
        return NULL;
    it = i->u.array_iterator_data;
    if (!it || it->kind != JS_ITERATOR_KIND_VALUE)
        return NULL;
    if (JS_VALUE_GET_TAG(it->obj) == JS_TAG_OBJECT) {
        JSObject *a = JS_VALUE_GET_OBJ(it->obj);
        /* the last reference of the array would be given back at the end */
        if (a->class_id != JS_CLASS_ARRAY || !a->fast_array || js_rc(a)->ref_count < 2 ||
            JS_VALUE_GET_TAG(a->prop[0].u.value) != JS_TAG_INT ||
            JS_VALUE_GET_INT(a->prop[0].u.value) != (int64_t)a->u.array.count)
            return NULL;
    }
    return it;
}
static JSObject *jl_bound_next(JSObject *b, uint64_t unused, JSContext *ctx)
{
    JSArrayIteratorData *it = jit_bound_next(b, ctx);
    JSObject *a = NULL;
    JSValue r, v = JS_UNDEFINED;
    BOOL done = TRUE;
    if (!it)
        return NULL;
    if (JS_VALUE_GET_TAG(it->obj) == JS_TAG_OBJECT) {
        a = JS_VALUE_GET_OBJ(it->obj);
        done = it->idx >= a->u.array.count;
        if (!done)
            v = a->u.array.u.values[it->idx];
    }
    r = JL_QUIET(ctx, js_create_iterator_result(ctx, JS_DupValue(ctx, v), done));
    if (JS_IsException(r))
        return NULL;
    if (!done) {
        it->idx++;
    } else if (a) {
        js_rc(a)->ref_count--;
        it->obj = JS_UNDEFINED;
    }
    return JS_VALUE_GET_OBJ(r);
}

static BOOL jit_is_c(const JSObject *p, const void *fn)
{
    return p->class_id == JS_CLASS_C_FUNCTION && (const void *)p->u.cfunc.c_function.generic == fn;
}

/* The call of p in slot w + j->base, as jit_map_call: 0 when it is none of these, and nothing is done then. */
static int jit_obj_call(Jit *j, uint32_t end, int w, int argc, int this, BOOL drop, JSObject *p)
{
    int fi = w + j->base, to = fi - (this != 0), a0 = fi + 1, o = this ? fi - 1 : -1, n = argc, g = -1, k, r, i, c;
    const JCallOut out = { end, w, argc, this, drop };
    const JSValue *h;
    const void *leaf;
    JSObject *q = NULL, *f = p;
    JSValue hv = JS_UNDEFINED;
    JV v;

    if (drop || j->depth > JIT_DEPTH || j->f->objects >= JIT_OBJECTS)
        return 0;
    if (p->class_id == JS_CLASS_BOUND_FUNCTION) {
        if (argc || !jit_bound_next(p, j->ctx))
            return 0;
        g = jit_g(j, fi);
        r = jit_galloc(j);
        jit_leaf(j, jl_bound_next, g, -1, 0, r);
        e_alu(j, 1, X_TEST, r, r);
        jit_or_call(j, CC_E, &out);
        jit_consume(j, fi);
        if (this)
            jit_consume(j, fi - 1);
        jit_assign(j, to, jit_reg(T_OBJ, r), NULL);
        return end;
    }
    if (p->class_id != JS_CLASS_C_FUNCTION)
        return 0;
    if (p->rv_fast == RV_FAST_CALL) {
        /* f.call(o, ...) */
        if (!this || argc < 1 || !(h = jhint(j, fi - 1)) || JS_VALUE_GET_TAG(*h) != JS_TAG_OBJECT)
            return 0;
        f = q = JS_VALUE_GET_OBJ(*h);
        if (f->class_id != JS_CLASS_C_FUNCTION)
            return 0;
        o = a0++;
        n--;
    }
    if (f->u.cfunc.realm != j->ctx)
        return 0;
    if (!q && jit_is_c(f, js_object_hasOwn)) {
        o = a0++;
        n--;
    }
    if (n == 1 && o >= 0 && (jit_is_c(f, js_object_hasOwnProperty) || jit_is_c(f, js_object_hasOwn)))
        leaf = jl_has_own;
    else if (n == 1 && o >= 0 && jit_is_c(f, js_object_propertyIsEnumerable))
        leaf = jl_own_enumerable;
    else if (n == 1 && jit_is_c(f, js_array_isArray))
        leaf = jl_is_array;
    else if (n == 0 && o >= 0 && jit_is_c(f, js_object_toString))
        leaf = jl_to_tag;
    else if (n == 1 && !this && jit_is_c(f, js_object_constructor))
        leaf = NULL;
    else
        return 0;
    if (!jit_args_known(j, fi, argc, this))
        return J_LATER;
    /* k: the slot of the value or the key */
    k = leaf == jl_to_tag ? o : a0;
    if (leaf == jl_has_own || leaf == jl_own_enumerable) {
        if (jt_of(*jhint(j, o)) != T_OBJ || jit_need(j, o) != T_OBJ)
            return 0;
    }
    c = jit_need(j, k);
    if (!leaf && c != T_OBJ)
        return 0;
    if (q && jit_need(j, fi - 1) != T_OBJ)
        return 0;

    jit_same(j, fi, p);
    if (q)
        jit_same(j, fi - 1, q);
    j->pin = j->xpin = 0;
    if (!leaf) {
        /* an object is its own */
        hv = *jhint(j, k);
        g = jit_g(j, k);
        r = jit_galloc(j);
        e_mov(j, 1, r, g);
        jit_incref(j, r);
        v = jit_reg(T_OBJ, r);
    } else if (leaf == jl_is_array && (c == T_OBJ ? j->depth < 2 && JS_VALUE_GET_OBJ(*jhint(j, k))->class_id != JS_CLASS_PROXY :
                                       c != T_UNK)) {
        v = (JV){ .type = T_BOOL, .kind = K_IMM };
        if (c == T_OBJ) {
            v.x = JS_VALUE_GET_OBJ(*jhint(j, k))->class_id == JS_CLASS_ARRAY;
            g = jit_g(j, k);
            e_cmp16(j, g, offsetof(JSObject, class_id), JS_CLASS_ARRAY);
            jit_jcc(j, v.x ? CC_NE : CC_E, jit_fail(j));
            if (!v.x) {
                e_cmp16(j, g, offsetof(JSObject, class_id), JS_CLASS_PROXY);
                jit_jcc(j, CC_E, jit_fail(j));
            }
        }
    } else {
        i = jroot(j, k);
        jit_store(j, i);
        if (leaf == jl_has_own || leaf == jl_own_enumerable)
            g = jit_g(j, o);
        r = jit_galloc(j);
        e_lea(j, 1, r, JR_F, HOME(i));
        jit_leaf(j, leaf, r, g, 0, r);
        if (leaf == jl_to_tag) {
            e_alu(j, 1, X_TEST, r, r);
            jit_or_call(j, CC_E, &out);
            v = jit_reg(T_STR, r);
        } else {
            e_alui(j, 0, X_CMP, r, JL_ASK);
            jit_or_call(j, CC_E, &out);
            v = jit_reg(T_BOOL, r);
        }
    }
    jit_unneeded(j, fi, p);
    for (i = 1; i <= argc; i++)
        jit_consume(j, fi + i);
    if (q)
        jit_unneeded(j, fi - 1, q);
    else if (this)
        jit_consume(j, fi - 1);
    jit_assign(j, to, v, leaf ? NULL : &hv);
    return end;
}
