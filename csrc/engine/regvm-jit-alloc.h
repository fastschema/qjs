/* regvm-jit-alloc.h: new objects and arrays in machine code, from blocks of the front cache. A collection
   starts only in the functions of C that are called when a list is empty: the heap does not grow here. */

/* the block obj becomes an object like o with the shape sh and room for its properties at the offset props */
static void jit_new_header(Jit *j, int obj, const JSObject *o, JSShape *sh, int props)
{
    JSMallocBlockHeader b = { 0 };
    b.gc_obj_type = JS_GC_OBJ_TYPE_JS_OBJECT;
    b.young = 1;
    e_stim8(j, obj, -5, ((uint8_t *)&b)[3]);
    e_stim(j, 0, obj, -1, -4, 1);
    /* the bits, the class, and no weak references */
    e_stim(j, 1, obj, -1, sizeof(JSGCObjectHeader), ((int32_t *)o)[4]);
    e_ptr(j, JR_X, sh);
    e_store(j, 1, JR_X, obj, offsetof(JSObject, shape));
    e_incm(j, JR_X, -4);
    e_lea(j, 1, JR_X, obj, props);
    e_store(j, 1, JR_X, obj, offsetof(JSObject, prop));
    /* the last one of the list */
    e_lea(j, 1, JR_X, JR_RT, offsetof(JSRuntime, young_obj_list));
    e_load(j, 1, JR_Y, JR_X, offsetof(struct list_head, prev));
    e_store(j, 1, JR_X, obj, offsetof(struct list_head, next));
    e_store(j, 1, JR_Y, obj, offsetof(struct list_head, prev));
    e_store(j, 1, obj, JR_Y, offsetof(struct list_head, next));
    e_store(j, 1, obj, JR_X, offsetof(struct list_head, prev));
}
_Static_assert(sizeof(JSGCObjectHeader) == 16 && offsetof(JSObject, class_id) == 18 &&
               offsetof(JSObject, weakref_count) == 20 && sizeof(JSMallocBlockHeader) == 8 &&
               offsetof(JSMallocBlockHeader, ref_count) == 4, "jit_new_header");

/* obj gets a new object of the shape sh with room for so many properties: js_new_object_inline. sure: NULL, or what
   jl_vnew needs to make one that must be made. */
static JSObject *jl_vnew(const JVKind *k, uint64_t unused, JSContext *ctx);
static void jit_object(Jit *j, JSShape *sh, int room, int obj, const JVKind *sure)
{
    int idx = jit_front(offsetof(JSObject, u) + sizeof(JSProperty) * (size_t)room);
    uint32_t some, done;
    JSObject o;
    if (idx >= 0) {
        memset(&o, 0, sizeof(o));
        o.extensible = TRUE;
        o.class_id = JS_CLASS_OBJECT;
        e_load(j, 1, obj, JR_RT, FRONT(idx, head));
        e_alu(j, 1, X_TEST, obj, obj);
        some = e_jcc(j, CC_E);
        jit_front_take(j, idx, obj);
        jit_new_header(j, obj, &o, sh, offsetof(JSObject, u));
        done = e_jmp(j);
        e_patch(j, some, j->p - j->buf);
    }
    if (sure) {
        jit_leaf(j, jl_vnew, -1, -1, (uintptr_t)sure, obj);
    } else {
        jit_leaf4(j, jl_new, -1, -1, (uintptr_t)sh, obj, room);
        jit_no_memory(j, obj);
    }
    if (idx >= 0)
        e_patch(j, done, j->p - j->buf);
}

/* obj gets a new array with n elements, 0 to 32, whose values are not there yet, or NULL: js_small_array */
static void jit_new_array(Jit *j, int n, int obj, const JVKind *sure)
{
    JSShape *sh = j->ctx->array_shape;
    /* js_values_inline */
    BOOL near = n && n <= JS_ARRAY_NEAR;
    int idx = jit_front(sizeof(JSObject) + sizeof(JSProperty) + (near ? n * sizeof(JSValue) : 0));
    int idx1 = n && !near ? jit_front(n * sizeof(JSValue)) : 0;
    uint32_t some, some1 = 0, done = 0;
    JSObject o;
    if (idx >= 0 && idx1 >= 0 && sh->exotic) {
        memset(&o, 0, sizeof(o));
        o.extensible = o.fast_array = o.is_exotic = TRUE;
        o.class_id = JS_CLASS_ARRAY;
        e_load(j, 1, obj, JR_RT, FRONT(idx, head));
        e_alu(j, 1, X_TEST, obj, obj);
        some = e_jcc(j, CC_E);
        if (n && !near) {
            /* the next one when both are of the same list */
            if (idx == idx1)
                e_load(j, 1, JR_Y, obj, sizeof(JSMallocBlockHeader));
            else
                e_load(j, 1, JR_Y, JR_RT, FRONT(idx1, head));
            e_alu(j, 1, X_TEST, JR_Y, JR_Y);
            some1 = e_jcc(j, CC_E);
        }
        jit_front_take(j, idx, obj);
        if (near)
            e_lea(j, 1, JR_Y, obj, sizeof(JSObject) + sizeof(JSProperty));
        else if (n)
            jit_front_take(j, idx1, JR_Y);
        if (n)
            e_store(j, 1, JR_Y, obj, offsetof(JSObject, u.array.u.values));
        else
            e_stim(j, 1, obj, -1, offsetof(JSObject, u.array.u.values), 0);
        /* and no skip */
        e_stim(j, 1, obj, -1, offsetof(JSObject, u.array.u1.size), n);
        e_stim(j, 0, obj, -1, offsetof(JSObject, u.array.count), n);
        e_stim(j, 1, obj, -1, sizeof(JSObject), n);
        e_stim(j, 1, obj, -1, sizeof(JSObject) + 8, JS_TAG_INT);
        jit_new_header(j, obj, &o, sh, sizeof(JSObject));
        done = e_jmp(j);
        e_patch(j, some, j->p - j->buf);
        if (some1)
            e_patch(j, some1, j->p - j->buf);
    }
    if (sure)
        jit_leaf(j, jl_vnew, -1, -1, (uintptr_t)sure, obj);
    else
        jit_leaf(j, n ? (const void *)jl_array_of : jl_array, -1, -1, n, obj);
    if (done)
        e_patch(j, done, j->p - j->buf);
}

/* the value at base + disp also goes to obj + to. base can be JR_X. Changes JR_X and JR_Y. */
static void jit_copy_value(Jit *j, int base, int32_t disp, int obj, int32_t to)
{
    uint8_t *at;
    e_load(j, 1, JR_Y, base, disp + offsetof(JSValue, tag));
    e_load(j, 1, JR_X, base, disp);
    e_store(j, 1, JR_X, obj, to);
    e_store(j, 1, JR_Y, obj, to + offsetof(JSValue, tag));
    e_alu(j, 0, X_TEST, JR_Y, JR_Y);
    at = e_jcc8(j, CC_NS);
    e_incm(j, JR_X, -4);
    e_here8(j, at);
}

/* the place of the JSVarRef of the captured variable cv in the frame, or -1 */
static int jit_ref_slot(RVFunc *rf, const JSClosureVar *cv)
{
    JSFunctionBytecode *b = rf->b;
    int k = b->vardefs[cv->var_idx + (cv->closure_type == JS_CLOSURE_LOCAL ? b->arg_count : 0)].var_ref_idx;
    return rf->vr_heap || b->func_kind != JS_FUNC_NORMAL || k >= rf->var_ref_count ? -1 :
        RV_HDR * 16 + (int)sizeof(JSStackFrame) + k * (int)sizeof(JSVarRef *);
}

/* obj gets the closure q, and cur is a register for the variables of the function: jl_closure_near.
   FALSE: nothing is made. *slow: the jump when a block is missing, or the JSVarRef of a local. */
/* what the function of q has without its closure variables, in the new block obj */
static void jit_closure_header(Jit *j, const JClosure *q, int obj)
{
    JSFunctionBytecode *b = JS_VALUE_GET_PTR(q->f);
    int32_t props = sizeof(JSFuncObject);
    jit_new_header(j, obj, &q->o, q->sh, props);
    e_stim(j, 1, obj, -1, props, b->defined_arg_count);
    e_stim(j, 1, obj, -1, props + 8, JS_TAG_INT);
    e_ptr(j, JR_X, JS_VALUE_GET_PTR(q->name));
    e_incm(j, JR_X, -4);
    e_store(j, 1, JR_X, obj, props + 16);
    e_stim(j, 1, obj, -1, props + 24, JS_VALUE_GET_TAG(q->name));
    if (b->has_prototype) {
        e_ptr(j, JR_X, j->ctx);
        e_incm(j, JR_X, -4);
        e_alui(j, 1, X_ADD, JR_X, JS_AUTOINIT_ID_PROTOTYPE);
        e_store(j, 1, JR_X, obj, props + 32 + offsetof(JSProperty, u.init.realm_and_id));
        e_stim(j, 1, obj, -1, props + 32 + offsetof(JSProperty, u.init.opaque), 0);
    }
    e_ptr(j, JR_X, b);
    e_incm(j, JR_X, -4);
    e_store(j, 1, JR_X, obj, offsetof(JSObject, u.func.function_bytecode));
    e_load(j, 1, JR_Y, JR_X, offsetof(JSFunctionBytecode, rv));
    e_store(j, 1, JR_Y, obj, offsetof(JSFuncObject, rv));
    e_stim(j, 1, obj, -1, offsetof(JSObject, u.func.home_object), 0);
}
/* The same with a block from the front of its list. Returns the jump for when there is none, or 0 when this is not
   possible. */
static uint32_t jit_closure_block(Jit *j, const JClosure *q, int obj)
{
    int idx = JIT_FREE_CLOSURES ? jit_front(q->size) : -1;
    uint32_t some;
    if (idx < 0)
        return 0;
    e_load(j, 1, obj, JR_RT, FRONT(idx, head));
    e_alu(j, 1, X_TEST, obj, obj);
    some = e_jcc(j, CC_E);
    jit_front_take(j, idx, obj);
    jit_closure_header(j, q, obj);
    return some;
}
static BOOL jit_new_closure(Jit *j, const JClosure *q, int obj, int cur, uint32_t *slow, int *nslow)
{
    JSFunctionBytecode *b = JS_VALUE_GET_PTR(q->f);
    RVFunc *rf = q->rf;
    int32_t props = sizeof(JSFuncObject), refs, cell;
    int idx = q->sh && JIT_FREE_CLOSURES ? jit_front(q->size) : -1, i, n = 0;
    BOOL outer = FALSE;
    if (idx < 0 || b->closure_var_count > JIT_CLOSURE_VARS)
        return FALSE;
    for (i = 0; i < b->closure_var_count; i++) {
        const JSClosureVar *cv = &b->closure_var[i];
        if (cv->closure_type != JS_CLOSURE_LOCAL && cv->closure_type != JS_CLOSURE_ARG)
            outer = TRUE;
        else if (!cv->by_value && jit_ref_slot(rf, cv) < 0)
            return FALSE;
    }
    for (i = 0; i < b->closure_var_count; i++) {
        const JSClosureVar *cv = &b->closure_var[i];
        if (!cv->by_value && (cv->closure_type == JS_CLOSURE_LOCAL || cv->closure_type == JS_CLOSURE_ARG)) {
            e_alumi(j, 1, X_CMP, JR_F, -1, jit_ref_slot(rf, cv), 0);
            slow[n++] = e_jcc(j, CC_E);
        }
    }
    e_load(j, 1, obj, JR_RT, FRONT(idx, head));
    e_alu(j, 1, X_TEST, obj, obj);
    slow[n++] = e_jcc(j, CC_E);
    *nslow = n;
    jit_front_take(j, idx, obj);
    jit_closure_header(j, q, obj);
    if (!b->closure_var_count) {
        e_stim(j, 1, obj, -1, offsetof(JSObject, u.func.var_refs), 0);
        return TRUE;
    }
    refs = props + q->sh->prop_size * (int)sizeof(JSProperty);
    cell = refs + b->closure_var_count * (int)sizeof(JSVarRef *);
    e_lea(j, 1, JR_X, obj, refs);
    e_store(j, 1, JR_X, obj, offsetof(JSObject, u.func.var_refs));
    if (outer) {
        e_load(j, 1, cur, JR_F, -rf->fofs * 16);
        e_load(j, 1, cur, cur, offsetof(JSObject, u.func.var_refs));
    }
    for (i = 0; i < b->closure_var_count; i++, refs += sizeof(JSVarRef *)) {
        const JSClosureVar *cv = &b->closure_var[i];
        int t = cv->closure_type;
        if (!cv->by_value) {
            if (t == JS_CLOSURE_LOCAL || t == JS_CLOSURE_ARG)
                e_load(j, 1, JR_X, JR_F, jit_ref_slot(rf, cv));
            else
                e_load(j, 1, JR_X, cur, cv->var_idx * (int)sizeof(JSVarRef *));
            e_incm(j, JR_X, -4);
            e_store(j, 1, JR_X, obj, refs);
            continue;
        }
        if (t == JS_CLOSURE_LOCAL || t == JS_CLOSURE_ARG) {
            int at = t == JS_CLOSURE_ARG ? 1 - rf->fofs : rf->xvars - rf->var_count;
            jit_copy_value(j, JR_F, (at + cv->var_idx) * 16, obj, cell);
        } else {
            e_load(j, 1, JR_X, cur, cv->var_idx * (int)sizeof(JSVarRef *));
            e_load(j, 1, JR_X, JR_X, offsetof(JSVarRef, pvalue));
            jit_copy_value(j, JR_X, 0, obj, cell);
        }
        e_lea(j, 1, JR_X, obj, cell);
        e_store(j, 1, JR_X, obj, cell + offsetof(JSValueCell, ref_pvalue));
        e_alui(j, 1, X_SUB, JR_X, JS_CELL_REF_OFS);
        e_store(j, 1, JR_X, obj, refs);
        cell += sizeof(JSValueCell);
    }
    return TRUE;
}
#undef FRONT
