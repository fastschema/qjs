/* for...of over Map and Set, and over keys() and entries() of an Array. Included by regvm-jit-ops.h.

   A step looks at the next record of the map first. When all checks are done it moves the iterator to that
   record, which then has one more reference, as js_map_iterator_next does. */

static JSValue js_map_iterator_next(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv,
                                    BOOL *pdone, int magic);
static void map_decref_record(JSRuntime *rt, JSMapRecord *mr);

/* an iterator leaves the record mr, which is not in the map any more */
static void jl_map_left(JSMapRecord *mr, uint64_t unused, JSContext *ctx)
{
    map_decref_record(ctx->rt, mr);
}

/* a new array [a, b], or NULL */
static JSObject *jl_pair(JSContext *ctx, JSValueConst a, JSValueConst b)
{
    JSObject *p = jl_array_of(2, 0, ctx);
    if (p) {
        p->u.array.u.values[0] = JS_DupValue(ctx, a);
        p->u.array.u.values[1] = JS_DupValue(ctx, b);
    }
    return p;
}
static JSObject *jl_map_entry(JSMapRecord *mr, uint64_t set, JSContext *ctx)
{
    return jl_pair(ctx, mr->key, set ? mr->key : mr->value);
}
static JSObject *jl_array_entry(JSObject *p, uint32_t i, JSContext *ctx)
{
    return jl_pair(ctx, JS_NewInt32(ctx, i), p->u.array.u.values[i]);
}

/* slot d gets the entry fn(a, b), fn(a, k) when b is negative. It can start a collection. */
static void jit_pair(Jit *j, int d, const void *fn, int a, int b, int k)
{
    int obj;
    jit_settle(j);
    obj = jit_galloc(j);
    jit_leaf(j, fn, a, b, k, obj);
    jit_no_memory(j, obj);
    jit_assign(j, d, (JV){ .type = T_OBJ, .kind = K_REG, .reg = obj, .flags = JF_ARR,
                           .x = jit_shape_id(j, j->ctx->array_shape) }, NULL);
}

/* checks that the object in slot i is the built-in next fn with this magic */
static void jit_is_builtin(Jit *j, int i, const void *fn, int magic)
{
    int k = JR_X, r = jroot(j, i);
    if (j->v[r].kind == K_MEM)
        jit_mem_to(j, r, JR_X);
    else
        k = jit_g(j, i);
    e_cmp16(j, k, offsetof(JSObject, class_id), JS_CLASS_C_FUNCTION);
    jit_jcc(j, CC_NE, jit_fail(j));
    e_movp(j, JR_Y, fn);
    e_cmpm(j, 1, JR_Y, k, offsetof(JSObject, u.cfunc.c_function));
    jit_jcc(j, CC_NE, jit_fail(j));
    if (magic >= 0) {
        e_cmp16(j, k, offsetof(JSObject, u.cfunc.magic), magic);
        jit_jcc(j, CC_NE, jit_fail(j));
    }
}

/* the step of the iterator p of a Map or Set in slot i, with its value in slot d. FALSE when the helper
   must do it: nothing is changed then. next: the function in slot i + 1, an object. */
static BOOL jit_map_next(Jit *j, int d, int i, JSObject *p, JSObject *next)
{
#define MR(field) ((int32_t)offsetof(JSMapRecord, field) - (int32_t)offsetof(JSMapRecord, link))
    int set = p->class_id == JS_CLASS_SET_ITERATOR, g, s, el;
    JSMapIteratorData *it = p->u.map_iterator_data;
    struct list_head *head, *hel;
    JSMapRecord *mr;
    int32_t at;
    uint32_t over;
    uint8_t *on, *off;

    if (next->class_id != JS_CLASS_C_FUNCTION || next->u.cfunc.cproto != JS_CFUNC_iterator_next ||
        next->u.cfunc.c_function.iterator_next != js_map_iterator_next || next->u.cfunc.magic != set ||
        !it || JS_VALUE_GET_TAG(it->obj) != JS_TAG_OBJECT)
        return FALSE;
    head = &JS_VALUE_GET_OBJ(it->obj)->u.map_state->records;
    hel = it->cur_record ? it->cur_record->link.next : head->next;
    mr = list_entry(hel, JSMapRecord, link);
    if (hel != head && mr->empty)
        return FALSE;
    g = jit_g(j, i);
    e_cmp16(j, g, offsetof(JSObject, class_id), p->class_id);
    jit_jcc(j, CC_NE, jit_fail(j));
    jit_is_builtin(j, i + 1, js_map_iterator_next, set);
    s = jit_galloc(j);
    el = jit_galloc(j);
    e_load(j, 1, s, g, offsetof(JSObject, u.map_iterator_data));
    g = s;
    e_alumi(j, 0, X_CMP, g, -1, offsetof(JSMapIteratorData, kind), it->kind);
    jit_jcc(j, CC_NE, jit_fail(j));
    e_alumi(j, 0, X_CMP, g, -1, offsetof(JSMapIteratorData, obj) + 8, JS_TAG_OBJECT);
    jit_jcc(j, CC_NE, jit_fail(j));
    /* the head of the list, and the link of the record where it is, or the head */
    s = jit_galloc(j);
    e_load(j, 1, s, g, offsetof(JSMapIteratorData, obj));
    e_load(j, 1, s, s, offsetof(JSObject, u.map_state));
    e_lea(j, 1, s, s, offsetof(JSMapState, records));
    e_load(j, 1, el, g, offsetof(JSMapIteratorData, cur_record));
    e_alu(j, 1, X_TEST, el, el);
    on = e_jcc8(j, CC_NE);
    e_lea(j, 1, el, s, MR(ref_count));
    e_here8(j, on);
    e_load(j, 1, el, el, offsetof(JSMapRecord, link) + offsetof(struct list_head, next));
    e_alu(j, 1, X_CMP, el, s);
    if (hel == head) {
        /* the end: this is not the place for an entry */
        jit_jcc(j, CC_NE, jit_fail(j));
        return FALSE;
    }
    jit_jcc(j, CC_E, jit_fail(j));
    e_lea(j, 1, s, el, MR(empty));
    e_mov32(j, JR_Y, 0);
    e_load_num(j, E_U8, JR_X, s, JR_Y);
    e_alu(j, 0, X_TEST, JR_X, JR_X);
    jit_jcc(j, CC_NE, jit_fail(j));
    if (it->kind == JS_ITERATOR_KIND_KEY_AND_VALUE) {
        at = jit_vnew_array(j, 2);
        if (at >= 0) {
            jit_read(j, at + 1, -1, -1, el, -1, MR(key), &mr->key);
            jit_read(j, at + 2, -1, -1, el, -1, set ? MR(key) : MR(value), set ? &mr->key : &mr->value);
            jit_vset(j, d, at);
        } else {
            e_lea(j, 1, s, el, MR(ref_count));
            jit_pair(j, d, jl_map_entry, s, -1, set);
        }
    } else {
        BOOL key = it->kind == JS_ITERATOR_KIND_KEY || set;
        at = key ? MR(key) : MR(value);
        jit_read(j, d, -1, -1, el, -1, at, key ? &mr->key : &mr->value);
    }
    /* it leaves the record where it was, which goes if it was deleted */
    e_load(j, 1, JR_X, g, offsetof(JSMapIteratorData, cur_record));
    e_alu(j, 1, X_TEST, JR_X, JR_X);
    on = e_jcc8(j, CC_E);
    e_alumi(j, 0, X_CMP, JR_X, -1, offsetof(JSMapRecord, ref_count), 1);
    off = e_jcc8(j, CC_E);
    e_alumi(j, 0, X_SUB, JR_X, -1, offsetof(JSMapRecord, ref_count), 1);
    e_here8(j, on);
    over = e_jmp(j);
    e_here8(j, off);
    jit_leaf(j, jl_map_left, JR_X, -1, 0, -1);
    e_patch(j, over, j->p - j->buf);
    e_alumi(j, 0, X_ADD, el, -1, MR(ref_count), 1);
    e_lea(j, 1, JR_X, el, MR(ref_count));
    e_store(j, 1, JR_X, g, offsetof(JSMapIteratorData, cur_record));
    return TRUE;
#undef MR
}
