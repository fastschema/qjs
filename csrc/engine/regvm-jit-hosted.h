/* Array methods with a callback, in JavaScript. Included by regvm-jit-ops.h.

   A built-in in C enters the machine code of the callback anew for each element. Where a call of
   forEach, map, ... on an array with a callback in JavaScript is compiled, the call goes to a function
   from here instead, which does the same. Each bytecode of a callback has a copy of its own, so the
   code of the copy is made for that callback. In a stack trace the frame of such a function is the one
   of the built-in (RVFunc.hosted). Everything else, such as an array with a constructor of its own,
   stays with the function in C.

   The sources are strict code. $call(t, f, ...) is a call of f with this = t, and $def(a, i, v)
   defines the element i of a (js_parse_hosted). They must use nothing else that a script can change. */

static JSValue js_array_every(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv,
                              int special);
static JSValue js_array_reduce(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv,
                               int special);
static JSValue js_array_find(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv,
                             int mode);
static JSValue js_array_sort(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);
static JSValue js_get_this(JSContext *ctx, JSValueConst this_val);

/* js_array_every and js_array_find by their magic, then js_array_reduce */
enum { H_EVERY, H_SOME, H_EACH, H_MAP, H_FILTER, H_FIND, H_FIND_INDEX, H_FIND_LAST, H_FIND_LAST_INDEX,
       H_REDUCE, H_REDUCE_RIGHT, H_REDUCE1, H_REDUCE_RIGHT1, H_SORT };
#define ALL "for(var n=this.length,i=0;i<n;i++)"
#define BACK "for(var i=this.length-1;i>=0;i--)"
static const char *const jit_hosted_src[] = {
    "(function(f,t){" ALL "if(i in this&&!$call(t,f,this[i],i,this))return false;return true})",
    "(function(f,t){" ALL "if(i in this&&$call(t,f,this[i],i,this))return true;return false})",
    "(function(f,t){" ALL "if(i in this)$call(t,f,this[i],i,this)})",
    "(function(f,t){var r=[];" ALL "if(i in this)$def(r,i,$call(t,f,this[i],i,this));"
        "if(r.length!==n)r.length=n;return r})",
    "(function(f,t){var r=[],k=0,v;" ALL "if(i in this){v=this[i];if($call(t,f,v,i,this))$def(r,k++,v)}return r})",
    "(function(f,t){var v;" ALL "{v=this[i];if($call(t,f,v,i,this))return v}})",
    "(function(f,t){" ALL "if($call(t,f,this[i],i,this))return i;return -1})",
    "(function(f,t){var v;" BACK "{v=this[i];if($call(t,f,v,i,this))return v}})",
    "(function(f,t){" BACK "if($call(t,f,this[i],i,this))return i;return -1})",
    "(function(f,x){" ALL "if(i in this)x=f(x,this[i],i,this);return x})",
    "(function(f,x){" BACK "if(i in this)x=f(x,this[i],i,this);return x})",
    /* jl_hosted_ok: the element they start with is there */
    "(function(f){var n=this.length,x=this[0],i=1;for(;i<n;i++)if(i in this)x=f(x,this[i],i,this);return x})",
    "(function(f){var i=this.length-1,x=this[i--];for(;i>=0;i--)if(i in this)x=f(x,this[i],i,this);return x})",
    /* js_sort_slots in C makes the same calls in the same order */
    "(function(f){var a=this,n=a.length,s=[],d=[],i,j,k,e,m,t,w,x,y;"
        "for(i=0;i<n;i++){x=a[i];$def(s,i,x);if(n>8)$def(d,i,x)}"
        "for(i=0;i<n;i+=8){e=i+8<n?i+8:n;"
            "for(j=i+1;j<e;j++){x=s[j];for(k=j-1;k>=i;k--){y=s[k];if(!(+f(y,x)>0))break;s[k+1]=y}s[k+1]=x}}"
        "for(w=8;w<n;w*=2){"
            "for(i=0;i<n;i=e){m=i+w<n?i+w:n;e=m+w<n?m+w:n;j=t=i;k=m;"
                "if(m<e&&+f(s[m-1],s[m])>0){x=s[j];y=s[k];for(;;)"
                    "if(+f(x,y)>0){d[t++]=y;if(++k===e)break;y=s[k]}else{d[t++]=x;if(++j===m)break;x=s[j]}}"
                "while(j<m)d[t++]=s[j++];while(k<e)d[t++]=s[k++]}"
            "x=s;s=d;d=x}"
        "for(i=0;i<n;i++)a[i]=s[i];return a})",
};
#undef ALL
#undef BACK
#define JIT_HOSTED_MAX 256 /* copies */

typedef struct JHosted {
    JSFunctionBytecode *b; /* of the callback */
    JSObject *p, *func;    /* the built-in and the copy */
    int kind;
} JHosted;

/* the kind of a call of p, or -1 */
static int jit_hosted_kind(JSObject *p, int argc)
{
    void *fn = (void *)p->u.cfunc.c_function.generic;
    int magic = p->u.cfunc.magic;
    if (argc < 1)
        return -1;
    if (fn == js_array_every)
        return magic <= H_FILTER ? magic : -1; /* not the ones of typed arrays */
    if (fn == js_array_find)
        return H_FIND + magic;
    if (fn == js_array_sort)
        return H_SORT;
    if (fn == js_array_reduce && magic <= 1)
        return (argc > 1 ? H_REDUCE : H_REDUCE1) + magic;
    return -1;
}

/* whether the function of this kind does for the array a what the built-in does */
static BOOL jl_hosted_ok(JSObject *a, uint64_t kind, JSContext *ctx)
{
    JSObject *q;
    JSProperty *pr;
    JSShapeProperty *prs;
    uint32_t i;
    switch (kind) {
    case H_MAP: case H_FILTER:
        /* the result is an Array: constructor and Symbol.species are the ones of the engine */
        q = JS_VALUE_GET_OBJ(ctx->class_proto[JS_CLASS_ARRAY]);
        if (a->shape->proto != q || find_own_property(&pr, a, JS_ATOM_constructor))
            return FALSE;
        prs = find_own_property(&pr, q, JS_ATOM_constructor);
        if (!prs || (prs->flags & JS_PROP_TMASK) || JS_VALUE_GET_TAG(pr->u.value) != JS_TAG_OBJECT ||
            JS_VALUE_GET_TAG(ctx->array_ctor) != JS_TAG_OBJECT ||
            JS_VALUE_GET_OBJ(pr->u.value) != JS_VALUE_GET_OBJ(ctx->array_ctor))
            return FALSE;
        prs = find_own_property(&pr, JS_VALUE_GET_OBJ(ctx->array_ctor), JS_ATOM_Symbol_species);
        return prs && (prs->flags & JS_PROP_TMASK) == JS_PROP_GETSET && pr->u.getset.getter &&
            pr->u.getset.getter->class_id == JS_CLASS_C_FUNCTION &&
            pr->u.getset.getter->u.cfunc.c_function.getter == js_get_this;
    case H_REDUCE1:
        return a->fast_array && a->u.array.count > 0;
    case H_REDUCE_RIGHT1: case H_SORT:
        if (!a->fast_array || !a->u.array.count || JS_VALUE_GET_TAG(a->prop[0].u.value) != JS_TAG_INT ||
            JS_VALUE_GET_INT(a->prop[0].u.value) != a->u.array.count)
            return FALSE;
        if (kind == H_SORT) {
            /* an undefined goes to the end without a call */
            for (i = 0; i < a->u.array.count; i++) {
                if (JS_VALUE_GET_TAG(a->u.array.u.values[i]) == JS_TAG_UNDEFINED)
                    return FALSE;
            }
        }
        return TRUE;
    default:
        return TRUE;
    }
}

/* a new copy, or NULL. It throws nothing and starts no collection. */
static JSObject *jit_hosted_make(JSContext *ctx, int kind, JSObject *p)
{
    JSRuntime *rt = ctx->rt;
    const char *src = jit_hosted_src[kind];
    size_t gc = rt->malloc_gc_threshold;
    uint8_t strip = rt->strip_flags;
    JSValue v, func = JS_EXCEPTION, old = rt->current_exception;
    JSFunctionBytecode *b;
    RVFunc *rf;
    int i;

    if (js_uncatchable_pending(rt) || rt->interrupt_flag)
        return NULL;
    rt->current_exception = JS_UNINITIALIZED;
    rt->malloc_gc_threshold = -1;
    rt->strip_flags |= JS_STRIP_DEBUG;
    v = js_eval_internal2(ctx, JS_UNDEFINED, src, strlen(src), "<native>", JS_EVAL_TYPE_GLOBAL |
                          JS_EVAL_FLAG_STRICT | JS_EVAL_FLAG_COMPILE_ONLY | JS_EVAL_FLAG_HOSTED, -1, 0);
    if (!JS_IsException(v)) {
        b = JS_VALUE_GET_PTR(v);
        for (i = 0; i < b->cpool_count; i++) {
            if (JS_VALUE_GET_TAG(b->cpool[i]) == JS_TAG_FUNCTION_BYTECODE)
                func = js_closure(ctx, JS_DupValue(ctx, b->cpool[i]), NULL, NULL, FALSE);
        }
        JS_FreeValue(ctx, v);
    }
    if (!JS_IsException(func)) {
        b = JS_VALUE_GET_OBJ(func)->u.func.function_bytecode;
        rf = rv_convert(ctx, b);
        /* a frame with the function keeps the built-in */
        if (rf->arg_count < 0 || JS_DefinePropertyValue(ctx, func, JS_ATOM_target,
                                 JS_DupValue(ctx, JS_MKPTR(JS_TAG_OBJECT, p)), 0) < 0) {
            JS_FreeValue(ctx, func);
            func = JS_EXCEPTION;
        } else {
            rf->hosted = p;
        }
    }
    rt->strip_flags = strip;
    rt->malloc_gc_threshold = gc;
    JS_FreeValue(ctx, js_take_exception(rt));
    rt->current_exception_is_uncatchable = FALSE;
    rt->current_exception = old;
    return JS_IsException(func) ? NULL : JS_VALUE_GET_OBJ(func);
}

/* the copy for the callbacks with the bytecode b, or NULL */
static JSObject *jit_hosted_func(Jit *j, int kind, JSObject *p, JSFunctionBytecode *b)
{
    JHosted *h;
    JSObject *func;
    int i;
    for (i = 0; i < j->nhosted; i++) {
        h = &j->hosted[i];
        if (h->b == b && h->kind == kind && h->p == p)
            return h->func;
    }
    if (j->nhosted == JIT_HOSTED_MAX)
        return NULL;
    if (j->nhosted == j->chosted) {
        h = jit_realloc(j, j->hosted, sizeof(*h) * j->chosted, sizeof(*h) * (j->chosted + 32));
        if (!h)
            return NULL;
        j->hosted = h;
        j->chosted += 32;
    }
    func = jit_hosted_make(j->ctx, kind, p);
    if (!func)
        return NULL;
    js_rc(b)->ref_count++;
    js_rc(p)->ref_count++;
    j->hosted[j->nhosted++] = (JHosted){ .b = b, .p = p, .func = func, .kind = kind };
    return func;
}

static void jit_hosted_free(Jit *j)
{
    while (j->nhosted) {
        JHosted h = j->hosted[--j->nhosted];
        JS_FreeValueRT(j->rt, JS_MKPTR(JS_TAG_OBJECT, h.func));
        JS_FreeValueRT(j->rt, JS_MKPTR(JS_TAG_OBJECT, h.p));
        JS_FreeValueRT(j->rt, JS_MKPTR(JS_TAG_FUNCTION_BYTECODE, h.b));
    }
    jit_mfree(j, j->hosted, sizeof(JHosted) * j->chosted);
    j->hosted = NULL;
    j->chosted = 0;
}

static int jit_gen_next(Jit *j, uint32_t end, int w, int argc, BOOL drop, JSObject *p);

/* The checks of jl_hosted_ok for map and filter of the array q in slot i, for which they are right now.
   FALSE when they cannot be made from constants. */
static BOOL jit_hosted_plain(Jit *j, int i, JSObject *q)
{
    JSContext *ctx = j->ctx;
    JSObject *proto = JS_VALUE_GET_OBJ(ctx->class_proto[JS_CLASS_ARRAY]),
             *ctor = JS_VALUE_GET_OBJ(ctx->array_ctor);
    JSProperty *pr;
    int b;
    int32_t disp;
    if (q->shape != ctx->array_shape || j->depth)
        return FALSE;
    jit_shape(j, i, jit_g(j, i), q->shape);
    /* their properties stay where they are as long as the epoch does */
    jit_rely(proto);
    jit_rely(ctor);
    jit_epoch(j);
    find_own_property(&pr, proto, JS_ATOM_constructor);
    b = e_at(j, &pr->u.value, &disp);
    e_alumi(j, 0, X_CMP, b, -1, disp, jit_low(ctor));
    jit_jcc(j, CC_NE, jit_fail(j));
    e_alumi(j, 0, X_CMP, b, -1, disp + 8, JS_TAG_OBJECT);
    jit_jcc(j, CC_NE, jit_fail(j));
    find_own_property(&pr, ctor, JS_ATOM_Symbol_species);
    jit_known(j, pr->u.getset.getter);
    b = e_at(j, &pr->u.getset.getter, &disp);
    e_alumi(j, 0, X_CMP, b, -1, disp, jit_low(pr->u.getset.getter));
    jit_jcc(j, CC_NE, jit_fail(j));
    return TRUE;
}

/* The call of the built-in p in slot w + j->base as a call of a function from here. 0 when there is
   none for it: nothing is done then. Else 1 more than the next pc, J_END or J_LATER. */
static JSValue jit_vcode(Jit *j, int h);
static int jit_hosted(Jit *j, uint32_t end, int w, int argc, int this, BOOL drop, JSObject *p)
{
    int fi = w + j->base, a0 = fi + 1, kind, g, c, ret, n, v = jit_vfunc(j, a0);
    const JSValue *hs, *h0;
    JSObject *q, *func;
    JSFunctionBytecode *b;
    RVFunc *rf;
    JFunc *f = NULL;

    if (this && p->u.cfunc.cproto == JS_CFUNC_iterator_next)
        return jit_gen_next(j, end, w, argc, drop, p);
    if (!this || p->u.cfunc.realm != j->ctx || j->depth >= 2 || j->f->objects >= JIT_OBJECTS ||
        (kind = jit_hosted_kind(p, argc)) < 0)
        return FALSE;
    hs = jhint(j, fi - 1);
    h0 = jhint(j, a0);
    if (jit_vof(j, fi - 1) >= 0)
        return FALSE;
    if (!hs || (!h0 && v < 0))
        return J_LATER;
    if (JS_VALUE_GET_TAG(*hs) != JS_TAG_OBJECT || (v < 0 && JS_VALUE_GET_TAG(*h0) != JS_TAG_OBJECT))
        return FALSE;
    q = JS_VALUE_GET_OBJ(*hs);
    if (q->class_id != JS_CLASS_ARRAY || (v < 0 && JS_VALUE_GET_OBJ(*h0)->class_id != JS_CLASS_BYTECODE_FUNCTION) ||
        !jl_hosted_ok(q, kind, j->ctx))
        return FALSE;
    b = v < 0 ? JS_VALUE_GET_OBJ(*h0)->u.func.function_bytecode : JS_VALUE_GET_PTR(jit_vcode(j, v));
    func = jit_hosted_func(j, kind, p, b);
    if (!func || !(rf = jit_rf(j, func)) ||
        jit_need(j, fi - 1) != T_OBJ || jit_need(j, a0) != T_OBJ)
        return FALSE;
    /* into this code, with the callback in it. The code of a sort is long. */
    n = min_int(argc, rf->arg_count);
    if (kind != H_SORT)
        f = jit_inlined(j, end, fi, rf, drop ? -1 : fi - 1, n, FALSE);
    if (!f && v >= 0)
        return FALSE;

    jit_same(j, fi, p);
    jit_array(j, fi - 1, jit_g(j, fi - 1));
    if (v < 0) {
        g = jit_g(j, a0);
        e_ptr(j, JR_X, b);
        e_cmpm(j, 1, JR_X, g, offsetof(JSObject, u.func.function_bytecode));
        jit_jcc(j, CC_NE, jit_fail(j));
    }
    if ((kind == H_MAP || kind == H_FILTER) ? !jit_hosted_plain(j, fi - 1, q) : kind >= H_REDUCE1) {
        jit_leaf(j, jl_hosted_ok, jit_g(j, fi - 1), -1, kind, -1);
        e_alu(j, 0, X_TEST, JR_X, JR_X);
        jit_or_call(j, CC_E, &(JCallOut){ end, w, argc, this, drop });
    }
    for (; argc > n; argc--)
        jit_consume(j, fi + argc);
    if (f) {
        if (jit_inline_room(j, f)) {
            c = jit_cold(j, C_CALL);
            j->cold[c].end = end;
            j->cold[c].w = (w & 0xff) | argc << 8 | 1 << 16 | drop << 17;
            j->cold[c].d = fi - 1;
            j->cold[c].argc = -1;
            jit_inline_check(j, fi, c);
        }
        jit_unneeded(j, fi, p);
        /* jit_push gives back what the slot has as a reference of func */
        j->v[fi] = (JV){ .type = T_UNDEF, .kind = K_IMM };
        jit_push(j, f, argc, func, TRUE, fi - 1, FALSE);
        return TRUE;
    }
    jit_flush_below(j, fi - 1, fi, fi);
    c = jit_cold(j, C_CALL);
    j->cold[c].end = end;
    j->cold[c].w = (w & 0xff) | argc << 8 | 1 << 16 | drop << 17;
    j->cold[c].d = fi - 1;
    j->cold[c].mode = 0;
    jit_room(j, fi, 0, rf, c);
    ret = jit_return_point(j, end, fi - 1, fi - 1, drop);
    j->cold[c].argc = ret;
    jit_unneeded(j, fi, p);
    jit_callee(j, end, fi, argc, rf, func, TRUE, fi - 1, -1, 0, drop ? RV_DST_DROP : w - 1, ret);
    return TRUE;
}
